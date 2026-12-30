#pragma once
// Astro stacking for Night / Astro: a tripod run of equal long frames merged into one CFA frame with the sky aligned
// on the stars and the ground held fixed.
//
// Credits (ideas and methods; this file is GPL-3.0 like the rest of the fork):
// - Star matching by triangle invariants + RANSAC: astroalign, Beroiz, Cabral & Sanchez (MIT), arXiv:1909.02946.
// - Star detection on a background-subtracted image and sigma-clipped stacking: Siril (GPL-3.0), https://siril.org.
// - Hot pixels from the run against same-colour neighbours: Google's Night Sight astrophotography write-up and
//   Siril's cosmetic correction.
// - Sky and ground stacked apart and joined: Sequator's "freeze ground" (closed source; the idea only).
// - Guided filter: He, Sun & Tang, "Guided Image Filtering" (ECCV 2010).
// - Lens distortion before alignment: Sequator's "reduce distortion" (the idea); Brown's radial model as in OpenCV.
// - Light-pollution removal (the JPEG look): Siril's background extraction (sample boxes, a polynomial surface).
// Desktop reference: tools/astro (Python), tested on the CC-BY-SA 4.0 sample set of pixls.us thread 17204.
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rawr::astro_stack {

struct Config {
    // Motion / long exposure (Dec 10): how the frames combine. 0 Astro (sky aligned on the stars, ground fixed; the
    // rest of this Config); 1 average without alignment (Motion SMOOTH: water, clouds, traffic smoothed, as one long
    // exposure); 2 lighten without alignment (Motion LIGHT TRAILS: where something bright passed, its brightest
    // moment; elsewhere the average, so the background isn't lifted by the noise as a plain maximum would). Hot
    // pixels are concealed in all three; 1 and 2 skip stars, alignment, the sky mask and the look. 3 (Dec 12, Long
    // exp. handheld Smooth motion): average with each frame aligned to the reference by its handheld shake (tile phase
    // correlation, an affine fit); frames that don't fit are left out.
    int combine = 0;
    std::uint32_t width = 0;   // CFA size; both even
    std::uint32_t height = 0;
    // Black level by 2x2 position: index (y & 1) * 2 + (x & 1). The colour order does not matter here.
    float black[4] = {0, 0, 0, 0};
    float white = 1023.0f;
    // Output codes = (black-subtracted stack + black) * outputScale, clamped to 16 bits (the merged DNG's widened codes).
    float outputScale = 1.0f;
    std::uint32_t reference = 0;  // frame the sky is aligned to (the middle one)
    float clipSigma = 2.5f;       // stack rejection (Siril sigma clipping)
    float hotSigma = 6.0f;        // hot pixels, in the noise of the stacked frame
    std::uint32_t threads = 0;    // 0 = hardware concurrency
    std::uint32_t maxStars = 400;
    std::uint32_t stripRows = 256;  // output rows stacked at a time (memory: frames x (strip + margin) rows)
    int forceMask = -1;  // tests: -1 normal, 0 ground stack only, 1 sky stack only
    // Lens (Dec 7). Focal in CFA pixels at this width; 0 = the X14U 1x's (2725 px on 4096, LENS_INTRINSIC_CALIBRATION).
    // Centre in CFA pixels; < 0 = the frame centre.
    float focalPx = 0.0f;
    float centerX = -1.0f, centerY = -1.0f;
    // Radial distortion (k1, k2 on focal-normalized coordinates). estimateDistortion: k1 from the run's stars (the
    // camera reports none for the 1x); the given k1 / k2 are used as they are otherwise.
    bool estimateDistortion = true;
    float k1 = 0.0f, k2 = 0.0f;
    // Sky motion model: 0 affine (as before Dec 7), 1 homography, 2 homography + lens distortion (default).
    int geometry = 2;
    // Resampling of the star-aligned frames (Dec 9): 0 bilinear (before Dec 9), 1 bicubic (Catmull-Rom on the colour
    // plane, clamped to its nearest four samples: no ringing around stars).
    int resample = 1;
    // A pixel clipped (>= clipFraction x white) in at least clipMinShare of its frames (and in 2 or more) comes out
    // at full scale (Dec 9): the average of clipped and unclipped frames is below white with the wrong colour, which
    // editors can't repair (pink stars); at full scale their highlight handling does. Fewer clipped frames are a
    // passing bright thing (plane, cosmic ray, twinkle) and stay as stacked. clipFraction 0 = off.
    float clipFraction = 0.98f;
    float clipMinShare = 0.25f;
    // Rawr 17U fork (Dec 27): the share for Astro's fixed (ground) stack; see AstroStack.cpp.
    float clipGroundShare = 0.75f;
    // Rawr 17U fork (Dec 13): averages (combine 1 and 3) fade to full scale with the share of clipped frames (from
    // clipMinShare, average kept, to every frame clipped, full scale) instead of switching at clipMinShare: moving
    // water over a bright patch clips in some frames only, and the switch drew hard-edged white shapes in it
    // (vlong1-1). Light trails and Astro keep the switch. false = as apos-fandango's.
    bool clipSoft = false;
    // Astro look for the JPEG (Dec 9, second version; see src/Look.h), on a copy (Result::lookCfa); the stacked CFA
    // (the DNG) stays linear. Light pollution and airglow gradients taken off the sky and the sky brought down to
    // lookSkyLevel x its median level, neutral after white balance; applied where the image matches the fitted sky
    // (no mask edges), clouds, ground and lit areas left alone. wbGains: the JPEG's white balance per 2x2 position.
    // 0 off, 1 global darkening (default when on: one offset per colour, keeps the sky's hue, can't make shapes),
    // 2 regional (light-pollution gradient removed and the sky made neutral where the picture matches the fitted sky;
    // experimental: left shapes on real skies, Dec 9).
    bool look = false;
    int lookMode = 1;
    // Global look (Dec 10): the darkest sky down to lookSkyLevel of itself (user's pick 0.1) and lookSkyColor of its
    // own colour kept, the rest neutral after white balance (0.3, from the user's StopBath edit; 1 = hue kept).
    float lookSkyLevel = 0.1f;
    float lookSkyColor = 0.3f;
    // Rawr 17U fork (Dec 25): the lens' share of the light over the frame (1 in the middle), corner-aligned
    // lookFalloffCols x lookFalloffRows. Empty = one level taken off, as apos-fandango's.
    std::vector<float> lookFalloff;
    std::uint32_t lookFalloffCols = 0, lookFalloffRows = 0;
    // Rawr 17U fork (Dec 27), with lookFalloff: the sky comes out at this level (share of white less black) in every part of
    // it, whatever its light (Look.h, evenNight; Result::lookEven); 0 = lookSkyLevel / lookSkyColor.
    float lookEvenLevel = 0.0f;
    // The lens-shading gains the JPEG will be rendered with (Dec 10: the Astro flat), corner-aligned grid of
    // lookGainCols x lookGainRows per 2x2 position (y & 1) * 2 + (x & 1); empty = none. The look measures and darkens
    // the sky as it will look evened out.
    std::array<std::vector<float>, 4> lookGain;
    std::uint32_t lookGainCols = 0, lookGainRows = 0;
    float wbGains[4] = {1, 1, 1, 1};
    // Below this sky motion over the run (CFA px) the sky can't be told from the ground: no lens estimate.
    float minSkyMotionPx = 4.0f;
};

// Fills dst with rows [y0, y0 + rows) of frame `index` (width codes per row, packed). The stack reads every frame
// several times in row windows (the frames are not held in memory; on the phone they come from the burst journal).
using ReadRows = std::function<void(std::uint32_t index, std::uint32_t y0, std::uint32_t rows, std::uint16_t* dst)>;
using Log = std::function<void(const std::string&)>;

// Affine map from a frame's CFA coordinates to the reference frame's: ref = A * p + t.
struct Affine {
    double a = 1, b = 0, c = 0;  // ref.x = a*x + b*y + c
    double d = 0, e = 1, f = 0;  // ref.y = d*x + e*y + f
    Affine inverse() const;
    void apply(double x, double y, double& ox, double& oy) const {
        ox = a * x + b * y + c;
        oy = d * x + e * y + f;
    }
};

struct FrameReport {
    std::uint32_t stars = 0;
    std::uint32_t inliers = 0;
    bool aligned = false;
    float residualPx = 0;  // median, in CFA pixels
    float rotationDeg = 0;
    float shiftX = 0, shiftY = 0;
    Affine toReference{};
};

struct Result {
    std::vector<std::uint16_t> cfa;  // width * height, widened codes (see Config::outputScale)
    std::vector<FrameReport> frames;
    std::uint32_t hotPixels = 0;
    std::uint32_t skyStars = 0;
    std::uint32_t alignedFrames = 0;
    float distortionK1 = 0;     // the k1 used (estimated or given)
    float cornerResidualPx = 0; // median star residual in the outer third of the frame, CFA pixels
    float skyMotionPx = 0;      // largest sky displacement over the run, CFA pixels
    std::uint32_t clippedOut = 0; // pixels written at full scale because enough frames clipped there
    // Astro look (Config::look): the JPEG's CFA (same codes as cfa), empty when off or not applied.
    std::vector<std::uint16_t> lookCfa;
    std::uint32_t lookBoxes = 0;
    bool lookEven = false;  // the even night was made (Config::lookEvenLevel)
    int lookDegree = -1;
    float lookGradient = 0;
    float lookApplied = 0;  // mean correction weight over the frame
    float skyFraction = 0;     // share of the frame taken from the star-aligned stack
    float skyBackground = 0;   // median sky level above black, as a fraction of (white - black)
    float frameNoise = 0;      // one frame's noise, same units
    std::uint64_t bytesRead = 0;
    double totalMs = 0;
};

// Throws std::runtime_error on bad input. Frames that cannot be aligned still feed the fixed (ground) stack.
Result stack(const Config& config, std::uint32_t frameCount, const ReadRows& read, const Log& log = {});

// Pieces, exposed for tests.
struct Star {
    float x = 0, y = 0;  // binned (half-resolution) pixel coordinates
    float flux = 0;
};
// Stars of a binned (2x2-averaged, black-subtracted) luma image, brightest first.
std::vector<Star> detectStars(const std::vector<float>& luma, std::uint32_t w, std::uint32_t h, std::uint32_t maxStars,
                              float* noiseOut = nullptr);
// Affine from `src` stars to `dst` stars (binned coordinates); false when no consistent match.
bool matchStars(const std::vector<Star>& src, const std::vector<Star>& dst, Affine& out, std::uint32_t& inliers,
                float& residual);

}  // namespace rawr::astro_stack
