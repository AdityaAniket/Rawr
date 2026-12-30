// camera/logical/FirstFrameMeter.h, and Rawr AE taking its reading when a lens comes back.
#include "camera/logical/FirstFrameMeter.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "color/AutoKeyExposure.h"
#include "color/RawrAutoExposure.h"

using namespace rawrcam::camera;
namespace ae = rawrcam::color::rawr_ae;

namespace {
constexpr uint32_t kW = 640, kH = 480;
constexpr float kBlack = 64.0f, kWhite = 1023.0f;

// A RAW with `level` (0..1 of the range) everywhere, `sky` in its top part, for one CFA.
std::vector<uint16_t> raw(uint32_t cfa, const float (&rgb)[3], float sky, float skyShare) {
    static constexpr int kColour[4][4] = {{0, 1, 1, 2}, {1, 0, 2, 1}, {1, 2, 0, 1}, {2, 1, 1, 0}};
    std::vector<uint16_t> out(size_t(kW) * kH);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const float v = float(y) < skyShare * float(kH) ? sky : rgb[kColour[cfa][(y & 1u) * 2u + (x & 1u)]];
            out[size_t(y) * kW + x] = uint16_t(std::lround(kBlack + v * (kWhite - kBlack)));
        }
    return out;
}

FirstFrameInput input(const std::vector<uint16_t>& pixels, uint32_t cfa) {
    FirstFrameInput in;
    in.base = reinterpret_cast<const uint8_t*>(pixels.data());
    in.rowBytes = kW * 2u;
    in.width = kW;
    in.height = kH;
    in.cfa = cfa;
    in.black = {kBlack, kBlack, kBlack, kBlack};
    in.white = kWhite;
    in.wb = {2.0f, 1.0f, 1.0f, 1.5f};
    in.lumaRow = {0.3f, 0.6f, 0.1f};
    return in;
}

float key(const FirstFrameStats& s) { return rawrcam::color::sceneKeyEv(s.data.weightedBins).value(); }

ae::FrameObservation observe(const FirstFrameStats& s, double shutterNs, double iso, uint64_t ns) {
    ae::FrameObservation f{s.data.weightedBins, std::log2(s.clipLuma), std::log2(shutterNs * iso), shutterNs, iso, 2.39f, ns};
    f.channelBins = s.data.channelBins;
    return f;
}
}  // namespace

int main() {
    // A grey patch reads its own luma, whatever the CFA.
    const float grey[3] = {0.05f, 0.10f, 0.10f / 1.5f};  // 0.1 in every channel after wb
    for (uint32_t cfa = 0; cfa < 4; ++cfa) {
        const auto pixels = raw(cfa, grey, 0.0f, 0.0f);
        const auto s = meterFirstFrame(input(pixels, cfa));
        assert(s.data.sampleCount == 192u * 144u);
        assert(std::abs(key(s) - std::log2(0.1f)) < 0.1f);
        assert(std::abs(s.clipLuma - 0.9f * (0.6f + 0.6f + 0.15f)) < 1e-4f);
        assert(s.data.clippedWeight == 0);
    }
    // Clipped sky in the top bin; the centre half counts three times.
    {
        const auto pixels = raw(0, grey, 1.0f, 0.25f);
        const auto s = meterFirstFrame(input(pixels, 0));
        const double share = double(s.data.clippedWeight) / double(s.data.totalWeight);
        assert(std::abs(share - 0.25 / 1.5) < 0.01);  // none of it in the centre half
        assert(s.data.weightedBins[image_scopes::kSceneExposureBins - 1u] == s.data.clippedWeight);
        // The recording's crop leaves it out.
        auto in = input(pixels, 0);
        in.area = {0.0f, 0.25f, 1.0f, 1.0f};
        assert(meterFirstFrame(in).data.clippedWeight == 0);
        // A spot on the sky reads only the sky; a focus area adds its own bins.
        in = input(pixels, 0);
        in.spot = {0.4f, 0.05f, 0.6f, 0.2f};
        const auto spot = meterFirstFrame(in);
        assert(spot.data.totalWeight > 0 && spot.data.clippedWeight == spot.data.totalWeight);
        in.spot = {};
        in.focus = {0.4f, 0.4f, 0.6f, 0.6f};
        assert(meterFirstFrame(in).data.focusSamples > 0);
    }
    // The lens shading's gain counts.
    {
        const auto pixels = raw(0, grey, 0.0f, 0.0f);
        const std::vector<float> two(3 * 3 * 4, 2.0f);
        auto in = input(pixels, 0);
        in.shading = two.data();
        in.shadingWidth = in.shadingHeight = 3;
        assert(std::abs(key(meterFirstFrame(in)) - std::log2(0.2f)) < 0.1f);
    }
    // Nothing to read: nothing said.
    assert(meterFirstFrame(FirstFrameInput{}).data.sampleCount == 0);
    // Recording: before the white balance, as the GPU's meter there, against the same clip.
    {
        const auto pixels = raw(3, grey, 0.0f, 0.0f);
        auto in = input(pixels, 3);
        const auto after = meterFirstFrame(in);
        in.beforeWb = true;
        const auto before = meterFirstFrame(in);
        const float own = 0.3f * grey[0] + 0.6f * grey[1] + 0.1f * grey[2];
        assert(std::abs(key(before) - std::log2(own)) < 0.1f && std::abs(key(after) - std::log2(0.1f)) < 0.1f);
        assert(before.clipLuma == after.clipLuma);
    }

    // Dec 28: an in-sensor zoom's RAW, the same colours in 2x2 blocks, reads as the plain one.
    {
        const float sea[3] = {0.03f, 0.10f, 0.14f};
        for (uint32_t cfa = 0; cfa < 4; ++cfa) {
            const auto plain = raw(cfa, sea, 0.0f, 0.0f);
            auto blocks = plain;
            for (uint32_t y = 0; y < kH; ++y)
                for (uint32_t x = 0; x < kW; ++x) blocks[size_t(y) * kW + x] = plain[size_t((y / 2) & 1u) * kW + ((x / 2) & 1u)];
            auto in = input(blocks, cfa);
            const float asPlain = key(meterFirstFrame(in));
            in.cfaBlock = 2;
            const float right = key(meterFirstFrame(input(plain, cfa)));
            assert(std::abs(key(meterFirstFrame(in)) - right) < 0.02f);
            std::printf("  blocks of 2, cfa %u: read as plain Bayer %+.2f EV off\n", cfa, double(asPlain - right));
        }
    }

    // Dec 25: the tele last used in the shade (2.7 ms), back 10 s later on the sky at the seed's 0.23 ms ISO 135.
    ae::Settings settings;
    settings.enabled = true;
    settings.limits = ae::Limits{50, 2560, 2560, 23'821, 16'666'666, 8'333'333, 2.0f};
    const auto shade = raw(0, {0.02f, 0.04f, 0.027f}, 0.0f, 0.0f), sky = raw(0, {0.09f, 0.18f, 0.12f}, 0.0f, 0.0f);
    const auto shadeStats = meterFirstFrame(input(shade, 0)), skyStats = meterFirstFrame(input(sky, 0));
    constexpr double kSeedNs = 232'037.0, kSeedIso = 135.0;
    const double seedLog = std::log2(kSeedNs * kSeedIso);
    const auto comeBack = [&](bool restart) {
        ae::Controller c;
        uint64_t ns = 1'000'000'000;
        for (int i = 0; i < 60; ++i) (void)c.update(observe(shadeStats, 2'671'640.0, 50.0, ns += 16'666'667), settings, 0.0f);
        ns += 10'000'000'000;
        if (restart) {
            c.restartMeter();
            (void)c.update(observe(skyStats, kSeedNs, kSeedIso, ns), settings, 0.0f);
        }
        return std::pair{c.residualEvFor(ns, seedLog).value(), c.residualEvFor(ns + 16'666'667, seedLog).value()};
    };
    ae::Controller fresh;
    (void)fresh.update(observe(skyStats, kSeedNs, kSeedIso, 5'000'000'000), settings, 0.0f);
    const float right = fresh.residualEvFor(5'000'000'000, seedLog).value();
    const auto [stale0, stale1] = comeBack(false);
    const auto [first, second] = comeBack(true);
    assert(stale0 - right > 1.5f && stale1 - right > 1.5f);  // the flash
    assert(std::abs(first - right) < 0.02f);
    assert(std::abs(second - right) < 0.02f);
    std::printf("first_frame_meter_test passed: stale %+.2f EV, metered %+.2f EV off\n", double(stale0 - right), double(first - right));
    return 0;
}
