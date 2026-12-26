#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

#include "imaging/QuadDisparity.h"

namespace rawrcam::imaging {

// Phase-detect disparity of a quad sensor with one on-chip lens per 2x2 block. The four pixels under a lens see
// different parts of the aperture, so each sees the image shifted along its side by an amount that depends on the
// depth: at the focus distance they sit on their own pixel positions, nearer they see it further apart, farther they
// see it closer together, down to all four seeing the same point (Xiaomi 17 Ultra 1x 50MP Q, sunlit beach: from
// about 0 px between the halves of a block for the far palms, through 1 px in focus, to 3 px for thatch close to the
// lens). A remosaic that takes the samples to be on their pixels turns the first into a 2-px staircase along sharp
// edges and the second into blocky 4-px bands along blurred ones.
//
// Rawr 17U fork (Dec 23), for the lenses that ask for it (CameraContextMetadata::photoPlacement: the 17 Ultra's 1x
// 50MP Q). Ed's correction (QuadDisparity.h, #166, #169), which every other lens keeps, measures the shift on soft
// edges and removes the split it explains; here the samples are put where they were seen, in both directions and at
// every sharpness.
//
// Per block of samples s0..s3 (s0 top left, s3 bottom right), mean m:
//  1. Splits dx = (s1 + s3) - (s0 + s2), dy = (s2 + s3) - (s0 + s1). m, dx and dy are taken on the green blocks (a
//     2-px quincunx, which does not alias like the 4-px lattice of one colour); red and blue blocks get the mean of
//     their four green neighbours. All three are smoothed with [1 2 1] x [1 2 1] / 16, and d is the central
//     difference of the smoothed m: a split of one pixel's worth of gradient is dx = d. On fine detail the difference over 4 px
//     reads low: for a sine of theta per block the in-focus split is 4 sin(theta / 4) / sin(theta) times it, taken
//     from t = 4 Laplacian^2 / gradient^2 (tan^2(theta / 2)) as 1 + 0.625 t / (1 + 0.165 t).
//  2. The separation sigma of the halves in pixels (1 = in focus) is regressed per axis over 3 x 3 cells of 4 x 4
//     blocks around each cell: sigma = (sum(w dx d) + r) / (sum(w d d) + r), w = 1 / (1 + pixel variance), 0 next to
//     clipped blocks and where the detail is too fine for the 2-px lattice (3 x 3 block sums of the smoothed m's
//     Laplacian^2 against its gradient^2), r = kPrior times the blocks in the window (flat areas read 1: nothing changes), then
//     (readings far below 0 are aliased texture: 1)
//     interpolated bilinearly between the four cells around the block.
//  3. Each sample moves to its own pixel along the image's slope: s_k += (1 - sigma) / 2 (ox gx + oy gy), offsets
//     o = (+-1, +-1), g the green slope per pixel at the block (a four-point difference over the blocks around it)
//     times the block's own level over the green's. Halves
//     seen far apart mean the image is blurred there: what a block still differs inside from that slope is no detail
//     and goes too (between kBlurLow and kBlurHigh). Fades out towards clipping. The block mean is kept.
//
// Mirrored expression for expression by native/raw_ingress/shaders/raw_placement.comp (passes 15 and 16).
struct QuadPlacement {
    static constexpr int kCell = 4;               // regression terms summed per 4 x 4 blocks
    static constexpr float kPrior = 0.02f;        // weight of "in focus" per block
    static constexpr float kMinSigma = -1.0f, kMaxSigma = 6.0f;
    static constexpr float kLostSigma = -0.7f, kTrustSigma = -0.4f;  // below: aliased texture
    static constexpr float kBlurLow = 1.5f, kBlurHigh = 2.25f;  // sigma: from here the block follows the slope alone
    static constexpr float kFineLow = 0.2f, kFineHigh = 0.5f;  // Laplacian^2 over gradient^2: too fine to measure
    static constexpr float kClipLow = 0.88f, kClipHigh = 0.94f;  // of white - black: the correction fades out between
    static constexpr float kMaxRatio = 8.0f;
    static constexpr float kMinGreen = 4.0f;      // DN above black
};

// In place on a RAW16 quad frame (width, height even). `black` and `white` are the raw levels (white 0: unknown, no
// clipping test); the noise model gives a pixel's variance as noiseSlope * max(level - black, 0) + noiseFloor.
inline void placeQuadSamples(uint16_t* raw, uint32_t width, uint32_t height, uint32_t order, float black,
                             float noiseSlope, float noiseFloor, uint32_t threads = 1, float white = 0.0f) {
    using D = QuadPlacement;
    if (!raw || width < 16 || height < 16 || width % 2 || height % 2) return;
    constexpr int C = D::kCell;
    const int bw = int(width / 2), bh = int(height / 2);
    const int cw = (bw + C - 1) / C, ch = (bh + C - 1) / C;
    const std::vector<uint16_t> src(raw, raw + size_t(width) * height);
    const auto at = [&](int x, int y) { return float(src[size_t(y) * width + size_t(x)]); };
    const bool clips = white > black;
    const float clipLow = clips ? black + D::kClipLow * (white - black) : 1e9f;
    const float clipHigh = clips ? black + D::kClipHigh * (white - black) : 2e9f;
    // Outside the frame the image is mirrored about the edge block (the green pattern goes on).
    const auto mirror = [](int v, int n) { return v < 0 ? -v : (v >= n ? 2 * n - 2 - v : v); };
    constexpr int kBand = 32;
    const int bands = (bh + kBand - 1) / kBand;
    constexpr int P = 4;  // padding, blocks
    const auto work = [&](int band) {
        const int b0 = band * kBand, b1 = std::min(bh, b0 + kBand);
        const int cr0 = std::max(0, b0 / C - 2), cr1 = std::min(ch, (b1 - 1) / C + 3);
        const int r0 = cr0 * C - P, r1 = std::min(bh, cr1 * C) + P;
        const int rows = r1 - r0, stride = bw + 2 * P;
        const auto idx = [&](int bx, int by) { return size_t(by - r0) * stride + size_t(bx + P); };
        std::vector<float> mean(size_t(rows) * stride), dx(mean.size()), dy(mean.size()), gm(mean.size()), gx(mean.size()),
            gy(mean.size()), sm(mean.size()), sx(mean.size()), sy(mean.size()), gradE(mean.size()), lapE(mean.size());
        for (int by = r0; by < r1; ++by)
            for (int bx = -P; bx < bw + P; ++bx) {
                const int x = 2 * mirror(bx, bw), y = 2 * mirror(by, bh);
                const float s0 = at(x, y), s1 = at(x + 1, y), s2 = at(x, y + 1), s3 = at(x + 1, y + 1);
                const size_t i = idx(bx, by);
                mean[i] = 0.25f * ((s0 + s1) + (s2 + s3));
                dx[i] = (s1 + s3) - (s0 + s2);
                dy[i] = (s2 + s3) - (s0 + s1);
            }
        const auto fill = [&](const std::vector<float>& in, std::vector<float>& out) {
            for (int by = r0 + 1; by < r1 - 1; ++by)
                for (int bx = 1 - P; bx < bw + P - 1; ++bx) {
                    const size_t i = idx(bx, by);
                    out[i] = quadGreenBlock(order, bx, by) ? in[i]
                                                           : 0.25f * ((in[i + 1] + in[i - 1]) + (in[i + stride] + in[i - stride]));
                }
        };
        fill(mean, gm);
        fill(dx, gx);
        fill(dy, gy);
        const auto smooth = [&](const std::vector<float>& in, std::vector<float>& out) {
            const auto row = [&](size_t i) { return (in[i - 1] + in[i + 1]) + 2.0f * in[i]; };
            for (int by = r0 + 2; by < r1 - 2; ++by)
                for (int bx = 2 - P; bx < bw + P - 2; ++bx) {
                    const size_t i = idx(bx, by);
                    out[i] = ((row(i - stride) + row(i + stride)) + 2.0f * row(i)) * 0.0625f;
                }
        };
        smooth(gm, sm);
        smooth(gx, sx);
        smooth(gy, sy);
        for (int by = r0 + 3; by < r1 - 3; ++by)
            for (int bx = 3 - P; bx < bw + P - 3; ++bx) {
                const size_t i = idx(bx, by);
                const float ex = 0.5f * (sm[i + 1] - sm[i - 1]), ey = 0.5f * (sm[i + stride] - sm[i - stride]);
                const float lap = sm[i] - 0.25f * ((sm[i + 1] + sm[i - 1]) + (sm[i + stride] + sm[i - stride]));
                gradE[i] = ex * ex + ey * ey;
                lapE[i] = lap * lap;
            }
        struct Terms {
            float px, qx, py, qy;
        };
        std::vector<Terms> cells(size_t(cr1 - cr0) * cw, Terms{0.0f, 0.0f, 0.0f, 0.0f});
        for (int cy = cr0; cy < cr1; ++cy)
            for (int cx = 0; cx < cw; ++cx) {
                Terms acc{0.0f, 0.0f, 0.0f, 0.0f};
                for (int by = cy * C; by < std::min(bh, cy * C + C); ++by)
                    for (int bx = cx * C; bx < std::min(bw, cx * C + C); ++bx) {
                        const size_t i = idx(bx, by);
                        float top = 0.0f, g2 = 0.0f, l2 = 0.0f;
                        for (int j = -1; j <= 1; ++j)
                            for (int k = -1; k <= 1; ++k) {
                                const size_t n = idx(bx + k, by + j);
                                top = std::max(top, mean[n]);
                                g2 += gradE[n];
                                l2 += lapE[n];
                            }
                        if (top >= clipLow) continue;
                        const float fine = std::clamp((D::kFineHigh * g2 - l2) / ((D::kFineHigh - D::kFineLow) * g2 + 1e-6f), 0.0f, 1.0f);
                        const float w = fine / (1.0f + (noiseSlope * std::max(sm[i] - black, 0.0f) + noiseFloor));
                        const float t = 4.0f * l2 / (g2 + 1e-6f);
                        const float gain = 0.5f * (1.0f + 0.625f * t / (1.0f + 0.165f * t));
                        const float ex = gain * (sm[i + 1] - sm[i - 1]), ey = gain * (sm[i + stride] - sm[i - stride]);
                        acc.px += w * (sx[i] * ex);
                        acc.qx += w * (ex * ex);
                        acc.py += w * (sy[i] * ey);
                        acc.qy += w * (ey * ey);
                    }
                cells[size_t(cy - cr0) * cw + cx] = acc;
            }
        // 3 x 3 cell window sums and the number of frame blocks they cover.
        const auto window = [&](int cx, int cy, int& n) {
            Terms acc{0.0f, 0.0f, 0.0f, 0.0f};
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i) {
                    const int qx = cx + i, qy = cy + j;
                    if (qx < 0 || qy < 0 || qx >= cw || qy >= ch) continue;
                    const Terms& t = cells[size_t(qy - cr0) * cw + qx];
                    acc.px += t.px;
                    acc.qx += t.qx;
                    acc.py += t.py;
                    acc.qy += t.qy;
                }
            n = (std::min(C * (cx + 2), bw) - std::max(C * (cx - 1), 0)) *
                (std::min(C * (cy + 2), bh) - std::max(C * (cy - 1), 0));
            return acc;
        };
        for (int by = b0; by < b1; ++by) {
            const float fy = (float(by) + 0.5f) * (1.0f / C) - 0.5f;
            const int cy0 = std::clamp(int(std::floor(fy)), 0, ch - 1), cy1 = std::min(cy0 + 1, ch - 1);
            const float ty = std::clamp(fy - float(cy0), 0.0f, 1.0f);
            for (int bx = 0; bx < bw; ++bx) {
                const float fx = (float(bx) + 0.5f) * (1.0f / C) - 0.5f;
                const int cx0 = std::clamp(int(std::floor(fx)), 0, cw - 1), cx1 = std::min(cx0 + 1, cw - 1);
                const float tx = std::clamp(fx - float(cx0), 0.0f, 1.0f);
                float sxc[4], syc[4];
                const int cxs[4] = {cx0, cx1, cx0, cx1}, cys[4] = {cy0, cy0, cy1, cy1};
                for (int k = 0; k < 4; ++k) {
                    int n = 0;
                    const Terms t = window(cxs[k], cys[k], n);
                    const float prior = D::kPrior * float(n);
                    sxc[k] = std::clamp((t.px + prior) / (t.qx + prior), D::kMinSigma, D::kMaxSigma);
                    syc[k] = std::clamp((t.py + prior) / (t.qy + prior), D::kMinSigma, D::kMaxSigma);
                }
                // A window that reads far below zero is texture aliased on the block lattice, not depth: in focus.
                for (float* c : {sxc, syc})
                    for (int k = 0; k < 4; ++k) {
                        const float trust = std::clamp((c[k] - D::kLostSigma) / (D::kTrustSigma - D::kLostSigma), 0.0f, 1.0f);
                        c[k] = 1.0f + trust * (c[k] - 1.0f);
                    }
                const float topX = sxc[0] + (sxc[1] - sxc[0]) * tx, bottomX = sxc[2] + (sxc[3] - sxc[2]) * tx;
                const float topY = syc[0] + (syc[1] - syc[0]) * tx, bottomY = syc[2] + (syc[3] - syc[2]) * tx;
                const float sigmaX = topX + (bottomX - topX) * ty, sigmaY = topY + (bottomY - topY) * ty;
                const size_t i = idx(bx, by);
                const int x = 2 * bx, y = 2 * by;
                const float s[4] = {at(x, y), at(x + 1, y), at(x, y + 1), at(x + 1, y + 1)};
                const float hi = std::max(std::max(s[0], s[1]), std::max(s[2], s[3]));
                const float fade = std::clamp((clipHigh - hi) / (clipHigh - clipLow), 0.0f, 1.0f);
                const float ratio = std::clamp((mean[i] - black) / std::max(gm[i] - black, D::kMinGreen), 0.0f, D::kMaxRatio);
                const float slopeX = (8.0f * (gm[i + 1] - gm[i - 1]) - (gm[i + 2] - gm[i - 2])) * (1.0f / 24.0f);
                const float slopeY = (8.0f * (gm[i + stride] - gm[i - stride]) - (gm[i + 2 * stride] - gm[i - 2 * stride])) * (1.0f / 24.0f);
                const float mx = fade * ratio * ((1.0f - sigmaX) * 0.5f) * slopeX;
                const float my = fade * ratio * ((1.0f - sigmaY) * 0.5f) * slopeY;
                const float blurX = fade * std::clamp((sigmaX - D::kBlurLow) / (D::kBlurHigh - D::kBlurLow), 0.0f, 1.0f);
                const float blurY = fade * std::clamp((sigmaY - D::kBlurLow) / (D::kBlurHigh - D::kBlurLow), 0.0f, 1.0f);
                const float cx = mx - blurX * ((((s[1] + s[3]) - (s[0] + s[2])) + 4.0f * mx) - 2.0f * ratio * slopeX) * 0.25f;
                const float cy = my - blurY * ((((s[2] + s[3]) - (s[0] + s[1])) + 4.0f * my) - 2.0f * ratio * slopeY) * 0.25f;
                const float cd = std::max(blurX, blurY) * ((s[0] + s[3]) - (s[1] + s[2])) * 0.25f;
                for (int k = 0; k < 4; ++k) {
                    const float ox = (k & 1) ? 1.0f : -1.0f, oy = (k & 2) ? 1.0f : -1.0f;
                    raw[size_t(y + (k >> 1)) * width + size_t(x + (k & 1))] =
                        uint16_t(std::clamp(std::floor(s[k] + (cx * ox + cy * oy - cd * ox * oy) + 0.5f), 0.0f, 65535.0f));
                }
            }
        }
    };
    threads = std::clamp(threads, 1u, 16u);
    std::vector<std::thread> pool;
    for (uint32_t t = 1; t < threads; ++t)
        pool.emplace_back([&, t] {
            for (int b = int(t); b < bands; b += int(threads)) work(b);
        });
    for (int b = 0; b < bands; b += int(threads)) work(b);
    for (auto& p : pool) p.join();
}

}  // namespace rawrcam::imaging
