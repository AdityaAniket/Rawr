#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace rawrcam::imaging {

// Chroma stage of the quad (2x2 same-colour blocks) remosaic, run on Detail's output ("Detail+").
//
// A quad sensor sees the scene at every pixel; only the colour is subsampled (one same-colour block per 4 px).
// Detail rebuilds each Bayer site's colour from neighbouring blocks, so its red and blue sites carry the noise of
// one 2x2 block mean (blotchy colour noise in dark areas) and, on thin lines at diagonal angles, colour dots and
// fringes (a 2 px wire is seen at different positions by the R, G and B blocks).
//
// The stage leaves every green site exactly as Detail made it (all luminance detail stays Detail's) and replaces the
// red and blue sites by est = G_hat * Lf_c / Lf_G: Detail's local green (Hamilton-Adams: a directional average plus
// the site's own colour Laplacian, the edge-sensing direction picked) times the smooth colour ratio of the fine
// colour plane (Gaussian, sigma 1.25 cells = 5 px, of the block means). Gated per cell:
//  * colour: where the fine and coarse (sigma 2 cells) ratio maps agree (|rf / rs - 1| < delta) and the cell's own
//    ratio sits within 3 sigma of noise of the coarse ratio, so colour that changes within a cell (thin coloured
//    strokes, lettering) keeps Detail's colour instead of a smooth ratio that cannot follow it;
//  * not near clipped samples, and a signal ramp (10 .. 40 DN) against noise.
// Where that gate is off but luminance structure is clearly above the noise and the colour ratios are consistent
// (|rf / rs - 1| < delta_c, without the per-cell test), red and blue are pulled to the same estimate: the
// green/cyan/yellow dots of aliased thin lines.
// On real 50 MP quad frames (tmp/quadplus) it keeps Detail's detail energy (0.99-1.00x) and removes 50-70% of
// Detail's colour noise power without the lattice an earlier version (which also colour-converted each pixel's own
// sample) left on flat surfaces and thin repeated strokes.
//
// A cell is 4 x 4 pixels (2 x 2 blocks: one R, two G, one B), so every smoothing runs on a grid 16x smaller
// than the pixels. Windows start on a multiple of 4 rows (strips: 8) and have width, height multiple of 4.
// Mirrors native/raw_ingress/shaders/raw_convert.comp (cell grids) and raw_remosaic.comp passes 8, 9 and 17 (cell
// statistics, Detail, the pixel pass).
struct QuadConvert {
    static constexpr float kSigmaCoarse = 2.0f, kSigmaFine = 1.25f;
    static constexpr int kRadCoarse = 6, kRadFine = 4;  // int(3 sigma + 0.5)
    static constexpr float kDelta = 0.08f, kDeltaChroma = 0.15f;
    static constexpr float kStructureThreshold = 3.0f;
    static constexpr float kNoiseSlope = 0.2f, kNoiseFloor = 0.25f;  // pixel variance model for the cell mean
    static constexpr float kCellSigmas = 3.0f;  // per-cell colour test: deviation beyond this many noise sigmas
    static constexpr float kSnrLow = 10.0f, kSnrHigh = 40.0f;        // coarse green level ramp (DN above black)
    static constexpr float kDarkRatioFloor = 3.0f;
    // Reach of one output pixel in cells (coarse blur 6 + ratio dilation 1 + bilinear 1), in Detail's output 2 px;
    // strips need a margin of 4 * this + 2 rows on top of the stages before it.
    static constexpr uint32_t kSupportCells = 8;
};

namespace detail {
// Round to IEEE half (nearest even) and back: the GPU keeps its cell grids in rgba16f.
inline float quadConvertHalf(float v) {
    if (!(std::fabs(v) < 65504.0f)) return v;
    int e;
    const float m = std::frexp(v, &e);  // v = m 2^e, 0.5 <= |m| < 1
    if (v == 0.0f) return 0.0f;
    const int bits = e < -13 ? 11 - (-13 - e) : 11;  // subnormals lose bits below 2^-14
    if (bits <= 0) return 0.0f;
    const float scale = std::ldexp(1.0f, bits);
    return std::ldexp(std::nearbyint(m * scale) / scale, e);
}
inline void quadConvertQuantize(std::vector<float>& a) {
    for (float& v : a) v = quadConvertHalf(v);
}
inline void quadConvertKernel(float sigma, int radius, std::vector<float>& k) {
    k.assign(size_t(2 * radius + 1), 0.0f);
    double sum = 0.0;
    std::vector<double> w(k.size());
    for (int i = -radius; i <= radius; ++i) sum += (w[size_t(i + radius)] = std::exp(-0.5 * double(i) * i / (double(sigma) * sigma)));
    for (size_t i = 0; i < k.size(); ++i) k[i] = float(w[i] / sum);
}
template <class F>
inline void quadConvertParallel(uint32_t count, uint32_t threads, F&& f) {
    threads = std::clamp(threads, 1u, 16u);
    if (threads == 1u || count < threads * 4u) {
        f(0u, count);
        return;
    }
    std::vector<std::thread> pool;
    const uint32_t chunk = (count + threads - 1) / threads;
    for (uint32_t t = 1; t < threads; ++t)
        if (t * chunk < count) pool.emplace_back([&, t] { f(t * chunk, std::min(count, (t + 1) * chunk)); });
    f(0u, std::min(count, chunk));
    for (auto& p : pool) p.join();
}
// Separable Gaussian with replicated borders over a w x h float plane.
inline void quadConvertBlur(const std::vector<float>& in, std::vector<float>& out, std::vector<float>& tmp, int w, int h,
                            float sigma, int radius, uint32_t threads) {
    std::vector<float> k;
    quadConvertKernel(sigma, radius, k);
    tmp.resize(in.size());
    out.resize(in.size());
    quadConvertParallel(uint32_t(h), threads, [&](uint32_t y0, uint32_t y1) {
        for (uint32_t y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                float s = 0.0f;
                for (int i = -radius; i <= radius; ++i) s += k[size_t(i + radius)] * in[size_t(y) * w + size_t(std::clamp(x + i, 0, w - 1))];
                tmp[size_t(y) * w + x] = s;
            }
    });
    quadConvertParallel(uint32_t(h), threads, [&](uint32_t y0, uint32_t y1) {
        for (uint32_t y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                float s = 0.0f;
                for (int i = -radius; i <= radius; ++i) s += k[size_t(i + radius)] * tmp[size_t(std::clamp(int(y) + i, 0, h - 1)) * w + x];
                out[size_t(y) * w + x] = s;
            }
    });
}
inline void quadConvertFilter3(const std::vector<float>& in, std::vector<float>& out, int w, int h, bool maximum, bool minimum) {
    out.resize(in.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float mx = -1e30f, mn = 1e30f, sum = 0.0f;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i) {
                    const float v = in[size_t(std::clamp(y + j, 0, h - 1)) * w + size_t(std::clamp(x + i, 0, w - 1))];
                    mx = std::max(mx, v);
                    mn = std::min(mn, v);
                    sum += v;
                }
            out[size_t(y) * w + x] = maximum ? mx : minimum ? mn : sum * (1.0f / 9.0f);  // neither: the mean
        }
}
}  // namespace detail

namespace detail {
// Per-cell colour test: how far the cell's own R/G and B/G ratios sit from the coarse ratios (relative), beyond
// kCellSigmas noise sigmas of the cell's block means; 0 within the noise. ns, nf: pixel variance model (variance =
// ns * level + nf, level above black); a cell's R and B are means of 4 pixels, its G of 8.
inline float quadConvertCellDeviation(float r, float g, float b, float lsR, float lsG, float lsB, float ns, float nf) {
    using Q = QuadConvert;
    const float eps = Q::kDarkRatioFloor;
    g = std::max(g, eps);
    r = std::max(r, 0.0f);
    b = std::max(b, 0.0f);
    const float vg = (ns * g + nf) * 0.125f, vr = (ns * r + nf) * 0.25f, vb = (ns * b + nf) * 0.25f;
    const float rsR = std::max(lsR / std::max(lsG, eps), 1e-3f), rsB = std::max(lsB / std::max(lsG, eps), 1e-3f);
    const float rR = r / g, rB = b / g, gg = vg / (g * g);
    const float sR = rR * std::sqrt(vr / std::max(r * r, 1.0f) + gg), sB = rB * std::sqrt(vb / std::max(b * b, 1.0f) + gg);
    const float hR = (std::fabs(rR - rsR) - Q::kCellSigmas * sR) / rsR, hB = (std::fabs(rB - rsB) - Q::kCellSigmas * sB) / rsB;
    return std::max(std::max(hR, hB), 0.0f);
}
// Green at a red/blue site (Hamilton-Adams): the directional average of the green neighbours plus the site's own
// colour Laplacian scaled to green (ratioGC = L_G / L_c, gain k = ratioGC / 4 clamped to [0, 1]); the direction with
// the smaller gradient + Laplacian wins, equal ones average. c: the site and its same-colour neighbours 2 px away
// (left, right, up, down); l, r, u, d: the green neighbours.
inline float quadConvertGreenAt(float c, float c2l, float c2r, float c2u, float c2d, float l, float r, float u, float d,
                                float ratioGC) {
    const float lh = 2.0f * c - c2l - c2r, lv = 2.0f * c - c2u - c2d;
    const float dh = std::fabs(l - r) + std::fabs(lh) * ratioGC, dv = std::fabs(u - d) + std::fabs(lv) * ratioGC;
    const float k = std::clamp(ratioGC, 0.0f, 4.0f) * 0.25f;
    const float gh = 0.5f * (l + r) + k * lh, gv = 0.5f * (u + d) + k * lv;
    return dh < dv ? gh : dv < dh ? gv : 0.5f * (gh + gv);
}
}  // namespace detail

// quad: RAW16 window after the gain field and disparity correction (what Detail read); detail: Detail's Bayer
// output of the same window; both width x height; out may alias neither. order: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
// (the quad's block order and the output's Bayer order). black: raw black level in codes. noiseSlope, noiseFloor:
// the frame's pixel variance model (QuadGainField; both 0: kNoiseSlope, kNoiseFloor).
inline void quadConvert(const uint16_t* quad, const uint16_t* detailIn, uint16_t* out, uint32_t width, uint32_t height,
                        uint32_t order, float black, float noiseSlope, float noiseFloor, uint32_t threads = 1) {
    using Q = QuadConvert;
    if (!quad || !detailIn || !out || width % 4 || height % 4 || width < 16 || height < 16 || order > 3) return;
    if (!(noiseSlope > 0.0f) && !(noiseFloor > 0.0f)) noiseSlope = Q::kNoiseSlope, noiseFloor = Q::kNoiseFloor;
    const int cw = int(width / 4), ch = int(height / 4);
    const size_t cells = size_t(cw) * ch;
    // Block parity ((y & 1) << 1 | (x & 1)) of the R and B blocks; green is the other two.
    static constexpr int kRy[4] = {0, 0, 1, 1}, kRx[4] = {0, 1, 0, 1}, kBy[4] = {1, 1, 0, 0}, kBx[4] = {1, 0, 1, 0};
    const int ry = kRy[order], rx = kRx[order], by = kBy[order], bx = kBx[order];
    const auto sample = [&](uint32_t x, uint32_t y) { return float(quad[size_t(y) * width + x]) - black; };
    // ---- cell statistics
    std::vector<float> R(cells), G(cells), B(cells), MX(cells);
    detail::quadConvertParallel(uint32_t(ch), threads, [&](uint32_t j0, uint32_t j1) {
        for (uint32_t j = j0; j < j1; ++j)
            for (uint32_t i = 0; i < uint32_t(cw); ++i) {
                float mean[2][2], mx = -1e30f;
                for (int a = 0; a < 2; ++a)
                    for (int b = 0; b < 2; ++b) {
                        const uint32_t x = 4 * i + 2 * b, y = 4 * j + 2 * a;
                        const float s0 = sample(x, y), s1 = sample(x + 1, y), s2 = sample(x, y + 1), s3 = sample(x + 1, y + 1);
                        mean[a][b] = 0.25f * ((s0 + s1) + (s2 + s3));
                        mx = std::max(std::max(mx, std::max(s0, s1)), std::max(s2, s3));
                    }
                // The two blocks that are neither R nor B.
                float g0, g1;
                if (ry == rx) g0 = mean[0][1], g1 = mean[1][0];  // R, B on the main diagonal
                else g0 = mean[0][0], g1 = mean[1][1];
                const size_t c = size_t(j) * cw + i;
                R[c] = mean[ry][rx];
                B[c] = mean[by][bx];
                G[c] = 0.5f * (g0 + g1);
                MX[c] = mx;
            }
    });
    for (auto* v : {&R, &G, &B, &MX}) detail::quadConvertQuantize(*v);
    // ---- smooth colour planes (coarse and fine)
    std::vector<float> tmp, Ls[3], Lf[3];
    const std::vector<float>* planes[3] = {&R, &G, &B};
    for (int c = 0; c < 3; ++c) {
        detail::quadConvertBlur(*planes[c], Ls[c], tmp, cw, ch, Q::kSigmaCoarse, Q::kRadCoarse, threads);
        detail::quadConvertBlur(*planes[c], Lf[c], tmp, cw, ch, Q::kSigmaFine, Q::kRadFine, threads);
    }
    // ---- colour-ratio disagreement (fine vs coarse; for the gate also the cell's own ratio vs coarse), luminance
    // structure (gradient above the cell-mean noise)
    std::vector<float> dis(cells), disCell(cells), Y(cells);
    for (size_t c = 0; c < cells; ++c) {
        const float eps = Q::kDarkRatioFloor;
        const float rsR = Ls[0][c] / std::max(Ls[1][c], eps), rsB = Ls[2][c] / std::max(Ls[1][c], eps);
        const float rfR = Lf[0][c] / std::max(Lf[1][c], eps), rfB = Lf[2][c] / std::max(Lf[1][c], eps);
        dis[c] = std::max(std::fabs(rfR / std::max(rsR, 1e-3f) - 1.0f), std::fabs(rfB / std::max(rsB, 1e-3f) - 1.0f));
        disCell[c] = std::max(dis[c], detail::quadConvertCellDeviation(R[c], G[c], B[c], Ls[0][c], Ls[1][c], Ls[2][c],
                                                                       noiseSlope, noiseFloor));
        Y[c] = (R[c] + 2.0f * G[c] + B[c]) * 0.25f;
    }
    for (int c = 0; c < 3; ++c) detail::quadConvertQuantize(Ls[c]), detail::quadConvertQuantize(Lf[c]);
    detail::quadConvertQuantize(dis);
    detail::quadConvertQuantize(disCell);
    std::vector<float> dis3, disCell3;
    detail::quadConvertFilter3(dis, dis3, cw, ch, true, false);
    detail::quadConvertFilter3(disCell, disCell3, cw, ch, true, false);
    std::vector<float> gx(cells), gy(cells);
    for (int j = 0; j < ch; ++j)
        for (int i = 0; i < cw; ++i) {
            const size_t c = size_t(j) * cw + i;
            gx[c] = i == 0 ? Y[c + 1] - Y[c] : i == cw - 1 ? Y[c] - Y[c - 1] : 0.5f * (Y[c + 1] - Y[c - 1]);
            gy[c] = j == 0 ? Y[c + cw] - Y[c] : j == ch - 1 ? Y[c] - Y[c - cw] : 0.5f * (Y[c + cw] - Y[c - cw]);
        }
    std::vector<float> structure(cells), clipMask(cells);
    for (size_t c = 0; c < cells; ++c) {
        const float gm = std::hypot(gx[c], gy[c]) * 2.0f;
        const float sg = std::sqrt(Q::kNoiseSlope * std::max(Y[c], 0.0f) + Q::kNoiseFloor) * 0.25f;
        structure[c] = gm / std::max(sg, 0.15f) > Q::kStructureThreshold ? 1.0f : 0.0f;
    }
    // Clipped: a sample code of 1020 or more (10-bit sensors; the cell maximum is black-subtracted).
    for (size_t c = 0; c < cells; ++c) clipMask[c] = MX[c] + black >= 1020.0f ? 1.0f : 0.0f;
    std::vector<float> struct3, struct33, clip3;
    detail::quadConvertFilter3(structure, struct3, cw, ch, true, false);
    detail::quadConvertFilter3(struct3, struct33, cw, ch, false, false);
    detail::quadConvertFilter3(clipMask, clip3, cw, ch, true, false);
    // Per-cell maps for the pixel pass: chroma weight, structure, chroma consistency.
    std::vector<float> wMap(cells), sMap(cells), dcMap(cells);
    for (size_t c = 0; c < cells; ++c) {
        float w = std::clamp(1.0f - disCell3[c] / Q::kDelta, 0.0f, 1.0f);
        if (clip3[c] > 0.0f) w = 0.0f;
        w *= std::clamp((Ls[1][c] - Q::kSnrLow) / (Q::kSnrHigh - Q::kSnrLow), 0.0f, 1.0f);
        wMap[c] = w;
        sMap[c] = std::clamp(struct33[c], 0.0f, 1.0f);
        dcMap[c] = std::clamp(1.0f - dis3[c] / Q::kDeltaChroma, 0.0f, 1.0f);
    }
    for (auto* v : {&wMap, &sMap, &dcMap}) detail::quadConvertQuantize(*v);
    // ---- pixel pass
    const auto up = [&](const std::vector<float>& a, int x0, int y0, float fx, float fy) {
        const float* p = a.data();
        const float top = p[size_t(y0) * cw + x0] * (1.0f - fx) + p[size_t(y0) * cw + x0 + 1] * fx;
        const float bot = p[size_t(y0 + 1) * cw + x0] * (1.0f - fx) + p[size_t(y0 + 1) * cw + x0 + 1] * fx;
        return top * (1.0f - fy) + bot * fy;
    };
    const auto det = [&](int x, int y) {  // Detail output, black removed, reflected at the window border
        const auto rf = [](int v, int n) { return v < 0 ? -v : v >= n ? 2 * n - 2 - v : v; };
        return float(detailIn[size_t(rf(y, int(height))) * width + size_t(rf(x, int(width)))]) - black;
    };
    detail::quadConvertParallel(height, threads, [&](uint32_t y0r, uint32_t y1r) {
        for (uint32_t y = y0r; y < y1r; ++y) {
            const float yy = (float(y) + 0.5f) * 0.25f - 0.5f;
            const int cy = std::clamp(int(std::floor(yy)), 0, ch - 2);
            const float fy = yy - float(cy);
            for (uint32_t x = 0; x < width; ++x) {
                const int oy = int(y & 1u), ox = int(x & 1u);
                const int cb = (oy == ry && ox == rx) ? 0 : (oy == by && ox == bx) ? 2 : 1;
                const float d = det(int(x), int(y));
                float result = d;
                if (cb != 1) {
                    const float xx = (float(x) + 0.5f) * 0.25f - 0.5f;
                    const int cx = std::clamp(int(std::floor(xx)), 0, cw - 2);
                    const float fx = xx - float(cx);
                    const float wco = up(wMap, cx, cy, fx, fy);
                    const float wc = up(sMap, cx, cy, fx, fy) * up(dcMap, cx, cy, fx, fy) * (1.0f - wco);
                    if (wco > 0.0f || wc > 0.0f) {
                        const int px = int(x), py = int(y);
                        const float lfc = up(Lf[cb], cx, cy, fx, fy), lfg = up(Lf[1], cx, cy, fx, fy);
                        const float ghat = detail::quadConvertGreenAt(
                            d, det(px - 2, py), det(px + 2, py), det(px, py - 2), det(px, py + 2), det(px - 1, py),
                            det(px + 1, py), det(px, py - 1), det(px, py + 1), lfg / std::max(lfc, Q::kDarkRatioFloor));
                        const float est = ghat * (lfc / std::max(lfg, Q::kDarkRatioFloor));
                        result = result * (1.0f - wco) + est * wco;
                        result = result * (1.0f - wc) + est * wc;
                    }
                }
                out[size_t(y) * width + x] = uint16_t(std::clamp(std::floor(result + black + 0.5f), 0.0f, 65535.0f));
            }
        }
    });
}

}  // namespace rawrcam::imaging
