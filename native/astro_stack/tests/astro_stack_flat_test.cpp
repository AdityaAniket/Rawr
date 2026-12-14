// Flat field (Dec 10): synthetic RAW frames of an evenly lit cloth through a vignetting lens (corners at about 22% of
// the centre, as measured on the X14U 1x at f/1.67, a little colour shading, cloth texture and noise). Checks the
// fit recovers the falloff, the checks pass it, and reject a fold, side light, too dark and clipped frames; the
// Camera2 map is >= 1 with the channels in the right places; serialization round-trips; and the look, given the flat,
// takes a vignetted sky down evenly.
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "Look.h"
#include "rawr/astro_stack/Flat.h"

using namespace rawr::astro_stack;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}
constexpr std::uint32_t W = 1024, H = 768;
constexpr float kBlack = 1024, kWhite = 16383;
// True relative light: radial falloff (cos^4-like), blue falls a bit faster (colour shading). Position p on BGGR:
// 0 B, 1 G, 2 G, 3 R.
double vignette(int p, double x, double y) {
    const double u = (x + 0.5) / W * 2 - 1, v = (y + 0.5) / H * 2 - 1;
    const double r2 = (u * u * W * W + v * v * H * H) / (double(W) * W + double(H) * H);
    const double k = p == 0 ? 1.65 : 1.5;
    return 1.0 / std::pow(1.0 + k * r2, 2.0) * (1 + 0.0 * r2);
}

struct Scene {
    double level = 0.45;    // centre level, share of the range
    double fold = 0;        // a dark crease (share of light lost) along a diagonal
    double side = 0;        // light from the right: + side * u
};

std::vector<std::uint16_t> frame(const Scene& s, std::mt19937& rng) {
    std::normal_distribution<double> n(0, 1);
    std::vector<std::uint16_t> raw(std::size_t(W) * H);
    for (std::uint32_t y = 0; y < H; ++y)
        for (std::uint32_t x = 0; x < W; ++x) {
            const int p = int((y & 1) * 2 + (x & 1));
            const double u = (x + 0.5) / W * 2 - 1, v = (y + 0.5) / H * 2 - 1;
            const double weave = 1 + 0.03 * std::sin(x * 0.9) * std::sin(y * 1.1);  // cloth texture, fine
            double light = vignette(p, x, y) * weave * (1 + s.side * u);
            if (s.fold > 0 && std::fabs(u - v) < 0.06) light *= 1 - s.fold;
            const double colour = p == 3 ? 0.8 : p == 0 ? 0.9 : 1.0;
            const double mean = s.level * (kWhite - kBlack) * light * colour;
            const double v0 = kBlack + mean + n(rng) * std::sqrt(4.0 + mean * 0.5);
            raw[std::size_t(y) * W + x] = std::uint16_t(std::clamp(v0, 0.0, double(kWhite)));
        }
    return raw;
}

FlatCheck run(const Scene& s, Flat& out) {
    std::mt19937 rng(5);
    FlatAccumulator acc;
    acc.reset(W, H);
    const float black[4] = {kBlack, kBlack, kBlack, kBlack};
    for (int i = 0; i < 8; ++i) {
        const auto f = frame(s, rng);
        acc.add(f.data(), black, kWhite);
    }
    return fitFlat(acc, black, out);
}
void show(const char* name, const FlatCheck& c) {
    std::printf("  %s: ok=%d reason=%s level=%.2f clipped=%.4f rough=%.4f tilt=%.3f offCentre=%.2f corner=%.2f\n", name,
                c.ok ? 1 : 0, c.reason.c_str(), c.level, c.clipped, c.roughness, c.tilt, c.offCentre, c.corner);
}
}  // namespace

int main() {
    Flat good;
    const auto c = run(Scene{}, good);
    show("even cloth", c);
    check(c.ok, "an even cloth passes");
    // The falloff recovered: relative light vs the truth at a few points (green and blue).
    double worst = 0;
    for (int p : {0, 1}) {
        const double c0 = vignette(p, W / 2.0, H / 2.0);
        for (auto [x, y] : std::array<std::pair<double, double>, 5>{{{0, 0}, {W - 1.0, H - 1.0}, {W / 2.0, 0}, {0, H / 2.0}, {W * 0.75, H * 0.3}}}) {
            const double truth = vignette(p, x, y) / c0, got = good.relative(p, x, y) / good.relative(p, W / 2.0, H / 2.0);
            worst = std::max(worst, std::fabs(got / truth - 1));
        }
    }
    std::printf("  falloff error worst %.1f%% (corner truth %.2f)\n", 100 * worst, vignette(1, 0, 0) / vignette(1, W / 2.0, H / 2.0));
    check(worst < 0.04, "the falloff recovered within 4%");

    Flat f;
    Scene fold;
    fold.fold = 0.25;
    show("fold", run(fold, f));
    check(!run(fold, f).ok, "a fold is rejected");
    Scene side;
    side.side = 0.3;
    show("side light", run(side, f));
    check(!run(side, f).ok, "side light is rejected");
    Scene dim;  // Dec 10: a T-shirt at the viewfinder's exposure reads a few % of white
    dim.level = 0.04;
    Flat dimFlat;
    const auto dc = run(dim, dimFlat);
    show("dim (4%)", dc);
    double dimWorst = 0;
    for (auto [x, y] : std::array<std::pair<double, double>, 3>{{{0, 0}, {W - 1.0, H - 1.0}, {W / 2.0, 0}}}) {
        const double truth = vignette(1, x, y) / vignette(1, W / 2.0, H / 2.0);
        dimWorst = std::max(dimWorst, std::fabs(dimFlat.relative(1, x, y) / dimFlat.relative(1, W / 2.0, H / 2.0) / truth - 1));
    }
    std::printf("  dim falloff error worst %.1f%%\n", 100 * dimWorst);
    check(dc.ok && dimWorst < 0.05, "a dim (4%) cloth passes and recovers the falloff within 5%");
    Scene dark;
    dark.level = 0.01;
    check(!run(dark, f).ok, "too dark is rejected");
    Scene bright;
    bright.level = 1.3;
    check(!run(bright, f).ok, "clipped is rejected");

    // Camera2 map: BGGR (code 3): R is position 3, B position 0.
    std::vector<float> cam;
    std::array<std::vector<float>, 4> byPhase;
    flatShadingMap(good, 3, 17, 13, cam, byPhase);
    float mn = 1e9f, mx = 0;
    for (float g : cam) {
        mn = std::min(mn, g);
        mx = std::max(mx, g);
    }
    std::printf("  map gains %.3f..%.2f; corner B %.2f (pos 0 %.2f) R %.2f (pos 3 %.2f)\n", mn, mx, cam[3], byPhase[0][0],
                cam[0], byPhase[3][0]);
    check(mn >= 1.0f && mx > 3.0f && mx < 8.0f, "map gains >= 1, corners about 3-8x (the synthetic lens: 16% light in the corners)");
    check(cam[3] == byPhase[0][0] && cam[0] == byPhase[3][0], "Camera2 channels: R from position 3, B from 0 on BGGR");

    const auto bytes = serializeFlat(good);
    Flat back;
    check(deserializeFlat(bytes.data(), bytes.size(), back) &&
              std::fabs(back.relative(1, 10, 10) - good.relative(1, 10, 10)) < 1e-12,
          "serialize round trip");

    // The look with the flat: a vignetted, star-free sky (the stack mask all sky) comes out even after the gains.
    {
        std::vector<std::uint16_t> sky(std::size_t(W) * H);
        const float blk[4] = {4096, 4096, 4096, 4096};
        for (std::uint32_t y = 0; y < H; ++y)
            for (std::uint32_t x = 0; x < W; ++x) {
                const int p = int((y & 1) * 2 + (x & 1));
                sky[std::size_t(y) * W + x] = std::uint16_t(4096 + 2000 * vignette(p, x, y) / vignette(p, W / 2.0, H / 2.0));
            }
        std::vector<float> mask(std::size_t(W / 2) * (H / 2), 1.0f);
        std::vector<std::pair<float, float>> stars;
        for (std::uint32_t y = 4; y < H / 2; y += 16)
            for (std::uint32_t x = 4; x < W / 2; x += 16) stars.emplace_back(float(x), float(y));
        std::vector<float> c2;
        std::array<std::vector<float>, 4> g;
        flatShadingMap(good, 3, 33, 25, c2, g);
        detail::GainGrid grid;
        grid.cols = 33;
        grid.rows = 25;
        grid.width = W;
        grid.height = H;
        for (int p = 0; p < 4; ++p) grid.g[p] = &g[std::size_t(p)];
        const float wb[4] = {1.8f, 1, 1, 2.1f};
        auto shown = [&](const std::vector<std::uint16_t>& c, std::uint32_t x, std::uint32_t y) {
            return (double(c[std::size_t(y) * W + x]) - 4096) * grid.at(int((y & 1) * 2 + (x & 1)), x, y);
        };
        auto look = sky;
        detail::skyDarken(look, W, H, blk, mask, 0.1f, stars, wb, 0.3f, grid);
        const double centre = shown(look, W / 2 + 1, H / 2), corner = shown(look, 5, 4), before = shown(sky, W / 2 + 1, H / 2);
        std::printf("  look with the flat (green, as rendered): centre %.0f -> %.0f, corner %.0f\n", before, centre, corner);
        check(std::fabs(corner / centre - 1) < 0.15, "with the flat the darkened sky is even to the corners");
        check(centre / before < 0.2, "and down to about 10%");
    }
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures ? 1 : 0;
}
