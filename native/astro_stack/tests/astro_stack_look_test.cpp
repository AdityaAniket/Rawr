#include <array>
// Astro look, second version (Dec 9): no mask edges. A sky with an orange light-pollution dome rising towards the
// horizon, two lit clouds, stars, dark green grass about as bright as the sky, and a bright warm wall. The stacker's
// sky mask is forced to "all sky" (forceMask 1): the worst mask possible, which the first version would have followed
// into the grass, the wall and the clouds. Checks the JPEG's CFA (Result::lookCfa): the clear sky flat, neutral after
// white balance and at the asked level; clouds, wall and grass colour left alone; stars keep their light; the
// correction has no edges; no look when the sky didn't move.
#include <cmath>
#include <cstdio>
#include <random>
#include <cstdlib>
#include <vector>

#include "rawr/astro_stack/AstroStack.h"
#include "Look.h"

using namespace rawr::astro_stack;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

constexpr std::uint32_t W = 1024, H = 768, N = 6, kGroundY = 600;
constexpr float kBlack = 64, kNoise = 3.0f;
double kRotDegPerFrame = 0.08;
constexpr double kPx = 300, kPy = -2000;
// RGGB at 2x2 positions 0..3; white balance gains as Camera2 gives them (G = 1).
constexpr float kWb[4] = {2.0f, 1.0f, 1.0f, 1.7f};
// Clouds: centre, radii (CFA px).
struct Cloud {
    double cx, cy, rx, ry;
};
constexpr Cloud kClouds[2] = {{300, 200, 110, 55}, {760, 330, 140, 60}};
// Wall: lit, warm.
constexpr std::uint32_t kWallX0 = 700, kWallX1 = 900, kWallY0 = 640, kWallY1 = 720;

double skyBg(double x, double y, int p) {
    const double t = y / kGroundY, s = x / W;
    const double neutral = 20.0;                                // grey after white balance (airglow)
    const double dome = 60.0 * t * t * (0.6 + 0.8 * s);         // light pollution
    const double colour[4] = {1.2, 1.0, 1.0, 0.35};             // per position, before white balance (orange)
    double v = neutral / kWb[p] + dome * colour[p];
    for (const auto& c : kClouds) {
        const double d = ((x - c.cx) / c.rx) * ((x - c.cx) / c.rx) + ((y - c.cy) / c.ry) * ((y - c.cy) / c.ry);
        if (d < 1.0) {
            // A lit cloud: 2.2x brighter than the sky there, greyish-warm (not the sky's colour).
            const double cl[4] = {0.75, 1.0, 1.0, 0.8};
            const double lit = 80.0 * cl[p] * (1.0 - d * d);
            v += lit;
        }
    }
    return v;
}
double groundValue(double x, double y, int p) {
    if (x >= kWallX0 && x < kWallX1 && y >= kWallY0 && y < kWallY1) {
        const double warm[4] = {0.9, 1.0, 1.0, 0.45};
        return 420.0 * warm[p];
    }
    // Dark green grass, about as bright as the sky above the horizon in green.
    const double grass[4] = {0.35, 1.0, 1.0, 0.3};
    return (55.0 + 10.0 * std::sin(x * 0.13) * std::cos(y * 0.11)) * grass[p];
}
struct StarT {
    double x, y, amp;
};

std::vector<std::uint16_t> makeFrame(std::uint32_t i, const std::vector<StarT>& stars, std::mt19937& rng) {
    std::normal_distribution<float> nd(0.0f, kNoise);
    std::vector<float> img(std::size_t(W) * H);
    for (std::uint32_t y = 0; y < H; ++y)
        for (std::uint32_t x = 0; x < W; ++x) {
            const int p = int((y & 1) * 2 + (x & 1));
            img[std::size_t(y) * W + x] = float(y >= kGroundY ? groundValue(x, y, p) : skyBg(x, y, p));
        }
    const double th = (double(i) - double(N / 2)) * kRotDegPerFrame * 3.14159265358979323846 / 180.0;
    const double c = std::cos(th), s = std::sin(th);
    for (const auto& st : stars) {
        const double x = kPx + c * (st.x - kPx) - s * (st.y - kPy), y = kPy + s * (st.x - kPx) + c * (st.y - kPy);
        for (int dy = -4; dy <= 4; ++dy)
            for (int dx = -4; dx <= 4; ++dx) {
                const int xx = int(std::floor(x)) + dx, yy = int(std::floor(y)) + dy;
                if (xx < 0 || yy < 0 || xx >= int(W) || yy >= int(kGroundY)) continue;
                const double r2 = (xx - x) * (xx - x) + (yy - y) * (yy - y);
                img[std::size_t(yy) * W + std::size_t(xx)] += float(st.amp * std::exp(-r2 / (2 * 1.4 * 1.4)));
            }
    }
    std::vector<std::uint16_t> out(img.size());
    for (std::size_t p = 0; p < img.size(); ++p)
        out[p] = std::uint16_t(std::clamp<long>(std::lround(img[p] + kBlack + nd(rng)), 0, 1023));
    return out;
}

// Median of one 2x2 position over a box (above black).
double boxMedian(const std::vector<std::uint16_t>& cfa, std::uint32_t x0, std::uint32_t y0, std::uint32_t size, int p) {
    std::vector<float> v;
    for (std::uint32_t y = y0 + std::uint32_t(p >> 1); y < y0 + size; y += 2)
        for (std::uint32_t x = x0 + std::uint32_t(p & 1); x < x0 + size; x += 2)
            v.push_back(float(cfa[std::size_t(y) * W + x]) - kBlack);
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}
bool inCloud(double x, double y, double grow) {
    for (const auto& c : kClouds) {
        const double d = ((x - c.cx) / (c.rx + grow)) * ((x - c.cx) / (c.rx + grow)) +
                         ((y - c.cy) / (c.ry + grow)) * ((y - c.cy) / (c.ry + grow));
        if (d < 1.0) return true;
    }
    return false;
}
}  // namespace

int main() {
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> ux(10, W - 10), uy(10, kGroundY - 30), ua(80, 500);
    std::vector<StarT> stars(300);
    for (auto& s : stars) s = {ux(rng), uy(rng), ua(rng)};
    std::vector<std::vector<std::uint16_t>> frames;
    for (std::uint32_t i = 0; i < N; ++i) frames.push_back(makeFrame(i, stars, rng));
    auto read = [&](std::uint32_t i, std::uint32_t y0, std::uint32_t rows, std::uint16_t* dst) {
        std::copy(frames[i].begin() + std::ptrdiff_t(y0) * W, frames[i].begin() + std::ptrdiff_t(y0 + rows) * W, dst);
    };
    auto log = [](const std::string& s) {
        if (s.rfind("ASTRO_LOOK", 0) == 0) std::printf("  %s\n", s.c_str());
    };

    Config cfg;
    cfg.width = W;
    cfg.height = H;
    for (auto& b : cfg.black) b = kBlack;
    cfg.white = 1023;
    cfg.reference = N / 2;
    cfg.look = true;
    cfg.lookMode = 2;  // the regional version first (experimental, adb); the global default is checked below
    cfg.lookSkyLevel = 0.5f;
    // The stacker's own sky mask (it only offers fit candidates; the look no longer follows its shape).
    if (std::getenv("LOOK_FORCE_MASK")) cfg.forceMask = 1;
    for (int p = 0; p < 4; ++p) cfg.wbGains[p] = kWb[p];
    const auto res = stack(cfg, N, read, log);
    check(!res.lookCfa.empty() && res.lookDegree >= 2, "look applied with a degree 2+ background");
    if (res.lookCfa.empty()) return 1;

    // Clear sky (away from the clouds and the last 100 rows above the horizon).
    constexpr std::uint32_t B = 32;
    double gMin = 1e9, gMax = -1e9, gSum = 0, rSum = 0, bSum = 0, g0Sum = 0;
    int n = 0;
    for (std::uint32_t y0 = 16; y0 + B < kGroundY - 100; y0 += B)
        for (std::uint32_t x0 = 16; x0 + B < W - 16; x0 += B) {
            if (inCloud(x0 + B / 2, y0 + B / 2, 90)) continue;
            const double g = 0.5 * (boxMedian(res.lookCfa, x0, y0, B, 1) + boxMedian(res.lookCfa, x0, y0, B, 2));
            gMin = std::min(gMin, g);
            gMax = std::max(gMax, g);
            gSum += g;
            rSum += boxMedian(res.lookCfa, x0, y0, B, 0);
            bSum += boxMedian(res.lookCfa, x0, y0, B, 3);
            g0Sum += 0.5 * (boxMedian(res.cfa, x0, y0, B, 1) + boxMedian(res.cfa, x0, y0, B, 2));
            ++n;
        }
    const double g = gSum / n, r = rSum / n * kWb[0], b = bSum / n * kWb[3], g0 = g0Sum / n;
    std::printf("  clear sky after: green %.1f (before %.1f), spread %.1f..%.1f; white balanced R %.1f G %.1f B %.1f\n",
                g, g0, gMin, gMax, r, g, b);
    check((gMax - gMin) / g < 0.25, "clear sky flat (light pollution removed)");
    check(std::fabs(r / g - 1) < 0.12 && std::fabs(b / g - 1) < 0.12, "clear sky neutral after white balance");
    check(std::fabs(g / (0.5 * g0) - 1) < 0.25, "clear sky at about half its former level");

    // Clouds: their centres keep their light.
    double worstCloud = 0;
    for (const auto& c : kClouds) {
        const auto x0 = std::uint32_t(c.cx - 16), y0 = std::uint32_t(c.cy - 16);
        const double before = 0.5 * (boxMedian(res.cfa, x0, y0, 32, 1) + boxMedian(res.cfa, x0, y0, 32, 2));
        const double after = 0.5 * (boxMedian(res.lookCfa, x0, y0, 32, 1) + boxMedian(res.lookCfa, x0, y0, 32, 2));
        worstCloud = std::max(worstCloud, std::fabs(after - before) / before);
    }
    std::printf("  cloud centres changed by at most %.1f%%\n", 100 * worstCloud);
    check(worstCloud < 0.15, "lit clouds keep their light");

    // Wall: untouched.
    double wd = 0, wl = 0;
    for (std::uint32_t y = kWallY0 + 8; y < kWallY1 - 8; ++y)
        for (std::uint32_t x = kWallX0 + 8; x < kWallX1 - 8; ++x) {
            wd += std::fabs(double(res.lookCfa[std::size_t(y) * W + x]) - double(res.cfa[std::size_t(y) * W + x]));
            wl += double(res.cfa[std::size_t(y) * W + x]) - kBlack;
        }
    std::printf("  wall change %.2f%%\n", 100 * wd / wl);
    check(wd / wl < 0.01, "lit wall untouched");

    // Grass: keeps its colour (green over red, white balanced).
    const std::uint32_t gx = 200, gy = 680;
    const double r0g = boxMedian(res.cfa, gx, gy, 64, 0) / (0.5 * (boxMedian(res.cfa, gx, gy, 64, 1) + boxMedian(res.cfa, gx, gy, 64, 2)));
    const double r1g = boxMedian(res.lookCfa, gx, gy, 64, 0) /
                       std::max(1e-3, 0.5 * (boxMedian(res.lookCfa, gx, gy, 64, 1) + boxMedian(res.lookCfa, gx, gy, 64, 2)));
    std::printf("  grass red/green before %.3f after %.3f\n", r0g, r1g);
    check(std::fabs(r1g / r0g - 1) < 0.15, "grass keeps its colour");

    // Stars in clear sky: their light above the local background is kept.
    double ratio = 0;
    int sn = 0;
    for (const auto& st : stars) {
        if (st.amp < 200 || st.y > kGroundY - 120 || st.x < 40 || st.x > W - 40 || st.y < 40 || inCloud(st.x, st.y, 90))
            continue;
        const int x = int(std::lround(st.x)), y = int(std::lround(st.y));
        double a = 0, l = 0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const std::size_t q = std::size_t(y + dy) * W + std::size_t(x + dx);
                const int p = int(((y + dy) & 1) * 2 + ((x + dx) & 1));
                const auto bx = std::uint32_t(x - 16) & ~1u, by = std::uint32_t(y - 16) & ~1u;
                a += double(res.cfa[q]) - kBlack - boxMedian(res.cfa, bx, by, 32, p);
                l += double(res.lookCfa[q]) - kBlack - boxMedian(res.lookCfa, bx, by, 32, p);
            }
        ratio += l / a;
        ++sn;
    }
    ratio /= sn;
    std::printf("  star light kept: %.3f over %d stars\n", ratio, sn);
    check(std::fabs(ratio - 1) < 0.06, "stars keep their light");

    // No edges: the correction (green, 16 px blocks) changes smoothly between neighbouring blocks.
    {
        const std::uint32_t S = 16, bw = W / S, bh = kGroundY / S;
        std::vector<double> corr(std::size_t(bw) * bh);
        double cmax = 1e-9;
        for (std::uint32_t by = 0; by < bh; ++by)
            for (std::uint32_t bx = 0; bx < bw; ++bx) {
                const double c0 = boxMedian(res.cfa, bx * S, by * S, S, 1) - boxMedian(res.lookCfa, bx * S, by * S, S, 1);
                corr[std::size_t(by) * bw + bx] = c0;
                cmax = std::max(cmax, std::fabs(c0));
            }
        // Over the open sky only (away from the clouds and the horizon, where the picture has real edges and the
        // correction may change with them): no blobs, no box-sized steps.
        auto open = [&](std::uint32_t bx, std::uint32_t by) {
            const double x = (bx + 0.5) * S, y = (by + 0.5) * S;
            return !inCloud(x, y, 60) && y < kGroundY - 48;
        };
        double jump = 0;
        for (std::uint32_t by = 0; by < bh; ++by)
            for (std::uint32_t bx = 0; bx + 1 < bw; ++bx)
                if (open(bx, by) && open(bx + 1, by))
                    jump = std::max(jump, std::fabs(corr[std::size_t(by) * bw + bx + 1] - corr[std::size_t(by) * bw + bx]));
        for (std::uint32_t by = 0; by + 1 < bh; ++by)
            for (std::uint32_t bx = 0; bx < bw; ++bx)
                if (open(bx, by) && open(bx, by + 1))
                    jump = std::max(jump, std::fabs(corr[std::size_t(by + 1) * bw + bx] - corr[std::size_t(by) * bw + bx]));
        std::printf("  correction: max %.1f, largest step between 16 px blocks %.1f (%.0f%%)\n", cmax, jump, 100 * jump / cmax);
        check(jump < 0.25 * cmax, "no blobs or steps in the open sky");
    }

    // The default look (global darkening, Dec 9): the darkest sky down to half, its hue kept, everything else only
    // shifted by the same small offset; it can't make shapes.
    {
        cfg.lookMode = 1;
        cfg.lookSkyColor = 1.0f;  // the Dec 9 behaviour: hue kept, half the level
        const auto gl = stack(cfg, N, read, log);
        check(!gl.lookCfa.empty(), "global look applied");
        if (!gl.lookCfa.empty()) {
            // The top of the sky (the darkest, little light pollution), away from the clouds.
            double g0 = 0, g1 = 0, r0 = 0, r1 = 0;
            int m = 0;
            for (std::uint32_t x0 = 16; x0 + 32 < W - 16; x0 += 32) {
                if (inCloud(x0 + 16, 32, 90)) continue;
                g0 += boxMedian(gl.cfa, x0, 16, 32, 1);
                g1 += boxMedian(gl.lookCfa, x0, 16, 32, 1);
                r0 += boxMedian(gl.cfa, x0, 16, 32, 0);
                r1 += boxMedian(gl.lookCfa, x0, 16, 32, 0);
                ++m;
            }
            std::printf("  global: top sky green %.1f -> %.1f, red/green %.3f -> %.3f\n", g0 / m, g1 / m, r0 / g0, r1 / g1);
            check(g1 / g0 > 0.4 && g1 / g0 < 0.65, "global: the darkest sky at about half");
            check(std::fabs((r1 / g1) / (r0 / g0) - 1) < 0.12, "global: the sky keeps its hue");
            double wd = 0, wl = 0;
            for (std::uint32_t y = kWallY0 + 8; y < kWallY1 - 8; ++y)
                for (std::uint32_t x = kWallX0 + 8; x < kWallX1 - 8; ++x) {
                    wd += std::fabs(double(gl.lookCfa[std::size_t(y) * W + x]) - double(gl.cfa[std::size_t(y) * W + x]));
                    wl += double(gl.cfa[std::size_t(y) * W + x]) - kBlack;
                }
            std::printf("  global: wall change %.1f%%\n", 100 * wd / wl);
            check(wd / wl < 0.05, "global: the lit wall barely changes");
        }
        // Dec 10 defaults: down to 10%, 30% of the sky's own colour kept (the colour is checked directly below).
        cfg.lookSkyLevel = 0.1f;
        cfg.lookSkyColor = 0.3f;
        const auto d10 = stack(cfg, N, read, log);
        check(!d10.lookCfa.empty(), "Dec 10 look applied");
        if (!d10.lookCfa.empty()) {
            double g0 = 0, g1 = 0;
            for (std::uint32_t y0 = 16; y0 + 32 < kGroundY - 100; y0 += 32)
                for (std::uint32_t x0 = 16; x0 + 32 < W - 16; x0 += 32)
                    if (!inCloud(x0 + 16, y0 + 16, 90)) {
                        g0 += boxMedian(d10.cfa, x0, y0, 32, 1);
                        g1 += boxMedian(d10.lookCfa, x0, y0, 32, 1);
                    }
            std::printf("  Dec 10: clear sky green %.0f -> %.0f at 10%%\n", g0, g1);
            check(g1 / g0 < 0.5, "Dec 10: the sky much darker");
        }
    }

    // Sky colour (Dec 10), on skyDarken directly: a blue sky (16-bit codes, as on the phone) keeps `color` of its own
    // colour and the rest goes neutral after white balance; stars keep their light above it.
    {
        constexpr std::uint32_t w = 256, h = 256;
        const float blk[4] = {4096, 4096, 4096, 4096};
        const float wbp[4] = {2.0f, 1.0f, 1.0f, 1.7f};       // R, G, G, B positions (RGGB)
        const double skyWb[4] = {300, 400, 400, 640};         // white balanced: blue sky (B/G 1.6, R/G 0.75)
        std::vector<std::uint16_t> cfa(std::size_t(w) * h);
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                const int p = int((y & 1) * 2 + (x & 1));
                cfa[std::size_t(y) * w + x] = std::uint16_t(blk[p] + skyWb[p] / wbp[p]);
            }
        const std::uint32_t sx = 100, sy = 100;  // one star (plane coords 50, 50): +2000 white balanced on all colours
        for (int p = 0; p < 4; ++p) cfa[std::size_t(sy + (p >> 1)) * w + sx + (p & 1)] += std::uint16_t(2000 / wbp[p]);
        std::vector<float> mask(std::size_t(w / 2) * (h / 2), 1.0f);
        std::vector<std::pair<float, float>> starsPl;
        for (std::uint32_t y = 4; y < h / 2; y += 8)
            for (std::uint32_t x = 4; x < w / 2; x += 8) starsPl.emplace_back(float(x), float(y));
        auto run = [&](float color, double out[4], double& star) {
            auto c = cfa;
            rawr::astro_stack::detail::skyDarken(c, w, h, blk, mask, 0.5f, starsPl, wbp, color);
            for (int p = 0; p < 4; ++p) out[p] = (double(c[std::size_t(20 + (p >> 1)) * w + 20 + (p & 1)]) - blk[p]) * wbp[p];
            star = (double(c[std::size_t(sy) * w + sx + 1]) - double(c[std::size_t(20) * w + 21])) * wbp[1];
        };
        double kept[4], c30[4], neu[4], sK, s30, sN;
        run(1.0f, kept, sK);
        run(0.3f, c30, s30);
        run(0.0f, neu, sN);
        auto bg = [](const double v[4]) { return v[3] / v[1]; };
        std::printf("  sky colour: B/G hue kept %.2f, colour 0.3 %.2f, neutral %.2f; star above sky %.0f %.0f %.0f\n",
                    bg(kept), bg(c30), bg(neu), sK, s30, sN);
        check(std::fabs(bg(kept) - 1.6) < 0.05, "sky colour 1: hue kept");
        check(std::fabs(bg(neu) - 1.0) < 0.05, "sky colour 0: neutral");
        check(std::fabs(bg(c30) - (1.0 + 0.3 * 0.6)) < 0.08, "sky colour 0.3: 30% of the blue kept");
        check(std::fabs(sK - 2000) < 40 && std::fabs(s30 - 2000) < 40, "the star keeps its light");
    }

    // Rawr 17U fork (Dec 27): the even night. A sky 3 times brighter at one end, darker towards the corners, over warm lit
    // sand: the sky at one level and colour everywhere, the sand in its own colour, a star over the sky, a cloud not green.
    {
        constexpr std::uint32_t w = 1024, h = 768, sandY = 640;
        const float blk[4] = {4096, 4096, 4096, 4096};
        const float wbp[4] = {1.62f, 1.0f, 1.0f, 2.2f};
        std::vector<float> fall(17 * 13);
        for (int j = 0; j < 13; ++j)
            for (int i = 0; i < 17; ++i) {
                const double x = i / 8.0 - 1.0, y = j / 6.0 - 1.0;
                fall[std::size_t(j * 17 + i)] = float(1.0 / (1.0 + 0.7 * (x * x + y * y)));
            }
        rawr::astro_stack::detail::GainGrid none, lens;
        lens.cols = 17, lens.rows = 13, lens.width = w, lens.height = h;
        for (auto& g : lens.g) g = &fall;
        const double skyWb[4] = {0.64, 1.0, 1.0, 1.6}, sandWb[4] = {1.3, 1.0, 1.0, 0.6};
        std::vector<std::uint16_t> cfa(std::size_t(w) * h);
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                const int p = int((y & 1) * 2 + (x & 1));
                const double sky = 1500.0 * std::exp(1.1 * y / sandY) * lens.at(p, x, y) * skyWb[p];
                const bool cloud = x >= 640 && x < 800 && y >= 200 && y < 300;
                const double v = y >= sandY ? 20000.0 * sandWb[p] : cloud ? 2.5 * sky : sky;
                cfa[std::size_t(y) * w + x] = std::uint16_t(blk[p] + v / wbp[p]);
            }
        for (int p = 0; p < 4; ++p) cfa[std::size_t(100 + (p >> 1)) * w + 300 + (p & 1)] += 6000;
        std::vector<float> mask(std::size_t(w / 2) * (h / 2), 0.0f);
        for (std::size_t q = 0; q < std::size_t(w / 2) * (sandY / 2); ++q) mask[q] = 1.0f;
        auto out = cfa;
        const auto rep = rawr::astro_stack::detail::skyDarken(out, w, h, blk, mask, 0.1f, {}, wbp, 0.3f, none, lens, 1000.0f);
        check(rep.applied && rep.flattened, "even night: made");
        auto at = [&](std::uint32_t x, std::uint32_t y, int p) {
            return (double(out[std::size_t(y + std::uint32_t(p >> 1)) * w + x + std::uint32_t(p & 1)]) - blk[p]) * wbp[p];
        };
        double least[4] = {1e9, 1e9, 1e9, 1e9}, most[4] = {0, 0, 0, 0};
        for (std::uint32_t y = 20; y < sandY - 80; y += 20)
            for (std::uint32_t x = 20; x < 560; x += 20)
                for (int p = 0; p < 4; ++p) {
                    if (y == 100 && x == 300) continue;
                    least[p] = std::min(least[p], at(x, y, p)), most[p] = std::max(most[p], at(x, y, p));
                }
        std::printf("  even night: green %.0f..%.0f red %.0f..%.0f blue %.0f..%.0f, star %.0f, sand R/G %.2f, cloud R/G %.2f\n",
                    least[1], most[1], least[0], most[0], least[3], most[3], at(300, 100, 1), at(500, 720, 0) / at(500, 720, 1),
                    at(720, 250, 0) / at(720, 250, 1));
        for (int p = 0; p < 4; ++p) check(most[p] < 1.12 * least[p], "even night: one level all over the sky");
        check(most[1] < 1150 && least[1] > 700, "even night: at the level asked for");
        check(at(300, 100, 1) > 5 * most[1], "even night: the star stands out");
        check(std::fabs(at(500, 720, 0) / at(500, 720, 1) - 1.3) < 0.05, "even night: the sand keeps its colour");
        check(at(500, 720, 1) > 12000, "even night: the lit sand keeps its light");
        check(std::fabs(at(720, 250, 0) / at(720, 250, 1) - 0.68) < 0.1, "even night: the cloud keeps its colour");
        check(at(720, 250, 1) > 1.5 * most[1], "even night: the cloud is seen");
    }

    // No sky motion: no look.
    kRotDegPerFrame = 0.0;
    frames.clear();
    for (std::uint32_t i = 0; i < N; ++i) frames.push_back(makeFrame(i, stars, rng));
    const auto still = stack(cfg, N, read, log);
    check(still.lookCfa.empty(), "no sky motion: no look");
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures ? 1 : 0;
}
