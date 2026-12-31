// camera/FocusRescue.h and imaging/BlurCheck.h: when the app steps in where the 1x's autofocus leaves the whole picture blurred.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "camera/FocusRescue.h"
#include "camera/IszFocusHold.h"
#include "imaging/BlurCheck.h"

#define CHECK(x) \
    do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

using namespace rawrcam;
using camera::FocusRescue;
using camera::IszFocusHold;

namespace {
constexpr int kW = 2048, kH = 1536;  // half the 1x's frame each way

// A scene of blocks of any size and light, blurred by boxes three times over (nearly a disc), with noise, as BGGR.
struct Picture {
    std::vector<float> light = std::vector<float>(size_t(kW) * kH);
    explicit Picture(float detail) {
        std::mt19937 random(5);
        std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
        std::fill(light.begin(), light.end(), 0.1f);
        for (int n = 0; n < int(detail * 9000); ++n) {
            const int w = 4 + int(uniform(random) * uniform(random) * 160), h = 4 + int(uniform(random) * uniform(random) * 160);
            const int x0 = int(uniform(random) * kW), y0 = int(uniform(random) * kH);
            const float v = 0.03f + 0.3f * uniform(random);
            for (int y = y0; y < std::min(kH, y0 + h); ++y)
                for (int x = x0; x < std::min(kW, x0 + w); ++x) light[size_t(y) * kW + x] = v;
        }
    }
    void blur(int size) {
        for (int pass = 0; pass < 3 && size > 1; ++pass) {
            std::vector<float> line(size_t(std::max(kW, kH)));
            const auto run = [&](int n, auto at) {
                float sum = 0;
                for (int i = 0; i < n; ++i) line[size_t(i)] = at(i);
                for (int i = -size / 2; i < size - size / 2; ++i) sum += line[size_t(std::clamp(i, 0, n - 1))];
                for (int i = 0; i < n; ++i) {
                    at(i) = sum / float(size);
                    sum += line[size_t(std::clamp(i + size - size / 2, 0, n - 1))] - line[size_t(std::clamp(i - size / 2, 0, n - 1))];
                }
            };
            for (int y = 0; y < kH; ++y) run(kW, [&](int i) -> float& { return light[size_t(y) * kW + i]; });
            for (int x = 0; x < kW; ++x) run(kH, [&](int i) -> float& { return light[size_t(i) * kW + x]; });
        }
    }
    imaging::BlurReading read(float exposure = 1.0f) const {
        std::mt19937 random(9);
        std::normal_distribution<float> normal;
        std::vector<uint16_t> raw(light.size());
        for (size_t i = 0; i < raw.size(); ++i) {
            const float v = light[i] * exposure;
            raw[i] = uint16_t(std::clamp(64.0f + 959.0f * (v + std::sqrt(v * 1.2e-4f + 3e-7f) * normal(random)), 0.0f, 1023.0f));
        }
        return imaging::readBlur({reinterpret_cast<const uint8_t*>(raw.data()), kW, kH, kW * 2, 3, 64.0f, 1});
    }
};

// The net and its hold as the controller runs them: a reading every four frames, 30 frames a second. Returns when the look came.
struct Net {
    FocusRescue rescue;
    IszFocusHold hold;
    IszFocusHold::Frame f;
    int64_t now = 0;
    int looks = 0;
    Net() {
        f.wanted = true;
        f.epoch = 1;
        f.diopters = 2.0f;
        f.tones = camera::SceneTones{{-3.0f, -1.0f, 1.0f}};
    }
    int64_t run(int64_t ms, bool judged, bool blurred, bool searching, bool pressed) {
        int64_t at = -1;
        for (int64_t from = now; now < from + ms; now += 33) {
            if ((now / 33) % 4 == 0) (void)rescue.read(judged, blurred, now);
            f.nowMs = now;
            f.due = rescue.due(now, searching, pressed);
            if (hold.update(f) == IszFocusHold::Change::Look) {
                ++looks;
                if (at < 0) at = now - from;
            }
        }
        return at;
    }
};
}  // namespace

int main() {
    // The picture.
    for (const float detail : {1.0f, 0.15f}) {
        Picture sharp(detail);
        const auto in = sharp.read();
        CHECK(in.judged() && !in.blurred() && in.quarter > 0.3f);
        CHECK(!sharp.read(0.05f).blurred());  // four stops darker
        Picture soft = sharp;
        soft.blur(13);
        const auto out = soft.read();
        CHECK(out.judged() && out.blurred() && out.quarter < 0.2f);
        // One thing in focus in it: a picture as it should be.
        for (int y = 560; y < 1000; ++y)
            for (int x = 700; x < 1300; ++x) soft.light[size_t(y) * kW + x] = sharp.light[size_t(y) * kW + x];
        CHECK(!soft.read().blurred());
    }
    // A bare wall: nothing to judge, nothing done.
    CHECK(!Picture(0.0f).read().judged());

    // Sharp, or nothing to see: never, and no photo waits.
    {
        Net net;
        CHECK(net.run(20'000, true, false, false, true) < 0 && net.run(20'000, false, true, true, true) < 0 && !net.rescue.pending(net.now));
    }
    // Focused there, it says (17:52's first photo): after half a second, once.
    {
        Net net;
        CHECK(net.run(3'000, true, false, false, false) < 0);
        const auto at = net.run(3'000, true, true, false, false);
        CHECK(at >= 500 && at < 700 && net.looks == 1 && net.hold.held());
        // Nothing better there: the camera's again, and no second look at the same picture for a good while.
        net.hold.letGo(net.now);
        net.rescue.rest(net.now);
        CHECK(!net.hold.held() && net.run(15'000, true, true, false, true) < 0 && !net.rescue.pending(net.now));
        // Sharp for a moment, then blurred: again.
        CHECK(net.run(1'000, true, false, false, false) < 0 && net.run(3'000, true, true, false, false) >= 0);
        // A small thing close by before a blurred background: the look finds it where the camera had it. No more looks there, however
        // long; a second one once the camera takes the lens elsewhere.
        net.rescue.lens(2.0f);
        net.hold.letGo(net.now);
        net.rescue.rest(net.now, 2.0f, 0.42f);
        CHECK(net.run(60'000, true, true, false, true) < 0);
        net.rescue.lens(3.0f);
        const auto moved = net.run(3'000, true, true, false, false);
        CHECK(moved >= 500 && moved < 700);
    }
    // Still searching: it has longer, unless a photo waits (the second photo: 314 ms into its search).
    {
        Net net;
        CHECK(net.run(3'000, true, false, false, false) < 0);
        const auto at = net.run(3'000, true, true, true, false);
        CHECK(at >= 1'200 && at < 1'400);
    }
    {
        Net net;
        CHECK(net.run(3'000, true, false, false, false) < 0 && net.run(300, true, true, true, false) < 0);
        CHECK(net.rescue.pending(net.now));
        const auto at = net.run(1'000, true, true, true, true);
        CHECK(at >= 350 && at < 500);
        // And where the camera had said it was done: at once.
        Net done;
        CHECK(done.run(3'000, true, false, false, false) < 0 && done.run(300, true, true, false, false) < 0);
        CHECK(done.run(1'000, true, true, false, true) < 60 && done.looks == 1);
    }
    // The lens on its way through a blur: over by itself; the photo leaves those frames out.
    {
        FocusRescue r;
        CHECK(!r.read(true, true, 0) && r.blurredMs(100) == 0 && r.pending(100));
        CHECK(!r.read(true, false, 130) && !r.pending(140));  // one reading is not a blur
        CHECK(!r.read(true, true, 260) && !r.read(true, true, 390) && r.pending(400));
        CHECK(!r.read(false, false, 520));  // nothing to judge for a moment
        CHECK(r.read(true, false, 650) && !r.pending(650));
    }
    // A phone on its way: not until it stands still.
    {
        Net net;
        float ev = 0.0f;
        for (int i = 0; i < 60; ++i) {
            ev += 0.1f;
            net.f.tones = camera::SceneTones{{ev, ev, ev}};
            CHECK(net.run(33, true, true, false, false) < 0);
        }
        CHECK(net.run(2'000, true, true, false, false) >= 400);
    }
    return 0;
}
