// camera/IszFocusHold.h: when the app looks for a fixed in-sensor zoom's focus, and for how long it holds it.
#include "camera/IszFocusHold.h"

#include <cstdio>
#include <cstdlib>

using rawrcam::camera::IszFocusHold;
using rawrcam::camera::SceneTones;
using Change = IszFocusHold::Change;

#define CHECK(x) \
    do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

int main() {
    const SceneTones scene{{-3.0f, -1.0f, 1.0f}};
    IszFocusHold h;
    IszFocusHold::Frame f;
    f.wanted = true;
    f.epoch = 1;
    f.tones = scene;
    f.diopters = .3f;
    int64_t lookedAt = -1;
    int looks = 0, releases = 0;
    const auto run = [&](int64_t from, int64_t to, auto&& each) {
        looks = releases = 0;
        for (f.nowMs = from; f.nowMs < to; f.nowMs += 33) {
            each(f.nowMs - from);
            const auto c = h.update(f);
            if (c == Change::Look) { ++looks; lookedAt = f.nowMs - from; h.settle(.2f, f.nowMs); }
            releases += c == Change::Released;
        }
    };
    const auto nothing = [](int64_t) {};
    // Once, about a second after the lens came, and then never again on a still scene (24 s of scans, photos-290955).
    run(0, 30'000, nothing);
    CHECK(looks == 1 && releases == 0 && lookedAt > 850 && lookedAt < 1'000 && h.held() && *h.held() == .2f);
    // A cloud, or a passer-by of a third of a second: nothing.
    run(30'000, 34'000, [&](int64_t t) { f.tones = t > 1000 ? SceneTones{{-3.6f, -1.6f, .4f}} : scene; });
    CHECK(looks == 0 && releases == 0);
    run(34'000, 38'000, [&](int64_t t) { f.tones = t > 1000 && t < 1300 ? SceneTones{{-3.0f, -2.5f, 1.0f}} : scene; });
    CHECK(looks == 0 && releases == 0);
    // Someone stays in front: again.
    f.tones = SceneTones{{-3.0f, -2.5f, 1.0f}};
    run(38'000, 45'000, nothing);
    CHECK(looks == 1 && releases == 1 && h.held());
    // The phone turned (a new epoch): not before the picture stands.
    f.epoch = 2;
    run(45'000, 52'000, [&](int64_t t) { f.tones = SceneTones{{t < 2'000 ? -3.0f + float(t) * .001f : -1.0f, -2.5f, 1.0f}}; });
    CHECK(looks == 1 && releases == 1 && lookedAt > 2'100 && lookedAt < 2'700);
    // A face comes.
    f.faceHeight = .2f;
    run(52'000, 59'000, nothing);
    CHECK(looks == 1 && releases == 1);
    // A tap: when the camera's own scan ends, or after 0.9 s of it, the picture moving or not.
    f.epoch = 3;
    f.tapped = true;
    run(59'000, 60'500, [&](int64_t t) { f.scanned = t > 300; });
    CHECK(looks == 1 && lookedAt > 300 && lookedAt < 400);
    f.epoch = 4;
    f.scanned = false;
    run(60'500, 63'000, nothing);
    CHECK(looks == 1 && lookedAt >= 900 && lookedAt < 1'000);
    // Its time is over: the focus stays.
    f.tapped = false;
    f.epoch = 5;
    h.adopt(5);
    run(63'000, 70'000, nothing);
    CHECK(looks == 0 && releases == 0 && h.held());
    // Recording: neither the picture nor the phone's turn moves it, only a tap does, and at once.
    f.recording = true;
    f.tones = SceneTones{{-1.0f, -2.5f, 0.0f}};
    run(70'000, 74'000, nothing);
    CHECK(looks == 0 && releases == 0);
    f.epoch = 6;
    f.nowMs = 74'000;
    CHECK(h.update(f) == Change::Held && h.held() && *h.held() == .2f);
    run(74'033, 78'000, nothing);
    CHECK(looks == 0 && releases == 0);
    f.epoch = 7;
    f.tapped = true;
    run(78'000, 79'000, nothing);
    CHECK(looks == 1 && releases == 1 && lookedAt < 100);
    f.tapped = false;
    h.adopt(7);
    // The recording ends: what the phone points at now.
    f.recording = false;
    run(80'000, 84'000, nothing);
    CHECK(looks == 1 && releases == 1 && lookedAt > 800);
    // A lens taken while recording: where the one before it was focused; with other optics, a look.
    for (const bool same : {true, false}) {
        IszFocusHold r;
        IszFocusHold::Frame g;
        g.wanted = g.recording = true;
        g.tones = scene;
        g.diopters = .05f;
        if (same) g.carried = .23f;
        Change first = Change::None;
        for (g.nowMs = 0; g.nowMs < 2'000 && first == Change::None; g.nowMs += 33) first = r.update(g);
        CHECK(first == (same ? Change::Held : Change::Look));
        if (same) CHECK(*r.held() == .23f && g.nowMs < 150);
    }
    // Another lens, or another focus mode.
    f.wanted = false;
    CHECK(h.update(f) == Change::Released && !h.held());
    CHECK(h.update(f) == Change::None);
    return 0;
}
