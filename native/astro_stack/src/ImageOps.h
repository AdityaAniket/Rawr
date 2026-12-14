#pragma once
// Small CPU image helpers for the astro stacker (float, row-major, w x h).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace rawr::astro_stack::detail {

inline unsigned threadCount(unsigned wanted) {
    if (wanted) return wanted;
    const unsigned hw = std::thread::hardware_concurrency();
    return hw ? std::min(hw, 8u) : 4u;
}

// Runs fn(y0, y1) over [0, rows) in contiguous blocks on `threads` threads.
inline void parallelRows(std::uint32_t rows, unsigned threads, const std::function<void(std::uint32_t, std::uint32_t)>& fn) {
    threads = std::max(1u, std::min<unsigned>(threads, rows ? rows : 1));
    if (threads == 1) {
        fn(0, rows);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(threads);
    const std::uint32_t block = (rows + threads - 1) / threads;
    for (unsigned t = 0; t < threads; ++t) {
        const std::uint32_t y0 = t * block, y1 = std::min(rows, y0 + block);
        if (y0 >= y1) break;
        pool.emplace_back([&fn, y0, y1] { fn(y0, y1); });
    }
    for (auto& th : pool) th.join();
}

inline float medianOf(std::vector<float>& v) {
    if (v.empty()) return 0.0f;
    const std::size_t m = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(m), v.end());
    float hi = v[m];
    if (v.size() % 2) return hi;
    const float lo = *std::max_element(v.begin(), v.begin() + std::ptrdiff_t(m));
    return 0.5f * (lo + hi);
}

// Robust sigma (1.4826 MAD) of a sample of values.
inline float robustSigma(std::vector<float> v) {
    if (v.empty()) return 0.0f;
    const float med = medianOf(v);
    for (auto& x : v) x = std::fabs(x - med);
    return 1.4826f * medianOf(v);
}

inline void gaussianBlur(std::vector<float>& img, std::uint32_t w, std::uint32_t h, float sigma, unsigned threads) {
    if (sigma <= 0.0f || !w || !h) return;
    const int r = std::max(1, int(std::ceil(3.0f * sigma)));
    std::vector<float> k(std::size_t(2 * r + 1));
    float sum = 0;
    for (int i = -r; i <= r; ++i) sum += k[std::size_t(i + r)] = std::exp(-0.5f * float(i * i) / (sigma * sigma));
    for (auto& x : k) x /= sum;
    std::vector<float> tmp(img.size());
    parallelRows(h, threads, [&](std::uint32_t y0, std::uint32_t y1) {
        for (std::uint32_t y = y0; y < y1; ++y) {
            const float* src = &img[std::size_t(y) * w];
            float* dst = &tmp[std::size_t(y) * w];
            for (std::uint32_t x = 0; x < w; ++x) {
                float acc = 0;
                for (int i = -r; i <= r; ++i) {
                    const int xx = std::clamp(int(x) + i, 0, int(w) - 1);
                    acc += k[std::size_t(i + r)] * src[xx];
                }
                dst[x] = acc;
            }
        }
    });
    parallelRows(h, threads, [&](std::uint32_t y0, std::uint32_t y1) {
        for (std::uint32_t y = y0; y < y1; ++y) {
            float* dst = &img[std::size_t(y) * w];
            for (std::uint32_t x = 0; x < w; ++x) {
                float acc = 0;
                for (int i = -r; i <= r; ++i) {
                    const int yy = std::clamp(int(y) + i, 0, int(h) - 1);
                    acc += k[std::size_t(i + r)] * tmp[std::size_t(yy) * w + x];
                }
                dst[x] = acc;
            }
        }
    });
}

// Mean over a (2r+1)^2 box, clamped at the borders (separable running sums).
inline std::vector<float> boxMean(const std::vector<float>& img, std::uint32_t w, std::uint32_t h, int r, unsigned threads) {
    std::vector<double> tmp(img.size());
    std::vector<float> out(img.size());
    parallelRows(h, threads, [&](std::uint32_t y0, std::uint32_t y1) {
        for (std::uint32_t y = y0; y < y1; ++y) {
            const float* src = &img[std::size_t(y) * w];
            double* dst = &tmp[std::size_t(y) * w];
            for (std::uint32_t x = 0; x < w; ++x) {
                const int a = std::max(0, int(x) - r), b = std::min(int(w) - 1, int(x) + r);
                double s = 0;
                for (int i = a; i <= b; ++i) s += src[i];
                dst[x] = s / double(b - a + 1);
            }
        }
    });
    parallelRows(h, threads, [&](std::uint32_t y0, std::uint32_t y1) {
        for (std::uint32_t y = y0; y < y1; ++y) {
            const int a = std::max(0, int(y) - r), b = std::min(int(h) - 1, int(y) + r);
            for (std::uint32_t x = 0; x < w; ++x) {
                double s = 0;
                for (int i = a; i <= b; ++i) s += tmp[std::size_t(i) * w + x];
                out[std::size_t(y) * w + x] = float(s / double(b - a + 1));
            }
        }
    });
    return out;
}

// Max over a (2r+1)^2 square (separable).
inline std::vector<float> maxFilter(const std::vector<float>& img, std::uint32_t w, std::uint32_t h, int r) {
    std::vector<float> tmp(img.size()), out(img.size());
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            float m = -INFINITY;
            for (int i = std::max(0, int(x) - r); i <= std::min(int(w) - 1, int(x) + r); ++i)
                m = std::max(m, img[std::size_t(y) * w + std::size_t(i)]);
            tmp[std::size_t(y) * w + x] = m;
        }
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            float m = -INFINITY;
            for (int i = std::max(0, int(y) - r); i <= std::min(int(h) - 1, int(y) + r); ++i)
                m = std::max(m, tmp[std::size_t(i) * w + x]);
            out[std::size_t(y) * w + x] = m;
        }
    return out;
}

// Morphology with a disc of radius r on a small image.
inline std::vector<float> discFilter(const std::vector<float>& img, std::uint32_t w, std::uint32_t h, int r, bool dilate) {
    std::vector<float> out(img.size());
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            float m = dilate ? -INFINITY : INFINITY;
            for (int dy = -r; dy <= r; ++dy) {
                const int yy = int(y) + dy;
                if (yy < 0 || yy >= int(h)) continue;
                for (int dx = -r; dx <= r; ++dx) {
                    if (dx * dx + dy * dy > r * r) continue;
                    const int xx = int(x) + dx;
                    if (xx < 0 || xx >= int(w)) continue;
                    const float v = img[std::size_t(yy) * w + std::size_t(xx)];
                    m = dilate ? std::max(m, v) : std::min(m, v);
                }
            }
            out[std::size_t(y) * w + x] = m;
        }
    return out;
}

// Closing (dilate, then erode) by a disc of radius r. The image is first extended by r with its edge values, so a
// region that does not reach the border is not glued to it by the erosion missing pixels outside.
inline std::vector<float> discClose(const std::vector<float>& img, std::uint32_t w, std::uint32_t h, int r) {
    const std::uint32_t pw = w + 2 * std::uint32_t(r), ph = h + 2 * std::uint32_t(r);
    std::vector<float> pad(std::size_t(pw) * ph);
    for (std::uint32_t y = 0; y < ph; ++y)
        for (std::uint32_t x = 0; x < pw; ++x) {
            const int sx = std::clamp(int(x) - r, 0, int(w) - 1), sy = std::clamp(int(y) - r, 0, int(h) - 1);
            pad[std::size_t(y) * pw + x] = img[std::size_t(sy) * w + std::size_t(sx)];
        }
    pad = discFilter(discFilter(pad, pw, ph, r, true), pw, ph, r, false);
    std::vector<float> out(img.size());
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) out[std::size_t(y) * w + x] = pad[std::size_t(y + std::uint32_t(r)) * pw + x + std::uint32_t(r)];
    return out;
}

// Bilinear resize (pixel centres aligned).
inline std::vector<float> resize(const std::vector<float>& img, std::uint32_t w, std::uint32_t h, std::uint32_t ow,
                                 std::uint32_t oh) {
    std::vector<float> out(std::size_t(ow) * oh);
    const float sx = float(w) / float(ow), sy = float(h) / float(oh);
    for (std::uint32_t y = 0; y < oh; ++y) {
        const float fy = std::clamp((float(y) + 0.5f) * sy - 0.5f, 0.0f, float(h - 1));
        const std::uint32_t y0 = std::uint32_t(fy), y1 = std::min(y0 + 1, h - 1);
        const float wy = fy - float(y0);
        for (std::uint32_t x = 0; x < ow; ++x) {
            const float fx = std::clamp((float(x) + 0.5f) * sx - 0.5f, 0.0f, float(w - 1));
            const std::uint32_t x0 = std::uint32_t(fx), x1 = std::min(x0 + 1, w - 1);
            const float wx = fx - float(x0);
            const float top = img[std::size_t(y0) * w + x0] * (1 - wx) + img[std::size_t(y0) * w + x1] * wx;
            const float bot = img[std::size_t(y1) * w + x0] * (1 - wx) + img[std::size_t(y1) * w + x1] * wx;
            out[std::size_t(y) * ow + x] = top * (1 - wy) + bot * wy;
        }
    }
    return out;
}

// Guided filter (He et al.): p smoothed while following the edges of guide I.
inline std::vector<float> guidedFilter(const std::vector<float>& I, const std::vector<float>& p, std::uint32_t w,
                                       std::uint32_t h, int r, float eps, unsigned threads) {
    const std::size_t n = I.size();
    std::vector<float> Ip(n), II(n);
    for (std::size_t i = 0; i < n; ++i) {
        Ip[i] = I[i] * p[i];
        II[i] = I[i] * I[i];
    }
    const auto mI = boxMean(I, w, h, r, threads), mp = boxMean(p, w, h, r, threads);
    const auto mIp = boxMean(Ip, w, h, r, threads), mII = boxMean(II, w, h, r, threads);
    std::vector<float> a(n), b(n);
    for (std::size_t i = 0; i < n; ++i) {
        a[i] = (mIp[i] - mI[i] * mp[i]) / (mII[i] - mI[i] * mI[i] + eps);
        b[i] = mp[i] - a[i] * mI[i];
    }
    const auto ma = boxMean(a, w, h, r, threads), mb = boxMean(b, w, h, r, threads);
    std::vector<float> q(n);
    for (std::size_t i = 0; i < n; ++i) q[i] = ma[i] * I[i] + mb[i];
    return q;
}

}  // namespace rawr::astro_stack::detail
