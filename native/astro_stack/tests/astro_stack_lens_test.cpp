// Wide-angle tripod run (Dec 7): stars on the celestial sphere turning about the pole, seen through a pinhole with the
// X14U 1x's field of view (focal 0.665 x width, about 74 degrees across) and barrel distortion. The sky's motion is then
// a homography bent by the lens, not an affine: checks that the stacker finds the distortion from the stars and keeps
// the corner stars sharp, where the affine (the stacker before Dec 7) smears them.
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "rawr/astro_stack/AstroStack.h"

using namespace rawr::astro_stack;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

constexpr std::uint32_t W = 1024, H = 768, N = 8;
constexpr float kBlack = 64, kWhite = 1023, kNoise = 3.0f, kSky = 40.0f;
constexpr double kF = 0.665 * W, kCx = 0.5 * (W - 1), kCy = 0.5 * (H - 1);
constexpr double kK1 = -0.08;              // barrel
constexpr double kDegPerFrame = 0.35;      // sky turn per frame (16 x 15 s at 4096 px is about the same in pixels)
constexpr double kPi = 3.14159265358979323846;

struct V3 {
    double x, y, z;
};
V3 norm(V3 v) {
    const double n = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return {v.x / n, v.y / n, v.z / n};
}
// Rodrigues rotation of v about unit axis a by angle t.
V3 rotate(V3 v, V3 a, double t) {
    const double c = std::cos(t), s = std::sin(t), d = a.x * v.x + a.y * v.y + a.z * v.z;
    const V3 cr{a.y * v.z - a.z * v.y, a.z * v.x - a.x * v.z, a.x * v.y - a.y * v.x};
    return {v.x * c + cr.x * s + a.x * d * (1 - c), v.y * c + cr.y * s + a.y * d * (1 - c),
            v.z * c + cr.z * s + a.z * d * (1 - c)};
}
// Ray -> distorted CFA pixel (camera: x right, y down, z forward).
bool project(V3 r, double& px, double& py) {
    if (r.z <= 0.05) return false;
    const double x = r.x / r.z, y = r.y / r.z, r2 = x * x + y * y, g = 1 + kK1 * r2;
    px = kCx + kF * x * g;
    py = kCy + kF * y * g;
    return true;
}

struct StarT {
    V3 dir;
    double amp;
};
const V3 kPole = norm({-0.35, -1.1, 0.9});  // up and to the left, outside the frame

std::vector<std::uint16_t> makeFrame(std::uint32_t i, const std::vector<StarT>& stars, std::mt19937& rng) {
    std::normal_distribution<float> nd(0.0f, kNoise);
    std::vector<float> img(std::size_t(W) * H, kSky);
    const double t = (double(i) - double(N / 2)) * kDegPerFrame * kPi / 180.0;
    for (const auto& st : stars) {
        double x, y;
        if (!project(rotate(st.dir, kPole, t), x, y)) continue;
        for (int dy = -4; dy <= 4; ++dy)
            for (int dx = -4; dx <= 4; ++dx) {
                const int xx = int(std::floor(x)) + dx, yy = int(std::floor(y)) + dy;
                if (xx < 0 || yy < 0 || xx >= int(W) || yy >= int(H)) continue;
                const double r2 = (xx - x) * (xx - x) + (yy - y) * (yy - y);
                img[std::size_t(yy) * W + std::size_t(xx)] += float(st.amp * std::exp(-r2 / (2 * 1.3 * 1.3)));
            }
    }
    std::vector<std::uint16_t> out(img.size());
    for (std::size_t p = 0; p < img.size(); ++p)
        out[p] = std::uint16_t(std::clamp<long>(std::lround(img[p] + kBlack + nd(rng)), 0, 1023));
    return out;
}

// Mean star peak / amplitude at the reference positions, for stars in the outer third or the centre.
double peakRatio(const Result& res, const std::vector<StarT>& stars, bool outer) {
    const double rMax = std::hypot(kCx, kCy);
    double sum = 0;
    int n = 0;
    for (const auto& st : stars) {
        double x, y;
        if (st.amp < 150 || !project(st.dir, x, y)) continue;
        if (x < 6 || y < 6 || x > W - 7 || y > H - 7) continue;
        const double r = std::hypot(x - kCx, y - kCy);
        if (outer ? r < 0.67 * rMax : r > 0.33 * rMax) continue;
        float peak = 0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                peak = std::max(peak, float(res.cfa[std::size_t(std::lround(y) + dy) * W + std::size_t(std::lround(x) + dx)]) -
                                          kBlack - kSky);
        sum += peak / st.amp;
        ++n;
    }
    return n ? sum / n : 0;
}
}  // namespace

int main() {
    std::mt19937 rng(11);
    std::uniform_real_distribution<double> ux(-30, W + 30), uy(-30, H + 30), ua(60, 450);
    std::vector<StarT> stars(500);
    for (auto& s : stars) {
        // A direction through an (undistorted) pixel of the reference frame, a little past the edges.
        const double x = (ux(rng) - kCx) / kF, y = (uy(rng) - kCy) / kF;
        s = {norm({x, y, 1.0}), ua(rng)};
    }
    // One very bright star: clips in the frames (a sub-pixel shift each frame: some frames clip a pixel, some don't).
    stars[0].amp = 1400;
    stars[0].dir = norm({0.05, -0.08, 1.0});
    std::vector<std::vector<std::uint16_t>> frames;
    for (std::uint32_t i = 0; i < N; ++i) frames.push_back(makeFrame(i, stars, rng));
    // A passing bright thing in one frame only (a plane, a cosmic ray): clipped there, on the reference frame so it
    // lands at the same output pixels. It must not come out at full scale (the 14 green stars of Dec 9, 21:25).
    constexpr int kBlipX = 700, kBlipY = 600;
    for (int dy = 0; dy < 4; ++dy)
        for (int dx = 0; dx < 4; ++dx) frames[N / 2][std::size_t(kBlipY + dy) * W + kBlipX + dx] = std::uint16_t(kWhite);
    auto read = [&](std::uint32_t i, std::uint32_t y0, std::uint32_t rows, std::uint16_t* dst) {
        std::copy(frames[i].begin() + std::ptrdiff_t(y0) * W, frames[i].begin() + std::ptrdiff_t(y0 + rows) * W, dst);
    };
    auto log = [](const std::string& s) {
        if (s.rfind("ASTRO_ALIGN", 0) != 0) std::printf("  %s\n", s.c_str());
    };

    Config cfg;
    cfg.width = W;
    cfg.height = H;
    for (auto& b : cfg.black) b = kBlack;
    cfg.white = kWhite;
    cfg.reference = N / 2;
    cfg.forceMask = 1;  // all sky: this test is about the geometry

    std::printf("affine (before Dec 7):\n");
    cfg.geometry = 0;
    const auto affine = stack(cfg, N, read, log);
    std::printf("homography, no distortion:\n");
    cfg.geometry = 1;
    const auto homog = stack(cfg, N, read, log);
    std::printf("homography + distortion from the stars:\n");
    cfg.geometry = 2;
    const auto full = stack(cfg, N, read, log);

    const double aOut = peakRatio(affine, stars, true), hOut = peakRatio(homog, stars, true), fOut = peakRatio(full, stars, true);
    const double fIn = peakRatio(full, stars, false);
    std::printf("  corner star peak / amplitude: affine %.2f, homography %.2f, with distortion %.2f (centre %.2f)\n",
                aOut, hOut, fOut, fIn);
    std::printf("  corner residual px: affine %.2f, homography %.2f, with distortion %.2f; k1 %.3f (true %.3f)\n",
                double(affine.cornerResidualPx), double(homog.cornerResidualPx), double(full.cornerResidualPx),
                double(full.distortionK1), kK1);
    check(std::fabs(full.distortionK1 - kK1) < 0.02, "k1 found from the stars (within 0.02)");
    check(full.cornerResidualPx < 0.5f, "corner stars align within half a pixel");
    check(full.cornerResidualPx < 0.5f * affine.cornerResidualPx, "corner residual at most half the affine's");
    check(fOut > aOut + 0.05, "corner stars sharper than with the affine");
    check(fOut > 0.85 * fIn, "corner stars about as sharp as the centre ones");
    // Clipping (Dec 9): the bright star's core comes out at full scale (editors repair clipped highlights); with the
    // flag off it averages to below white (the pink stars of the Dec 9 DNG).
    {
        double bx, by;
        project(stars[0].dir, bx, by);
        auto coreMax = [&](const Result& r) {
            std::uint16_t m = 0;
            for (int dy = -2; dy <= 2; ++dy)
                for (int dx = -2; dx <= 2; ++dx)
                    m = std::max(m, r.cfa[std::size_t(std::lround(by) + dy) * W + std::size_t(std::lround(bx) + dx)]);
            return m;
        };
        cfg.clipFraction = 0.0f;
        const auto noFlag = stack(cfg, N, read, [](const std::string&) {});
        std::printf("  bright star core: %u with clipping marked (%u px), %u without\n", unsigned(coreMax(full)),
                    unsigned(full.clippedOut), unsigned(coreMax(noFlag)));
        check(coreMax(full) == 1023, "a star clipped in the frames comes out at full scale");
        check(coreMax(noFlag) < 1023, "(without the flag it averages below white)");
        std::uint16_t blip = 0;
        for (int dy = 0; dy < 4; ++dy)
            for (int dx = 0; dx < 4; ++dx) blip = std::max(blip, full.cfa[std::size_t(kBlipY + dy) * W + kBlipX + dx]);
        std::printf("  clipped in one frame only: %u\n", unsigned(blip));
        check(blip < 1023, "a pixel clipped in one frame only is not marked (stack rejects it)");
        // Bicubic vs bilinear: sharper stars.
        cfg.clipFraction = 0.98f;
        cfg.resample = 0;
        const auto bil = stack(cfg, N, read, [](const std::string&) {});
        const double bOut = peakRatio(bil, stars, true), bIn = peakRatio(bil, stars, false);
        std::printf("  star peak bilinear: corner %.2f centre %.2f; bicubic: corner %.2f centre %.2f\n", bOut, bIn, fOut,
                    fIn);
        check(fOut > bOut + 0.03 && fIn > bIn + 0.03, "bicubic keeps stars sharper than bilinear");
    }
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures ? 1 : 0;
}
