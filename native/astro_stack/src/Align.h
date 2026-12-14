#pragma once
// Handheld alignment for Long exp. Smooth motion (Dec 12, user: a handheld 1 s burst stacked with alignment looked
// good). Each frame's shift against the reference is measured by phase correlation: once over the whole picture at an
// eighth of the size (the coarse shake), then on a grid of tiles at a quarter of the size around that guess. The tile
// shifts are fitted with an affine (shift, rotation, a little zoom) and frames that don't fit are left out. Phase
// correlation answers "where did the texture go", so moving water and people in a tile mostly lose to the still parts;
// the robust fit drops the tiles they win.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

#include "Geometry.h"

namespace rawr::astro_stack::detail {

// In-place radix-2 FFT (n a power of two); inverse divides by n.
inline void fft1(std::complex<float>* a, int n, int stride, bool inverse) {
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i * stride], a[j * stride]);
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float ang = 2.0f * 3.14159265358979f / float(len) * (inverse ? 1.0f : -1.0f);
        const std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (int i = 0; i < n; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (int k = 0; k < len / 2; ++k) {
                const auto u = a[(i + k) * stride], v = a[(i + k + len / 2) * stride] * w;
                a[(i + k) * stride] = u + v;
                a[(i + k + len / 2) * stride] = u - v;
                w *= wl;
            }
        }
    }
    if (inverse)
        for (int i = 0; i < n; ++i) a[i * stride] /= float(n);
}

inline void fft2(std::vector<std::complex<float>>& a, int n, bool inverse) {
    for (int y = 0; y < n; ++y) fft1(a.data() + std::size_t(y) * n, n, 1, inverse);
    for (int x = 0; x < n; ++x) fft1(a.data() + x, n, n, inverse);
}

// A luma image (row major).
struct Gray {
    int w = 0, h = 0;
    std::vector<float> v;
    float at(int x, int y) const {
        x = std::clamp(x, 0, w - 1);
        y = std::clamp(y, 0, h - 1);
        return v[std::size_t(y) * w + x];
    }
    float sample(double x, double y) const {
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        const float fx = float(x - x0), fy = float(y - y0);
        return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
    }
};

inline Gray halve(const Gray& g) {
    Gray o;
    o.w = g.w / 2;
    o.h = g.h / 2;
    o.v.resize(std::size_t(o.w) * o.h);
    for (int y = 0; y < o.h; ++y)
        for (int x = 0; x < o.w; ++x)
            o.v[std::size_t(y) * o.w + x] =
                0.25f * (g.at(2 * x, 2 * y) + g.at(2 * x + 1, 2 * y) + g.at(2 * x, 2 * y + 1) + g.at(2 * x + 1, 2 * y + 1));
    return o;
}

struct PhaseResult {
    double dx = 0, dy = 0;  // where the reference window's content is in the frame window
    float peak = 0;         // correlation peak (1 = identical texture), the match's confidence
    float texture = 0;      // reference window's standard deviation (flat sky or wall: nothing to align on)
};

// Phase correlation of the n x n windows centred at (rx, ry) in ref and (fx, fy) in frame (n a power of two).
inline PhaseResult phaseCorrelate(const Gray& ref, double rx, double ry, const Gray& frame, double fx, double fy, int n) {
    std::vector<std::complex<float>> A(std::size_t(n) * n), B(A.size());
    double meanA = 0, meanB = 0;
    std::vector<float> ta(A.size()), tb(A.size());
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const std::size_t i = std::size_t(y) * n + x;
            ta[i] = ref.sample(rx - n / 2 + x, ry - n / 2 + y);
            tb[i] = frame.sample(fx - n / 2 + x, fy - n / 2 + y);
            meanA += ta[i];
            meanB += tb[i];
        }
    meanA /= double(A.size());
    meanB /= double(A.size());
    double varA = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            // Hann window: the windows' edges don't correlate as a cross.
            const float wy = 0.5f - 0.5f * std::cos(2.0f * 3.14159265f * (y + 0.5f) / n);
            const float wx = 0.5f - 0.5f * std::cos(2.0f * 3.14159265f * (x + 0.5f) / n);
            const std::size_t i = std::size_t(y) * n + x;
            const float a = float(ta[i] - meanA), b = float(tb[i] - meanB);
            varA += double(a) * a;
            A[i] = {a * wx * wy, 0};
            B[i] = {b * wx * wy, 0};
        }
    PhaseResult out;
    out.texture = float(std::sqrt(varA / double(A.size())));
    fft2(A, n, false);
    fft2(B, n, false);
    for (std::size_t i = 0; i < A.size(); ++i) {
        const auto c = B[i] * std::conj(A[i]);
        const float m = std::abs(c);
        A[i] = m > 1e-12f ? c / m : std::complex<float>(0, 0);
    }
    fft2(A, n, true);
    int bx = 0, by = 0;
    float best = -1e30f;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const float v = A[std::size_t(y) * n + x].real();
            if (v > best) {
                best = v;
                bx = x;
                by = y;
            }
        }
    auto val = [&](int x, int y) { return A[std::size_t((y + n) % n) * n + std::size_t((x + n) % n)].real(); };
    // Sub-pixel (Foroosh, Zerubia and Berthod 2002): a phase-correlation peak is a sampled sinc, not a parabola (a
    // parabola pulls the shift toward whole pixels). With the larger neighbour r on one side of the peak c, the
    // offset toward it is r / (r + c) or r / (r - c), whichever lies in [0, 1).
    auto sub = [](float l, float c, float r) {
        const bool right = r >= l;
        const float nb = right ? r : l;
        if (c <= 1e-12f || nb <= 0.0f) return 0.0f;
        float d = nb / (nb + c);
        const float d2 = nb / (nb - c);
        if (!(d >= 0.0f && d < 1.0f) || (d2 >= 0.0f && d2 < 1.0f && std::fabs(nb - c) > 1e-12f && d2 < d)) {
            if (d2 >= 0.0f && d2 < 1.0f) d = d2;
        }
        d = std::clamp(d, 0.0f, 0.5f);
        return right ? d : -d;
    };
    const double sx = bx + sub(val(bx - 1, by), best, val(bx + 1, by));
    const double sy = by + sub(val(bx, by - 1), best, val(bx, by + 1));
    out.dx = sx > n / 2 ? sx - n : sx;
    out.dy = sy > n / 2 ? sy - n : sy;
    out.peak = best;
    return out;
}

struct HandheldFit {
    bool aligned = false;
    Homography H;  // reference CFA pixel (normalized: (p - centre) / W) -> frame CFA pixel (same normalization)
    std::uint32_t tiles = 0, inliers = 0;
    float residualPx = 0, shiftX = 0, shiftY = 0, rotationDeg = 0;
};

// A frame against the reference: half-size luma (one value per 2 x 2 CFA group), the reference also at a quarter and an
// eighth. W, H: the CFA's size (for the normalization of the fit).
inline HandheldFit alignHandheld(const Gray& ref2, const Gray& ref4, const Gray& ref8, const Gray& f2, std::uint32_t W,
                                 std::uint32_t H) {
    HandheldFit fit;
    const Gray f4 = halve(f2);
    const Gray f8 = halve(f4);
    // Coarse: the whole picture at an eighth of the size (up to about +-25% of its width).
    int n8 = 1;
    while (n8 * 2 <= std::min(ref8.w, ref8.h)) n8 *= 2;
    const auto coarse = phaseCorrelate(ref8, ref8.w / 2.0, ref8.h / 2.0, f8, f8.w / 2.0, f8.h / 2.0, n8);
    const double gx = coarse.dx * 2.0, gy = coarse.dy * 2.0;  // in quarter-size pixels
    // Fine: a 6 x 4 grid of 64 px windows at a quarter of the size, each searched around the coarse guess.
    constexpr int kN = 64, kCols = 6, kRows = 4;
    std::vector<PointPair> pairs;
    const double scale = 4.0;  // quarter-size pixel -> CFA pixel
    const double cxN = W / 2.0, cyN = H / 2.0, norm = double(W);
    for (int j = 0; j < kRows; ++j)
        for (int i = 0; i < kCols; ++i) {
            const double rx = (i + 0.5) * ref4.w / kCols, ry = (j + 0.5) * ref4.h / kRows;
            ++fit.tiles;
            const auto r = phaseCorrelate(ref4, rx, ry, f4, rx + gx, ry + gy, kN);
            if (r.texture < 0.002f || r.peak < 0.08f) continue;  // flat or no clear match
            const double fx = rx + gx + r.dx, fy = ry + gy + r.dy;
            pairs.push_back({(rx * scale - cxN) / norm, (ry * scale - cyN) / norm, (fx * scale - cxN) / norm,
                             (fy * scale - cyN) / norm});
        }
    if (pairs.size() < 6) return fit;
    std::vector<double> res;
    // Floor 1.5 CFA pixels: a tile won by moving water or a passer-by lands further off than that.
    if (!fitRobust(pairs, fit.H, res, 1.5 / norm, /*projective=*/false)) return fit;
    // Fine: the same grid at half the size, each tile searched where the quarter-size fit puts it (a quarter-size
    // pixel is 4 CFA pixels; half size gets the shift to about a tenth of a CFA pixel).
    {
        std::vector<PointPair> fine;
        constexpr int kF = 64, fCols = 8, fRows = 6;
        for (int j = 0; j < fRows; ++j)
            for (int i = 0; i < fCols; ++i) {
                const double rx = (i + 0.5) * ref2.w / fCols, ry = (j + 0.5) * ref2.h / fRows;
                double X, Y;
                if (!fit.H.apply((rx * 2.0 - cxN) / norm, (ry * 2.0 - cyN) / norm, X, Y)) continue;
                const double px = (X * norm + cxN) / 2.0, py = (Y * norm + cyN) / 2.0;
                const auto r = phaseCorrelate(ref2, rx, ry, f2, px, py, kF);
                if (r.texture < 0.002f || r.peak < 0.08f || std::hypot(r.dx, r.dy) > 4.0) continue;
                fine.push_back({(rx * 2.0 - cxN) / norm, (ry * 2.0 - cyN) / norm, ((px + r.dx) * 2.0 - cxN) / norm,
                                ((py + r.dy) * 2.0 - cyN) / norm});
            }
        Homography refined;
        std::vector<double> fres;
        if (fine.size() >= 8 && fitRobust(fine, refined, fres, 0.75 / norm, /*projective=*/false)) {
            fit.H = refined;
            res = fres;
            fit.tiles = std::uint32_t(fine.size());
        }
    }
    std::vector<double> kept;
    for (double r : res)
        if (r <= 3.0 / norm) kept.push_back(r * norm);
    fit.inliers = std::uint32_t(kept.size());
    if (kept.size() < 6) return fit;
    std::nth_element(kept.begin(), kept.begin() + std::ptrdiff_t(kept.size() / 2), kept.end());
    fit.residualPx = float(kept[kept.size() / 2]);
    double ox = 0, oy = 0;
    fit.H.apply(0, 0, ox, oy);
    fit.shiftX = float(ox * norm);
    fit.shiftY = float(oy * norm);
    fit.rotationDeg = float(std::atan2(fit.H.h[3], fit.H.h[0]) * 180.0 / 3.14159265358979);
    // Dec 12, the user's sink test: 11 of 30 real frames came out at 1.0-1.4 px (a close scene at several depths, which
    // one shift and rotation can't fit exactly, and moving water), and the result was sharp; past 1.5 a frame has
    // turned or jolted too much (frame 21: 1.75 px, 0.55 deg).
    fit.aligned = fit.residualPx < 1.5f;
    return fit;
}

}  // namespace rawr::astro_stack::detail
