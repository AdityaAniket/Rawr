#pragma once
// Hot pixel repair for quad (2 x 2 same-colour block) RAW. A defect lights one pixel of a block, or two (a pair sharing a
// readout), far above the block's other pixels, above every pixel of its colour in the 8 nearest same-colour blocks (4 px
// away: an edge or a line through the block continues into them), while the 12 pixels around the block stay near their
// colour's local level (the lens spreads any real light past one block). Two detections are combined:
//  - per frame, strict: strong defects, including those that blink (random telegraph noise: on in some frames only);
//  - steady: weak defects that are on in most frames, which one frame's noise hides: pixels a relaxed per-frame test lists in
//    enough of the burst's frames (steadyQuadDefects; a sensor defect keeps its pixel index however the camera moves).
// A repaired pixel takes the mean of its block's unflagged pixels. Without this the reference frame's defects merge at its full
// weight and show as small coloured dots (a remosaic to Bayer happens to smooth them away).
// The GPU twin is native/raw_ingress/shaders/raw_remosaic.comp pass 18 (quad out), expression for expression.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace rawrcam::imaging {

struct QuadHotOptions {
    float sigmas = 6.0f;     // flagged pixels exceed the block background by this many noise sigmas ...
    float ratio = 3.0f;      // ... and by (ratio - 1) x the background level
    float ringShare = 0.25f;  // ring pixels may rise above their colour's local level by this share of the excess (+ 3 sigma)
};

// Finds defect pixels in one image (a frame, or the burst mean with varianceScale = 1 / frames). noiseSlope / noiseFloor:
// variance in DN^2 = noiseSlope * (value - black) + noiseFloor, for one frame. Returns raw pixel indices, sorted.
template <typename T>
std::vector<std::uint32_t> findQuadHotPixels(const T* img, std::uint32_t width, std::uint32_t height, float black, float noiseSlope,
                                             float noiseFloor, float varianceScale = 1.0f, std::uint32_t threads = 1,
                                             QuadHotOptions opt = {}) {
    if (!img || width < 16 || height < 16 || (width | height) & 1u) return {};
    const std::uint32_t blockRows = height / 2u, blockCols = width / 2u;
    threads = std::max(1u, std::min(threads, blockRows));
    std::vector<std::vector<std::uint32_t>> found(threads);
    std::vector<std::thread> pool;
    const auto at = [&](int y, int x) { return float(img[std::size_t(y) * width + std::size_t(x)]) - black; };
    for (std::uint32_t t = 0; t < threads; ++t)
        pool.emplace_back([&, t] {
            const std::uint32_t b0 = std::max(3u, blockRows * t / threads), b1 = std::min(blockRows - 3u, blockRows * (t + 1) / threads);
            float local[4][16];
            for (std::uint32_t by = b0; by < b1; ++by)
                for (std::uint32_t bx = 3; bx + 3 < blockCols; ++bx) {
                    const int x0 = int(2 * bx), y0 = int(2 * by);
                    const std::uint32_t idx[4] = {std::uint32_t(y0) * width + x0, std::uint32_t(y0) * width + x0 + 1,
                                                  std::uint32_t(y0 + 1) * width + x0, std::uint32_t(y0 + 1) * width + x0 + 1};
                    float v[4];
                    int order[4] = {0, 1, 2, 3};
                    for (int i = 0; i < 4; ++i) v[i] = float(img[idx[i]]) - black;
                    std::sort(order, order + 4, [&](int a, int b) { return v[a] < v[b] || (v[a] == v[b] && a < b); });  // as the GPU
                    // Cheap in-block test first: one flagged pixel (the brightest), then a pair (the two brightest).
                    for (int flagged = 1; flagged <= 2; ++flagged) {
                        // Samples are whole codes minus the black (quarter codes at most): the ratio and agreement tests
                        // are written without a division so they hold exactly (ties are common) on the CPU and the GPU.
                        const float n = float(4 - flagged), dimmer = v[order[4 - flagged]];  // the dimmer flagged pixel
                        float sum = 0.0f;
                        for (int i = 0; i < 4 - flagged; ++i) sum += v[order[i]];
                        sum = std::max(0.0f, sum);
                        const float background = sum / n, excess = dimmer - background;
                        const float sigma = std::sqrt(std::max(0.0f, (noiseSlope * background + noiseFloor) * varianceScale));
                        if (excess <= opt.sigmas * sigma || dimmer * n <= opt.ratio * sum) continue;
                        // unflagged pixels disagree (an edge): spread > excess / 2
                        if (2.0f * n * (v[order[3 - flagged]] - v[order[0]]) > dimmer * n - sum) continue;
                        // Above every same-colour pixel of the 8 nearest same-colour blocks (an edge or line continues there).
                        float sameMax = -1e30f;
                        for (int dby = -2; dby <= 2; dby += 2)
                            for (int dbx = -2; dbx <= 2; dbx += 2) {
                                if (dbx == 0 && dby == 0) continue;
                                for (int j = 0; j < 2; ++j)
                                    for (int i = 0; i < 2; ++i)
                                        sameMax = std::max(sameMax, at(y0 + 2 * dby + j, x0 + 2 * dbx + i));
                            }
                        if (v[order[4 - flagged]] <= sameMax) continue;
                        // Each ring colour's local level: the median over the 7 x 7 blocks around (minus the centre 3 x 3), one
                        // pixel per block. Block colour repeats every 2 blocks, so class = block parity relative to the centre.
                        int count[4] = {0, 0, 0, 0};
                        for (int dby = -3; dby <= 3; ++dby)
                            for (int dbx = -3; dbx <= 3; ++dbx) {
                                if (std::abs(dby) <= 1 && std::abs(dbx) <= 1) continue;
                                const int c = (dby & 1) * 2 + (dbx & 1);
                                if (c == 0 || count[c] >= 16) continue;
                                local[c][count[c]++] = at(y0 + 2 * dby + ((dbx + 3) & 1), x0 + 2 * dbx + ((dby + 3) & 1));
                            }
                        float level[4] = {0, 0, 0, 0};
                        for (int c = 1; c < 4; ++c) {
                            std::nth_element(local[c], local[c] + count[c] / 2, local[c] + count[c]);
                            level[c] = local[c][count[c] / 2];
                        }
                        const float allowed = opt.ringShare * excess + 3.0f * sigma;
                        bool dark = true;
                        for (int dy = -1; dy <= 2 && dark; ++dy)
                            for (int dx = -1; dx <= 2; ++dx) {
                                if (dx >= 0 && dx <= 1 && dy >= 0 && dy <= 1) continue;
                                const int c = ((dy < 0 || dy > 1) ? 2 : 0) + ((dx < 0 || dx > 1) ? 1 : 0);
                                if (at(y0 + dy, x0 + dx) - level[c] > allowed) {
                                    dark = false;
                                    break;
                                }
                            }
                        if (!dark) break;  // lit ring: real detail (a pair test would only be laxer)
                        for (int i = 4 - flagged; i < 4; ++i) found[t].push_back(idx[order[i]]);
                        break;
                    }
                }
        });
    for (auto& th : pool) th.join();
    std::vector<std::uint32_t> out;
    for (const auto& f : found) out.insert(out.end(), f.begin(), f.end());
    std::sort(out.begin(), out.end());
    return out;
}

// Steady defects without a burst mean: pixels listed (by a relaxed per-frame test) in at least minFrames frames' lists.
// Each list sorted; a sensor defect stays at the same pixel index however the camera moves.
inline std::vector<std::uint32_t> steadyQuadDefects(const std::vector<std::vector<std::uint32_t>>& perFrame, std::uint32_t minFrames) {
    std::vector<std::uint32_t> all;
    for (const auto& f : perFrame) all.insert(all.end(), f.begin(), f.end());
    std::sort(all.begin(), all.end());
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < all.size();) {
        std::size_t j = i;
        while (j < all.size() && all[j] == all[i]) ++j;
        if (j - i >= minFrames) out.push_back(all[i]);
        i = j;
    }
    return out;
}

// Sets each listed pixel to the mean of its block's unlisted pixels (sorted list; a fully listed block is left alone).
inline void repairQuadPixels(std::uint16_t* raw, std::uint32_t width, const std::vector<std::uint32_t>& pixels) {
    const auto listed = [&](std::uint32_t i) { return std::binary_search(pixels.begin(), pixels.end(), i); };
    for (const auto p : pixels) {
        const std::uint32_t y0 = (p / width) & ~1u, x0 = (p % width) & ~1u;
        float sum = 0.0f;
        int n = 0;
        for (std::uint32_t dy = 0; dy < 2; ++dy)
            for (std::uint32_t dx = 0; dx < 2; ++dx) {
                const std::uint32_t i = (y0 + dy) * width + x0 + dx;
                if (!listed(i)) sum += raw[i], ++n;
            }
        if (n) raw[p] = static_cast<std::uint16_t>(std::lround(sum / float(n)));
    }
}

// repairQuadPixels on a frame reached one block at a time (a journal file): io(x0, y0, codes, write) reads (write false)
// or writes back (write true) the block's four codes, row-major. Only blocks holding a listed pixel are touched; returns
// how many were written.
template <typename Io>
std::size_t repairQuadPixelsBlockwise(std::uint32_t width, const std::vector<std::uint32_t>& pixels, Io&& io) {
    std::vector<std::uint64_t> blocks;  // (block index << 4) | listed positions
    blocks.reserve(pixels.size());
    for (const auto p : pixels) {
        const std::uint32_t y = p / width, x = p % width;
        const std::uint64_t block = std::uint64_t(y / 2u) * ((width + 1u) / 2u) + x / 2u;
        blocks.push_back((block << 4) | (1u << ((y & 1u) * 2u + (x & 1u))));
    }
    std::sort(blocks.begin(), blocks.end());
    std::size_t written = 0;
    const std::uint32_t blocksPerRow = (width + 1u) / 2u;
    for (std::size_t i = 0; i < blocks.size();) {
        const std::uint64_t block = blocks[i] >> 4;
        std::uint32_t mask = 0;
        for (; i < blocks.size() && (blocks[i] >> 4) == block; ++i) mask |= std::uint32_t(blocks[i] & 15u);
        if (mask == 15u) continue;  // fully listed: left alone, as repairQuadPixels
        const std::uint32_t x0 = std::uint32_t(block % blocksPerRow) * 2u, y0 = std::uint32_t(block / blocksPerRow) * 2u;
        std::uint16_t codes[4];
        io(x0, y0, codes, false);
        float sum = 0.0f;
        int n = 0;
        for (int k = 0; k < 4; ++k)
            if (!(mask & (1u << k))) sum += codes[k], ++n;
        const auto fill = static_cast<std::uint16_t>(std::lround(sum / float(n)));
        for (int k = 0; k < 4; ++k)
            if (mask & (1u << k)) codes[k] = fill;
        io(x0, y0, codes, true);
        ++written;
    }
    return written;
}

}  // namespace rawrcam::imaging
