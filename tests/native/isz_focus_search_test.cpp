// camera/IszFocusSearch.h.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <vector>

#include "camera/IszFocusSearch.h"

#define CHECK(x) \
    do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

using namespace rawrcam::camera;
using rawrcam::imaging::FocusDetail;
using rawrcam::imaging::measureFocusDetail;

// The scene, the lens and the camera are those of Steve's tap_focus_check_test.cpp (his patch, v57).
// A 408 x 306 px tapped area (a tenth of the 17 Ultra tele's frame) with a dark subject in front of bright, detailed
// trees; the lens blurs each by its own focus error, commands take four frames to arrive, the hand shakes.
namespace {
constexpr int kW = 252, kH = 201, kEdge = 24, kFullW = kW - 2 * kEdge, kFullH = kH - 2 * kEdge;
// The lens in use, and the side of its same-colour blocks (2: the in-sensor zooms).
struct Lens { float pixelsPerDiopter = 96.0f, nearest = 3.0f; uint32_t block = 1; };
constexpr Lens kMainIsz{28.4f, 6.67f, 2}, kTeleIsz{212.0f, 3.33f, 2};  // as his phone's log has them
Lens lensInUse = kMainIsz;

std::vector<float> disk(const std::vector<float>& in, float diameter) {
    if (diameter < 1.0f) return in;
    const float r = std::min(diameter, 60.0f) / 2;
    const int reach = int(std::ceil(r));
    std::vector<double> sums(size_t(kW + 1) * kH);
    std::vector<float> out(in.size());
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) sums[size_t(y) * (kW + 1) + x + 1] = sums[size_t(y) * (kW + 1) + x] + in[size_t(y) * kW + x];
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            double sum = 0;
            int n = 0;
            for (int j = -reach; j <= reach; ++j) {
                if (float(j * j) > r * r) continue;
                const int k = int(std::lround(std::sqrt(r * r - float(j * j)))), row = std::clamp(y + j, 0, kH - 1);
                const int a = std::max(0, x - k), b = std::min(kW - 1, x + k);
                sum += sums[size_t(row) * (kW + 1) + b + 1] - sums[size_t(row) * (kW + 1) + a];
                n += b - a + 1;
            }
            out[size_t(y) * kW + x] = float(sum / n);
        }
    return out;
}

struct Scene {
    std::vector<float> subject = std::vector<float>(size_t(kW) * kH), trees = subject, mask = subject;
    float subjectAt = 0.35f, treesAt = 0.018f;
    // part: how much of the area the subject covers. light: its brightness, 0..1 (0.0015 is 23 steps of 15360).
    Scene(float part, float light, bool plain = false) {
        std::mt19937 random(7);
        std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
        std::vector<float> coarse(size_t(kW) * kH);
        for (auto& v : coarse) v = uniform(random) < 0.3f ? 2.6f : 0.3f;
        coarse = disk(coarse, 3.0f);
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x) {
                const size_t i = size_t(y) * kW + x;
                mask[i] = float(x) + 0.3f * float(y) < part * kW + 0.15f * kH ? 1.0f : 0.0f;
                float v = 0.8f;
                if (0.7f * float(x) + float(y) > 185) v = 1.5f;
                if (float(x) - 0.4f * float(y) > 130) v = 0.45f;
                if (std::hypot(float(x) - 110, float(y) - 88) < 16) v = 0.3f;
                subject[i] = (plain ? 1.0f : v) * light * mask[i];
                trees[i] = 0.03f * coarse[i];
            }
    }
};

struct Camera {
    const Scene& scene;
    float lens;  // as the camera reports it: not under 0.05 on the 1x
    std::deque<float> past;
    int lag;     // the lens itself is this many frames behind
    std::deque<float> commands;
    std::mt19937 random;
    float shakeX = 0, shakeY = 0;
    Camera(const Scene& s, float at, unsigned seed, int behind) : scene(s), lens(at), lag(behind), commands(5, at), random(seed) {}
    FocusDetail frame() {
        if (commands.size() > 1) commands.pop_front();  // no new command: the last one stands
        lens = std::max(commands.front(), lensInUse.pixelsPerDiopter < 50.0f ? 0.05f : 0.0f);
        past.push_back(lens);
        const float real = past[size_t(std::max(0, int(past.size()) - 1 - lag))];
        std::normal_distribution<float> normal;
        shakeX = std::clamp(0.95f * shakeX + normal(random), -10.0f, 10.0f);
        shakeY = std::clamp(0.95f * shakeY + normal(random), -10.0f, 10.0f);
        const auto subject = disk(scene.subject, 0.8f + std::abs(real - scene.subjectAt) * lensInUse.pixelsPerDiopter / 2);
        const auto mask = disk(scene.mask, 0.8f + std::abs(real - scene.subjectAt) * lensInUse.pixelsPerDiopter / 2);
        const auto trees = disk(scene.trees, 0.8f + std::abs(real - scene.treesAt) * lensInUse.pixelsPerDiopter / 2);
        std::vector<uint16_t> raw(size_t(kFullW) * 2 * kFullH * 2, 1024);
        const auto light = [&](int x, int y) {
            const size_t i = size_t(y + kEdge + int(shakeY)) * kW + size_t(x + kEdge + int(shakeX));
            return subject[i] + (1 - mask[i]) * trees[i];
        };
        const auto put = [&](int x, int y, float v) {
            raw[size_t(y) * kFullW * 2 + size_t(x)] = uint16_t(std::clamp(
                1024.0f + 15360.0f * (v + std::sqrt(v * 1.2e-4f + 3e-7f) * normal(random)), 0.0f, 16383.0f));
        };
        // BGGR: the greens at (1, 0) and (0, 1), each a pixel or a 2x2 block (one step of the scene is 2 pixels). The
        // other colours stay at black: reading one for a green would fail every check here.
        for (int y = 0; y < kFullH; ++y)
            for (int x = 0; x < kFullW; ++x) {
                if (lensInUse.block == 1) {
                    for (int k = 0; k < 2; ++k) put(2 * x + 1 - k, 2 * y + k, light(x, y));
                } else if ((x + y) % 2 == 1) {
                    for (int k = 0; k < 4; ++k) put(2 * x + k % 2, 2 * y + k / 2, light(x, y));
                }
            }
        FocusDetail detail;
        const bool measured = measureFocusDetail({reinterpret_cast<const uint8_t*>(raw.data()), uint32_t(kFullW * 2),
                                                  uint32_t(kFullH * 2), uint32_t(kFullW * 4), 3, 1024.0f, lensInUse.block}, {0, 0, 1, 1}, detail);
        CHECK(measured);
        return detail;
    }
};

struct Result { bool found = false; float lens = 0; int frames = 0; };
Result look(const Scene& scene, float cameraAt, unsigned seed, int lag = 1) {
    Camera camera(scene, cameraAt, seed, lag);
    IszFocusSearch search;
    CHECK(IszFocusSearch::useful(lensInUse.pixelsPerDiopter, lensInUse.nearest));
    auto step = search.start(lensInUse.pixelsPerDiopter, lensInUse.nearest, cameraAt, 0);
    camera.commands.push_back(step.target);
    for (int f = 0; f < 110; ++f) {
        const auto detail = camera.frame();
        step = search.feed(camera.lens, detail, f * 33);
        if (step.done) return {step.found, step.target, f + 1};
        camera.commands.push_back(step.target);
    }
    CHECK(!"no end");
    return {};
}
float blur(const Scene& s, float lens) { return std::abs(lens - s.subjectAt) * lensInUse.pixelsPerDiopter; }
}  // namespace

int main() {
    // Paulo's sun lounger: 5 m away, the sea behind it, the camera on 20 m. From 4 pixels of blur to about 1.
    lensInUse = kMainIsz;
    Scene lounger(0.9f, 0.1f);
    lounger.subjectAt = 0.2f;
    lounger.treesAt = 0.03f;
    for (int lag = 0; lag <= 2; ++lag) {
        const auto r = look(lounger, 0.05f, 1, lag);
        CHECK(r.found && blur(lounger, r.lens) < 1.6f && r.frames < 70);
    }
    // His roof, 3 m: the lens behind the distance the camera reports held it at 0.52 for 0.34.
    lounger.subjectAt = 0.34f;
    for (int lag = 0; lag <= 2; ++lag) {
        const auto r = look(lounger, 0.226f, 2, lag);
        CHECK(r.found && blur(lounger, r.lens) < 1.8f && r.frames < 75);
    }
    // The same scene at other distances: the far one, and something in the hand.
    for (const float at : {0.03f, 3.0f}) {
        lounger.subjectAt = at;
        const auto r = look(lounger, 0.35f, 3);
        CHECK(r.found && blur(lounger, r.lens) < 3.0f && r.frames < 85);
    }
    // The tele's, seven times as sensitive.
    lensInUse = kTeleIsz;
    lounger.subjectAt = 0.05f;
    lounger.treesAt = 0.004f;
    const auto tele = look(lounger, 0.007f, 1);
    CHECK(tele.found && blur(lounger, tele.lens) < 2.0f && tele.frames < 75);
    // The 1x itself, half as sensitive in its binned pixels, for its safety net (FocusRescue.h): from a lens left at 35 cm to what is
    // metres away, and the other way round.
    lensInUse = {14.2f, 6.67f, 1};
    lounger.treesAt = 0.03f;
    for (const float at : {0.05f, 0.2f, 0.5f, 3.0f})
        for (const float camera : {2.9f, 0.05f}) {
            lounger.subjectAt = at;
            const auto r = look(lounger, camera, 2);
            CHECK(r.found && std::min(blur(lounger, r.lens), std::abs(r.lens - lounger.treesAt) * 14.2f) < 3.0f && r.frames < 70);
        }
    // A bare wall: back to where the camera stood.
    lensInUse = kMainIsz;
    const Scene wall(2.0f, 0.1f, true);
    const auto none = look(wall, 0.35f, 1);
    CHECK(!none.found && none.lens == 0.35f);
    return 0;
}
