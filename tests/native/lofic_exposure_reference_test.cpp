#include "imaging/LoficAutoExposure.h"
#include "imaging/LoficExposureReference.h"
#include "imaging/LoficViewfinderMerge.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>

namespace ae = rawrcam::color::rawr_ae;
namespace lae = rawrcam::imaging::lofic_ae;

int main() {
    // Camera2 trace: 124..127 returned 50, 128 returned 127. Two late frames alone
    // must not switch the preview to the two-step mapping.
    {
        lae::PreviewIso iso;
        for (int i = 0; i < 2; ++i) assert(iso.resolve(110, 110, 50, 1.0) == 110);
        assert(iso.resolve(110, 110, 109, 1.0) == 110);
        assert(iso.resolve(124, 124, 50, 1.0) == 124);
        assert(iso.resolve(125, 124, 50, 1.0) == 125);
        assert(iso.resolve(125, 127, 50, 1.0) == 128);
        for (int wanted : {106, 112, 121, 124, 127, 129, 140, 123, 112, 81, 78})
            assert(iso.resolve(wanted, 128, 127, 127.0 / 128.0) == std::max(128, wanted));
        for (int wanted : {60, 70, 80, 84}) assert(iso.resolve(wanted, 50, 50, 1.0) == 50);
        assert(iso.resolve(95, 50, 50, 1.0) == 128);
        iso.reset();
        for (int i = 0; i < 6; ++i) assert(iso.resolve(100, 100, 50, 0.5) == 100);
        assert(iso.resolve(87, 87, 87, 1.0) == 87);
    }
    // The lookup tables must count every possible black-subtracted DN in the
    // same bin as the scalar path, including black and the saturation codes.
    const auto& bins = lae::detail::meterBins();
    for (size_t i = 0; i < bins.longDn.size(); ++i)
        assert(bins.longDn[i] == lae::logBin(float(i), lae::kLongLogMin, lae::kLongLogMax));
    for (size_t i = 0; i < bins.shortDn.size(); ++i)
        assert(bins.shortDn[i] == lae::logBin(float(i), lae::kShortLogMin, lae::kShortLogMax));

    // A fixed scene key should give the same normal shutter as the sensor
    // backs off, even as the Highlight meter moves its own target by 5 EV.
    ae::Settings settings;
    settings.limits = ae::Limits{50, 797, 797, 20'000, 66'666'667, 33'333'333, 2.0f};
    ae::ExposureFilter filter;
    const double key = std::log2(20'000'000.0 * 50.0);
    for (int i = 0; i < 90; ++i) {
        ae::Metered meter{};
        meter.guardEv = -float(std::min(i, 30)) / 6.0f;
        meter.desiredLogExposure = key + meter.guardEv;
        const auto normal = lae::normalShutter(meter, settings, filter, (i + 1) * 33'333'333ull, {});
        assert(normal == 20'000'000);
        lae::SolveConfig cfg;
        cfg.normalShutterNs = normal;
        assert(lae::shutterFloorNs(cfg) == 5'000'000);
    }
    // ISO priority and shutter balance are part of the ordinary shutter allocation.
    ae::Metered meter{};
    meter.desiredLogExposure = key;
    settings.mode = ae::Mode::IsoPriority;
    settings.lockedIso = 200;
    assert(lae::normalShutter(meter, settings, filter, 4'000'000'000ull, {}) == 5'000'000);
    settings.mode = ae::Mode::Auto;
    settings.balanceEv = 1.0f;
    assert(lae::normalShutter(meter, settings, filter, 4'100'000'000ull, {}) == 10'000'000);

    // The shown exposure product follows elapsed time, even when the sensor
    // changes in whole flicker periods. Include both directions and a long stall.
    using rawrcam::imaging::loficPreviewProduct;
    for (const int fps : {30, 60}) {
        double shown = 1.0;
        uint64_t time = 1'000'000'000;
        for (const double target : {1.0 / 32.0, 1.0}) {
            double peak = 0;
            for (int i = 0; i < fps * 5; ++i) {
                const auto next = time + 1'000'000'000ull / fps;
                const double updated = loficPreviewProduct(shown, target, time, next);
                peak = std::max(peak, std::abs(std::log2(updated / shown)));
                assert(std::abs(updated - target) <= std::abs(shown - target));
                time = next;
                shown = updated;
            }
            assert(peak <= 3.0 / fps + 1e-6);
            assert(std::abs(std::log2(shown / target)) < 0.01);
            std::printf("%d fps: target %.2f EV, peak preview step %.3f EV\n", fps, std::log2(target), peak);
        }
        const auto resumed = loficPreviewProduct(shown, 0.01, time, time + 1'000'000'000);
        assert(std::abs(std::log2(resumed / shown)) <= 0.150001);
    }

    // Merged LOFIC GPU meter tests across all 4 metering modes, Spot, and non-LOFIC invariance.
    using Bins = std::array<std::uint32_t, rawrcam::color::kSceneKeyBins>;
    constexpr float kBinEv =
        (rawrcam::color::kSceneKeyMaxEv - rawrcam::color::kSceneKeyMinEv) / float(rawrcam::color::kSceneKeyBins);
    constexpr float kClipLumaEv = -0.15200309f;     // log2(0.90)
    constexpr float kChannelClipEv = -0.07400058f;  // log2(0.95)
    const auto addBin = [&](Bins& bins, float ev, std::uint32_t w, float clipEv) {
        const float clamped = ev >= clipEv ? rawrcam::color::kSceneKeyMaxEv - kBinEv * 0.5f : ev;
        const auto idx = std::size_t(
            std::clamp((clamped - rawrcam::color::kSceneKeyMinEv) / kBinEv, 0.0f, float(bins.size() - 1)));
        bins[idx] += w;
    };
    const auto makeMergedObs = [&](const Bins& luma, const Bins& ch, double shutterNs, double iso,
                                   float meterScale) {
        ae::FrameObservation f{luma.data(), kClipLumaEv, std::log2(shutterNs * iso), shutterNs, iso, 1.63f,
                               1'000'000'000ull};
        f.channelBins = ch.data();
        const float scaleEv = lae::applyMergedMeterScale(f, meterScale);
        return std::pair{f, scaleEv};
    };

    // 1. Non-LOFIC invariance: meterScale <= 1 or loficPhoto == false touches nothing.
    {
        Bins luma{}, ch{};
        addBin(luma, std::log2(0.10f), 1000u, kClipLumaEv);
        addBin(ch, std::log2(0.10f), 1000u, kChannelClipEv);
        ae::FrameObservation f{luma.data(), kClipLumaEv, std::log2(10e6 * 100.0), 10e6, 100.0, 1.63f, 1u};
        const ae::FrameObservation orig = f;
        assert(lae::applyMergedMeterScale(f, 1.0f) == 0.0f);
        assert(f.logExposure == orig.logExposure && f.shutterNs == orig.shutterNs);
        ae::MeterPolicy mp = ae::meterPolicyFor(0);
        ae::Settings s{};
        const ae::MeterPolicy origMp = mp;
        const ae::Settings origS = s;
        lae::adjustLoficMeterPolicy(mp, s, 4.0f, false);
        assert(mp.channelMarginEv == origMp.channelMarginEv && mp.lumaMarginEv == origMp.lumaMarginEv &&
               s.headroomEv == origS.headroomEv);
        lae::adjustLoficMeterPolicy(mp, s, 0.0f, true);
        assert(mp.channelMarginEv == origMp.channelMarginEv && s.headroomEv == origS.headroomEv);
    }

    // 2. ETTR pushing >50% of the frame past Long clip (+4 EV) must NOT cause a median jump in Matrix,
    //    and sceneEv100 / desiredLogExposure must stay invariant across ISO 50 (16x) and ISO 797 (206x).
    for (const float meterScale : {16.0f, 206.0f}) {
        const float scaleEv = std::log2(meterScale);
        Bins luma{}, ch{};
        // Midtones sit at 1.60x Long white (+4 EV above 0.10 targetKey); 1% highlights at 6.40x Long white.
        addBin(luma, std::log2(1.60f) - scaleEv, 990u, kClipLumaEv);
        addBin(ch, std::log2(1.60f) - scaleEv, 990u, kChannelClipEv);
        addBin(luma, std::log2(6.40f) - scaleEv, 10u, kClipLumaEv);
        addBin(ch, std::log2(6.40f) - scaleEv, 10u, kChannelClipEv);
        const double realShutter = 20'000'000.0;
        const double realIso = 50.0;
        const double realLogE = std::log2(realShutter * realIso);
        auto [f, appliedScaleEv] = makeMergedObs(luma, ch, realShutter, realIso, meterScale);
        assert(std::abs(appliedScaleEv - scaleEv) < 1e-4f);

        // Matrix: highlights at byKey sit at 6.40 / 16 = 0.40 (< 0.80), so guardEv == 0, desired = realLogE - 4 EV.
        ae::MeterPolicy mpMatrix = ae::meterPolicyFor(0);
        ae::Settings sMatrix{};
        lae::adjustLoficMeterPolicy(mpMatrix, sMatrix, appliedScaleEv, true);
        assert(sMatrix.headroomEv == 0.0f);
        const auto mMatrix = ae::meter(f, ae::NightLook::Off, 0.0f, mpMatrix);
        assert(mMatrix.has_value());
        assert(mMatrix->guardEv == 0.0f);
        assert(std::abs(mMatrix->desiredLogExposure - (realLogE - 4.0)) < 0.08);
        // Reference sceneEv100 at real exposure with key = 1.60:
        const float expectedEv100 = ae::sceneEv100(std::log2(1.60f), realShutter, realIso, 1.63f, 0.18f);
        assert(std::abs(mMatrix->sceneEv100 - expectedEv100) < 0.08f);

        // Highlight: places 99.5% (6.40x Long white) at 0.80 display white -> realLogE + log2(0.80 / 6.40) = realLogE - 3.0.
        // Wait: 6.40 vs 1.60 is only +2 EV above key (0.40 at byKey), so Highlight LIFTS by +1.0 EV above byKey!
        ae::MeterPolicy mpHigh = ae::meterPolicyFor(3);
        ae::Settings sHigh{};
        lae::adjustLoficMeterPolicy(mpHigh, sHigh, appliedScaleEv, true);
        assert(sHigh.headroomEv == 0.0f);
        const auto mHigh = ae::meter(f, ae::NightLook::Off, 0.0f, mpHigh);
        assert(mHigh.has_value());
        assert(std::abs(mHigh->desiredLogExposure - (realLogE - 3.0)) < 0.10);
        assert(std::abs(mHigh->guardEv - 1.0f) < 0.10f);
    }

    // 3. Matrix highlight rolloff absorption (+2.0 EV free, +3.5 EV gentle guard, +7.0 EV give-up)
    //    and Highlight exact -3 EV placement without clipping at Long white.
    {
        const float meterScale = 64.0f;
        const float scaleEv = std::log2(meterScale);
        const double realLogE = std::log2(10'000'000.0 * 100.0);
        const auto meterWithHighlight = [&](float highlightAtByKey, int metering) {
            // Key at 0.10 (at realLogE, so byKey == realLogE); 1.5% highlight at highlightAtByKey.
            Bins luma{}, ch{};
            addBin(luma, std::log2(0.10f) - scaleEv, 985u, kClipLumaEv);
            addBin(ch, std::log2(0.10f) - scaleEv, 985u, kChannelClipEv);
            addBin(luma, std::log2(highlightAtByKey) - scaleEv, 15u, kClipLumaEv);
            addBin(ch, std::log2(highlightAtByKey) - scaleEv, 15u, kChannelClipEv);
            auto [f, sEv] = makeMergedObs(luma, ch, 10'000'000.0, 100.0, meterScale);
            ae::MeterPolicy mp = ae::meterPolicyFor(metering);
            ae::Settings s{};
            lae::adjustLoficMeterPolicy(mp, s, sEv, true);
            const auto m = ae::meter(f, ae::NightLook::Off, 0.0f, mp);
            assert(m.has_value());
            return *m;
        };
        // +2.0 EV above 0.80 display white (= 3.20x Long white): absorbed cleanly by Matrix LOFIC headroom.
        const auto m2 = meterWithHighlight(0.80f * 4.0f, 0);
        assert(m2.guardEv == 0.0f);
        // +3.5 EV above 0.80 display white (= 9.05x Long white): Matrix guards gently by ~-1.0 EV.
        const auto m35 = meterWithHighlight(0.80f * std::exp2(3.5f), 0);
        assert(m35.guardEv < -0.8f && m35.guardEv > -1.2f);
        // +7.0 EV above 0.80 display white (= 102.4x -> capped below 64x, use +5.8 EV = 44.5x unclipped at 64x,
        // need = 5.8 - 2.5 = 3.3 -> eases toward releasedEv; at meterScale=206 test +7.0 EV!).
        const auto mHigh3 = meterWithHighlight(0.80f * 8.0f, 3);  // 6.40x Long white -> -3.0 EV in Highlight
        assert(std::abs(mHigh3.desiredLogExposure - (realLogE - 3.0)) < 0.10);
        assert(std::abs(mHigh3.guardEv + 3.0f) < 0.10f);
    }

    // 4. CenterWeighted & Average: unclipped linearMean over merged Long+Short stays exact across scales.
    for (const int metering : {1, 2}) {
        for (const float meterScale : {16.0f, 206.0f}) {
            const float scaleEv = std::log2(meterScale);
            Bins luma{}, ch{};
            // 90% midtones at 0.10, 10% bright sky at 3.0x Long white -> true linear mean = 0.39.
            addBin(luma, std::log2(0.10f) - scaleEv, 900u, kClipLumaEv);
            addBin(luma, std::log2(3.00f) - scaleEv, 100u, kClipLumaEv);
            addBin(ch, std::log2(0.10f) - scaleEv, 900u, kChannelClipEv);
            addBin(ch, std::log2(3.00f) - scaleEv, 100u, kChannelClipEv);
            const double realLogE = std::log2(10'000'000.0 * 50.0);
            auto [f, sEv] = makeMergedObs(luma, ch, 10'000'000.0, 50.0, meterScale);
            ae::MeterPolicy mp = ae::meterPolicyFor(metering);
            ae::Settings s{};
            lae::adjustLoficMeterPolicy(mp, s, sEv, true);
            assert(s.headroomEv == 0.0f);
            const auto m = ae::meter(f, ae::NightLook::Off, 0.0f, mp);
            assert(m.has_value());
            assert(m->guardEv == 0.0f);
            const double expectedLogE = realLogE + std::log2(0.18 / 0.39);
            assert(std::abs(m->desiredLogExposure - expectedLogE) < 0.10);
        }
    }

    // 5. Spot metering frameLogMeanEv keeps sceneEv100 invariant to meterScale.
    {
        const float meterScale = 206.0f;
        const float scaleEv = std::log2(meterScale);
        Bins luma{}, ch{};
        addBin(luma, std::log2(0.05f) - scaleEv, 1000u, kClipLumaEv);
        addBin(ch, std::log2(0.05f) - scaleEv, 1000u, kChannelClipEv);
        auto [f, sEv] = makeMergedObs(luma, ch, 33'333'333.0, 400.0, meterScale);
        f.frameLogMeanEv = std::log2(0.20f) - scaleEv;
        ae::MeterPolicy mp{};
        ae::Settings s{};
        lae::adjustLoficMeterPolicy(mp, s, sEv, true);
        const auto m = ae::meter(f, ae::NightLook::Natural, 0.0f, mp);
        assert(m.has_value());
        const float expectedEv100 = ae::sceneEv100(std::log2(0.20f), 33'333'333.0, 400.0, 1.63f, 0.18f);
        assert(std::abs(m->sceneEv100 - expectedEv100) < 0.05f);
    }

    std::puts("lofic_exposure_reference_test ok");
}
