#pragma once
// Astro look for the JPEG (Dec 9, second version): light pollution removed and a darker neutral sky, on a copy of the
// stacked CFA; the DNG keeps the linear stack.
//
// The first version (Dec 7) applied the correction through the stacker's sky mask. That mask only chooses between two
// stacks that agree in smooth areas, so its shape is blobby, and a strong change through it cut blobs into the sky,
// grass and water (user tests Dec 8-9). This version needs no mask to decide where it applies:
//  1. Each colour plane is cut into boxes; each box's background is a star-rejected median (Siril's sample rejection).
//  2. A low-order polynomial surface per colour is fitted to the boxes that look like sky (the stack mask only offers
//     candidates; a robust refit drops clouds, ground and lamps that don't follow the surface).
//  3. Every box gets a weight from how well it matches the fitted sky, in brightness and in colour (white-balanced
//     ratios): sky that follows the surface gets the full correction; clouds, ground and lit areas get little or none.
//     The weights are smoothed over a wide area, so the correction has no edges.
//  4. Anything clearly brighter than the sky at a finer scale (lamps, lit walls, lit cloud edges) is protected;
//     stars are too small to count at that scale, so they lose the background under them like the sky around them.
// The sky gets v - w * (background - pedestal), the pedestal the same grey in every colour after white balance.
// Credit: Siril's background extraction (sample boxes, a polynomial surface), GPL-3.0.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "Geometry.h"

namespace rawr::astro_stack::detail {

inline int polyTerms(int degree) { return (degree + 1) * (degree + 2) / 2; }
inline void polyRow(double u, double v, int degree, double* row) {
    int k = 0;
    for (int d = 0; d <= degree; ++d)
        for (int j = 0; j <= d; ++j) row[k++] = std::pow(u, d - j) * std::pow(v, j);
}

inline bool fitPoly(const std::vector<double>& us, const std::vector<double>& vs, const std::vector<double>& val,
                    const std::vector<std::uint8_t>& use, int degree, std::vector<double>& coef) {
    const int n = polyTerms(degree);
    std::vector<double> AtA(std::size_t(n * n), 0.0), Atb(std::size_t(n), 0.0);
    double row[15];
    std::size_t used = 0;
    for (std::size_t k = 0; k < val.size(); ++k) {
        if (!use[k]) continue;
        polyRow(us[k], vs[k], degree, row);
        // Relative error (weight 1 / value^2): the dim top of the sky counts as much as the bright horizon.
        const double wk = 1.0 / std::max(val[k] * val[k], 1e-2);
        for (int i = 0; i < n; ++i) {
            Atb[std::size_t(i)] += wk * row[i] * val[k];
            for (int j = 0; j < n; ++j) AtA[std::size_t(i * n + j)] += wk * row[i] * row[j];
        }
        ++used;
    }
    if (used < std::size_t(n) * 3) return false;
    double tr = 0;
    for (int i = 0; i < n; ++i) tr += AtA[std::size_t(i * n + i)];
    for (int i = 0; i < n; ++i) AtA[std::size_t(i * n + i)] += 1e-12 * tr;
    return solveLinear(AtA, Atb, n, coef);
}

inline double evalPoly(const std::vector<double>& coef, int degree, double u, double v) {
    double row[15];
    polyRow(u, v, degree, row);
    double s = 0;
    for (int i = 0; i < polyTerms(degree); ++i) s += coef[std::size_t(i)] * row[i];
    return s;
}

// Star-rejected median of a sample set (iterative clip of bright outliers).
inline float robustMedian(std::vector<float>& v) {
    if (v.empty()) return 0;
    for (int pass = 0; pass < 3; ++pass) {
        auto mid = v.begin() + std::ptrdiff_t(v.size() / 2);
        std::nth_element(v.begin(), mid, v.end());
        const float med = *mid;
        std::vector<float> dev(v.size());
        for (std::size_t i = 0; i < v.size(); ++i) dev[i] = std::fabs(v[i] - med);
        auto dm = dev.begin() + std::ptrdiff_t(dev.size() / 2);
        std::nth_element(dev.begin(), dm, dev.end());
        const float sigma = std::max(1.4826f * *dm, 1e-3f);
        std::vector<float> kept;
        kept.reserve(v.size());
        for (float x : v)
            if (x - med < 2.5f * sigma && med - x < 4.0f * sigma) kept.push_back(x);
        if (kept.size() < v.size() / 4 || kept.size() == v.size()) break;
        v.swap(kept);
    }
    auto mid = v.begin() + std::ptrdiff_t(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

// Median of each colour position over blocks of `size` plane pixels: out[p][by * bw + bx].
inline void blockMedians(const std::vector<std::uint16_t>& cfa, std::uint32_t W, std::uint32_t H, const float black[4],
                         std::uint32_t size, std::uint32_t& bw, std::uint32_t& bh, std::vector<float> out[4],
                         bool robust) {
    const std::uint32_t W2 = W / 2, H2 = H / 2;
    bw = std::max(1u, W2 / size);
    bh = std::max(1u, H2 / size);
    for (int p = 0; p < 4; ++p) out[p].assign(std::size_t(bw) * bh, 0.0f);
    std::vector<float> vals;
    for (std::uint32_t by = 0; by < bh; ++by)
        for (std::uint32_t bx = 0; bx < bw; ++bx) {
            const std::uint32_t x0 = bx * W2 / bw, x1 = (bx + 1) * W2 / bw, y0 = by * H2 / bh, y1 = (by + 1) * H2 / bh;
            for (int p = 0; p < 4; ++p) {
                const int px = p & 1, py = p >> 1;
                vals.clear();
                for (std::uint32_t y = y0; y < y1; ++y)
                    for (std::uint32_t x = x0; x < x1; ++x)
                        vals.push_back(float(cfa[std::size_t(2 * y + py) * W + 2 * x + px]) - black[p]);
                if (robust) {
                    out[p][std::size_t(by) * bw + bx] = robustMedian(vals);
                } else {
                    auto mid = vals.begin() + std::ptrdiff_t(vals.size() / 2);
                    std::nth_element(vals.begin(), mid, vals.end());
                    out[p][std::size_t(by) * bw + bx] = *mid;
                }
            }
        }
}

// Bilinear lookup in a block grid at plane coordinates (x, y), block centres at (i + 0.5) * size.
inline float gridAt(const std::vector<float>& g, std::uint32_t bw, std::uint32_t bh, double sx, double sy, double x,
                    double y) {
    const double u = std::clamp(x / sx - 0.5, 0.0, double(bw - 1)), v = std::clamp(y / sy - 0.5, 0.0, double(bh - 1));
    const std::uint32_t i = std::min(bw - 1, std::uint32_t(u)), j = std::min(bh - 1, std::uint32_t(v));
    const std::uint32_t i1 = std::min(bw - 1, i + 1), j1 = std::min(bh - 1, j + 1);
    const double fu = u - i, fv = v - j;
    const auto at = [&](std::uint32_t a, std::uint32_t b) { return double(g[std::size_t(b) * bw + a]); };
    return float((at(i, j) * (1 - fu) + at(i1, j) * fu) * (1 - fv) + (at(i, j1) * (1 - fu) + at(i1, j1) * fu) * fv);
}

// Global sky darkening (Dec 9, the default look): one offset per colour over the whole frame, so it can't make shapes.
// Each colour's darkest sky (20th percentile of the sky boxes: boxes the stack mask calls sky with a sky-following star
// in or next to them) is taken down to `level` of itself, keeping the sky's own hue (a blue twilight stays blue; forcing
// it neutral turned the whole picture yellow). Below that level a soft toe instead of a clip, so the darkest ground keeps
// some shadow detail. Stars, clouds and lit things keep their light above it. On the user's Dec 9 stacks: clean on all
// three (dark sky, clouds over the sea, twilight); the regional version (below) left shapes on real skies.
// Lens-shading gains over the frame (corner-aligned grid, per 2x2 position), as the renderer will apply them (Dec 10:
// the Astro flat). Empty = none (gain 1).
struct GainGrid {
    std::uint32_t cols = 0, rows = 0, width = 0, height = 0;
    const std::vector<float>* g[4] = {nullptr, nullptr, nullptr, nullptr};
    bool empty() const { return cols < 2 || rows < 2 || !g[0]; }
    float at(int p, double x, double y) const {
        if (empty()) return 1.0f;
        const double u = std::clamp(x / double(width - 1) * (cols - 1), 0.0, double(cols - 1));
        const double v = std::clamp(y / double(height - 1) * (rows - 1), 0.0, double(rows - 1));
        const std::uint32_t i = std::min(cols - 2, std::uint32_t(u)), j = std::min(rows - 2, std::uint32_t(v));
        const double fu = u - i, fv = v - j;
        const auto& a = *g[p];
        const double top = a[std::size_t(j) * cols + i] * (1 - fu) + a[std::size_t(j) * cols + i + 1] * fu;
        const double bot = a[std::size_t(j + 1) * cols + i] * (1 - fu) + a[std::size_t(j + 1) * cols + i + 1] * fu;
        return float(top * (1 - fv) + bot * fv);
    }
};

struct DarkenReport {
    std::uint32_t boxes = 0;
    float levelGreen = 0;  // the darkest sky's green level before (codes above black)
    bool applied = false;
    bool flattened = false;
};
// Rawr 17U fork (Paulo, Dec 25, full moon): one offset for the whole frame left the middle of the sky a light disc: the
// lens' falloff (0.073 of white in the middle, 0.037 at the top). The sky's light per colour is the lens' known falloff
// times a slope. Fitting the falloff from the photo itself drew a dark disc and a blue ring where a palm tree stood in
// the middle, with no sky there to tell its shape.
// Dec 27 (06:06, the sky getting light over the sea, 3 times brighter there than at the top): the slope became
// a second degree curve of the level's logarithm (light grows by a share per degree towards the horizon). A straight slope
// left that sky up to 55% off: a black hole, red at its rim, over a bright blue band.
struct SkyShape {
    static constexpr int kTerms = 6;
    double coef[4][kTerms] = {};
    static void terms(double u, double v, double* t) {
        t[0] = 1, t[1] = u, t[2] = v, t[3] = u * u, t[4] = u * v, t[5] = v * v;
    }
    double lo[4] = {}, hi[4] = {};  // the slope's levels where there was sky: past them (the ground) the nearest
    bool valid = false;
    double at(int p, double u, double v) const {
        double t[kTerms], y = 0;
        terms(u, v, t);
        for (int i = 0; i < kTerms; ++i) y += coef[p][i] * t[i];
        return std::clamp(std::exp(std::min(y, 20.0)), lo[p], hi[p]);
    }
};
// us, vs: box centres in -1..1; lv: their levels per 2x2 position with the falloff divided out; boxes off the fit
// (clouds, lamps) are dropped.
inline SkyShape fitSkyShape(const std::vector<double>& us, const std::vector<double>& vs, const std::vector<float> lv[4]) {
    SkyShape out;
    const std::size_t n = us.size();
    std::vector<std::uint8_t> ok(n, 1), use;
    for (std::size_t k = 0; k < n; ++k)
        for (int p = 0; p < 4; ++p)
            if (!(lv[p][k] > 1.0f)) ok[k] = 0;
    use = ok;
    for (int pass = 0; pass < 8; ++pass) {
        if (std::count(use.begin(), use.end(), std::uint8_t(1)) < 60) return out;
        for (int p = 0; p < 4; ++p) {
            constexpr int N = SkyShape::kTerms;
            std::vector<double> AtA(N * N, 0.0), Atb(N, 0.0), co;
            double row[N];
            for (std::size_t k = 0; k < n; ++k) {
                if (!use[k]) continue;
                SkyShape::terms(us[k], vs[k], row);
                const double y = std::log(double(lv[p][k]));
                for (int i = 0; i < N; ++i) {
                    Atb[std::size_t(i)] += row[i] * y;
                    for (int j = 0; j < N; ++j) AtA[std::size_t(i * N + j)] += row[i] * row[j];
                }
            }
            if (!solveLinear(AtA, Atb, N, co)) return out;
            out.lo[p] = 1e30, out.hi[p] = 0;
            for (int i = 0; i < N; ++i) out.coef[p][i] = co[std::size_t(i)];
            for (std::size_t k = 0; k < n; ++k)
                if (use[k]) {
                    SkyShape::terms(us[k], vs[k], row);
                    double y = 0;
                    for (int i = 0; i < N; ++i) y += co[std::size_t(i)] * row[i];
                    const double s = std::exp(y);
                    out.lo[p] = std::min(out.lo[p], s), out.hi[p] = std::max(out.hi[p], s);
                }
            out.lo[p] = std::max(out.lo[p], 1e-3), out.hi[p] = std::max(out.hi[p], out.lo[p]);
        }
        std::vector<float> err(n), used;
        for (std::size_t k = 0; k < n; ++k) {
            const double fit = out.at(1, us[k], vs[k]) + out.at(2, us[k], vs[k]);
            err[k] = float(std::fabs((lv[1][k] + lv[2][k]) / std::max(fit, 1e-3) - 1.0));
            if (use[k]) used.push_back(err[k]);
        }
        std::nth_element(used.begin(), used.begin() + std::ptrdiff_t(used.size() / 2), used.end());
        // Wide at first, then closer (Dec 27): cut to 3% at once, the bright end of a sky that rises towards the horizon was
        // left out and the curve never came to follow it.
        constexpr float kWithin[8] = {0.5f, 0.35f, 0.25f, 0.18f, 0.12f, 0.08f, 0.06f, 0.06f};
        const float limit = std::max(4.0f * used[used.size() / 2], kWithin[pass]);
        for (std::size_t k = 0; k < n; ++k) use[k] = ok[k] && err[k] < limit;
    }
    out.valid = true;
    return out;
}
// Rawr 17U fork (Paulo, Dec 27, 23:39, a beach with lamps): the sky's level taken off left what the curve misses (up to a
// tenth of a sky 10 times brighter than the dark one asked for), so the dark sky came out yellow at the top and blue at the
// horizon; and the sky's blue taken off the ground turned the sand yellow and the hut red. Now the sky is divided by its own
// level (the curve, corrected by what each part of the sky really shows), so a miss stays as small as it is, and
// what stands out of it (stars, the moon, a lit cloud) is added back with its own light and colour. The ground goes
// down by one factor for the three colours: it keeps its own.
constexpr double kSkyWithin = 0.25;   // a box is sky when every colour is this near the curve
constexpr double kSkyColours = 0.12;  // and the colours are off it by the same share, within this
constexpr double kStandsOut = 0.12;   // above the sky's level by this share: something in front of it, not the sky
constexpr double kStarLift = 3.5;     // the stars' own light: ASTRO renders 1.3 EV darker, and they are to stand out
inline void evenNight(std::vector<std::uint16_t>& cfa, std::uint32_t W, std::uint32_t H, const float black[4],
                      const std::vector<float> box[4], std::uint32_t bw, std::uint32_t bh, const std::vector<float>& isSky,
                      const double target[4], const double lo[4], const GainGrid& gain, const GainGrid& falloff,
                      const SkyShape& shape) {
    const std::uint32_t W2 = W / 2, H2 = H / 2;
    const std::size_t nb = std::size_t(bw) * bh;
    // The sky's level per colour, box by box: the curve times the share the box is off it, from the sky boxes around.
    std::vector<float> sky[4];
    for (int p = 0; p < 4; ++p) {
        std::vector<float> fit(nb), off(nb, 0.0f), on(nb, 0.0f);
        for (std::uint32_t by = 0; by < bh; ++by)
            for (std::uint32_t bx = 0; bx < bw; ++bx) {
                const std::size_t k = std::size_t(by) * bw + bx;
                const double cx = (bx + 0.5) * double(W) / bw, cy = (by + 0.5) * double(H) / bh;
                fit[k] = float(std::max(1.0, shape.at(p, (bx + 0.5) / bw * 2.0 - 1.0, (by + 0.5) / bh * 2.0 - 1.0) *
                                                 double(falloff.at(p, cx, cy)) * gain.at(p, cx + (p & 1), cy + (p >> 1))));
                const double share = box[p][k] / fit[k];
                if (isSky[k] > 0.5f && std::fabs(share - 1.0) < kSkyWithin) off[k] = float(share), on[k] = 1.0f;
            }
        sky[p].resize(nb);
        for (int by = 0; by < int(bh); ++by)
            for (int bx = 0; bx < int(bw); ++bx) {
                double sum = 0.3, weight = 0.3;  // no sky around: the curve alone
                for (int y = std::max(0, by - 2); y <= std::min(int(bh) - 1, by + 2); ++y)
                    for (int x = std::max(0, bx - 2); x <= std::min(int(bw) - 1, bx + 2); ++x) {
                        const double near = std::exp(-0.5 * double((x - bx) * (x - bx) + (y - by) * (y - by)));
                        const std::size_t k = std::size_t(y) * bw + std::size_t(x);
                        sum += near * off[k], weight += near * on[k];
                    }
                const std::size_t k = std::size_t(by) * bw + std::size_t(bx);
                sky[p][k] = float(fit[k] * sum / weight);
            }
    }
    std::uint32_t fw, fh;
    std::vector<float> fine[4];
    blockMedians(cfa, W, H, black, 8, fw, fh, fine, false);
    const double groundLevel = 0.25 * (lo[0] + lo[1] + lo[2] + lo[3]);
    const double groundTarget = 0.25 * (target[0] + target[1] + target[2] + target[3]);
    const double groundKeep = groundTarget / groundLevel;
    for (std::uint32_t qy = 0; qy < H2; ++qy)
        for (std::uint32_t qx = 0; qx < W2; ++qx) {
            double v[4], s[4], g[4], sumV = 0, sumS = 0;
            const double cx = 2.0 * qx + 1.0, cy = 2.0 * qy + 1.0;
            for (int p = 0; p < 4; ++p) {
                const std::uint32_t x = 2 * qx + std::uint32_t(p & 1), y = 2 * qy + std::uint32_t(p >> 1);
                g[p] = gain.empty() ? 1.0 : double(gain.at(p, x, y));
                v[p] = (double(cfa[std::size_t(y) * W + x]) - double(black[p])) * g[p];
                s[p] = std::max(1.0, double(gridAt(sky[p], bw, bh, double(W) / bw, double(H) / bh, cx, cy)));
                sumV += v[p], sumS += s[p];
            }
            const double w = gridAt(isSky, bw, bh, double(W) / bw, double(H) / bh, cx, cy);
            const double level = 0.25 * sumV, r = sumV / sumS;
            // Ground: up to the darkest sky's level it goes down with the sky; above it, its own light.
            const double over = level - groundLevel;
            const double soft = 0.35 * groundLevel;
            const double lit = over > 8 * soft ? over : soft * std::log1p(std::exp(over / soft));
            const double ground = level > 1.0 ? std::min(1.0, groundKeep + (1.0 - groundKeep) * lit / level) : groundKeep;
            const double stands = std::max(0.0, r - 1.0 - kStandsOut);
            double around = 0;
            for (int p = 0; p < 4; ++p) around += double(gridAt(fine[p], fw, fh, double(W2) / fw, double(H2) / fh, qx + 0.5, qy + 0.5)) * g[p];
            // Only what is smaller than a block of 8 is a star: the clouds keep their light.
            const double point = stands > 0 ? std::clamp((r - std::max(1.0, around / sumS)) / (r - 1.0), 0.0, 1.0) : 0.0;
            const double lift = 1.0 + (kStarLift - 1.0) * point * std::min(1.0, 2.0 * stands);
            const double share = stands > 0 ? lift * stands / r : 0.0;
            for (int p = 0; p < 4; ++p) {
                // What stands out comes back in its own colour: a cloud less the sky's blue turned green and yellow.
                const double held = std::clamp(v[p] / s[p], 0.0, 1.0 + 2 * kStandsOut);
                const double out = w * (target[p] * held + share * std::max(0.0, v[p])) + (1.0 - w) * v[p] * ground;
                const std::uint32_t x = 2 * qx + std::uint32_t(p & 1), y = 2 * qy + std::uint32_t(p >> 1);
                cfa[std::size_t(y) * W + x] =
                    std::uint16_t(std::clamp(std::lround(out / g[p] + double(black[p])), 0L, 65535L));
            }
        }
}
// Dec 10: `color` (0..1) how much of the sky's own colour stays: 1 = its hue kept (as on Dec 9), 0 = neutral grey
// after white balance (wb: the JPEG's gains per 2x2 position, green = 1); the default 0.3 follows the user's own
// StopBath edit (sky mostly desaturated). Default level 0.1 (user's pick from 15 / 10 / 7 % on the 22:58 stack).
inline DarkenReport skyDarken(std::vector<std::uint16_t>& cfa, std::uint32_t W, std::uint32_t H, const float black[4],
                              const std::vector<float>& stackMask, float level,
                              const std::vector<std::pair<float, float>>& skyStarsPlane, const float wb[4] = nullptr,
                              float color = 1.0f, const GainGrid& gain = GainGrid{}, const GainGrid& falloff = GainGrid{},
                              float ceiling = 0.0f) {
    DarkenReport rep;
    const std::uint32_t W2 = W / 2, H2 = H / 2;
    constexpr std::uint32_t kBox = 32;
    std::uint32_t bw, bh;
    std::vector<float> box[4];
    blockMedians(cfa, W, H, black, kBox, bw, bh, box, true);
    // With a shading map (the flat) the sky is measured and darkened as the renderer will show it: evened out.
    if (!gain.empty())
        for (std::uint32_t by = 0; by < bh; ++by)
            for (std::uint32_t bx = 0; bx < bw; ++bx)
                for (int p = 0; p < 4; ++p) {
                    const double cx = (bx + 0.5) * double(W) / bw, cy = (by + 0.5) * double(H) / bh;
                    box[p][std::size_t(by) * bw + bx] *= gain.at(p, cx + (p & 1), cy + (p >> 1));
                }
    const std::size_t nb = std::size_t(bw) * bh;
    std::vector<std::uint8_t> starred(nb, skyStarsPlane.size() >= 20 ? 0 : 1);
    for (const auto& st : skyStarsPlane) {
        const int bx = std::clamp(int(st.first * bw / W2), 0, int(bw) - 1), by = std::clamp(int(st.second * bh / H2), 0, int(bh) - 1);
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const int x = bx + dx, y = by + dy;
                if (x >= 0 && y >= 0 && x < int(bw) && y < int(bh)) starred[std::size_t(y) * bw + std::size_t(x)] = 1;
            }
    }
    std::vector<float> lv[4], even[4];
    std::vector<double> us, vs;
    for (std::uint32_t by = 0; by < bh; ++by)
        for (std::uint32_t bx = 0; bx < bw; ++bx) {
            const std::size_t k = std::size_t(by) * bw + bx;
            const std::uint32_t x0 = bx * W2 / bw, x1 = (bx + 1) * W2 / bw, y0 = by * H2 / bh, y1 = (by + 1) * H2 / bh;
            double m = 0, c = 0;
            for (std::uint32_t y = y0; y < y1; y += 2)
                for (std::uint32_t x = x0; x < x1; x += 2) {
                    m += stackMask[std::size_t(y) * W2 + x];
                    c += 1;
                }
            if (!starred[k] || m < 0.9 * c) continue;
            for (int p = 0; p < 4; ++p) lv[p].push_back(box[p][k]);
            if (!falloff.empty())
                for (int p = 0; p < 4; ++p) {
                    const double cx = (bx + 0.5) * double(W) / bw, cy = (by + 0.5) * double(H) / bh;
                    even[p].push_back(float(box[p][k] / (gain.at(p, cx + (p & 1), cy + (p >> 1)) * falloff.at(p, cx, cy))));
                }
            us.push_back((bx + 0.5) / bw * 2.0 - 1.0);
            vs.push_back((by + 0.5) / bh * 2.0 - 1.0);
        }
    rep.boxes = std::uint32_t(lv[0].size());
    if (rep.boxes < 12) return rep;
    const SkyShape shape = falloff.empty() ? SkyShape{} : fitSkyShape(us, vs, even);
    double lo[4];
    for (int p = 0; p < 4; ++p) {
        auto& v = lv[p];
        std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 5), v.end());
        lo[p] = std::max(0.0, double(v[v.size() / 5]));
    }
    rep.levelGreen = float(0.5 * (lo[1] + lo[2]));  // (approximate: the two middle positions are green on RGGB/BGGR)
    if (rep.levelGreen <= 1.0f) return rep;
    // Rawr 17U fork (Dec 27): the even night (a ceiling, codes above black) brings the sky to one level, as dark whatever the
    // exposure and the moon, with half of its own colour.
    const bool evenSky = ceiling > 0 && shape.valid;
    const double wanted = evenSky ? std::min(0.9, double(ceiling) / rep.levelGreen) : double(level);
    const double keep = std::clamp(wanted, 0.02, 1.0);
    // Target per colour: `color` of its own level plus the rest of a neutral level (white balanced: the two greens'
    // level, the positions whose gain is nearest 1), all times keep.
    double target[4];
    {
        double g[4] = {1, 1, 1, 1};
        if (wb)
            for (int p = 0; p < 4; ++p) g[p] = wb[p] > 0 ? double(wb[p]) : 1.0;
        int order[4] = {0, 1, 2, 3};
        std::sort(order, order + 4, [&](int a, int b) { return std::fabs(g[a] - 1) < std::fabs(g[b] - 1); });
        const double neutral = 0.5 * (lo[order[0]] * g[order[0]] + lo[order[1]] * g[order[1]]);
        const double c = wb ? std::clamp(evenSky ? 0.5 : double(color), 0.0, 1.0) : 1.0;
        for (int p = 0; p < 4; ++p) target[p] = keep * (c * lo[p] + (1 - c) * neutral / g[p]);
    }
    rep.flattened = evenSky;
    // The shape is the sky's (Dec 27): where the sky is 3 times brighter at the horizon, its level there would take the sea
    // and the trees below down to black. The ground gets no more than 1.4 times the darkest sky's level. Boxes count as sky
    // when they stand on the shape in every colour; grown by two boxes and smoothed over about five, so a treeline has
    // the sky's level right up to its edge and the change below it has no line.
    std::vector<float> isSky;
    if (evenSky) {
        isSky.assign(nb, 0.0f);
        for (std::uint32_t by = 0; by < bh; ++by)
            for (std::uint32_t bx = 0; bx < bw; ++bx) {
                const double cx = (bx + 0.5) * double(W) / bw, cy = (by + 0.5) * double(H) / bh;
                double least = 1e9, most = 0;
                for (int p = 0; p < 4; ++p) {
                    const double sky = shape.at(p, (bx + 0.5) / bw * 2.0 - 1.0, (by + 0.5) / bh * 2.0 - 1.0) *
                                       falloff.at(p, cx, cy) * gain.at(p, cx + (p & 1), cy + (p >> 1));
                    const double part = double(box[p][std::size_t(by) * bw + bx]) / std::max(sky, 1e-3);
                    least = std::min(least, part), most = std::max(most, part);
                }
                // A cloud is off the curve by its colour too: the sky's glow keeps the sky's.
                const bool on = least > 1.0 - kSkyWithin && most < 1.0 + kSkyWithin && most - least < kSkyColours * most;
                isSky[std::size_t(by) * bw + bx] = on ? 1.0f : 0.0f;
            }
        const auto window = [&](int radius, auto&& combine) {
            std::vector<float> out(nb);
            for (int by = 0; by < int(bh); ++by)
                for (int bx = 0; bx < int(bw); ++bx) out[std::size_t(by) * bw + std::size_t(bx)] = combine(bx, by, radius);
            isSky.swap(out);
        };
        const auto mean = [&](int bx, int by, int radius) {
            float sum = 0;
            int count = 0;
            for (int y = std::max(0, by - radius); y <= std::min(int(bh) - 1, by + radius); ++y)
                for (int x = std::max(0, bx - radius); x <= std::min(int(bw) - 1, bx + radius); ++x)
                    sum += isSky[std::size_t(y) * bw + std::size_t(x)], ++count;
            return sum / float(count);
        };
        // A box alone among others (a patch of sea or sand that happens to match) is not sky.
        window(1, [&](int x, int y, int k) { return mean(x, y, k) > 0.5f ? 1.0f : 0.0f; });
        window(2, [&](int x, int y, int k) { return mean(x, y, k) > 0.0f ? 1.0f : 0.0f; });
        window(1, mean);
        window(1, mean);
    }
    if (evenSky) {
        evenNight(cfa, W, H, black, box, bw, bh, isSky, target, lo, gain, falloff, shape);
        rep.applied = true;
        return rep;
    }
    for (std::uint32_t y = 0; y < H; ++y)
        for (std::uint32_t x = 0; x < W; ++x) {
            const int p = int((y & 1u) * 2 + (x & 1u));
            const std::size_t q = std::size_t(y) * W + x;
            const double g = gain.empty() ? 1.0 : double(gain.at(p, x, y));
            const double t = target[p], off = lo[p] - t;
            if (t <= 0.0) continue;
            const double v = (double(cfa[q]) - double(black[p])) * g - off;
            const double outv = v > t ? v : t * std::exp(std::max(-50.0, (v - t) / t));
            cfa[q] = std::uint16_t(std::clamp(std::lround(outv / g + double(black[p])), 0L, 65535L));
        }
    rep.applied = true;
    return rep;
}

struct LookReport {
    std::uint32_t boxes = 0;     // boxes the surface was fitted on (after rejection)
    int degree = -1;             // -1: not applied
    float gradient = 0;          // green background spread over the fitted sky, (max - min) / median
    float pedestal = 0;          // green, codes above black
    float applied = 0;           // mean correction weight over the frame (0..1)
};

// cfa: W x H codes; black per 2x2 position in the same codes; wb: white balance gains per 2x2 position (Camera2's,
// G = 1); stackMask: (W/2) x (H/2), 1 = sky (only used to offer fit candidates); skyStarsPlane: the stars that
// followed the sky's motion (plane coordinates): definitely sky, so only boxes with one in or next to them are offered
// (lamps and lit ground don't follow the sky; a cloud hides the stars behind it).
inline LookReport skyLook(std::vector<std::uint16_t>& cfa, std::uint32_t W, std::uint32_t H, const float black[4],
                          const float wb[4], const std::vector<float>& stackMask, float skyLevel,
                          const std::vector<std::pair<float, float>>& skyStarsPlane = {}) {
    LookReport rep;
    const std::uint32_t W2 = W / 2, H2 = H / 2;
    // 1. Coarse boxes (background, weights) and fine blocks (lit-area protection).
    constexpr std::uint32_t kBox = 32, kFine = 8;
    std::uint32_t bw, bh, fw, fh;
    std::vector<float> box[4], fine[4];
    blockMedians(cfa, W, H, black, kBox, bw, bh, box, true);
    blockMedians(cfa, W, H, black, kFine, fw, fh, fine, false);
    const bool known = !(wb[0] == wb[1] && wb[1] == wb[2] && wb[2] == wb[3]);
    const int ga = wb[0] + wb[3] <= wb[1] + wb[2] ? 0 : 1, gb = 3 - ga;
    const int ra = ga == 0 ? 1 : 0, rb = ga == 0 ? 2 : 3;  // the other diagonal: red and blue positions
    auto green = [&](const std::vector<float>* g, std::size_t k) { return 0.5 * (g[ga][k] + g[gb][k]); };

    // 2. Fit candidates: boxes the stack mask calls sky (mostly), then a robust fit per colour.
    const std::size_t nb = std::size_t(bw) * bh;
    std::vector<double> us(nb), vs(nb);
    std::vector<std::uint8_t> cand(nb, 0);
    for (std::uint32_t by = 0; by < bh; ++by)
        for (std::uint32_t bx = 0; bx < bw; ++bx) {
            const std::size_t k = std::size_t(by) * bw + bx;
            us[k] = ((bx + 0.5) / bw) * 2.0 - 1.0;
            vs[k] = ((by + 0.5) / bh) * 2.0 - 1.0;
            const std::uint32_t x0 = bx * W2 / bw, x1 = (bx + 1) * W2 / bw, y0 = by * H2 / bh, y1 = (by + 1) * H2 / bh;
            double m = 0;
            for (std::uint32_t y = y0; y < y1; y += 2)
                for (std::uint32_t x = x0; x < x1; x += 2) m += stackMask[std::size_t(y) * W2 + x];
            const double cells = double(((x1 - x0 + 1) / 2) * ((y1 - y0 + 1) / 2));
            cand[k] = m >= 0.9 * cells && green(box, k) > 0.0;
        }
    if (skyStarsPlane.size() >= 20) {
        std::vector<std::uint8_t> starred(nb, 0);
        for (const auto& st : skyStarsPlane) {
            const int bx = std::clamp(int(st.first * bw / W2), 0, int(bw) - 1), by = std::clamp(int(st.second * bh / H2), 0, int(bh) - 1);
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int x = bx + dx, y = by + dy;
                    if (x >= 0 && y >= 0 && x < int(bw) && y < int(bh)) starred[std::size_t(y) * bw + std::size_t(x)] = 1;
                }
        }
        for (std::size_t k = 0; k < nb; ++k) cand[k] = cand[k] && starred[k];
    }
    std::size_t candN = std::count(cand.begin(), cand.end(), std::uint8_t(1));
    if (candN < 12) return rep;
    const int maxDegree = candN >= 120 ? 3 : candN >= 40 ? 2 : 1;
    int degree = 1;  // grown stage by stage (below)
    // Robust, in brightness and colour: fit every colour on the candidates, then drop boxes whose green is off the fit
    // by > 3 MAD or brighter than 1.6x it (clouds, lamp glow), or whose white-balanced colour is off by > 3 MAD (grass,
    // lit ground: a different colour from the sky's glow), and refit.
    std::vector<std::uint8_t> use = cand;
    std::vector<double> gval(nb), cval[4];
    for (std::size_t k = 0; k < nb; ++k) gval[k] = green(box, k);
    for (int p = 0; p < 4; ++p) {
        cval[p].resize(nb);
        for (std::size_t k = 0; k < nb; ++k) cval[p][k] = box[p][k];
    }
    std::vector<double> gcoef, coef[4];
    auto fitAll = [&](const std::vector<std::uint8_t>& u) {
        if (!fitPoly(us, vs, gval, u, degree, gcoef)) return false;
        for (int p = 0; p < 4; ++p)
            if (!fitPoly(us, vs, cval[p], u, degree, coef[p])) return false;
        return true;
    };
    auto chroma = [&](std::size_t k, double& eL, double& eC) {
        const double mg = std::max(evalPoly(gcoef, degree, us[k], vs[k]), 1e-3);
        eL = (gval[k] - mg) / mg;
        if (gval[k] <= 1e-3) {
            eC = 1.0;
            return;
        }
        const double mr = evalPoly(coef[ra], degree, us[k], vs[k]) / mg, mb = evalPoly(coef[rb], degree, us[k], vs[k]) / mg;
        const double sr = cval[ra][k] / gval[k], sb = cval[rb][k] / gval[k];
        eC = std::max(std::fabs(sr - mr) / std::max(mr, 1e-3), std::fabs(sb - mb) / std::max(mb, 1e-3));
    };
    // Coarse to fine: a plane first (it can't bend around both the sky and the ground, so the ground goes), then
    // degree 2 and 3 starting from what survived; any candidate that fits the finer surface comes back (the sky near
    // a curved glow that the plane missed).
    for (degree = 1; degree <= maxDegree; ++degree) {
        if (!fitAll(use)) {
            if (degree == 1) return rep;
            --degree;
            fitAll(use);
            break;
        }
        for (int pass = 0; pass < 4; ++pass) {
            std::vector<double> aL, aC;
            for (std::size_t k = 0; k < nb; ++k)
                if (use[k]) {
                    double eL, eC;
                    chroma(k, eL, eC);
                    aL.push_back(std::fabs(eL));
                    aC.push_back(eC);
                }
            if (aL.size() < 6) break;
            std::nth_element(aL.begin(), aL.begin() + std::ptrdiff_t(aL.size() / 2), aL.end());
            std::nth_element(aC.begin(), aC.begin() + std::ptrdiff_t(aC.size() / 2), aC.end());
            const double tolL = std::max(3.0 * 1.4826 * aL[aL.size() / 2], 0.03);
            const double tolC = std::max(3.0 * 1.4826 * aC[aC.size() / 2], 0.03);
            std::vector<std::uint8_t> next(nb, 0);
            for (std::size_t k = 0; k < nb; ++k) {
                if (!cand[k]) continue;
                double eL, eC;
                chroma(k, eL, eC);
                next[k] = std::fabs(eL) <= tolL && eL <= 0.6 && eC <= tolC;
            }
            if (std::count(next.begin(), next.end(), std::uint8_t(1)) < polyTerms(degree) * 3) break;
            if (!fitAll(next)) {
                fitAll(use);
                break;
            }
            use = next;
        }
    }
    degree = std::min(degree, maxDegree);
    if (!fitAll(use)) return rep;
    rep.boxes = std::uint32_t(std::count(use.begin(), use.end(), std::uint8_t(1)));
    rep.degree = degree;

    // Pedestal: skyLevel x the fitted sky's median green; the other colours at the level white balance brings to the
    // same grey.
    std::vector<double> gm;
    for (std::size_t k = 0; k < nb; ++k)
        if (use[k]) gm.push_back(evalPoly(gcoef, degree, us[k], vs[k]));
    std::nth_element(gm.begin(), gm.begin() + std::ptrdiff_t(gm.size() / 2), gm.end());
    const double gMed = std::max(gm[gm.size() / 2], 1e-3);
    rep.gradient = float((*std::max_element(gm.begin(), gm.end()) - *std::min_element(gm.begin(), gm.end())) / gMed);
    const double gGain = known ? 0.5 * (wb[ga] + wb[gb]) : double(wb[0]);
    const double greyWb = gMed * double(skyLevel) * gGain;
    rep.pedestal = float(greyWb / gGain);
    double ped[4];
    for (int p = 0; p < 4; ++p) ped[p] = greyWb / std::max(1e-3f, wb[p]);

    // 3. Box weights: how well each box matches the fitted sky (brightness and white-balanced colour).
    std::vector<float> wbox(nb, 0.0f);
    for (std::size_t k = 0; k < nb; ++k) {
        double eL, eC;
        chroma(k, eL, eC);
        // Darker than the sky (silhouettes) is let through more than brighter (clouds, lit ground).
        const double tolL = eL < 0 ? 0.35 : 0.15;
        wbox[k] = float(std::exp(-(eL * eL) / (tolL * tolL)) * std::exp(-(eC * eC) / (0.12 * 0.12)));
    }
    // Grow the weights by one box (max filter) before smoothing, so the sky next to the ground or a cloud keeps its
    // full weight (the fine match below stops the correction at the real edge), then smooth (2 passes of a 3 x 3 box
    // blur): no box-sized steps.
    {
        std::vector<float> t(nb);
        for (std::uint32_t by = 0; by < bh; ++by)
            for (std::uint32_t bx = 0; bx < bw; ++bx) {
                float m = 0.0f;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int x = int(bx) + dx, y = int(by) + dy;
                        if (x < 0 || y < 0 || x >= int(bw) || y >= int(bh)) continue;
                        m = std::max(m, wbox[std::size_t(y) * bw + std::size_t(x)]);
                    }
                t[std::size_t(by) * bw + bx] = m;
            }
        wbox.swap(t);
    }
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<float> t(nb);
        for (std::uint32_t by = 0; by < bh; ++by)
            for (std::uint32_t bx = 0; bx < bw; ++bx) {
                double s = 0;
                int c = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int x = int(bx) + dx, y = int(by) + dy;
                        if (x < 0 || y < 0 || x >= int(bw) || y >= int(bh)) continue;
                        s += wbox[std::size_t(y) * bw + std::size_t(x)];
                        ++c;
                    }
                t[std::size_t(by) * bw + bx] = float(s / c);
            }
        wbox.swap(t);
    }
    // 4. Fine match (8 px blocks): the same test at a fine scale, so the correction stops at the picture's own edges
    //    (the horizon, a cloud's rim, a lit wall) instead of bleeding past them. Brighter than the sky is protected
    //    hardest (lamps, lit walls); a different colour (grass, lit ground) too; darker but the sky's colour
    //    (silhouettes, the sky between trees) passes. Stars are too small to move an 8 px median.
    const std::size_t nf = std::size_t(fw) * fh;
    std::vector<float> protect(nf, 1.0f);
    for (std::uint32_t y = 0; y < fh; ++y)
        for (std::uint32_t x = 0; x < fw; ++x) {
            const std::size_t k = std::size_t(y) * fw + x;
            const double u = ((x + 0.5) / fw) * 2.0 - 1.0, v = ((y + 0.5) / fh) * 2.0 - 1.0;
            const double mg = std::max(evalPoly(gcoef, degree, u, v), 1e-3);
            const double fg = green(fine, k);
            const double eL = (fg - mg) / mg;
            double eC = 1.0;
            if (fg > 1e-3) {
                const double mr = evalPoly(coef[ra], degree, u, v) / mg, mb = evalPoly(coef[rb], degree, u, v) / mg;
                eC = std::max(std::fabs(fine[ra][k] / fg - mr) / std::max(mr, 1e-3),
                              std::fabs(fine[rb][k] / fg - mb) / std::max(mb, 1e-3));
            }
            const double tolL = eL < 0 ? 0.5 : 0.25;
            // Colour matters less where the block is much darker than the sky (noise dominates its ratios there).
            const double tolC = 0.18 + 0.3 * std::clamp(-eL, 0.0, 1.0);
            protect[k] = float(std::exp(-(eL * eL) / (tolL * tolL)) * std::exp(-(eC * eC) / (tolC * tolC)));
        }
    // Lightly smoothed (one 3 x 3 pass): edges stay where the picture has them.
    {
        std::vector<float> t(protect);
        for (std::uint32_t y = 0; y < fh; ++y)
            for (std::uint32_t x = 0; x < fw; ++x) {
                double sum = 0;
                int c = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int xx = int(x) + dx, yy = int(y) + dy;
                        if (xx < 0 || yy < 0 || xx >= int(fw) || yy >= int(fh)) continue;
                        sum += protect[std::size_t(yy) * fw + std::size_t(xx)];
                        ++c;
                    }
                t[std::size_t(y) * fw + x] = float(sum / c);
            }
        protect.swap(t);
    }

    // Apply.
    const double sbx = double(W2) / bw, sby = double(H2) / bh, sfx = double(W2) / fw, sfy = double(H2) / fh;
    double wsum = 0;
    for (std::uint32_t y = 0; y < H; ++y) {
        const int py = int(y & 1u);
        const double yp = double(y >> 1) + 0.5;
        const double v = (yp / H2) * 2.0 - 1.0;
        for (std::uint32_t x = 0; x < W; ++x) {
            const double xp = double(x >> 1) + 0.5;
            const float w = gridAt(wbox, bw, bh, sbx, sby, xp, yp) * gridAt(protect, fw, fh, sfx, sfy, xp, yp);
            if ((y & 1u) == 0 && (x & 1u) == 0) wsum += w;
            if (w <= 0.001f) continue;
            const int p = py * 2 + int(x & 1u);
            const double u = (xp / W2) * 2.0 - 1.0;
            const double bg = evalPoly(coef[p], degree, u, v);
            const double out = double(cfa[std::size_t(y) * W + x]) - double(w) * (bg - ped[p]);
            cfa[std::size_t(y) * W + x] = std::uint16_t(std::clamp(std::lround(out), 0L, 65535L));
        }
    }
    rep.applied = float(wsum / double(std::size_t(W2) * H2));
    return rep;
}

}  // namespace rawr::astro_stack::detail
