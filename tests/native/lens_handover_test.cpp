// camera/LensHandover.h: brightness, colour, window and focus across a lens switch on the 17 Ultra.
#include "camera/LensHandover.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "color/RawrAutoExposure.h"

using namespace rawrcam::camera;
namespace ae = rawrcam::color::rawr_ae;

namespace {
bool close(double a, double b, double tol) { return std::fabs(a - b) <= tol; }
}  // namespace

int main() {
    // Views.
    assert(close(lensBaseZoom("4", 3.2), 3.205, 0.001) && close(lensBaseZoom("4", 4.3), 4.274, 0.001));
    assert(sameView(3.25, 3.205) && sameView(1.0, 0.6 * 1.69) && !sameView(1.0, 3.205) && !sameView(0.0, 1.0));
    // Brightness: only between lenses of one kind.
    assert(close(*sensitivityStepEv("2", "1x Normal", "4", "Tele Normal"), 1.6, 1e-9));
    assert(close(*sensitivityStepEv("4", "Tele Normal", "2", "1x Normal"), -1.6, 1e-9));
    assert(close(*sensitivityStepEv("2", "1x DCG", "4", "Tele DCG"), 1.1, 1e-9));
    assert(!sensitivityStepEv("2", "1x Normal", "4", "Tele DCG") && !sensitivityStepEv("2", "1x ISZ", "4", "Tele Normal") &&
           !sensitivityStepEv("2", "1x DCG", "3", "0.6x DSG"));
    {
        std::array<uint32_t, 256> sharp{}, blurred{};
        const auto bin = [](double ev) { return size_t((ev + 20.0) * 256.0 / 24.0); };
        sharp[bin(-9.0)] = 700, sharp[bin(-3.0)] = 300;  // a dark wall and a window
        const double mean = 0.7 * std::exp2(-9.0) + 0.3 * std::exp2(-3.0);
        blurred[bin(std::log2(mean))] = 1000;            // all of it one smear
        assert(close(*histogramMeanEv(sharp, 0.9f), *histogramMeanEv(blurred, 0.9f), 0.1));
        assert(!histogramMeanEv(std::array<uint32_t, 256>{}, 0.9f));
    }
    {
        // The new lens reads the scene 1.6 EV darker at the same shutter and ISO: it is shown 1.6 EV up on the last target.
        const ShownExposure last{8, 1'000'000'000, -5.0, 28.0};
        const LensHandover h{8, 2};
        assert(close(*matchedTarget(last, h, 2, 1'100'000'000, -6.6), 29.6, 1e-9));
        assert(!matchedTarget(last, h, 1, 1'100'000'000, -6.6));                // another lens
        assert(!matchedTarget(last, {}, 2, 1'100'000'000, -6.6));               // a button to another view
        assert(!matchedTarget(last, {7, 2}, 2, 1'100'000'000, -6.6));           // not the lens it came from
        assert(!matchedTarget(last, h, 2, 4'000'000'000, -6.6));                // too long ago
        // The in-sensor zoom by its button: the exposure goes on, whatever part of the scene it sees.
        assert(close(*modeStepEv("2", false, true, "1x Normal"), -0.2, 1e-9) && close(*modeStepEv("2", true, false, "1x Normal"), 0.2, 1e-9));
        assert(close(*modeStepEv("4", false, true, "Tele Normal"), 0.0, 1e-9));
        assert(!modeStepEv("2", false, true, "1x DCG") && !modeStepEv("2", false, false, "1x Normal") && !modeStepEv("3", false, true, "0.6 Normal"));
        assert(close(*matchedTarget(last, {8, 2, -0.2}, 2, 1'100'000'000, -2.0), 27.8, 1e-9));
        // Rawr AE from there: the first frame at it, then to its own without passing it.
        ae::Controller c;
        ae::Settings s;
        s.enabled = true;
        s.limits = ae::Limits{50, 3200, 3200, 100'000, 33'000'000, 16'000'000, 0.0f};
        std::array<uint32_t, 256> bins{};
        for (size_t i = 60; i < 180; ++i) bins[i] = 100;
        const double log = std::log2(4.0e6 * 100.0);
        ae::FrameObservation f{bins.data(), std::log2(0.9f), log, 4.0e6, 100.0, 2.39f, 1'100'000'000};
        ae::Controller own;
        const double target = own.update(f, s, 0.0f)->targetLogExposure;
        c.restartMeter();
        c.startFrom(target - 1.2, f.timestampNs);
        double at = c.update(f, s, 0.0f)->targetLogExposure;
        assert(close(at, target - 1.2, 0.03));
        double worst = 0.0;
        for (int i = 1; i <= 90; ++i) {
            f.timestampNs += 33'333'333;
            const double next = c.update(f, s, 0.0f)->targetLogExposure;
            worst = std::max(worst, std::fabs(next - at));
            assert(next >= at - 1e-6 && next <= target + 0.05);
            at = next;
        }
        std::printf("exposure: 1.2 EV eased, largest step a frame %.3f EV, left after 3 s %.3f\n", worst, target - at);
        assert(worst < 0.25 && close(at, target, 0.12));
    }
    // The in-sensor zoom by its button against the light (his video of Dec 28, 18:18): shown 1.0 EV over the sensor, its own 1.8 EV under
    // it, and the sensor answers 18 frames later, then 4. What is shown never goes under the exposure of the frame on screen: what that
    // one clipped would be grey.
    {
        ae::Settings s;
        s.enabled = true;
        s.limits = ae::Limits{50, 3200, 3200, 100'000, 33'000'000, 16'000'000, 0.0f};
        const double before = std::log2(7.7e6 * 50.0);
        const auto histogram = [](int shift) {
            std::array<uint32_t, 256> bins{};
            for (int b = 60; b < 160; ++b) bins[size_t(std::clamp(b + shift, 0, 255))] = 100;
            return bins;
        };
        // How light the view is, for its own exposure to be 1.8 EV under [before].
        int light = -40;
        for (double own = 99.0; own > before - 1.8 && light < 95; ++light) {
            const auto bins = histogram(light);
            ae::Controller probe;
            own = probe.update({bins.data(), std::log2(0.9f), before, 7.7e6, 50.0, 1.67f, 1'000'000'000}, s, 0.0f)->targetLogExposure;
        }
        const auto run = [&](std::uint64_t wait) {
            ae::Controller c;
            ae::FilterPolicy slow = ae::filterPolicyForSpeed(0);
            std::vector<double> asked;
            double lowest = 9.0, step = 0.0, shown = 0.0, own = 0.0;
            for (int i = 0; i < 90; ++i) {
                const int lag = i < 18 ? -1 : std::max(0, i - 4);
                const double sensor = lag < 0 ? before : asked[size_t(lag)];
                // The same light: the histogram moves with the exposure; its key wants 1.8 EV less than [before].
                const auto bins = histogram(light + int(std::lround((sensor - before) / (24.0 / 256.0))));
                const std::uint64_t t = 1'000'000'000ULL + std::uint64_t(i) * 33'333'333ULL;
                ae::FrameObservation f{bins.data(), std::log2(0.9f), sensor, std::exp2(sensor) / 50.0, 50.0, 1.67f, t};
                if (i == 0) {
                    ae::Controller probe;
                    own = probe.update(f, s, 0.0f)->targetLogExposure;
                    c.restartMeter();
                    c.startFrom(own + 2.8, t, slow, wait);
                    shown = own + 2.8;
                }
                const auto r = c.update(f, s, 0.0f, {}, slow);
                asked.push_back(r->request.logExposure());
                lowest = std::min(lowest, r->targetLogExposure - sensor);
                step = std::max(step, std::fabs(r->targetLogExposure - shown));
                shown = r->targetLogExposure;
            }
            std::printf("button: shown over the frame's exposure, least %.2f EV; largest step %.2f EV; at the end %.2f EV from the first reading\n",
                        lowest, step, shown - own);
            std::fflush(stdout);
            return std::array<double, 3>{lowest, step, shown - own};
        };
        const auto plain = run(0), waited = run(1'000'000'000ULL);
        assert(plain[0] < -1.0 && waited[0] > 0.5 && waited[1] < 0.3 && std::fabs(waited[2] - plain[2]) < 0.1);
    }
    // Window.
    {
        assert(lensAim("2", 2.0f).x == 0.0f && lensAim("4", 3.0f).x == 0.0f && lensAim("2", 1.0f).zoom == 1.0f);
        const auto at = lensAim("2", 75.0f / 23.4f);
        assert(close(at.zoom, 3.13, 0.001) && close(at.x * 4096, -44, 0.1) && close(at.y * 3072, 66, 0.1));
        const auto isz = lensAim("2", 75.0f / 46.8f, 2.0f);  // the same window out of the in-sensor zoom's frame
        assert(close(isz.zoom * 2.0f, at.zoom, 0.001) && close(isz.x, 2.0f * at.x, 1e-5) && close(isz.y, 2.0f * at.y, 1e-5));
        float before = 1.0f;
        for (float z = 1.0f; z < 28.0f; z *= 1.01f) {
            for (const float sensor : {1.0f, 2.0f}) {
                if (z < sensor) continue;
                const auto a = lensAim("2", z / sensor, sensor);
                assert(std::fabs(a.x) <= 0.5f - 0.5f / a.zoom + 1e-6f && std::fabs(a.y) <= 0.5f - 0.5f / a.zoom + 1e-6f);
            }
            const float shown = lensAim("2", z).zoom;
            assert(shown >= before);  // never out while zooming in
            before = shown;
        }
    }
    // Colour.
    {
        WhiteCarry carry;
        const auto frames = [&](const char* camera, uint64_t from, int count, std::array<float, 2> own, bool goesOn, float* step = nullptr) {
            std::array<float, 4> g{};
            float last = 0.0f;
            for (int i = 0; i < count; ++i) {
                g = {own[0], 1, 1, own[1]};
                (void)carry.apply(camera, from + uint64_t(i) * 33'333'333, g, goesOn);
                if (step && i) *step = std::max(*step, std::fabs(std::log2(g[0] / last)));
                last = g[0];
            }
            return g;
        };
        const std::array<float, 2> main{2.44434f, 1.56836f}, tele{2.16016f, 1.60547f};  // Dec 27, 12:34:50-52
        (void)frames("2", 1'000'000'000, 60, main, false);
        // The tele's first two frames carry an old white.
        std::array<float, 4> first{2.42676f, 1, 1, 1.43652f};
        assert(carry.apply("4", 3'000'000'000, first, true) && carry.startedAt(3'000'000'000));
        std::printf("colour: the tele starts at %.3f %.3f; its own is 2.160 1.605, the old white was 2.427 1.437\n", double(first[0]), double(first[3]));
        assert(std::fabs(std::log2(first[0] / first[3] / (tele[0] / tele[1]))) < 0.12);  // the flash: 0.33
        float step = 0.0f;
        const auto end = frames("4", 3'033'000'000, 60, tele, true, &step);
        assert(close(end[0], tele[0], 1e-4) && close(end[3], tele[1], 1e-4) && step < 0.02f);
        // Learned from that switch, towards what was seen.
        assert(std::fabs((*carry.scale("4"))[0] - tele[0] / main[0]) < std::fabs(0.87f - tele[0] / main[0]));
        auto still = std::array<float, 4>{2.0f, 1, 1, 1.5f};
        assert(!carry.blend(9'000'000'000, still) && still[0] == 2.0f);
        // Long apart: its own at once.
        std::array<float, 4> late{2.5f, 1, 1, 1.4f};
        assert(!carry.apply("2", 20'000'000'000, late, true) && late[0] == 2.5f);
        // Another light on the way is no lesson.
        const auto kept = *carry.scale("4");
        (void)frames("2", 20'033'000'000, 60, main, false);
        (void)frames("4", 22'100'000'000, 60, {1.2f, 2.8f}, true);
        assert(*carry.scale("4") == kept);
    }
    // The tele's in-sensor zoom: the same camera, its Auto steps 8 frames later (Dec 28). Eased, and nothing without a change of mode.
    for (const bool mode : {true, false}) {
        WhiteCarry carry;
        float last = 0.0f, step = 0.0f, end = 0.0f;
        for (int i = 0; i < 120; ++i) {
            std::array<float, 4> g{i < 38 ? 1.966f : 1.60f, 1, 1, i < 38 ? 1.497f : 1.62f};
            (void)carry.apply("4", 1'000'000'000 + uint64_t(i) * 33'333'333, g, false, mode && i >= 30 ? 49 : 44);
            if (i) step = std::max(step, std::fabs(std::log2(g[0] / last)));
            end = last = g[0];
        }
        assert(close(end, 1.60, 1e-4) && (mode ? step < 0.03f : step > 0.25f));
    }
    // Focus: nothing until learned, then only near what was seen.
    {
        FocusHandover f;
        assert(!f.expect("1x Normal", "Tele Normal", 1.0f));
        f.learn("1x Normal", "Tele Normal", 1.0f, 2.0f);
        assert(close(*f.expect("1x Normal", "Tele Normal", 1.05f), 2.0f, 1e-6) && !f.expect("1x Normal", "Tele Normal", 2.0f) &&
               !f.expect("Tele Normal", "1x Normal", 1.0f) && !f.expect("1x Normal", "Tele Normal", -1.0f));
        f.learn("1x Normal", "Tele Normal", 1.1f, 2.2f);
        assert(close(*f.expect("1x Normal", "Tele Normal", 1.05f), 2.1f, 1e-4));
    }
    std::puts("lens_handover_test ok");
}
