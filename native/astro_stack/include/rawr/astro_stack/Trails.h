#pragma once
// Rawr 17U fork: copied whole from apos-fandango's Rawr X14U (rawr-xiaomi14u x14u-2026.12.19), with its host test.
// Star trails (Night TRAILS, Dec 17): frames of a tripod run combined one at a time, as Olympus / OM System's Live
// Composite does ("only new light is added"), so a run can go on for hundreds of frames with constant memory, and the
// result so far can be shown after every frame (the live build-up) or taken at any moment (stop, temperature stop).
//
// Per 2x2 CFA group: a running maximum (the group's four values from its brightest frame, by their summed level) and a
// running sum. The result takes the maximum only where it stands clearly above the average for the frames so far
// (threshold grows with the frame count, as the largest of N noise samples does), else the average: stars draw their
// arcs, the sky background and the ground stay at their averaged, low-noise level instead of being lifted by every
// frame's noise peaks (a plain maximum's grey, grainy sky).
//
// Dec 18 (user's 203-frame run, 100% on a 4K screen: trails "twisted and blocky", a hook at every trail's end):
// - Brightness and colour apart. A star is 1-2 px, so from frame to frame its light lands on different colour sites;
//   a per-site maximum leaves each colour's trail spotty (blue / yellow bites after demosaic). The trail's brightness is
//   now the maximum of every site white balanced (all sites see the star, so the trail is continuous and as sharp as
//   the sensor), and its colour comes from the trail's own light over the groups around it (smooth, no speckle).
// - Frames moved back onto the first by the ground (house, trees, horizon: whatever stays put; stars are taken out
//   first). Last night's run: the tripod settled ~1.4 px in the first minute, drifted ~4 px and zoomed 0.1% over 35 min,
//   and the last two frames dropped 1.3 px (the hook). No ground in view: frames are left where they are.
// - A frame whose ground is clearly softer than in the run's recent frames (the phone moved while it was exposing) is
//   left out, and frames left out between two good ones are rebuilt from them along the sky's measured turn (the
//   darker of the two neighbours, so a plane or meteor isn't copied): the trail goes on without a gap.
// - Hot pixels are hidden in each frame before it is moved (they stay on the sensor while the picture moves); warm
//   ones too: 2.5 sigma over their neighbours' mean in 40% of the frames.
// - Light kept only where the neighbouring frames, turned with the sky, have light too (user: plane / satellite trails
//   and red dashes from warm pixels drawn along the camera's drift). Each frame waits for the next one.
//
// Hot pixels: a pixel standing out alone (its same-colour neighbours and its four different-colour neighbours not
// following it) is counted in each frame; stars move a few pixels a frame, so a pixel found again and again is hot.
//
// Ideas: Live Composite (Olympus / OM System); StarStaX's lighten blending; Sequator's star trails mode. The hot pixel
// test follows the paired finder idea of Paulo's single-photo finder (utalpt/rawr) and Google's Night Sight write-up.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rawr::astro_stack {

struct TrailsConfig {
    std::uint32_t width = 0;   // CFA size; both even
    std::uint32_t height = 0;
    float black[4] = {0, 0, 0, 0};  // by 2x2 position (y & 1) * 2 + (x & 1)
    float white = 1023.0f;
    float outputScale = 1.0f;       // output codes = (value + black) * outputScale
    float clipFraction = 0.98f;     // a group whose brightest moment reached this share of white comes out white
    // Colour of each 2x2 position for the preview: 0 red, 1 green, 2 blue.
    int colorAt[4] = {0, 1, 1, 2};
    // How far above the noise of N frames' maximum a group must rise to count as light that passed, in noise sigmas.
    float marginSigma = 1.5f;
    float hotSigma = 6.0f;          // a lone pixel this far above its same-colour neighbours counts as an outlier
    float hotShare = 0.3f;          // ...in this share of the frames (and at least 3) is hot
    // Trail colour taken over this many 2x2 groups around (0 = each group's own). A star's light falls on different
    // colour sites from frame to frame, so one group's colour is noisy (speckled trails, user's run Dec 17); each trail
    // group keeps its own brightness and takes the colour of the trail light around it. Off by default (Dec 18, user:
    // the trails look more pixelated with it: each group's four sites then share one shape); adb debug.rawr.trails_colour.
    std::uint32_t colourRadius = 0;  // Dec 18: no longer used (the trail colour is now always taken over its neighbours)
    // White balance gains by 2x2 position (green 1): each site's level times its gain is the trail's brightness.
    float wbGains[4] = {1, 1, 1, 1};
    bool removeStreaks = true;      // light kept only where the neighbouring frames (turned with the sky) have it too
    bool trailSoften = true;        // trails' light softened by a 3 x 3 binomial (no false colour from the demosaic)
    // Rawr 17U fork: the lens' focal length in CFA pixels, for a phone that tilts during the run (0 = only shift, zoom, roll).
    float focalPx = 0;
    bool align = true;              // move frames back onto the first by the ground (when the view has enough of it)
    float smearRatio = 0.85f;       // ground edge energy below this share of the recent frames': left out (0 = keep all)
    std::uint32_t fillGaps = 10;    // left-out frames in a row rebuilt from their neighbours (0 = never)
    std::uint32_t threads = 0;      // 0 = hardware concurrency
};

struct TrailsResult {
    std::vector<std::uint16_t> cfa;  // width * height
    std::uint32_t frames = 0;
    std::uint32_t hotPixels = 0;
    std::uint32_t trailGroups = 0;   // 2x2 groups taken from the maximum
    std::uint32_t clippedOut = 0;    // pixels written at full scale
    float noise = 0;                 // one frame's noise (codes above black)
    float thresholdSigma = 0;        // the rise a group needed, in sigmas of its summed noise
    std::uint32_t dropped = 0;       // frames left out (moved while exposing)
    std::uint32_t filled = 0;        // left-out frames rebuilt from their neighbours
    std::uint32_t moved = 0;         // frames moved back onto the first
    std::uint32_t starFixed = 0;     // frames whose trails the stars put elsewhere than the ground said
    float maxShift = 0;              // the largest move, px
    bool ground = false;             // ground found to align on
    double ms = 0;
};

// What add() did with a frame.
struct TrailsFrame {
    bool used = false;               // false: left out (see smeared)
    bool smeared = false;
    float dx = 0, dy = 0;            // the frame's offset from the first at the centre, px (sampled at x + dx)
    float zoom = 0, turn = 0;        // its zoom and turn against the first (fractions; 0.001 = 0.1%)
    bool shiftFound = false;         // the ground gave the offset this time
    std::uint32_t tiles = 0, agree = 0;  // ground tiles matched / agreeing with the fit
    float starFixX = 0, starFixY = 0;    // the trails moved by the stars' check (0 = the ground's move stood)
    float sharpness = 0;             // the ground's edge energy against the first frame's (0 = no ground to tell)
    std::uint32_t filled = 0;        // frames rebuilt before this one
};

struct TrailsPreview {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba;  // sRGB, 4 bytes a pixel
    float gain = 0;                  // the brightness used (auto unless given)
    double ms = 0;
};

using TrailsLog = std::function<void(const std::string&)>;

class TrailsStack {
public:
    explicit TrailsStack(const TrailsConfig& config, TrailsLog log = {});
    ~TrailsStack();
    TrailsStack(const TrailsStack&) = delete;
    TrailsStack& operator=(const TrailsStack&) = delete;

    // One frame, width * height codes. The frame can be dropped afterwards. Returns the milliseconds it took.
    double add(const std::uint16_t* frame);
    const TrailsFrame& lastFrame() const;
    std::uint32_t frames() const;   // frames used
    std::uint32_t dropped() const;
    std::uint32_t hotPixels() const;
    float noise() const;

    // The result for the frames so far (the run goes on). Throws when no frame was added.
    TrailsResult render() const;
    // The live build-up: the result so far, at most maxWidth wide (whole 2x2 groups averaged), white balanced
    // (wbGains by 2x2 position), brightness `gain` (relative to white; <= 0 = auto: the sky's median to a dark grey).
    TrailsPreview preview(std::uint32_t maxWidth, const float wbGains[4], float gain = 0) const;

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace rawr::astro_stack
