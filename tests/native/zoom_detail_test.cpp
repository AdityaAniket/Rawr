// Zoom detail on a synthetic burst: a fine pattern sampled with known sub-pixel shifts. The enlarged picture must come closer
// to the scene, a moved area must not make it worse, and a picture that does not match the raw must be left alone.
#include "capture/multiframe/ZoomDetail.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>

#include "encoding/jpeg/JpegAspectCrop.h"

using namespace rawrcam::capture::multiframe;
using namespace rawrcam::encoding::jpeg;

namespace {
constexpr int kW = 1280, kH = 1152, kFrames = 6;
constexpr float kNoise = 1.0e-5f;

// Crossed waves, the finest 1.8 px long (beyond what one frame can hold), softened as a pixel's own area does.
float scene(float x, float y) {
    float v = 0.4f;
    const float waves[4][3] = {{3.5f, 0.5f, 0.05f}, {0.9f, 2.0f, 0.10f}, {1.3f, -0.9f, 0.08f}, {0.12f, 0.05f, 0.06f}};
    for (const auto& w : waves) {
        const auto sinc = [](float f) { return std::fabs(f) < 1e-4f ? 1.0f : std::sin(f / 2) / (f / 2); };
        v += w[2] * sinc(w[0]) * sinc(w[1]) * std::sin(w[0] * x + w[1] * y);
    }
    return v;
}
float encode(float l) { return 255.0f * std::pow(std::clamp(l, 0.0f, 1.0f), 1.0f / 2.2f); }

struct Known final : ZoomDetail::Aligner {
    const std::vector<std::array<float, 2>>* shifts = nullptr;
    int w = 0, h = 0;
    std::size_t n = 0;
    void reference(const std::uint16_t*) override {}
    bool align(const std::uint16_t*, std::vector<float>& flow, int& gw, int& gh) override {
        ++n;
        gw = w / 16;
        gh = h / 16;
        flow.resize(2u * std::size_t(gw) * std::size_t(gh));
        for (std::size_t i = 0; i < flow.size(); ++i) flow[i] = (*shifts)[n][i & 1u];
        return true;
    }
};

struct Result {
    double plain, detail;
    ZoomDetail::Report report;
};

Result run(bool moved, bool wrongPicture) {
    const std::vector<std::array<float, 2>> shifts{{0, 0}, {.5f, .25f}, {-1.3f, .6f}, {2.2f, -.7f}, {.8f, 1.5f}, {-.4f, -.9f}};
    std::vector<std::vector<std::uint8_t>> frames;
    std::mt19937 rng(3);
    std::normal_distribution<float> noise;
    for (int n = 0; n < kFrames; ++n) {
        std::vector<std::uint8_t> bytes(std::size_t(kW) * kH * 2u);
        auto* raw = reinterpret_cast<std::uint16_t*>(bytes.data());
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x) {
                float px = float(x) - shifts[std::size_t(n)][0], py = float(y) - shifts[std::size_t(n)][1];
                if (moved && n > 0 && x > 500 && x < 800 && y > 420 && y < 720) px += 5.3f * float(n);
                const float s = scene(px, py) + std::sqrt(kNoise * 0.4f) * noise(rng);
                raw[std::size_t(y) * kW + std::size_t(x)] = std::uint16_t(std::lround(std::clamp(64.0f + s * 4031.0f, 0.0f, 4095.0f)));
            }
        frames.push_back(std::move(bytes));
    }
    std::vector<unsigned char> photo(std::size_t(kW) * kH * 4u, 255);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x)
            for (int c = 0; c < 3; ++c)
                photo[(std::size_t(y) * kW + std::size_t(x)) * 4u + std::size_t(c)] =
                    (unsigned char)std::lround(encode(scene(wrongPicture ? float(kW - x) : float(x), float(y))));
    const auto crop = zoomCrop(kW, kH, 1.6f);
    const auto window = cropPlanes(photo.data(), kW, kH, 1, crop);
    const auto plain = resizePlanes(window.data(), crop.width, crop.height, 1, kW, kH);
    auto detail = plain;
    ZoomDetail::Input in{};
    in.width = kW;
    in.height = kH;
    in.black = {64, 64, 64, 64};
    in.white = 4095;
    in.noiseSlope = kNoise;
    in.noiseOffset = 1.0e-7f;
    for (int n = 0; n < kFrames; ++n) {
        in.frames.push_back(std::size_t(n));
        in.gain.push_back(1.0f);
    }
    in.read = [&](std::size_t i, std::vector<std::uint8_t>& out) { out = frames[i]; };
    in.makeAligner = [&](int w, int h) {
        auto a = std::make_unique<Known>();
        a->shifts = &shifts;
        a->w = w;
        a->h = h;
        return a;
    };
    Result r{};
    r.report = ZoomDetail(in).apply(detail.data(), kW, kH, window.data(),
                                    {int(crop.x), int(crop.y), int(crop.width), int(crop.height)});
    if (!r.report.applied) assert(detail == plain);
    std::size_t count = 0;
    for (int y = 40; y < kH - 40; ++y)
        for (int x = 40; x < kW - 40; ++x) {
            const float want = encode(scene(float(crop.x) + (float(x) + .5f) * float(crop.width) / kW - .5f,
                                            float(crop.y) + (float(y) + .5f) * float(crop.height) / kH - .5f));
            const std::size_t i = (std::size_t(y) * kW + std::size_t(x)) * 4u + 1u;
            r.plain += std::pow(double(plain[i]) - want, 2);
            r.detail += std::pow(double(detail[i]) - want, 2);
            ++count;
        }
    r.plain = std::sqrt(r.plain / double(count));
    r.detail = std::sqrt(r.detail / double(count));
    std::fprintf(stderr, "moved %d wrong %d: applied %d frames %zu contrast %.2f agreement %.2f error %.2f -> %.2f (%s)\n", moved, wrongPicture,
                r.report.applied, r.report.frames, double(r.report.slope), double(r.report.agreement), r.plain, r.detail, r.report.note.c_str());
    return r;
}
}  // namespace

int main() {
    const auto still = run(false, false);
    assert(still.report.applied && still.report.frames == kFrames && still.detail < still.plain * 0.9);
    const auto moved = run(true, false);
    assert(moved.detail <= moved.plain);
    const auto wrong = run(false, true);
    assert(!wrong.report.applied);
    ZoomDetail::Input none{};
    std::vector<unsigned char> px(64 * 64 * 4);
    assert(!ZoomDetail(none).apply(px.data(), 64, 64, px.data(), {0, 0, 64, 64}).applied);
    return 0;
}
