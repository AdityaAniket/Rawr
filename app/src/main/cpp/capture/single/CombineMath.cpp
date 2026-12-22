// Rawr 17U fork: DOUBLE and DIPTYCH (see CombineMath.h).
#include "capture/single/CombineMath.h"

#include <algorithm>
#include <cmath>

namespace rawrcam::capture::combine {

namespace {
constexpr float kClipShare = 0.97f;  // of the range above black: at or past it a site counts as clipped

inline int site(uint32_t x, uint32_t y) { return int((y & 1u) * 2u + (x & 1u)); }

inline uint16_t toRaw(float v, float white) {
    return uint16_t(std::clamp(v + 0.5f, 0.0f, white));
}
}  // namespace

void blend(const Layout& L, const Frame& a, const Frame& b, uint16_t* out) {
    const uint32_t w = L.width, h = L.height;
    // a's colour as it would be under b's white balance: a neutral in a stays neutral.
    float toB[4];
    for (int s = 0; s < 4; ++s) toB[s] = b.gain[s] > 0 ? a.gain[s] / b.gain[s] : 1.0f;
    float rangeA[4], rangeB[4];
    for (int s = 0; s < 4; ++s) {
        rangeA[s] = std::max(1.0f, L.white - a.black[s]);
        rangeB[s] = std::max(1.0f, L.white - b.black[s]);
    }
    // White in b's balance: equal after its gains (the site with the smallest gain at full range, the others less).
    // Equal raw values would turn pink once the red and blue gains are applied.
    float gmin = 1e9f;
    for (int s = 0; s < 4; ++s) gmin = std::min(gmin, b.gain[s] > 0 ? b.gain[s] : 1.0f);
    float neutral[4];
    for (int s = 0; s < 4; ++s) neutral[s] = rangeB[s] * gmin / (b.gain[s] > 0 ? b.gain[s] : 1.0f);
    for (uint32_t y = 0; y < h; y += 2) {
        for (uint32_t x = 0; x < w; x += 2) {
            float va[4], vb[4];
            bool clipA = false, clipB = false;
            for (int s = 0; s < 4; ++s) {
                const uint32_t px = x + (s & 1), py = y + (s >> 1);
                const std::size_t i = std::size_t(py) * w + px;
                va[s] = std::max(0.0f, float(a.raw[i]) - a.black[s]);
                vb[s] = std::max(0.0f, float(b.raw[i]) - b.black[s]);
                clipA = clipA || va[s] >= kClipShare * rangeA[s];
                clipB = clipB || vb[s] >= kClipShare * rangeB[s];
            }
            for (int s = 0; s < 4; ++s) {
                // Both in b's range: a clipped block is white (neutral in b's balance), the rest a's level re-balanced.
                const float fa = clipA ? neutral[s] : va[s] * toB[s] * (rangeB[s] / rangeA[s]);
                const float fb = clipB ? neutral[s] : vb[s];
                const float v = 0.5f * (fa + fb);
                const uint32_t px = x + (s & 1), py = y + (s >> 1);
                out[std::size_t(py) * w + px] = toRaw(b.black[s] + std::min(v, rangeB[s]), L.white);
            }
        }
    }
}

void diptych(const Layout& L, const Frame& a, const Frame& b, uint32_t gap, uint16_t* out) {
    const uint32_t w = L.width, h = L.height;
    const uint32_t half = (w / 2) & ~1u;
    const uint32_t offset = (w / 4) & ~1u;  // where each frame's middle half starts
    gap = std::max(2u, (gap + 1) & ~1u);
    const uint32_t gapFrom = half - gap / 2, gapTo = half + gap / 2;
    for (uint32_t y = 0; y < h; ++y) {
        const std::size_t row = std::size_t(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            const int s = site(x, y);
            uint16_t v;
            if (x >= gapFrom && x < gapTo) {
                v = toRaw(b.black[s], L.white);  // the line: black
            } else if (x < half) {
                v = a.raw[row + x + offset];
            } else {
                v = b.raw[row + (x - half) + offset];
            }
            out[row + x] = v;
        }
    }
    // a's half keeps a's own black; b's metadata (black) describes the result, so a's half is moved onto b's black.
    for (uint32_t y = 0; y < h; ++y) {
        const std::size_t row = std::size_t(y) * w;
        for (uint32_t x = 0; x < std::min(gapFrom, half); ++x) {
            const int s = site(x, y);
            const float v = float(out[row + x]) - a.black[s] + b.black[s];
            out[row + x] = toRaw(v, L.white);
        }
    }
}

Preview preview(const Layout& L, const Frame& f, uint32_t maxWidth) {
    Preview p;
    const uint32_t qw = L.width / 2, qh = L.height / 2;  // 2x2 blocks
    if (qw == 0 || qh == 0) return p;
    const uint32_t step = std::max(1u, (qw + std::max(1u, maxWidth) - 1) / std::max(1u, maxWidth));
    p.width = qw / step;
    p.height = qh / step;
    if (p.width == 0 || p.height == 0) return p;
    std::vector<float> rgb(std::size_t(p.width) * p.height * 3, 0.0f);
    for (uint32_t py = 0; py < p.height; ++py)
        for (uint32_t px = 0; px < p.width; ++px) {
            float c[3] = {0, 0, 0};
            float n[3] = {0, 0, 0};
            // One 2x2 block per output pixel (its corner block): quick and enough for a ghost.
            const uint32_t bx = px * step * 2, by = py * step * 2;
            for (int s = 0; s < 4; ++s) {
                const uint32_t x = bx + (s & 1), y = by + (s >> 1);
                const float v = std::max(0.0f, float(f.raw[std::size_t(y) * L.width + x]) - f.black[s]) * f.gain[s];
                c[L.colour[s]] += v;
                n[L.colour[s]] += 1.0f;
            }
            float* o = &rgb[(std::size_t(py) * p.width + px) * 3];
            for (int k = 0; k < 3; ++k) o[k] = n[k] > 0 ? c[k] / n[k] : 0.0f;
        }
    // Scaled so the brightest 1% sit at white, then a display gamma.
    std::vector<float> luma(std::size_t(p.width) * p.height);
    for (std::size_t i = 0; i < luma.size(); ++i) luma[i] = 0.25f * rgb[i * 3] + 0.5f * rgb[i * 3 + 1] + 0.25f * rgb[i * 3 + 2];
    std::vector<float> sorted = luma;
    const std::size_t k = std::min(sorted.size() - 1, std::size_t(double(sorted.size()) * 0.99));
    std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(k), sorted.end());
    const float top = std::max(1e-3f, sorted[k]);
    p.rgba.resize(std::size_t(p.width) * p.height * 4);
    for (std::size_t i = 0; i < luma.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            const float v = std::clamp(rgb[i * 3 + c] / top, 0.0f, 1.0f);
            p.rgba[i * 4 + c] = uint8_t(std::lround(std::pow(v, 1.0f / 2.2f) * 255.0f));
        }
        p.rgba[i * 4 + 3] = 255;
    }
    return p;
}

}  // namespace rawrcam::capture::combine
