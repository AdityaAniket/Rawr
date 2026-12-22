#include "imaging/LoficAutoExposure.h"
#include "imaging/LoficGrab.h"
#include "imaging/LoficViewfinderMerge.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#define CHECK(cond)                                                                                     \
    do {                                                                                                \
        if (!(cond)) {                                                                                  \
            std::fprintf(stderr, "%s:%d FAILED: %s\n", __FILE__, __LINE__, #cond);                      \
            return 1;                                                                                   \
        }                                                                                               \
    } while (0)

namespace {

using namespace rawrcam::imaging;
using namespace rawrcam::imaging::lofic_ae;

std::vector<uint8_t> packRaw14(const std::vector<int>& raw, uint32_t width, uint32_t rows) {
    const size_t rowBytes = size_t(width / 4u) * 7u;
    std::vector<uint8_t> out(size_t(rows) * rowBytes, 0u);
    for (uint32_t y = 0; y < rows; ++y) {
        uint8_t* dst = out.data() + size_t(y) * rowBytes;
        const int* src = raw.data() + size_t(y) * width;
        for (uint32_t x = 0; x < width; x += 4u, dst += 7u) {
            uint32_t lsb = 0u;
            for (uint32_t i = 0; i < 4u; ++i) {
                const uint32_t v = uint32_t(std::clamp(src[x + i], 0, 16383));
                dst[i] = uint8_t(v >> 6u);
                lsb |= (v & 63u) << (6u * i);
            }
            dst[4] = uint8_t(lsb & 0xffu);
            dst[5] = uint8_t((lsb >> 8u) & 0xffu);
            dst[6] = uint8_t((lsb >> 16u) & 0xffu);
        }
    }
    return out;
}

std::vector<uint8_t> packRaw10(const std::vector<int>& raw, uint32_t width, uint32_t rows) {
    const size_t rowBytes = size_t(width / 4u) * 5u;
    std::vector<uint8_t> out(size_t(rows) * rowBytes, 0u);
    for (uint32_t y = 0; y < rows; ++y) {
        uint8_t* dst = out.data() + size_t(y) * rowBytes;
        const int* src = raw.data() + size_t(y) * width;
        for (uint32_t x = 0; x < width; x += 4u, dst += 5u) {
            uint32_t lsb = 0u;
            for (uint32_t i = 0; i < 4u; ++i) {
                const uint32_t v = uint32_t(std::clamp(src[x + i], 0, 1023));
                dst[i] = uint8_t(v >> 2u);
                lsb |= (v & 3u) << (2u * i);
            }
            dst[4] = uint8_t(lsb & 0xffu);
        }
    }
    return out;
}

// Builds a MeterSample directly from a synthetic scene electron distribution (at exposure `t0Ns`, `iso0`).
MeterSample sampleFromElectrons(const std::vector<double>& electrons, int64_t t0Ns, int32_t iso0) {
    MeterSample m{};
    m.exposureNs = t0Ns;
    m.iso = iso0;
    m.rows = 3072u;
    const double g0 = std::clamp(double(iso0) / double(kIsoBase), 1.0, double(kMaxAnalogGain));
    std::vector<double> shorts, longs;
    shorts.reserve(electrons.size());
    longs.reserve(electrons.size());
    for (const double Ne : electrons) {
        const double lDn = std::clamp(Ne * double(kLongDnPerElecBase) * g0, 0.0, double(kLongClip));
        const double sDn = std::clamp(Ne / double(kLongElecPerShortDn), 0.0, double(kShortClip));
        shorts.push_back(sDn);
        longs.push_back(lDn);
        ++m.totalSamples;
        if (lDn < double(kLongValidMax)) {
            ++m.longBins[logBin(float(lDn), kLongLogMin, kLongLogMax)];
        } else {
            ++m.longClippedSamples;
            ++m.shortBins[logBin(float(sDn), kShortLogMin, kShortLogMax)];
        }
    }
    std::sort(shorts.begin(), shorts.end());
    std::sort(longs.begin(), longs.end());
    const size_t idx = std::min(shorts.size() - 1u, size_t(double(shorts.size()) * 0.999));
    for (size_t c = 0; c < 4u; ++c) {
        m.shortChTop[c] = float(shorts[idx]);
        m.longChTop[c] = float(longs[idx]);
    }
    return m;
}

int testPackedSamplingAndBlueChannel() {
    // Pure blue highlight (BGGR site (0,0) = Blue) covering 1% of frame at S=800; G/R at S=20.
    // Odd strides must detect the Blue highlight in shortChTop[0].
    const uint32_t W = 256u, H = 256u;
    std::vector<int> rawL(size_t(W) * H, kLongBlackDefault + 5000);
    std::vector<int> rawS(size_t(W) * H, kShortBlackDefault + 20);
    for (uint32_t y = 0; y < 32u; ++y) {
        for (uint32_t x = 0; x < 32u; ++x) {
            if ((y & 1u) == 0u && (x & 1u) == 0u) {
                rawL[size_t(y) * W + x] = 16383;
                rawS[size_t(y) * W + x] = kShortBlackDefault + 800;
            }
        }
    }
    const auto lp = packRaw14(rawL, W, H);
    const auto sp = packRaw10(rawS, W, H);
    auto sample = samplePackedPair(lp.data(), size_t(W / 4u) * 7u, sp.data(), size_t(W / 4u) * 5u, W, H);
    sample.exposureNs = 10'000'000;
    sample.iso = 100;
    std::printf("  packed BGGR sample: total=%u shortChTop=[%.0f, %.0f, %.0f, %.0f]\n", sample.totalSamples,
                sample.shortChTop[0], sample.shortChTop[1], sample.shortChTop[2], sample.shortChTop[3]);
    CHECK(sample.shortChTop[0] >= 795.0f);  // Blue highlight captured!
    CHECK(sample.shortChTop[1] <= 25.0f);
    CHECK(sample.shortChTop[2] <= 25.0f);
    CHECK(sample.shortChTop[3] <= 25.0f);
    CHECK(sample.shortHighlight == 800.0f);
    const float excess = highlightExcessEv(sample, 10'000'000, 100, 0.95f, 0.3f);
    CHECK(excess > 4.4f && excess < 4.6f);
    CHECK(std::abs(highlightExcessEv(sample, 5'000'000, 100, 0.95f, 0.3f) - (excess - 1)) < 0.001f);
    CHECK(std::abs(highlightExcessEv(sample, 5'000'000, 200, 0.95f, 0.3f) - excess) < 0.001f);
    sample.shortHighlight = 2.0f;
    CHECK(highlightExcessEv(sample, 10'000'000, 100, 0.95f, 0.3f) == 0.3f);
    CHECK(samplePackedPair(lp.data(), size_t(W / 4u) * 7u, sp.data(), size_t(W / 4u) * 5u - 1u, W, H)
              .totalSamples == 0u);
    return 0;
}

int testTinyHighlightSeparatesDisplayAndShutter() {
    // A 40 x 40 sampling grid puts 400 samples on each CFA site. Illuminate one sample per site (0.25%).
    constexpr uint32_t width = 40u * kLiveMeterColStep, rows = 40u * kLiveMeterRowStep;
    constexpr size_t longPitch = width / 4u * 7u, shortPitch = width / 4u * 5u;
    constexpr int64_t timestamp = 1'000'000'000, shutterNs = 10'000'000;
    constexpr int backgroundDn = 120, highlightDn = 800;
    constexpr float channelClip = 0.95f, fallbackEv = 0.3f;
    const auto longRaw = packRaw14(std::vector<int>(size_t(width) * rows, 16383), width, rows);
    std::vector<int> shortPixels(size_t(width) * rows, kShortBlackDefault + backgroundDn);
    for (const uint32_t y : {0u, kLiveMeterRowStep})
        for (const uint32_t x : {0u, kLiveMeterColStep})
            shortPixels[size_t(y) * width + x] = kShortBlackDefault + highlightDn;
    const auto shortRaw = packRaw10(shortPixels, width, rows);

    const auto liveLong = sampleLivePlane(timestamp, longRaw.data(), longPitch, width, rows, true);
    const auto liveShort = sampleLivePlane(timestamp, shortRaw.data(), shortPitch, width, rows, false);
    auto samples = std::array{
        samplePackedPair(longRaw.data(), longPitch, shortRaw.data(), shortPitch, width, rows,
                         kLongBlackSites, kShortBlackSites, kLiveMeterRowStep, kLiveMeterColStep),
        sampleLivePair(liveLong, liveShort)};
    const double displayEv = std::log2(double(backgroundDn) * kModelKBase / (kLongClip * channelClip));
    const double physicalShutter = double(shutterNs) * kShortClip / highlightDn * std::exp2(-kShortMarginEv);
    for (auto& sample : samples) {
        sample.exposureNs = shutterNs;
        sample.iso = kIsoBase;
        CHECK(sample.totalSamples == 1600u);
        CHECK(std::all_of(sample.shortChTop.begin(), sample.shortChTop.end(),
                          [](float dn) { return dn == highlightDn; }));
        CHECK(sample.shortHighlight == backgroundDn);
        CHECK(std::abs(highlightExcessEv(sample, shutterNs, kIsoBase, channelClip, fallbackEv) - displayEv) < 0.001);
        CHECK(std::abs(double(solve(sample, SolveConfig{}).shutterNs) - physicalShutter) < 10.0);
    }
    return 0;
}

int testLiveTimestampMatching() {
    auto& grab = LoficGrab::instance();
    grab.setActive(true);
    CHECK(grab.exposureIntent().mode == -1 && !grab.liveMeterWanted());
    LoficGrab::ExposureIntent intent;
    intent.mode = 0;
    intent.liveMeterEnabled = true;
    grab.setExposureIntent(intent);
    CHECK(grab.liveMeterWanted());

    constexpr uint32_t width = 84u, rows = 76u;
    constexpr int64_t frameA = 1'000'000'000, frameB = frameA + 33'000'000, frameC = frameB + 33'000'000;
    const auto longRaw = packRaw14(std::vector<int>(width * rows, 16383), width, rows);
    const auto shortA = packRaw10(std::vector<int>(width * rows, kShortBlackDefault + 110), width, rows);
    const auto shortB = packRaw10(std::vector<int>(width * rows, kShortBlackDefault + 710), width, rows);
    constexpr size_t shortPitch = width / 4u * 5u;
    const auto latest = [&] {
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return grab.latestMeterSample(now);
    };

    // Long and nearby metadata arrive first. A neighbouring Short or result must not complete the sample.
    grab.sampleLiveMeter(frameA, longRaw.data(), width, rows);
    grab.offerMeterShort(frameB, shortB.data(), shortPitch, width, rows);
    grab.offerResult(frameB, 300, 2'000'000, {});
    CHECK(!latest());
    grab.offerMeterShort(frameA, shortA.data(), shortPitch, width, rows);
    CHECK(!latest());
    grab.offerResult(frameA, 100, 7'000'000, {});
    auto sample = latest();
    CHECK(sample && sample->timestampNs == frameA && sample->iso == 100 && sample->exposureNs == 7'000'000);
    CHECK(sample->totalSamples == sample->longClippedSamples && sample->maxShortTop() == 110.0f);

    // Short and result can also arrive first, with a different exposure and highlight level.
    grab.sampleLiveMeter(frameB, longRaw.data(), width, rows);
    sample = latest();
    CHECK(sample && sample->timestampNs == frameB && sample->iso == 300 && sample->exposureNs == 2'000'000);
    CHECK(sample->maxShortTop() == 710.0f);

    // Buffered Long and old intent cannot be used after a camera session switch.
    grab.sampleLiveMeter(frameC, longRaw.data(), width, rows);
    grab.setActive(false);
    grab.setActive(true);
    CHECK(grab.exposureIntent().mode == -1 && !grab.liveMeterWanted() && !latest());
    grab.setExposureIntent(intent);
    grab.offerResult(frameC, 400, 5'000'000, {});
    grab.offerMeterShort(frameC, shortB.data(), shortPitch, width, rows);
    CHECK(!latest());
    grab.setActive(false);
    return 0;
}

int testStillPairProvenanceAndIsoConversion() {
    auto& grab = LoficGrab::instance();
    grab.setActive(true);
    constexpr uint32_t width = 8u, rows = 2u;
    const auto longRaw = packRaw14(std::vector<int>(width * rows, 4000), width, rows);
    const auto shortRaw = packRaw10(std::vector<int>(width * rows, 400), width, rows);
    constexpr auto noWait = std::chrono::milliseconds(0);
    grab.request();
    grab.offerShort(99, shortRaw.data(), width, rows);
    grab.offerLong(100, longRaw.data(), width, rows);
    CHECK(!grab.wait(noWait));

    grab.request();
    grab.offerLong(101, longRaw.data(), width, rows);
    grab.offerResult(101, 150, 2'000'000, {}, {}, 0, 0, {7, 2'000'000, 100, true});
    grab.offerShort(101, shortRaw.data(), width, rows);
    const auto pair = grab.wait(noWait);
    CHECK(pair && pair->resultMatched && pair->iso == 150 && pair->exposureNs == 2'000'000);
    CHECK(pair->request.capture && pair->request.serial == 7 && pair->request.iso == 100 &&
          pair->request.exposureNs == 2'000'000);

    LoficGrab::ExposureIntent intent;
    intent.mode = 0;
    intent.reportedPerRequest = 1.5;
    grab.setExposureIntent(intent);
    grab.noteViewfinderExposure(300'000'000.0, 0.5f);
    const auto shown = grab.viewfinderTargetLogExposure(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    CHECK(shown && std::abs(*shown - std::log2(100'000'000.0)) < 1e-6);
    grab.setCaptureExposure(4'000'000, 200);
    CHECK(grab.captureExposure() == std::make_pair(int64_t(4'000'000), int32_t(200)));
    CHECK(grab.shotViewfinderExposure(200, 4'000'000) == 0.0);
    CHECK(grab.shotViewfinderExposure(300, 4'000'000) == 300'000'000.0);
    grab.offerResult(102, 300, 4'000'000, {});
    grab.setCaptureExposure(8'000'000, 300);
    CHECK(grab.shotViewfinderExposure(450, 8'000'000) == 300'000'000.0);

    grab.setActive(false);
    CHECK(grab.captureExposure().first == 0 && grab.shotViewfinderExposure(450, 8'000'000) == 0.0);
    grab.setActive(true);
    grab.request();
    grab.offerShort(202, shortRaw.data(), width, rows);
    grab.offerLong(202, longRaw.data(), width, rows);
    grab.offerResult(202, 0, 0, {});
    grab.offerResult(203, 125, 1'000'000, {});
    const auto unmatched = grab.wait(noWait);
    CHECK(unmatched && unmatched->timestampNs == 202 && !unmatched->resultMatched);
    CHECK(unmatched->iso == 0 && unmatched->exposureNs == 0);

    // A missing result can still carry the legacy fallback as explicitly unconfirmed metadata.
    grab.request();
    grab.offerLong(204, longRaw.data(), width, rows);
    grab.offerShort(204, shortRaw.data(), width, rows);
    const auto missing = grab.wait(noWait);
    CHECK(missing && missing->timestampNs == 204 && !missing->resultMatched);
    CHECK(missing->iso == 125 && missing->exposureNs == 1'000'000);
    CHECK(!missing->request.capture && missing->request.serial == 0);
    grab.setActive(false);
    return 0;
}

int testStillQueueAndConsecutiveFollow() {
    auto& grab = LoficGrab::instance();
    grab.setActive(true);
    constexpr uint32_t width = 8u, rows = 2u;
    const auto longRaw = packRaw14(std::vector<int>(width * rows, 4000), width, rows);
    const auto shortRaw = packRaw10(std::vector<int>(width * rows, 400), width, rows);
    constexpr auto noWait = std::chrono::milliseconds(0);
    constexpr int64_t first = 2'000'000'000, interval = 33'000'000;
    const auto stamp = [](int frame) { return first + frame * interval; };
    const auto offerLong = [&](int frame) { grab.offerLong(stamp(frame), longRaw.data(), width, rows); };
    const auto offerShort = [&](int frame) { grab.offerShort(stamp(frame), shortRaw.data(), width, rows); };
    const auto offerResult = [&](int frame) { grab.offerResult(stamp(frame), 150 + frame, 2'000'000 + 5'000 * frame, {}); };

    grab.follow(4);
    grab.request();
    offerShort(0);
    offerShort(1);
    offerShort(2);
    offerLong(0);
    offerLong(3);
    // Long has passed the full Short queue. Accept Short 4 even though Long 4 has yet to arrive and Long 0
    // still matches Short 0. Otherwise Long 5 evicts Long 0 and no valid pair remains.
    offerShort(4);
    offerLong(4);
    offerLong(5);
    offerResult(4);
    const auto initial = grab.wait(noWait);
    CHECK(initial && initial->timestampNs == stamp(4) && initial->resultMatched);

    // Matching results can arrive before RAW, after both RAWs, or after the next frame's result. Follow must
    // keep the pairs and return them by frame time, with the result for each exact timestamp.
    offerShort(5);
    offerResult(6);
    offerShort(6);
    offerLong(6);
    offerLong(7);
    offerShort(7);
    offerResult(7);
    offerResult(5);
    for (int frame = 5; frame <= 7; ++frame) {
        const auto pair = grab.wait(noWait);
        CHECK(pair && pair->timestampNs == stamp(frame) && pair->resultMatched);
        CHECK(pair->timestampNs - stamp(frame - 1) == interval);
        CHECK(pair->iso == 150 + frame && pair->exposureNs == 2'000'000 + 5'000 * frame);
    }
    // follow(0) must clear wanting even when request() timed out before the first pair arrived.
    grab.follow(0);
    CHECK(!grab.wanted());
    grab.follow(4);
    grab.request();
    CHECK(grab.wanted());
    grab.follow(0);
    CHECK(!grab.wanted());
    grab.setActive(false);
    return 0;
}

int testAutoShortEttrAndClippedBackoff() {
    // Low-DR daylight scene (100..25,000 e- at 1 ms ISO 50): Auto should lengthen shutter into Short (Short-ETTR)
    // until Short sits ~0.65 EV under clip (~610 DN = ~293,000 e- -> ~11.7x longer -> ~11.7 ms)!
    std::vector<double> scene(4000);
    for (size_t i = 0; i < scene.size(); ++i) scene[i] = 100.0 * std::pow(250.0, double(i) / double(scene.size() - 1));
    auto m = sampleFromElectrons(scene, 1'000'000, 50);
    SolveConfig cfg;
    cfg.mode = Mode::Auto;
    cfg.shutterMaxNs = 33'333'333;
    const auto sol = solve(m, cfg);
    std::printf("  Auto Short-ETTR: 1.0 ms -> %.2f ms ISO %d (headroom=%.2f EV)\n", sol.shutterNs / 1e6, sol.iso,
                sol.shortHeadroomEv);
    CHECK(sol.shutterNs > 9'000'000 && sol.shutterNs < 15'000'000);
    CHECK(sol.iso == 50);
    CHECK(!sol.shutterCapped);

    // When the highlights allow more than either ceiling, Auto follows the selected limit and snaps
    // down to a whole 50 Hz light period.
    const auto dim = sampleFromElectrons(std::vector<double>(4000, 300.0), 1'000'000, 50);
    cfg.flickerPeriodNs = 10'000'000;
    CHECK(solve(dim, cfg).shutterNs == 30'000'000);
    cfg.shutterMaxNs = 66'666'667;
    const auto longer = solve(dim, cfg);
    CHECK(longer.shutterCapped);
    CHECK(longer.shutterNs == 60'000'000);
    LiveController live;
    cfg.shutterMaxNs = 33'333'333;
    const auto firstLive = live.update(dim, cfg, 1'000'000);
    CHECK(firstLive.shutterNs > dim.exposureNs && firstLive.shutterNs < 30'000'000);
    uint64_t nowNs = 1'000'000;
    for (int frame = 0; frame < 120; ++frame) {
        nowNs += 33'333'333;
        live.update(dim, cfg, nowNs);
    }
    CHECK(live.last().shutterNs == 30'000'000);
    cfg.shutterMaxNs = 66'666'667;
    for (int frame = 0; frame < 60; ++frame) {
        nowNs += 33'333'333;
        live.update(dim, cfg, nowNs);
    }
    CHECK(live.last().shutterNs == longer.shutterNs);
    cfg.mode = Mode::IsoPriority;
    cfg.lockedIso = 200;
    const auto locked = solve(dim, cfg);
    CHECK(locked.shutterNs == longer.shutterNs && locked.iso == 200);
    cfg.mode = Mode::Auto;
    cfg.flickerPeriodNs = 0;

    // Fully clipped Short leaves the raw still target one stop below the measured shutter.
    std::vector<double> clipped(4000, 600'000.0);
    auto mc = sampleFromElectrons(clipped, 10'000'000, 50);
    const auto solC = solve(mc, cfg);
    std::printf("  Clipped Short backoff: 10.0 ms -> %.2f ms (clipped=%d)\n", solC.shutterNs / 1e6,
                solC.shortWasClipped ? 1 : 0);
    CHECK(solC.shortWasClipped);
    CHECK(solC.wantedShutterNs == 5'000'000 && solC.shutterNs == 5'000'000);
    return 0;
}

int testNormalShutterLimitsAutoAndIsoPriority() {
    const std::vector<double> clippedScene(1000, 800'000.0);
    const auto first = sampleFromElectrons(clippedScene, 20'000'000, 100);
    const auto retry = sampleFromElectrons(clippedScene, 15'000'000, 100);
    SolveConfig cfg;
    cfg.shutterMaxNs = 80'000'000;
    for (const auto mode : {Mode::Auto, Mode::IsoPriority}) {
        cfg.mode = mode;
        cfg.lockedIso = 320;
        cfg.normalShutterNs = 0;
        cfg.flickerPeriodNs = 0;
        cfg.shutterMaxNs = 80'000'000;
        const auto uncapped = solve(first, cfg);
        CHECK(uncapped.shutterNs == 10'000'000 && !uncapped.shutterCapped);
        cfg.normalShutterNs = 60'000'000;
        const auto limited = solve(first, cfg);
        CHECK(limited.shutterNs == 15'000'000 && limited.shutterCapped);
        CHECK(limited.wantedShutterNs == uncapped.wantedShutterNs);
        const auto refined = solve(retry, cfg);
        CHECK(refined.wantedShutterNs == 7'500'000 && refined.shutterNs == limited.shutterNs);
        if (mode == Mode::IsoPriority) {
            CHECK(uncapped.iso == 320 && limited.iso == 320 && refined.iso == 320);
        }

        cfg.flickerPeriodNs = 10'000'000;
        CHECK(solve(first, cfg).shutterNs == 20'000'000);
        cfg.shutterMaxNs = 17'000'000;  // No whole flicker period fits above the floor.
        CHECK(solve(first, cfg).shutterNs == 15'000'000);
        cfg.shutterMaxNs = 12'000'000;
        CHECK(solve(first, cfg).shutterNs == 12'000'000);
    }

    // S holds the user's shutter and runs the same ISO minimizer even below the automatic shutter floor.
    std::vector<double> mixed(1000);
    for (size_t i = 0; i < mixed.size(); ++i) mixed[i] = 2.0 * std::pow(10'000.0, double(i) / (mixed.size() - 1));
    const auto fixed = sampleFromElectrons(mixed, 20'000'000, 200);
    cfg.mode = Mode::ShutterPriority;
    cfg.shutterMaxNs = 80'000'000;
    cfg.lockedShutterNs = 8'000'000;
    cfg.normalShutterNs = 0;
    const auto fixedBefore = solve(fixed, cfg);
    cfg.normalShutterNs = 60'000'000;
    const auto fixedAfter = solve(fixed, cfg);
    CHECK(fixedBefore.shutterNs == 8'000'000 && fixedAfter.shutterNs == fixedBefore.shutterNs);
    CHECK(fixedAfter.iso == fixedBefore.iso && fixedAfter.bestCostDb == fixedBefore.bestCostDb &&
          fixedAfter.baseIsoCostDb == fixedBefore.baseIsoCostDb);
    return 0;
}

int testLiveShutterAndIsoRateLimits() {
    SolveConfig cfg;
    cfg.shutterMaxNs = 66'666'667;
    const auto dim = sampleFromElectrons(std::vector<double>(1000, 20.0), 20'000'000, 400);
    const auto clipped = sampleFromElectrons(std::vector<double>(1000, 800'000.0), 20'000'000, 400);
    const auto checkSteps = [](const Solution& before, const Solution& after, double dt) {
        const double shutterStep = std::log2(double(after.shutterNs) / before.shutterNs);
        const double isoStep = std::log2(double(after.iso) / before.iso);
        // ISO commands are integers. Allow for rounding at both ends of the step.
        const double isoRoundEv = std::log2((double(after.iso) + 0.5) / after.iso) +
                                  std::log2(double(before.iso) / (double(before.iso) - 0.5));
        return shutterStep >= -4.0 * dt - 1e-6 && shutterStep <= 3.0 * dt + 1e-6 &&
               std::abs(isoStep) <= 4.0 * dt + isoRoundEv + 1e-6;
    };
    for (const int fps : {30, 60}) {
        for (const auto& sample : {dim, clipped}) {
            LiveController live;
            const auto target = solve(sample, cfg);
            constexpr uint64_t start = 1'000'000'000;
            Solution measured;
            measured.shutterNs = sample.exposureNs;
            measured.iso = sample.iso;
            auto last = live.update(sample, cfg, start);
            CHECK(checkSteps(measured, last, 1.0 / 30.0));
            CHECK(last.shutterNs > std::min(measured.shutterNs, target.shutterNs));
            CHECK(last.shutterNs < std::max(measured.shutterNs, target.shutterNs));
            CHECK(last.shortWasClipped == target.shortWasClipped);
            const uint64_t interval = 1'000'000'000ull / uint64_t(fps);
            for (int frame = 1; frame <= 2 * fps; ++frame) {
                const auto next = live.update(sample, cfg, start + uint64_t(frame) * interval);
                CHECK(checkSteps(last, next, double(interval) * 1e-9));
                last = next;
            }
            CHECK(std::abs(std::log2(double(last.shutterNs) / target.shutterNs)) <=
                  LiveController::kShutterHysteresisEv + 0.001);
            CHECK(std::abs(std::log2(double(last.iso) / target.iso)) <= LiveController::kIsoHysteresisEv + 0.03);
        }
    }

    // Flicker quantization may step farther than the continuous rate limit. The user's locked value applies at once.
    cfg.flickerPeriodNs = 10'000'000;
    cfg.mode = Mode::ShutterPriority;
    cfg.lockedShutterNs = 13'000'000;
    LiveController live;
    CHECK(live.update(dim, cfg, 1'000'000'000).shutterNs == 13'000'000);
    cfg.mode = Mode::IsoPriority;
    cfg.lockedIso = 100;
    const auto locked = live.update(dim, cfg, 1'016'666'666);
    CHECK(locked.iso == 100);
    CHECK(locked.shutterNs == 10'000'000);  // The quantized step from 13 ms exceeds the continuous rate bound.
    return 0;
}

int testNormalShutterCacheLifetime() {
    auto& grab = LoficGrab::instance();
    constexpr int64_t now = 1'000'000'000, timeout = 500'000'000;
    constexpr int64_t normal = 20'000'000, update = 40'000'000;
    grab.noteNormalShutterNs(normal, now);
    CHECK(grab.normalShutterNs(now) == 0);  // No active session.
    grab.setActive(true);
    grab.noteNormalShutterNs(normal, now);
    CHECK(grab.normalShutterNs(now - 1) == 0);
    CHECK(grab.normalShutterNs(now) == normal);
    CHECK(grab.normalShutterNs(now + timeout) == normal);
    CHECK(grab.normalShutterNs(now + timeout + 1) == 0);

    grab.request();
    grab.noteNormalShutterNs(update, now + 1);
    CHECK(grab.normalShutterNs(now + 1) == normal);
    CHECK(!grab.wait(std::chrono::milliseconds(0)));
    grab.setCaptureExposure(10'000'000, 200);
    grab.noteNormalShutterNs(update, now + 2);
    CHECK(grab.normalShutterNs(now + 2) == normal);
    CHECK(grab.normalShutterNs(now + timeout + 1) == 0);  // The rejected publication did not renew its lifetime.
    grab.setCaptureExposure(0, 0);
    grab.noteNormalShutterNs(update, now + 3);
    CHECK(grab.normalShutterNs(now + 3) == update);

    grab.setActive(false);
    grab.setActive(true);
    CHECK(grab.normalShutterNs(now + 3) == 0);
    grab.setActive(false);
    return 0;
}

int testShutterPriorityPerceptualIsoRegimes() {
    SolveConfig cfg;
    cfg.mode = Mode::ShutterPriority;
    cfg.lockedShutterNs = 20'000'000;  // 1/50 s fixed
    cfg.shutterMaxNs = 200'000'000;
    cfg.frames = 4;
    cfg.guidedMerge = true;

    // 1. Night street + 5% bright lamps: lamps are already in Short at every ISO -> must pick high ISO (~797),
    //    NOT collapse to ISO 50!
    {
        std::vector<double> e(10000);
        for (size_t i = 0; i < e.size(); ++i) {
            const double u = double(i) / double(e.size());
            if (u < 0.60) e[i] = 1.0 + 14.0 * (u / 0.60);
            else if (u < 0.95) e[i] = 15.0 * std::pow(500.0 / 15.0, (u - 0.60) / 0.35);
            else e[i] = 50000.0 * std::pow(4.0, (u - 0.95) / 0.05);
        }
        const auto sol = solve(sampleFromElectrons(e, 20'000'000, 100), cfg);
        std::printf("  S-ETTR Night+lamps: ISO %d (cost %.3f dB vs base %.3f dB)\n", sol.iso, sol.bestCostDb,
                    sol.baseIsoCostDb);
        CHECK(sol.shutterNs == 20'000'000);
        CHECK(sol.iso >= 600);
        CHECK(sol.bestCostDb < sol.baseIsoCostDb - 0.5f);
    }

    // 2. Dim room + bright window (mirrors real 17U indoor doorway DNG): must pick intermediate sweet-spot ISO
    //    (e.g. 150..500), avoiding both ISO 50 shadow penalty and ISO 797 midtone Short spill!
    {
        std::vector<double> e(10000);
        for (size_t i = 0; i < e.size(); ++i) {
            const double u = double(i) / double(e.size());
            if (u < 0.15) e[i] = 4.0 + 20.0 * (u / 0.15);
            else if (u < 0.94) e[i] = 24.0 * std::pow(4500.0 / 24.0, (u - 0.15) / 0.79);
            else e[i] = 50000.0 * std::pow(3.0, (u - 0.94) / 0.06);
        }
        const auto sol = solve(sampleFromElectrons(e, 20'000'000, 400), cfg);
        std::printf("  S-ETTR Dim room+door: ISO %d (cost %.3f dB vs base %.3f dB)\n", sol.iso, sol.bestCostDb,
                    sol.baseIsoCostDb);
        CHECK(sol.iso >= 120 && sol.iso <= 450);
    }

    // 3. Daylight fast shutter + sky (darkest shadows >= 60 e-, already shot-noise dominated): stay at ISO 50!
    {
        std::vector<double> e(10000);
        for (size_t i = 0; i < e.size(); ++i) {
            const double u = double(i) / double(e.size());
            if (u < 0.05) e[i] = 60.0 * std::pow(4.0, u / 0.05);
            else if (u < 0.85) e[i] = 240.0 * std::pow(15000.0 / 240.0, (u - 0.05) / 0.80);
            else e[i] = 40000.0 * std::pow(5.0, (u - 0.85) / 0.15);
        }
        const auto sol = solve(sampleFromElectrons(e, 20'000'000, 100), cfg);
        std::printf("  S-ETTR Daylight+sky: ISO %d (cost %.3f dB vs base %.3f dB)\n", sol.iso, sol.bestCostDb,
                    sol.baseIsoCostDb);
        CHECK(sol.iso == 50);
    }

    // 4. Low-DR dark studio (max 800 e-): everything fits in Long -> full ISO 797!
    {
        std::vector<double> e(10000);
        for (size_t i = 0; i < e.size(); ++i) e[i] = 2.0 * std::pow(400.0, double(i) / double(e.size()));
        const auto sol = solve(sampleFromElectrons(e, 20'000'000, 50), cfg);
        std::printf("  S-ETTR Dark studio: ISO %d (cost %.3f dB vs base %.3f dB)\n", sol.iso, sol.bestCostDb,
                    sol.baseIsoCostDb);
        CHECK(sol.iso == kIsoAnalogMax);
    }

    // 5. Wide log-uniform 2..20,000 e- (0% clipped at ISO 50): intentionally pushes top ~5% into LOFIC Zone 1/2
    //    (ISO > 100) to recover cleaner 2..10 e- shadows while stopping well before ISO 797!
    {
        std::vector<double> e(10000);
        for (size_t i = 0; i < e.size(); ++i) e[i] = 2.0 * std::pow(10000.0, double(i) / double(e.size()));
        const auto sol = solve(sampleFromElectrons(e, 20'000'000, 50), cfg);
        std::printf("  S-ETTR Log-uniform 2..20k e-: ISO %d (cost %.3f dB vs base %.3f dB)\n", sol.iso, sol.bestCostDb,
                    sol.baseIsoCostDb);
        CHECK(sol.iso >= 110 && sol.iso <= 250);
        CHECK(sol.bestCostDb < sol.baseIsoCostDb - 0.15f);
    }
    return 0;
}

int testLiveControllerAndViewfinderHeadroom() {
    // LiveController must lock ShutterPriority shutter immediately and converge ISO smoothly.
    std::vector<double> e(4000);
    for (size_t i = 0; i < e.size(); ++i) e[i] = 2.0 * std::pow(300.0, double(i) / double(e.size()));
    LiveController live;
    SolveConfig cfg;
    cfg.mode = Mode::ShutterPriority;
    cfg.lockedShutterNs = 10'000'000;
    cfg.shutterMaxNs = 200'000'000;
    uint64_t ts = 1'000'000'000ull;
    // Start at ISO 50 on a bright scene, then transition to dark studio: ISO must rise smoothly to 797.
    std::vector<double> bright(4000, 10000.0);
    auto s0 = live.update(sampleFromElectrons(bright, 10'000'000, 50), cfg, ts);
    CHECK(s0.shutterNs == 10'000'000 && s0.iso == 50);
    for (int f = 1; f <= 30; ++f) {
        ts += 100'000'000ull;
        s0 = live.update(sampleFromElectrons(e, 10'000'000, s0.iso), cfg, ts);
    }
    std::printf("  LiveController dark transition: shutter=%lldms iso=%d\n", (long long)(s0.shutterNs / 1'000'000),
                s0.iso);
    CHECK(s0.shutterNs == 10'000'000);
    CHECK(s0.iso >= 700);

    // Viewfinder merge headroom scaling when Long is overexposed (viewfinderGain < 1.0):
    // At gain=0.125 (-3 EV), ISO 200 (k=828, fullShort=51.7x): headroom must expand past old 16x cap up to full Short!
    const auto rNormal = loficViewfinderRange(828.0f, 1.0f, 64.0f);
    CHECK(loficViewfinderRange(828.0f, 0.125f, 64.0f).headroom == 16.0f);
    const auto rOver3 = loficViewfinderRange(828.0f, 0.125f, 64.0f, true);
    std::printf("  VF headroom ISO 200: gain=1.0 -> %.1fx | gain=0.125 (-3 EV) -> %.1fx (outScale=%.4f)\n",
                rNormal.headroom, rOver3.headroom, rOver3.outScale);
    CHECK(std::fabs(rNormal.headroom - 16.0f) < 0.01f);
    CHECK(rOver3.headroom > 50.0f && rOver3.headroom * 0.125f <= 64.0f);
    // Live mode supports down to -7 EV (1/128) attenuation at ISO 797 (k=3300, fullShort=206x).
    const auto rOver7 = loficViewfinderRange(3300.0f, 1.0f / 128.0f, 64.0f, true);
    CHECK(rOver7.headroom > 200.0f && rOver7.headroom * (1.0f / 128.0f) <= 64.0f);
    return 0;
}

int testShortShotNoisePhysicsAndReportedIsoScale() {
    // True LOFIC overflow capacitor integrates over full exposure t: photon shot variance is 1.0 * Ne
    // (NOT 12.55 * Ne). Right above ISO 50 Long clip (~40k e-), excess noise vs ideal sensor is mild
    // (~1.7 dB), and deep in Short (~200k e-) it is perceptually negligible (<0.2 dB).
    const double log40k = perceptualExcessNoiseLog(40'000.0, 1.0, 1.0, false);
    const double log200k = perceptualExcessNoiseLog(200'000.0, 1.0, 1.0, false);
    std::printf("  LOFIC Short excess noise (ISO 50, 1f): 40k e- -> %.2f dB | 200k e- -> %.2f dB\n",
                log40k * 8.6858896, log200k * 8.6858896);
    CHECK(log40k > 0.10 && log40k < 0.25);
    CHECK(log200k >= 0.0 && log200k < 0.03);

    // Request ISO range clamping and solver physics must be invariant to reportedPerRequest scaling.
    const auto [lo2, hi2] = clampRequestIsoRange(10, 10000, 2.0);
    CHECK(lo2 == 25 && hi2 == 399);
    std::vector<double> scene(6000);
    for (size_t i = 0; i < scene.size(); ++i) {
        const double u = double(i) / double(scene.size());
        if (u < 0.20) scene[i] = 3.0 + 15.0 * (u / 0.20);
        else if (u < 0.94) scene[i] = 18.0 * std::pow(4000.0 / 18.0, (u - 0.20) / 0.74);
        else scene[i] = 60000.0 * std::pow(3.0, (u - 0.94) / 0.06);
    }
    auto m1 = sampleFromElectrons(scene, 20'000'000, 200);
    SolveConfig cfg1;
    cfg1.mode = Mode::ShutterPriority;
    cfg1.lockedShutterNs = 20'000'000;
    cfg1.reportedPerRequest = 1.0;
    const auto s1 = solve(m1, cfg1);

    auto m2 = m1;
    m2.iso = 100;  // Request ISO 100 with reportedPerRequest = 2.0 -> same sensor ISO 200.
    SolveConfig cfg2 = cfg1;
    cfg2.isoMin = 25;
    cfg2.isoMax = 399;
    cfg2.reportedPerRequest = 2.0;
    const auto s2 = solve(m2, cfg2);
    CHECK(s2.shutterNs == s1.shutterNs);
    CHECK(std::abs(sensorAnalogGain(s2.iso, 2.0) - sensorAnalogGain(s1.iso, 1.0)) < 0.35);
    CHECK(std::abs(s2.bestCostDb - s1.bestCostDb) < 0.05f);

    // highlightExcessEv fallback must also agree under reportedPerRequest scaling.
    m1.shortHighlight = 400.0f;
    m2.shortHighlight = 400.0f;
    const float ex1 = highlightExcessEv(m1, 20'000'000, 200, 0.95f, 0.3f, 1.0);
    const float ex2 = highlightExcessEv(m2, 20'000'000, 100, 0.95f, 0.3f, 2.0);
    CHECK(std::abs(ex1 - ex2) < 1e-4f);
    return 0;
}

int testModeSpecificShutterDropFloor() {
    CHECK(maxShutterDropEvForMetering(0) == kDefaultMaxShutterDropEv);
    CHECK(maxShutterDropEvForMetering(1) == kDefaultMaxShutterDropEv);
    CHECK(maxShutterDropEvForMetering(2) == kDefaultMaxShutterDropEv);
    CHECK(maxShutterDropEvForMetering(3) == kHighlightMaxShutterDropEv);

    // Stage spotlight: normal shutter is 32 ms, bright spotlight needs 2 ms (-4 EV) to fit in Short.
    // Matrix/Centre/Average cap drop at -2 EV (8 ms) to protect midtones; Highlight allows -5 EV (1 ms)
    // and lands cleanly at 2 ms, saving the spotlight in Short.
    std::vector<double> stage(4000, 300.0);
    for (size_t i = 3960; i < 4000; ++i) stage[i] = 4'600'000.0;  // ~16x above Short target at 32 ms
    const auto m = sampleFromElectrons(stage, 32'000'000, 50);
    // Construct an exact unclipped measurement at 4 ms where Short sits at ~610 * 2 = 1220 -> at 2 ms ~610 DN.
    // Simpler: measure at 4 ms where highlight is 300'000 e- (~623 DN, unclipped -> wanted ~3.9 ms) or 600'000 e- at 8 ms.
    // Use 8 ms frame with 1'180'000 e- -> 2450 DN would clip, so measure at 2 ms with 295'000 e- (~612 DN, unclipped)!
    std::vector<double> stageAt2ms(4000, 20.0);
    for (size_t i = 3960; i < 4000; ++i) stageAt2ms[i] = 294'000.0;  // ~611 DN at 2 ms -> wanted ~2.0 ms
    const auto ms = sampleFromElectrons(stageAt2ms, 2'000'000, 50);
    SolveConfig cfg;
    cfg.mode = Mode::Auto;
    cfg.shutterMaxNs = 66'666'667;
    cfg.normalShutterNs = 32'000'000;

    cfg.maxShutterDropEv = maxShutterDropEvForMetering(0);
    const auto solMatrix = solve(ms, cfg);
    CHECK(shutterFloorNs(cfg) == 8'000'000);
    CHECK(solMatrix.shutterNs == 8'000'000 && solMatrix.shutterCapped);

    cfg.maxShutterDropEv = maxShutterDropEvForMetering(3);
    const auto solHigh = solve(ms, cfg);
    CHECK(shutterFloorNs(cfg) == 1'000'000);
    CHECK(solHigh.shutterNs > 1'800'000 && solHigh.shutterNs < 2'200'000 && !solHigh.shutterCapped);

    // Extreme spotlight (-7 EV below normal): Highlight still obeys its -5 EV floor (1 ms).
    const auto solExtreme = solve(m, cfg);
    CHECK(solExtreme.shutterNs == 1'000'000 || solExtreme.shutterNs == 16'000'000);  // clipped backoff is 16 ms here
    auto mExtreme = sampleFromElectrons(stageAt2ms, 250'000, 50);  // wanted ~250 us (-7 EV below 32 ms)
    CHECK(solve(mExtreme, cfg).shutterNs == 1'000'000);

    // Switching metering mode in LoficGrab clears the cached normalShutterNs immediately.
    auto& grab = LoficGrab::instance();
    grab.setActive(true);
    LoficGrab::ExposureIntent intent;
    intent.mode = 0;
    intent.metering = 0;
    intent.maxShutterDropEv = maxShutterDropEvForMetering(0);
    grab.setExposureIntent(intent);
    grab.noteNormalShutterNs(32'000'000, 1'000'000'000);
    CHECK(grab.normalShutterNs(1'000'000'000) == 32'000'000);
    intent.metering = 3;
    intent.maxShutterDropEv = maxShutterDropEvForMetering(3);
    grab.setExposureIntent(intent);
    CHECK(grab.exposureIntent().maxShutterDropEv == kHighlightMaxShutterDropEv);
    CHECK(grab.normalShutterNs(1'000'000'000) == 0);
    grab.setActive(false);
    return 0;
}

}  // namespace

int main() {
    for (int delay = 0; delay <= 2; ++delay) {
        PreviewRecovery recovery;
        CHECK(!recovery.transient(false, 500'000, 50, 500'000, 100, 2.0));
        CHECK(recovery.transient(true, 40'000'000, 147, 40'000'000, 294, 2.0));
        for (int i = 0; i < delay; ++i)
            CHECK(recovery.transient(false, 500'000, 50, 40'000'000, 294, 2.0));
        CHECK(!recovery.transient(false, 500'000, 50, 499'500, 101, 2.0));
    }
    // Ordinary Matrix Auto (including Camera2 Auto) still solves at shutter
    // press. Live metering is a separate choice. Spot, flash and video win.
    CHECK(exposureRoute(true, false, false, false) == ExposureRoute::Capture);
    CHECK(exposureRoute(false, false, false, false) == ExposureRoute::Viewfinder);
    CHECK(!LoficGrab::liveAeEnabled());
    CHECK(LoficGrab::captureAeEnabled());
    CHECK(exposureRoute(true, true, false, false) == ExposureRoute::Capture);
    CHECK(exposureRoute(false, true, false, false) == ExposureRoute::Capture);
    CHECK(exposureRoute(true, true, true, false) == ExposureRoute::Viewfinder);
    CHECK(exposureRoute(true, true, false, true) == ExposureRoute::Viewfinder);
    CHECK(exposureRoute(true, false, false, true) == ExposureRoute::Viewfinder);
    if (testPackedSamplingAndBlueChannel() != 0) return 1;
    if (testTinyHighlightSeparatesDisplayAndShutter() != 0) return 1;
    if (testLiveTimestampMatching() != 0) return 1;
    if (testStillPairProvenanceAndIsoConversion() != 0) return 1;
    if (testStillQueueAndConsecutiveFollow() != 0) return 1;
    if (testAutoShortEttrAndClippedBackoff() != 0) return 1;
    if (testNormalShutterLimitsAutoAndIsoPriority() != 0) return 1;
    if (testLiveShutterAndIsoRateLimits() != 0) return 1;
    if (testNormalShutterCacheLifetime() != 0) return 1;
    if (testShutterPriorityPerceptualIsoRegimes() != 0) return 1;
    if (testLiveControllerAndViewfinderHeadroom() != 0) return 1;
    if (testShortShotNoisePhysicsAndReportedIsoScale() != 0) return 1;
    if (testModeSpecificShutterDropFloor() != 0) return 1;
    std::puts("lofic_auto_exposure_test ok");
    return 0;
}
