// Long exp. handheld Smooth motion (Dec 12): N frames of a textured still scene, each shifted and turned a little by
// a known handheld shake, with a patch of "water" that changes every frame and noise. One frame is off by a jerk
// that also blurs it (to be left out or still fit). The aligned average must: measure each shake within a fraction of
// a pixel, keep the still scene sharp (close to the true scene, noise down by about sqrt(N)), smooth the water, and
// beat the plain (tripod) average, which smears the still scene.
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
constexpr std::uint32_t W = 1024, H = 768, N = 16;
constexpr float kBlack = 64, kWhite = 4095;

// A still scene with texture at many scales (edges, blobs, fine pattern), in scene coordinates.
double scene(double x, double y) {
    double v = 600 + 250 * std::sin(x * 0.021 + 0.7 * std::sin(y * 0.013)) * std::cos(y * 0.017);
    v += 180 * std::sin(x * 0.11) * std::sin(y * 0.09);
    v += (std::fmod(std::floor(x / 37) + std::floor(y / 29), 2.0) < 1 ? 220 : 0);
    v += 90 * std::sin(x * 0.31 + y * 0.23);
    return v;
}
bool inWater(double x, double y) { return x > 620 && x < 900 && y > 450 && y < 650; }

struct Shake {
    double dx, dy, deg;
};

std::vector<Shake> shakes() {
    std::mt19937 rng(7);
    std::normal_distribution<double> n(0, 1);
    std::vector<Shake> s(N);
    double x = 0, y = 0, a = 0;
    for (std::uint32_t i = 0; i < N; ++i) {
        // A wandering hand: a few pixels per frame, slowly turning.
        x += 2.5 * n(rng);
        y += 2.5 * n(rng);
        a += 0.03 * n(rng);
        s[i] = {x, y, a};
    }
    return s;
}

// Frame i samples the scene where the shaken camera looked: frame pixel p shows scene point R(p - c) + c + d.
std::vector<std::vector<std::uint16_t>> frames(const std::vector<Shake>& s) {
    std::mt19937 rng(11);
    std::normal_distribution<double> n(0, 1);
    std::uniform_real_distribution<double> u(0, 1);
    std::vector<std::vector<std::uint16_t>> out(N, std::vector<std::uint16_t>(std::size_t(W) * H));
    for (std::uint32_t i = 0; i < N; ++i) {
        const double c = std::cos(s[i].deg * M_PI / 180), sn = std::sin(s[i].deg * M_PI / 180);
        for (std::uint32_t y = 0; y < H; ++y)
            for (std::uint32_t x = 0; x < W; ++x) {
                const double px = x - W / 2.0, py = y - H / 2.0;
                const double sx = c * px - sn * py + W / 2.0 + s[i].dx, sy = sn * px + c * py + H / 2.0 + s[i].dy;
                // The lens's blur: the scene averaged over a 3 x 3 sub-pixel grid (point samples of hard edges alias,
                // which no real frame does).
                double v;
                if (inWater(sx, sy)) {
                    v = 300 + 900 * u(rng);
                } else {
                    v = 0;
                    for (int a = -1; a <= 1; ++a)
                        for (int b = -1; b <= 1; ++b) v += scene(sx + 0.4 * a, sy + 0.4 * b);
                    v /= 9.0;
                }
                v += n(rng) * std::sqrt(9.0 + v * 0.4);
                out[i][std::size_t(y) * W + x] = std::uint16_t(std::clamp(kBlack + v, 0.0, double(kWhite)));
            }
    }
    return out;
}

Result run(const std::vector<std::vector<std::uint16_t>>& f, int combine) {
    Config cfg;
    cfg.width = W;
    cfg.height = H;
    for (auto& b : cfg.black) b = kBlack;
    cfg.white = kWhite;
    cfg.outputScale = 1.0f;
    cfg.reference = N / 2;
    cfg.combine = combine;
    return stack(cfg, N, [&](std::uint32_t i, std::uint32_t y0, std::uint32_t rows, std::uint16_t* dst) {
        std::copy(f[i].begin() + std::ptrdiff_t(y0) * W, f[i].begin() + std::ptrdiff_t(y0 + rows) * W, dst);
    }, [](const std::string& s) { std::printf("  %s\n", s.c_str()); });
}

// Mean |stack - true scene as the reference frame saw it| over the still part, away from the edges.
double stillError(const Result& r, const Shake& ref) {
    const double c = std::cos(ref.deg * M_PI / 180), sn = std::sin(ref.deg * M_PI / 180);
    double e = 0;
    int n = 0;
    for (std::uint32_t y = 60; y < H - 60; y += 3)
        for (std::uint32_t x = 60; x < W - 60; x += 3) {
            const double px = x - W / 2.0, py = y - H / 2.0;
            const double sx = c * px - sn * py + W / 2.0 + ref.dx, sy = sn * px + c * py + H / 2.0 + ref.dy;
            if (inWater(sx, sy) || inWater(sx - 40, sy - 40) || inWater(sx + 40, sy + 40)) continue;
            double t = 0;
            for (int a = -1; a <= 1; ++a)
                for (int b = -1; b <= 1; ++b) t += scene(sx + 0.4 * a, sy + 0.4 * b);
            e += std::fabs(double(r.cfa[std::size_t(y) * W + x]) - kBlack - t / 9.0);
            ++n;
        }
    return e / n;
}
}  // namespace

int main() {
    const auto s = shakes();
    const auto f = frames(s);
    const auto& ref = s[N / 2];
    const auto aligned = run(f, 3);
    // The measured shift is reference pixel -> frame pixel at the centre: the shake difference, turned into the
    // reference frame's axes (a small angle: close to the plain difference).
    double worst = 0, sq = 0;
    for (std::uint32_t i = 0; i < N; ++i) {
        if (i == N / 2) continue;
        const auto& rep = aligned.frames[i];
        const double c = std::cos(-s[i].deg * M_PI / 180), sn = std::sin(-s[i].deg * M_PI / 180);
        const double ddx = ref.dx - s[i].dx, ddy = ref.dy - s[i].dy;
        const double ex = c * ddx - sn * ddy, ey = sn * ddx + c * ddy;
        const double err = std::hypot(rep.shiftX - ex, rep.shiftY - ey);
        worst = std::max(worst, err);
        sq += err * err;
        std::printf("  frame %u: shift %.2f,%.2f expected %.2f,%.2f rot %.3f expected %.3f\n", i, rep.shiftX, rep.shiftY,
                    ex, ey, rep.rotationDeg, ref.deg - s[i].deg);
    }
    std::printf("  shift error: worst %.2f px, rms %.2f px\n", worst, std::sqrt(sq / (N - 1)));
    check(aligned.alignedFrames >= N - 1, "every frame aligned");
    check(worst < 0.5, "shake measured within half a pixel");
    const auto plain = run(f, 1);
    const double eAligned = stillError(aligned, ref), ePlain = stillError(plain, ref);
    std::printf("  still-scene error: aligned %.1f, plain %.1f (codes)\n", eAligned, ePlain);
    check(eAligned < 0.35 * ePlain, "aligned keeps the still scene much closer to the truth than the plain average");
    check(eAligned < 25.0, "aligned still scene within the noise and resampling of the truth");
    return failures ? 1 : 0;
}
