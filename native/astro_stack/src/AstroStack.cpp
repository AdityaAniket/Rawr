// Astro stack: hot pixels from the run, stars matched to the reference, a star-aligned (sky) and a fixed (ground)
// stack with per-pixel median / MAD rejection, and a sky mask that joins them. See AstroStack.h for credits and
// tools/astro for the Python reference.
//
// The frames are never all in memory: each pass reads them in row windows (strips), so a 16-frame 12 MP run needs
// the strip buffers plus the full-resolution sky and ground results.
#include "rawr/astro_stack/AstroStack.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <stdexcept>

#include "Align.h"
#include "Geometry.h"
#include "ImageOps.h"
#include "Look.h"

namespace rawr::astro_stack {
// Rawr 17U fork (Config::clipSoft): 0 below minShare of clipped frames, 1 when every frame clipped, smooth between.
static inline float softClipWeight(float share, float minShare) {
    if (minShare >= 1.0f) return share >= 1.0f ? 1.0f : 0.0f;
    const float t = std::clamp((share - minShare) / (1.0f - minShare), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
using namespace detail;

namespace {
std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

// Insertion sort for short arrays (std::sort on them trips GCC's -Warray-bounds).
inline void sortSmall(float* v, int n) {
    for (int i = 1; i < n; ++i) {
        const float x = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            --j;
        }
        v[j + 1] = x;
    }
}

inline float medianSorted(const float* v, int n) { return n % 2 ? v[n / 2] : 0.5f * (v[n / 2 - 1] + v[n / 2]); }

// Same-colour neighbours are 2 px away; at the image border they mirror inward on the same colour.
inline int mirror(int v, int n) {
    if (v < 0) return -v;
    if (v >= n) return 2 * (n - 1) - v;
    return v;
}

// A window of rows [y0, y1) of one frame.
struct Rows {
    int y0 = 0, y1 = 0;
    std::vector<std::uint16_t> codes;
    const std::uint16_t* row(int y, std::uint32_t w) const { return &codes[std::size_t(y - y0) * w]; }
};

struct Reader {
    const ReadRows& read;
    std::uint32_t w, h;
    std::uint64_t bytes = 0;
    void fill(std::uint32_t i, int y0, int y1, Rows& r) {
        y0 = std::max(0, y0);
        y1 = std::min(int(h), y1);
        r.y0 = y0;
        r.y1 = std::max(y0, y1);
        r.codes.resize(std::size_t(r.y1 - r.y0) * w);
        if (r.y1 > r.y0) read(i, std::uint32_t(y0), std::uint32_t(r.y1 - r.y0), r.codes.data());
        bytes += std::uint64_t(r.codes.size()) * 2;
    }
};

// Residual of pixel (x, y) against the median of its 8 same-colour neighbours; the window holds rows y-2..y+2 (or
// the image border).
inline float residualAt(const Rows& r, std::uint32_t w, std::uint32_t h, int x, int y) {
    float nb[8];
    int k = 0;
    for (int dy = -2; dy <= 2; dy += 2)
        for (int dx = -2; dx <= 2; dx += 2) {
            if (!dx && !dy) continue;
            nb[k++] = r.row(mirror(y + dy, int(h)), w)[mirror(x + dx, int(w))];
        }
    sortSmall(nb, 8);
    return float(r.row(y, w)[x]) - 0.5f * (nb[3] + nb[4]);
}

// Hot pixels in the window's rows [ya, yb) replaced by the median of their same-colour neighbours that are not hot.
void conceal(Rows& r, std::uint32_t w, std::uint32_t h, const std::vector<std::uint8_t>& isHot, int ya, int yb) {
    ya = std::max(ya, r.y0);
    yb = std::min(yb, r.y1);
    std::vector<std::pair<std::size_t, std::uint16_t>> fixes;
    float nb[8];
    for (int y = ya; y < yb; ++y)
        for (int x = 0; x < int(w); ++x) {
            if (!isHot[std::size_t(y) * w + std::size_t(x)]) continue;
            int k = 0;
            for (int pass = 0; pass < 2 && !k; ++pass)
                for (int dy = -2; dy <= 2; dy += 2)
                    for (int dx = -2; dx <= 2; dx += 2) {
                        if (!dx && !dy) continue;
                        const int yy = mirror(y + dy, int(h)), xx = mirror(x + dx, int(w));
                        if (yy < r.y0 || yy >= r.y1) continue;
                        if (pass == 0 && isHot[std::size_t(yy) * w + std::size_t(xx)]) continue;
                        nb[k++] = r.row(yy, w)[xx];
                    }
            if (!k) continue;
            sortSmall(nb, k);
            fixes.push_back({std::size_t(y - r.y0) * w + std::size_t(x), std::uint16_t(std::lround(medianSorted(nb, k)))});
        }
    for (const auto& [i, v] : fixes) r.codes[i] = v;
}

// Bilinear sample of frame window r at reference CFA pixel (x, y) through inv (reference -> frame), on the pixel's own
// colour plane. False outside the frame or the window.
inline bool sampleWarped(const Rows& r, std::uint32_t w, const WarpGrid& warp, int x, int y, float& out,
                         int resample, float clipCode, bool& clipped) {
    double qx, qy;
    warp.apply(double(x), double(y), qx, qy);
    const int px = x & 1, py = y & 1;
    const double u = (qx - px) * 0.5, v = (qy - py) * 0.5;  // plane coordinates
    const int u0 = int(std::floor(u)), v0 = int(std::floor(v));
    const int ya = 2 * v0 + py, yb = ya + 2;
    const int xa = 2 * u0 + px, xb = xa + 2;
    const float fu = float(u - u0), fv = float(v - v0);
    if (resample == 1 && xa - 2 >= 0 && xb + 2 < int(w) && ya - 2 >= r.y0 && yb + 2 < r.y1) {
        // Catmull-Rom on the colour plane (4 x 4 same-colour samples), clamped to the four nearest.
        auto wts = [](float t, float* c) {
            const float t2 = t * t, t3 = t2 * t;
            c[0] = 0.5f * (-t3 + 2 * t2 - t);
            c[1] = 0.5f * (3 * t3 - 5 * t2 + 2);
            c[2] = 0.5f * (-3 * t3 + 4 * t2 + t);
            c[3] = 0.5f * (t3 - t2);
        };
        float cu[4], cv[4];
        wts(fu, cu);
        wts(fv, cv);
        float acc = 0, lo = 1e30f, hi = -1e30f;
        for (int j = 0; j < 4; ++j) {
            const std::uint16_t* row = r.row(ya + 2 * (j - 1), w);
            float rowAcc = 0;
            for (int i = 0; i < 4; ++i) {
                const float s = float(row[xa + 2 * (i - 1)]);
                rowAcc += cu[i] * s;
                if ((i == 1 || i == 2) && (j == 1 || j == 2)) {
                    lo = std::min(lo, s);
                    hi = std::max(hi, s);
                    if (s >= clipCode) clipped = true;
                }
            }
            acc += cv[j] * rowAcc;
        }
        out = std::clamp(acc, lo, hi);
        return true;
    }
    if (xa < 0 || xb >= int(w) || ya < r.y0 || yb >= r.y1) return false;
    const std::uint16_t* r0 = r.row(ya, w);
    const std::uint16_t* r1 = r.row(yb, w);
    if (float(std::max({r0[xa], r0[xb], r1[xa], r1[xb]})) >= clipCode) clipped = true;
    out = (float(r0[xa]) * (1 - fu) + float(r0[xb]) * fu) * (1 - fv) + (float(r1[xa]) * (1 - fu) + float(r1[xb]) * fu) * fv;
    return true;
}

// Rejection around the median (Siril-style, MAD as the scale): the mean of the kept values, and the plain variance
// of all of them (how much the stack moves here, for the sky mask).
inline void clipStack(float* v, int n, float k, float floorSigma, float& mean, float& rawVar) {
    if (n <= 0) {
        mean = 0;
        rawVar = 1e30f;
        return;
    }
    double s = 0, s2 = 0;
    for (int i = 0; i < n; ++i) {
        s += v[i];
        s2 += double(v[i]) * v[i];
    }
    const double m = s / n;
    rawVar = float(std::max(0.0, s2 / n - m * m));
    if (n < 3) {
        mean = float(m);
        return;
    }
    sortSmall(v, n);
    const float med = medianSorted(v, n);
    float dev[64];
    for (int i = 0; i < n; ++i) dev[i] = std::fabs(v[i] - med);
    sortSmall(dev, n);
    const float sigma = std::max(1.4826f * medianSorted(dev, n), floorSigma);
    double ks = 0;
    int kn = 0;
    for (int i = 0; i < n; ++i)
        if (std::fabs(v[i] - med) <= k * sigma) {
            ks += v[i];
            ++kn;
        }
    mean = kn ? float(ks / kn) : med;
}

// Star (binned) to CFA coordinates and back.
inline double binToCfa(double v) { return 2.0 * v + 0.5; }
inline double cfaToBin(double v) { return (v - 0.5) * 0.5; }

// Binned-coordinate affine (stars) to CFA coordinates: binned pixel X sits at CFA 2X + 0.5.
Affine toCfa(const Affine& m) {
    Affine r = m;
    r.c = 2.0 * m.c + 0.5 - 0.5 * (m.a + m.b);
    r.f = 2.0 * m.f + 0.5 - 0.5 * (m.d + m.e);
    return r;
}
}  // namespace

Result stack(const Config& cfg, std::uint32_t frameCount, const ReadRows& read, const Log& log) {
    const auto t0 = std::chrono::steady_clock::now();
    auto say = [&](const std::string& s) {
        if (log) log(s);
    };
    const std::uint32_t W = cfg.width, H = cfg.height, N = frameCount;
    if (!W || !H || (W & 1u) || (H & 1u)) throw std::runtime_error("astro_stack: bad size");
    if (N < 2 || N > 64) throw std::runtime_error("astro_stack: 2..64 frames");
    if (cfg.reference >= N) throw std::runtime_error("astro_stack: bad reference");
    if (!read) throw std::runtime_error("astro_stack: no frame source");
    const unsigned T = threadCount(cfg.threads);
    const std::size_t P = std::size_t(W) * H;
    const std::uint32_t W2 = W / 2, H2 = H / 2;
    const std::uint32_t strip = std::max(16u, cfg.stripRows & ~1u);
    auto blackAt = [&](int x, int y) { return cfg.black[(y & 1) * 2 + (x & 1)]; };
    Reader reader{read, W, H};
    std::vector<Rows> win(N);

    Result result;
    result.frames.resize(N);

    // ---- Pass 1 (strips): hot pixels. Each frame's residual against its same-colour neighbours; hot where the
    // temporal median of the residual is above the stacked frame's noise and the four adjacent pixels are dark
    // (a real point of light is spread over them by the lens).
    std::vector<std::uint8_t> isHot(P, 0);
    float noise = 0;
    {
        std::vector<float> rmed(cfg.combine != 3 ? P : 0);
        // The pixel's temporal median code: the local level a spike is judged against.
        std::vector<std::uint16_t> vmed(cfg.combine != 3 ? P : 0);
        std::vector<std::vector<float>> diffs(N);
        // Long exp. handheld (Dec 12, the user's sink test: this pass took 8.8 of 14.6 s): short daylight frames at a
        // low ISO, shaken between frames, so a hot pixel lands on a different spot of the scene in each frame and
        // averages away; the learned map (HotPixelMemory) fixes the known ones. Only the noise is measured, on every
        // eighth strip.
        const bool hotSearch = cfg.combine != 3;
        for (std::uint32_t y0 = 0, s = 0; y0 < H; y0 += strip, ++s) {
            const std::uint32_t y1 = std::min(H, y0 + strip);
            if (!hotSearch && s % 8 != 0) continue;
            for (std::uint32_t i = 0; i < N; ++i) {
                reader.fill(i, int(y0) - 2, int(y1) + 2, win[i]);
                for (std::uint32_t y = y0; y < y1; y += 16) {
                    const std::uint16_t* r = win[i].row(int(y), W);
                    for (std::uint32_t x = 0; x + 2 < W; x += 16) diffs[i].push_back(float(r[x + 2]) - float(r[x]));
                }
            }
            if (hotSearch) parallelRows(y1 - y0, T, [&](std::uint32_t a, std::uint32_t b) {
                float v[64];
                for (std::uint32_t y = y0 + a; y < y0 + b; ++y)
                    for (std::uint32_t x = 0; x < W; ++x) {
                        for (std::uint32_t i = 0; i < N; ++i) v[i] = residualAt(win[i], W, H, int(x), int(y));
                        sortSmall(v, int(N));
                        rmed[std::size_t(y) * W + x] = medianSorted(v, int(N));
                        for (std::uint32_t i = 0; i < N; ++i) v[i] = float(win[i].row(int(y), W)[x]);
                        sortSmall(v, int(N));
                        vmed[std::size_t(y) * W + x] = std::uint16_t(std::lround(medianSorted(v, int(N))));
                    }
            });
        }
        std::vector<float> noises;
        for (auto& d : diffs) noises.push_back(robustSigma(std::move(d)) / std::sqrt(2.0f));
        noise = medianOf(noises);
        const float thr = cfg.hotSigma * noise * 1.25f / std::sqrt(float(N));
        // A hot pixel adds a fixed amount of dark signal, so it shows on a dark sky or ground and vanishes into a lit
        // surface. Scene detail grows with the light instead: on lit edges and fine texture (the Dec 6 candle test) the
        // residual test alone took single colour sites out of real detail, leaving green / red dots. So the spike must
        // be a fair share of the local level, and nothing in a clipped area is touched.
        const float clipCode = 0.9f * cfg.white;
        auto spikeStandsOut = [&](std::size_t p, float m) {
            // The neighbours' level (code minus the spike): a saturated hot pixel on a dark sky is still a hot pixel.
            const float around = float(vmed[p]) - m;
            if (around >= clipCode) return false;
            const float level = std::max(0.0f, around - blackAt(int(p % W), int(p / W)));
            return m >= 0.25f * level;
        };
        // Isolation: a real point of light is spread over its adjacent pixels by the lens, a hot pixel is not. On the
        // X14U a hot pixel often leaks ~30% into one adjacent pixel (seen in the DCG and RAW10 darks and the Dec 6
        // candle test), so the test is on the second-brightest adjacent pixel, and the leak is taken as hot with it.
        for (std::uint32_t y = 0; y < (hotSearch ? H : 0u); ++y)
            for (std::uint32_t x = 0; x < W; ++x) {
                const std::size_t p = std::size_t(y) * W + x;
                const float m = rmed[p];
                if (m <= thr || !spikeStandsOut(p, m)) continue;
                float adj[4] = {x > 0 ? rmed[p - 1] : -INFINITY, x + 1 < W ? rmed[p + 1] : -INFINITY,
                                y > 0 ? rmed[p - W] : -INFINITY, y + 1 < H ? rmed[p + W] : -INFINITY};
                sortSmall(adj, 4);
                if (adj[2] >= 0.25f * m) continue;  // second brightest of the four
                isHot[p] = 1;
                ++result.hotPixels;
            }
        // The leaks: an adjacent pixel above the threshold next to a hot pixel, dimmer than it.
        std::vector<std::size_t> grow;
        for (std::uint32_t y = 0; y < (hotSearch ? H : 0u); ++y)
            for (std::uint32_t x = 0; x < W; ++x) {
                const std::size_t p = std::size_t(y) * W + x;
                if (isHot[p] || rmed[p] <= thr || !spikeStandsOut(p, rmed[p])) continue;
                const std::size_t nbs[4] = {x > 0 ? p - 1 : p, x + 1 < W ? p + 1 : p, y > 0 ? p - W : p,
                                            y + 1 < H ? p + W : p};
                for (std::size_t q : nbs)
                    if (q != p && isHot[q] && rmed[q] > rmed[p]) {
                        grow.push_back(p);
                        break;
                    }
            }
        for (std::size_t p : grow) isHot[p] = 1;
        result.hotPixels += std::uint32_t(grow.size());
        say(fmt("ASTRO_HOT frames=%u noise=%.2f hot=%u ppm=%.0f", N, double(noise), result.hotPixels,
                1e6 * double(result.hotPixels) / double(P)));
    }
    const float range = std::max(1.0f, cfg.white - 0.25f * (cfg.black[0] + cfg.black[1] + cfg.black[2] + cfg.black[3]));
    result.frameNoise = noise / range;

    // ---- Long exp. handheld (Dec 12): each frame aligned to the middle one, then averaged.
    if (cfg.combine == 3) {
        const std::uint32_t ref = std::min(cfg.reference, N - 1);
        const float b4 = 0.25f * (cfg.black[0] + cfg.black[1] + cfg.black[2] + cfg.black[3]);
        // Half-size luma: one value per 2 x 2 CFA group, relative to the range.
        auto half = [&](std::uint32_t i) {
            Rows full;
            reader.fill(i, 0, int(H), full);
            Gray g;
            g.w = int(W / 2);
            g.h = int(H / 2);
            g.v.resize(std::size_t(g.w) * g.h);
            parallelRows(std::uint32_t(g.h), T, [&](std::uint32_t a, std::uint32_t b) {
                for (std::uint32_t y = a; y < b; ++y) {
                    const std::uint16_t* r0 = full.row(int(2 * y), W);
                    const std::uint16_t* r1 = full.row(int(2 * y + 1), W);
                    for (int x = 0; x < g.w; ++x)
                        g.v[std::size_t(y) * g.w + x] =
                            ((float(r0[2 * x]) + r0[2 * x + 1] + r1[2 * x] + r1[2 * x + 1]) * 0.25f - b4) / range;
                }
            });
            return g;
        };
        const Gray ref2 = half(ref);
        const Gray ref4 = halve(ref2);
        const Gray ref8 = halve(ref4);
        std::vector<WarpGrid> warps(N);
        std::vector<std::uint32_t> used{ref};
        result.frames[ref].aligned = true;
        const double cxN = W / 2.0, cyN = H / 2.0, norm = double(W);
        for (std::uint32_t i = 0; i < N; ++i) {
            if (i == ref) continue;
            const Gray f2 = half(i);
            const auto fit = alignHandheld(ref2, ref4, ref8, f2, W, H);
            auto& rep = result.frames[i];
            rep.aligned = fit.aligned;
            rep.inliers = fit.inliers;
            rep.residualPx = fit.residualPx;
            rep.rotationDeg = fit.rotationDeg;
            rep.shiftX = fit.shiftX;
            rep.shiftY = fit.shiftY;
            say(fmt("HANDHELD_ALIGN frame=%u tiles=%u inliers=%u aligned=%d residualPx=%.2f rotDeg=%.3f shift=%.1f,%.1f", i,
                    fit.tiles, fit.inliers, fit.aligned ? 1 : 0, double(fit.residualPx), double(fit.rotationDeg),
                    double(fit.shiftX), double(fit.shiftY)));
            if (!fit.aligned) continue;
            const Homography Hm = fit.H;
            warps[i].build(W, H, [&](double x, double y, double& ox, double& oy) {
                double X, Y;
                if (!Hm.apply((x - cxN) / norm, (y - cyN) / norm, X, Y)) {
                    ox = x;
                    oy = y;
                    return;
                }
                ox = X * norm + cxN;
                oy = Y * norm + cyN;
            });
            used.push_back(i);
        }
        result.alignedFrames = std::uint32_t(used.size());
        const float clipCode = cfg.clipFraction > 0 ? cfg.clipFraction * cfg.white : 1e30f;
        const std::uint16_t fullScale = std::uint16_t(std::clamp(std::lround(cfg.white * cfg.outputScale), 0L, 65535L));
        result.cfa.assign(P, 0);
        std::atomic<std::uint32_t> clippedCount{0};
        std::vector<Rows> fw(N);
        for (std::uint32_t y0 = 0; y0 < H; y0 += strip) {
            const std::uint32_t y1 = std::min(H, y0 + strip);
            for (std::uint32_t i : used) {
                if (i == ref) {
                    reader.fill(i, int(y0) - 2, int(y1) + 2, fw[i]);
                    conceal(fw[i], W, H, isHot, int(y0), int(y1));
                    continue;
                }
                double lo, hi;
                warps[i].rowRange(y0, y1, lo, hi);
                const int ya = std::max(0, int(std::floor(lo)) - 8), yb = std::min(int(H), int(std::ceil(hi)) + 9);
                if (yb <= ya) {
                    fw[i] = Rows{};
                    continue;
                }
                reader.fill(i, ya - 2, yb + 2, fw[i]);
                conceal(fw[i], W, H, isHot, ya, yb);
            }
            const std::uint32_t quadRows = (y1 - y0 + 1) / 2;
            parallelRows(quadRows, T, [&](std::uint32_t a, std::uint32_t b) {
                for (std::uint32_t qy = a; qy < b; ++qy) {
                    const std::uint32_t y = y0 + 2 * qy;
                    for (std::uint32_t x = 0; x < W; x += 2) {
                        float out[4];
                        std::size_t px[4];
                        int n = 0;
                        bool clipped = false;
                        float clipShare = 0.0f;  // Rawr 17U fork: the group's largest share of clipped samples
                        for (std::uint32_t dy = 0; dy < 2; ++dy)
                            for (std::uint32_t dx = 0; dx < 2; ++dx) {
                                if (x + dx >= W || y + dy >= H) continue;
                                const int xx = int(x + dx), yy = int(y + dy);
                                px[n] = std::size_t(yy) * W + std::size_t(xx);
                                const float bl = blackAt(xx, yy);
                                double sum = 0;
                                int m = 0, nClip = 0;
                                for (std::uint32_t i : used) {
                                    float s;
                                    bool c = false;
                                    if (i == ref) {
                                        s = float(fw[i].row(yy, W)[xx]);
                                        c = s >= clipCode;
                                    } else if (!sampleWarped(fw[i], W, warps[i], xx, yy, s, cfg.resample, clipCode, c)) {
                                        continue;
                                    }
                                    if (c) ++nClip;
                                    sum += s - bl;
                                    ++m;
                                }
                                out[n] = m ? float(sum / m) : 0.0f;
                                // Clipped in enough of the samples: the whole 2 x 2 group goes to full scale (white,
                                // not green: green clips first).
                                if (nClip >= 2 && float(nClip) >= cfg.clipMinShare * float(m)) clipped = true;
                                if (nClip >= 2 && m > 0) clipShare = std::max(clipShare, float(nClip) / float(m));
                                out[n] += bl;
                                ++n;
                            }
                        for (int j = 0; j < n; ++j) {
                            if (cfg.clipSoft) {
                                const float w = softClipWeight(clipShare, cfg.clipMinShare);
                                const float code = out[j] * cfg.outputScale;
                                result.cfa[px[j]] = std::uint16_t(
                                    std::clamp(std::lround(code + w * (float(fullScale) - code)), 0L, 65535L));
                                if (w >= 0.5f) clippedCount.fetch_add(1, std::memory_order_relaxed);
                            } else if (clipped) {
                                result.cfa[px[j]] = fullScale;
                                clippedCount.fetch_add(1, std::memory_order_relaxed);
                            } else {
                                result.cfa[px[j]] = std::uint16_t(std::clamp(std::lround(out[j] * cfg.outputScale), 0L, 65535L));
                            }
                        }
                    }
                }
            });
        }
        result.clippedOut = clippedCount.load();
        result.bytesRead = reader.bytes;
        result.totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        say(fmt("MOTION_STACK combine=handheld frames=%u aligned=%u hot=%u clippedOut=%u noise=%.5f totalMs=%.0f", N,
                result.alignedFrames, result.hotPixels, result.clippedOut, double(result.frameNoise), result.totalMs));
        return result;
    }

    // ---- Motion (Dec 10): average or lighten, no alignment (tripod), hot pixels concealed.
    if (cfg.combine == 1 || cfg.combine == 2) {
        const bool lighten = cfg.combine == 2;
        const float clipCode = cfg.clipFraction > 0 ? cfg.clipFraction * cfg.white : 1e30f;
        const std::uint16_t fullScale = std::uint16_t(std::clamp(std::lround(cfg.white * cfg.outputScale), 0L, 65535L));
        result.cfa.assign(P, 0);
        std::atomic<std::uint32_t> clippedCount{0};
        for (std::uint32_t y0 = 0; y0 < H; y0 += strip) {
            const std::uint32_t y1 = std::min(H, y0 + strip);
            for (std::uint32_t i = 0; i < N; ++i) {
                reader.fill(i, int(y0) - 2, int(y1) + 2, win[i]);
                conceal(win[i], W, H, isHot, int(y0), int(y1));
            }
            // Dec 10 (user's LIGHT TRAILS test: flat green patches on reflections, colour speckle along bright
            // edges): every decision is made per 2x2 CFA group, not per pixel. A group clips as a whole (green clips
            // first in white light: green alone at full scale over averaged red / blue read pure green), and lighten
            // takes all four of a group's values from the same frame (each pixel picking its own brightest frame mixed
            // moments into one colour).
            const std::uint32_t quadRows = (y1 - y0 + 1) / 2;  // strip and y0 are even
            parallelRows(quadRows, T, [&](std::uint32_t a, std::uint32_t b) {
                float v[4][64];
                float tmp[64], L[64];
                for (std::uint32_t qy = a; qy < b; ++qy) {
                    const std::uint32_t y = y0 + 2 * qy;
                    for (std::uint32_t x = 0; x < W; x += 2) {
                        std::size_t px[4];
                        float bl[4], avg[4];
                        int nClip[4] = {0, 0, 0, 0};
                        int n = 0;
                        for (std::uint32_t dy = 0; dy < 2; ++dy)
                            for (std::uint32_t dx = 0; dx < 2; ++dx) {
                                if (x + dx >= W || y + dy >= H) continue;
                                px[n] = std::size_t(y + dy) * W + x + dx;
                                bl[n] = blackAt(int(x + dx), int(y + dy));
                                double sum = 0;
                                for (std::uint32_t i = 0; i < N; ++i) {
                                    const float raw = float(win[i].row(int(y + dy), W)[x + dx]);
                                    if (raw >= clipCode) ++nClip[n];
                                    v[n][i] = raw - bl[n];
                                    sum += v[n][i];
                                }
                                avg[n] = float(sum / N);
                                ++n;
                            }
                        float out[4];
                        for (int j = 0; j < n; ++j) out[j] = avg[j];
                        // Clipped in enough frames (as Astro): the group is a steady clipped light.
                        bool clipped = false;
                        for (int j = 0; j < n; ++j)
                            if (nClip[j] >= 2 && float(nClip[j]) >= cfg.clipMinShare * float(N)) clipped = true;
                        if (lighten) {
                            // Something passed: the group's brightest frame (by its summed level) above the group's
                            // typical level by more than 4 robust sigmas (floor: the frame noise of the summed pixels).
                            std::uint32_t kmax = 0;
                            for (std::uint32_t i = 0; i < N; ++i) {
                                L[i] = 0;
                                for (int j = 0; j < n; ++j) L[i] += v[j][i];
                                if (L[i] > L[kmax]) kmax = i;
                            }
                            const float lmax = L[kmax];
                            for (std::uint32_t i = 0; i < N; ++i) tmp[i] = L[i];
                            sortSmall(tmp, int(N));
                            const float lmed = medianSorted(tmp, int(N));
                            for (std::uint32_t i = 0; i < N; ++i) tmp[i] = std::fabs(L[i] - lmed);
                            sortSmall(tmp, int(N));
                            const float sigma =
                                std::max(0.5f * noise * std::sqrt(float(n)), 1.4826f * medianSorted(tmp, int(N)));
                            const float rise = lmax - lmed;
                            if (rise > 4.0f * sigma) {
                                // The same share of every channel's rise in that frame: its colour kept. (A trail in
                                // one frame of N ends at about its own brightness, less the 4 sigma margin.)
                                const float f = (rise - 4.0f * sigma) / rise;
                                for (int j = 0; j < n; ++j) {
                                    for (std::uint32_t i = 0; i < N; ++i) tmp[i] = v[j][i];
                                    sortSmall(tmp, int(N));
                                    const float med = medianSorted(tmp, int(N));
                                    out[j] = std::max(avg[j], med + f * (v[j][kmax] - med));
                                }
                                // The brightest moment clipped anywhere in the group: the group is full scale.
                                for (int j = 0; j < n; ++j)
                                    if (v[j][kmax] + bl[j] >= clipCode) clipped = true;
                            }
                        }
                        float clipShare = 0.0f;  // Rawr 17U fork: the group's largest share of clipped frames
                        for (int j = 0; j < n; ++j)
                            if (nClip[j] >= 2) clipShare = std::max(clipShare, float(nClip[j]) / float(N));
                        for (int j = 0; j < n; ++j) {
                            if (cfg.clipSoft && !lighten) {
                                const float w = softClipWeight(clipShare, cfg.clipMinShare);
                                const float code = (out[j] + bl[j]) * cfg.outputScale;
                                result.cfa[px[j]] = std::uint16_t(
                                    std::clamp(std::lround(code + w * (float(fullScale) - code)), 0L, 65535L));
                                if (w >= 0.5f) clippedCount.fetch_add(1, std::memory_order_relaxed);
                            } else if (clipped) {
                                result.cfa[px[j]] = fullScale;
                                clippedCount.fetch_add(1, std::memory_order_relaxed);
                            } else {
                                result.cfa[px[j]] =
                                    std::uint16_t(std::clamp(std::lround((out[j] + bl[j]) * cfg.outputScale), 0L, 65535L));
                            }
                        }
                    }
                }
            });
        }
        result.clippedOut = clippedCount.load();
        result.bytesRead = reader.bytes;
        result.totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        say(fmt("MOTION_STACK combine=%s frames=%u hot=%u clippedOut=%u noise=%.5f totalMs=%.0f",
                lighten ? "lighten" : "average", N, result.hotPixels, result.clippedOut, double(result.frameNoise),
                result.totalMs));
        return result;
    }

    // ---- Pass 2 (whole frames): stars on each frame's binned luma.
    std::vector<std::vector<Star>> stars(N);
    {
        Rows full;
        std::vector<float> luma(std::size_t(W2) * H2);
        const float b = 0.25f * (cfg.black[0] + cfg.black[1] + cfg.black[2] + cfg.black[3]);
        for (std::uint32_t i = 0; i < N; ++i) {
            reader.fill(i, 0, int(H), full);
            conceal(full, W, H, isHot, 0, int(H));
            for (std::uint32_t y = 0; y < H2; ++y) {
                const std::uint16_t* r0 = full.row(int(2 * y), W);
                const std::uint16_t* r1 = full.row(int(2 * y + 1), W);
                for (std::uint32_t x = 0; x < W2; ++x)
                    luma[std::size_t(y) * W2 + x] =
                        0.25f * (float(r0[2 * x]) + float(r0[2 * x + 1]) + float(r1[2 * x]) + float(r1[2 * x + 1])) - b;
            }
            stars[i] = detectStars(luma, W2, H2, cfg.maxStars);
            result.frames[i].stars = std::uint32_t(stars[i].size());
        }
    }

    // ---- Alignment: every frame's stars onto the reference's. First an affine from triangle matching (robust, needs
    // no model), then (Dec 7) the lens and a homography per frame fitted on the star pairs it gives.
    std::vector<Affine> inv(N);  // reference CFA -> frame CFA (affine)
    const std::uint32_t ref = cfg.reference;
    for (std::uint32_t i = 0; i < N; ++i) {
        auto& rep = result.frames[i];
        if (i == ref) {
            rep.aligned = true;
            rep.inliers = rep.stars;
            continue;
        }
        Affine m;
        std::uint32_t inl = 0;
        float res = 0;
        rep.aligned = matchStars(stars[i], stars[ref], m, inl, res);
        rep.inliers = inl;
        rep.residualPx = 2.0f * res;
        if (rep.aligned) {
            rep.toReference = toCfa(m);
            inv[i] = rep.toReference.inverse();
            rep.rotationDeg = float(std::atan2(m.d, m.a) * 180.0 / 3.14159265358979323846);
            rep.shiftX = float(rep.toReference.c);
            rep.shiftY = float(rep.toReference.f);
        }
    }
    Lens lens;
    lens.f = cfg.focalPx > 0 ? double(cfg.focalPx) : 2725.0 / 4096.0 * double(W);
    lens.cx = cfg.centerX >= 0 ? double(cfg.centerX) : 0.5 * double(W - 1);
    lens.cy = cfg.centerY >= 0 ? double(cfg.centerY) : 0.5 * double(H - 1);
    if (cfg.geometry >= 2 && !cfg.estimateDistortion) {
        lens.k1 = cfg.k1;
        lens.k2 = cfg.k2;
    }
    // Star pairs (frame star, reference star) per aligned frame, in binned coordinates: through the affine with a
    // loose tolerance (the corners are off it by the lens and the projection), then through the fitted model.
    struct StarPair {
        Star frame, ref;
    };
    std::vector<std::vector<StarPair>> pairs(N);
    std::vector<Homography> homs(N);  // reference -> frame, normalized undistorted
    const double rMax = std::hypot(std::max(lens.cx, double(W) - lens.cx), std::max(lens.cy, double(H) - lens.cy));
    auto unique = [&](std::vector<StarPair>& v, const std::vector<double>& d) {
        // One frame star per reference star: the closest.
        std::vector<std::size_t> order(v.size());
        for (std::size_t k = 0; k < order.size(); ++k) order[k] = k;
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return d[a] < d[b]; });
        std::vector<StarPair> out;
        for (std::size_t k : order) {
            bool taken = false;
            for (const auto& q : out)
                if (q.ref.x == v[k].ref.x && q.ref.y == v[k].ref.y) taken = true;
            if (!taken) out.push_back(v[k]);
        }
        v.swap(out);
    };
    auto nearestStar = [](const std::vector<Star>& list, double x, double y, double& d2) {
        std::size_t best = 0;
        d2 = 1e30;
        for (std::size_t k = 0; k < list.size(); ++k) {
            const double dx = list[k].x - x, dy = list[k].y - y, e = dx * dx + dy * dy;
            if (e < d2) {
                d2 = e;
                best = k;
            }
        }
        return best;
    };
    for (std::uint32_t i = 0; i < N; ++i) {
        if (i == ref || !result.frames[i].aligned) continue;
        const Affine& toRef = result.frames[i].toReference;
        std::vector<StarPair> v;
        std::vector<double> dist;
        for (const auto& st : stars[i]) {
            double x, y, d2;
            toRef.apply(binToCfa(st.x), binToCfa(st.y), x, y);
            const std::size_t j = nearestStar(stars[ref], cfaToBin(x), cfaToBin(y), d2);
            if (d2 < 4.0 * 4.0) {
                v.push_back({st, stars[ref][j]});
                dist.push_back(d2);
            }
        }
        unique(v, dist);
        pairs[i] = std::move(v);
    }
    // Fit every frame's homography for a lens; the cost is the trimmed mean square residual over all pairs.
    auto toPP = [&](const StarPair& p, const Lens& L) {
        PointPair q{};
        L.toNorm(binToCfa(p.ref.x), binToCfa(p.ref.y), q.x, q.y);
        L.toNorm(binToCfa(p.frame.x), binToCfa(p.frame.y), q.X, q.Y);
        return q;
    };
    bool projective = false;  // the first fit (for the log) is the affine; the model fits follow cfg.geometry
    auto fitAll = [&](const Lens& L, std::vector<Homography>& out, std::vector<double>* allRes,
                      std::vector<double>* outerRes) -> double {
        std::vector<double> sq;
        for (std::uint32_t i = 0; i < N; ++i) {
            if (i == ref || pairs[i].size() < 8) continue;
            std::vector<PointPair> pp;
            for (const auto& p : pairs[i]) pp.push_back(toPP(p, L));
            std::vector<double> res;
            if (!fitRobust(pp, out[i], res, 0.75 / L.f, projective)) continue;
            for (std::size_t k = 0; k < res.size(); ++k) {
                const double px = res[k] * L.f;  // CFA pixels
                sq.push_back(px * px);
                if (allRes) allRes->push_back(px);
                const double r = std::hypot(binToCfa(pairs[i][k].ref.x) - L.cx, binToCfa(pairs[i][k].ref.y) - L.cy);
                if (outerRes && r > 0.67 * rMax) outerRes->push_back(px);
            }
        }
        if (sq.empty()) return 1e30;
        std::sort(sq.begin(), sq.end());
        const std::size_t keep = std::max<std::size_t>(1, sq.size() * 8 / 10);
        double s = 0;
        for (std::size_t k = 0; k < keep; ++k) s += sq[k];
        return s / double(keep);
    };
    auto median = [](std::vector<double> v) {
        if (v.empty()) return 0.0;
        std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
        return v[v.size() / 2];
    };
    std::vector<double> outer0;
    {
        // The affine alone, for the log (how far the corners were off before).
        std::vector<Homography> tmp(N);
        Lens flat = lens;
        flat.k1 = flat.k2 = 0;
        fitAll(flat, tmp, nullptr, &outer0);
        projective = cfg.geometry >= 1;
    }
    // How far the sky moved over the run (Dec 8): the largest displacement of the frame's corners and centre under
    // any frame's affine. Under a few pixels the sky can't be told from the ground (a cloudy night: the "stars" are
    // fixed lamps): no lens estimate and no look then.
    double skyMotion = 0;
    for (std::uint32_t i = 0; i < N; ++i) {
        if (i == ref || !result.frames[i].aligned) continue;
        for (const double px : {0.0, 0.5 * W, double(W - 1)})
            for (const double py : {0.0, 0.5 * H, double(H - 1)}) {
                double qx, qy;
                inv[i].apply(px, py, qx, qy);
                skyMotion = std::max(skyMotion, std::hypot(qx - px, qy - py));
            }
    }
    result.skyMotionPx = float(skyMotion);
    const bool skyMoved = skyMotion >= double(cfg.minSkyMotionPx);
    double cost0 = 0, cost = 0;
    if (cfg.geometry >= 1) {
        auto estimateK1 = [&]() {
            Lens L = lens;
            L.k1 = L.k2 = 0;
            cost0 = fitAll(L, homs, nullptr, nullptr);
            double bestK = 0, best = cost0;
            for (double k = -0.25; k <= 0.2501; k += 0.01) {
                L.k1 = k;
                const double c = fitAll(L, homs, nullptr, nullptr);
                if (c < best) {
                    best = c;
                    bestK = k;
                }
            }
            // Bounds fixed before the loop (Dec 8: the bound read bestK, which moves inside it: it walked to 0.46).
            const double kLo = bestK - 0.01, kHi = bestK + 0.01001;
            for (double k = kLo; k <= kHi; k += 0.001) {
                L.k1 = k;
                const double c = fitAll(L, homs, nullptr, nullptr);
                if (c < best) {
                    best = c;
                    bestK = k;
                }
            }
            // Keep it only when it clearly explains the stars better (a short run barely moves: no evidence).
            lens.k1 = (best < 0.8 * cost0 && std::fabs(bestK) > 0.004) ? bestK : 0.0;
            lens.k2 = 0;
        };
        for (int round = 0; round < 2; ++round) {
            if (cfg.geometry >= 2 && cfg.estimateDistortion && skyMoved) estimateK1();
            cost = fitAll(lens, homs, nullptr, nullptr);
            // Re-pair through the model: corner stars the affine missed come in.
            for (std::uint32_t i = 0; i < N; ++i) {
                if (i == ref || pairs[i].size() < 8) continue;
                std::vector<StarPair> v;
                std::vector<double> dist;
                for (const auto& rs : stars[ref]) {
                    double xu, yu, X, Y, px, py, d2;
                    lens.toNorm(binToCfa(rs.x), binToCfa(rs.y), xu, yu);
                    if (!homs[i].apply(xu, yu, X, Y)) continue;
                    lens.fromNorm(X, Y, px, py);
                    const std::size_t j = nearestStar(stars[i], cfaToBin(px), cfaToBin(py), d2);
                    if (d2 < 1.5 * 1.5) {
                        v.push_back({stars[i][j], rs});
                        dist.push_back(d2);
                    }
                }
                unique(v, dist);
                if (v.size() >= 8) pairs[i] = std::move(v);
            }
        }
    }
    std::vector<double> allRes, outerRes;
    if (cfg.geometry >= 1) cost = fitAll(lens, homs, &allRes, &outerRes);
    result.distortionK1 = float(lens.k1);
    result.cornerResidualPx = float(cfg.geometry >= 1 ? median(outerRes) : median(outer0));

    std::vector<WarpGrid> warps(N);
    for (std::uint32_t i = 0; i < N; ++i) {
        auto& rep = result.frames[i];
        if (i == ref || !rep.aligned) continue;
        if (cfg.geometry >= 1 && pairs[i].size() >= 8) {
            const Homography& Hm = homs[i];
            warps[i].build(W, H, [&](double x, double y, double& ox, double& oy) {
                double xu, yu, X, Y;
                lens.toNorm(x, y, xu, yu);
                if (!Hm.apply(xu, yu, X, Y)) {
                    inv[i].apply(x, y, ox, oy);
                    return;
                }
                lens.fromNorm(X, Y, ox, oy);
            });
            std::vector<double> res;
            for (const auto& p : pairs[i]) res.push_back(pairResidual(Hm, toPP(p, lens)) * lens.f);
            rep.inliers = std::uint32_t(pairs[i].size());
            rep.residualPx = float(median(res));
        } else {
            warps[i].build(W, H, [&](double x, double y, double& ox, double& oy) { inv[i].apply(x, y, ox, oy); });
        }
        say(fmt("ASTRO_ALIGN frame=%u stars=%u inliers=%u aligned=%d residualPx=%.2f rotDeg=%.3f shift=%.1f,%.1f", i,
                rep.stars, rep.inliers, rep.aligned ? 1 : 0, double(rep.residualPx), double(rep.rotationDeg),
                double(rep.shiftX), double(rep.shiftY)));
    }
    say(fmt("ASTRO_LENS geometry=%d f=%.0f k1=%.3f estimated=%d skyMotionPx=%.1f cost0=%.3f cost=%.3f cornerResPx affine=%.2f "
            "now=%.2f pairs=%zu",
            cfg.geometry, lens.f, lens.k1, cfg.geometry >= 2 && cfg.estimateDistortion && skyMoved ? 1 : 0, skyMotion, cost0, cost,
            median(outer0), double(result.cornerResidualPx), allRes.size()));
    std::vector<std::uint32_t> skyFrames;
    for (std::uint32_t i = 0; i < N; ++i)
        if (result.frames[i].aligned) skyFrames.push_back(i);
    result.alignedFrames = std::uint32_t(skyFrames.size());

    // ---- Pass 3 (strips): both stacks with median / MAD rejection. The fixed stack reads each frame's own rows; the
    // aligned stack reads the rows each frame's transform maps this strip onto (plus the bilinear and conceal margin).
    std::vector<float> ground(P), sky(P);
    // Clipped somewhere in the stack (bit 0: the fixed stack's frames, bit 1: the aligned stack's samples).
    std::vector<std::uint8_t> clipFlag(cfg.clipFraction > 0 ? P : 0, 0);
    const float clipCode = cfg.clipFraction > 0 ? cfg.clipFraction * cfg.white : 1e30f;
    // Clipped in enough of the frames (Dec 9 evening): a star that is really clipped clips in most of them; one bright
    // moment (a plane, a cosmic ray, a twinkle) in one or two frames is rejected by the stack and must not mark it (14
    // green stars in the 21:25 run: green at white, red and blue at 15%).
    const auto clippedEnough = [&](int nClip, int n) {
        return nClip >= 2 && float(nClip) >= cfg.clipMinShare * float(n);
    };
    std::vector<float> lvG(std::size_t(W2) * H2, 0.0f), lvS(std::size_t(W2) * H2, 0.0f);
    const float k = cfg.clipSigma, floorSigma = 0.5f * noise;
    std::vector<Rows> skyWin(N);
    for (std::uint32_t y0 = 0; y0 < H; y0 += strip) {
        const std::uint32_t y1 = std::min(H, y0 + strip);
        for (std::uint32_t i = 0; i < N; ++i) {
            reader.fill(i, int(y0) - 2, int(y1) + 2, win[i]);
            conceal(win[i], W, H, isHot, int(y0), int(y1));
        }
        for (std::uint32_t i : skyFrames) {
            if (i == ref) continue;
            double lo, hi;
            warps[i].rowRange(y0, y1, lo, hi);
            // +-8 rows: the bicubic taps on the colour plane (2 plane rows each way), and the conceal margin.
            const int ya = int(std::floor(lo)) - 8, yb = int(std::ceil(hi)) + 9;
            if (yb <= 0 || ya >= int(H)) {
                skyWin[i] = Rows{};
                continue;
            }
            reader.fill(i, ya - 2, yb + 2, skyWin[i]);
            conceal(skyWin[i], W, H, isHot, ya, yb);
        }
        // Thread blocks are whole row pairs, so each binned spread cell is written by one thread.
        parallelRows((y1 - y0) / 2, T, [&](std::uint32_t a, std::uint32_t b) {
            float gv[64], sv[64];
            for (std::uint32_t y = y0 + 2 * a; y < y0 + 2 * b; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    const std::size_t p = std::size_t(y) * W + x;
                    const float bl = blackAt(int(x), int(y));
                    int nClipG = 0, nClipS = 0;
                    for (std::uint32_t i = 0; i < N; ++i) {
                        const float raw = float(win[i].row(int(y), W)[x]);
                        if (raw >= clipCode) ++nClipG;
                        gv[i] = raw - bl;
                    }
                    int sn = 0;
                    for (std::uint32_t i : skyFrames) {
                        float s;
                        bool c = false;
                        if (i == ref) {
                            s = float(win[i].row(int(y), W)[x]);
                            c = s >= clipCode;
                        } else if (!sampleWarped(skyWin[i], W, warps[i], int(x), int(y), s, cfg.resample, clipCode, c))
                            continue;
                        if (c) ++nClipS;
                        sv[sn++] = s - bl;
                    }
                    // Rawr 17U fork (Paulo, Dec 27, 23:39: green and pink blocks round lit beach chairs): the ground
                    // does not move between the frames as a star does, so a pixel at the rim of a clipped light clips
                    // in some frames by the phone's own small drift. A quarter of the frames wrote green at full scale
                    // over red and blue as they were. On the ground it now takes most of the frames; fewer
                    // stay as stacked.
                    if (!clipFlag.empty())
                        clipFlag[p] = std::uint8_t(
                            (clippedEnough(nClipG, int(N)) && float(nClipG) >= cfg.clipGroundShare * float(N) ? 1 : 0) |
                            (clippedEnough(nClipS, sn) ? 2 : 0));
                    float gm, gvar, sm, svar;
                    clipStack(gv, int(N), k, floorSigma, gm, gvar);
                    clipStack(sv, sn, k, floorSigma, sm, svar);
                    ground[p] = gm;
                    sky[p] = sn ? sm : gm;
                    lvG[std::size_t(y / 2) * W2 + x / 2] += 0.25f * gvar;
                    lvS[std::size_t(y / 2) * W2 + x / 2] += 0.25f * std::min(svar, 1e30f);
                }
        });
    }
    result.bytesRead = reader.bytes;
    std::vector<Rows>().swap(win);
    std::vector<Rows>().swap(skyWin);
    std::vector<std::uint8_t>().swap(isHot);

    // ---- Sky mask (binned resolution).
    std::vector<float> Ls0(std::size_t(W2) * H2), Lg0(std::size_t(W2) * H2);
    for (std::uint32_t y = 0; y < H2; ++y)
        for (std::uint32_t x = 0; x < W2; ++x) {
            const std::size_t i = std::size_t(2 * y) * W + 2 * x;
            Ls0[std::size_t(y) * W2 + x] = 0.25f * (sky[i] + sky[i + 1] + sky[i + W] + sky[i + W + 1]);
            Lg0[std::size_t(y) * W2 + x] = 0.25f * (ground[i] + ground[i + 1] + ground[i + W] + ground[i + W + 1]);
        }
    std::vector<float> mask(std::size_t(W2) * H2, 0.0f);
    std::vector<Star> skyStars;
    if (skyFrames.size() >= 2) {
        // 1) Prior: stars that follow the sky's motion in most aligned frames (lamps on the ground don't).
        const auto& rs = stars[ref];
        std::vector<std::uint32_t> votes(rs.size(), 0);
        for (std::uint32_t i : skyFrames) {
            if (i == ref) continue;
            // The reference star carried into frame i by the sky's motion: a frame star there follows the sky.
            for (std::size_t j = 0; j < rs.size(); ++j) {
                double x, y, d2;
                warps[i].apply(binToCfa(rs[j].x), binToCfa(rs[j].y), x, y);
                nearestStar(stars[i], cfaToBin(x), cfaToBin(y), d2);
                if (d2 < 1.5 * 1.5) ++votes[j];
            }
        }
        const float need = 0.6f * float(skyFrames.size() - 1);
        for (std::size_t j = 0; j < rs.size(); ++j)
            if (float(votes[j]) >= need) skyStars.push_back(rs[j]);
        result.skyStars = std::uint32_t(skyStars.size());

        constexpr std::uint32_t kGrid = 8;  // prior at 1/8 of the binned size
        const std::uint32_t gw = std::max(1u, W2 / kGrid), gh = std::max(1u, H2 / kGrid);
        std::vector<float> dens(std::size_t(gw) * gh, 0.0f);
        for (const auto& s : skyStars) {
            const std::uint32_t gx = std::min(gw - 1, std::uint32_t(s.x / float(kGrid)));
            const std::uint32_t gy = std::min(gh - 1, std::uint32_t(s.y / float(kGrid)));
            dens[std::size_t(gy) * gw + gx] = 1.0f;
        }
        const int r = 8;  // ~60 binned px: the gap between stars in a sparse sky
        dens = discFilter(dens, gw, gh, r, true);
        dens = discClose(dens, gw, gh, 2 * r);
        gaussianBlur(dens, gw, gh, float(r) / 2.0f, 1);
        const auto prior = resize(dens, gw, gh, W2, H2);

        // 2) Which stack holds still (spread before rejection, so a passing star still counts).
        gaussianBlur(lvS, W2, H2, 3.0f, T);
        gaussianBlur(lvG, W2, H2, 3.0f, T);
        std::vector<float> coarse(mask.size());
        for (std::size_t i = 0; i < mask.size(); ++i) {
            // The prior only says "stars nearby"; it is dilated to bridge the gaps between them, so it is held to
            // 5..95% and a clear verdict from the spreads (texture smeared by the alignment) overrides it.
            const float pr = std::clamp(prior[i], 0.05f, 0.95f);
            const float ratio = std::log((lvG[i] + 1e-6f) / (lvS[i] + 1e-6f));
            const float logit = 2.0f * std::log(pr / (1.0f - pr)) + 3.0f * std::clamp(ratio, -10.0f, 10.0f);
            coarse[i] = 1.0f / (1.0f + std::exp(-logit));
        }
        // 3) Follow the silhouettes of the ground stack (guided filter on its square-root luma).
        std::vector<float> sorted;
        for (std::size_t i = 0; i < Lg0.size(); i += 7) sorted.push_back(Lg0[i]);
        const std::size_t q = std::min(sorted.size() - 1, std::size_t(0.995 * double(sorted.size())));
        std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(q), sorted.end());
        const float top = std::max(sorted[q], 1e-3f);
        std::vector<float> G(Lg0.size());
        for (std::size_t i = 0; i < G.size(); ++i) G[i] = std::sqrt(std::clamp(Lg0[i] / top, 0.0f, 1.0f));
        mask = guidedFilter(G, coarse, W2, H2, 12, 1e-3f, T);
        for (auto& m : mask) m = std::clamp(m, 0.0f, 1.0f);

        // 4) Ghosts: where the stacks disagree beyond the noise, something on the ground moved against the stars:
        //    the fixed stack, except at the sky's own stars (which the fixed stack loses).
        auto Ls = Ls0, Lg = Lg0;
        gaussianBlur(Ls, W2, H2, 1.5f, T);
        gaussianBlur(Lg, W2, H2, 1.5f, T);
        std::vector<float> dd(Ls.size());
        std::vector<float> sample;
        for (std::size_t i = 0; i < dd.size(); ++i) {
            dd[i] = Lg[i] - Ls[i];
            if (i % 5 == 0) sample.push_back(dd[i]);
        }
        const float nsig = std::max(robustSigma(sample), 1e-6f);
        std::vector<float> starmask(dd.size(), 0.0f);
        for (const auto& s : skyStars)
            for (int dy = -6; dy <= 6; ++dy)
                for (int dx = -6; dx <= 6; ++dx) {
                    if (dx * dx + dy * dy > 36) continue;
                    const int xx = int(std::lround(s.x)) + dx, yy = int(std::lround(s.y)) + dy;
                    if (xx >= 0 && yy >= 0 && xx < int(W2) && yy < int(H2)) starmask[std::size_t(yy) * W2 + std::size_t(xx)] = 1;
                }
        auto smooth4 = Ls0;
        gaussianBlur(smooth4, W2, H2, 4.0f, T);
        for (std::size_t i = 0; i < dd.size(); ++i)
            if (Ls0[i] - smooth4[i] > 6.0f * nsig) starmask[i] = 1;
        starmask = maxFilter(starmask, W2, H2, 2);
        std::vector<float> ghost(dd.size());
        for (std::size_t i = 0; i < dd.size(); ++i)
            ghost[i] = std::clamp((std::fabs(dd[i]) / nsig - 4.0f) / 4.0f, 0.0f, 1.0f) * (1.0f - starmask[i]);
        ghost = maxFilter(ghost, W2, H2, 2);
        gaussianBlur(ghost, W2, H2, 3.0f, T);
        double skySum = 0;
        for (std::size_t i = 0; i < mask.size(); ++i) {
            mask[i] = std::clamp(mask[i] * (1.0f - ghost[i]), 0.0f, 1.0f);
            skySum += mask[i];
        }
        result.skyFraction = float(skySum / double(mask.size()));
    }
    if (cfg.forceMask >= 0) std::fill(mask.begin(), mask.end(), float(cfg.forceMask));
    say(fmt("ASTRO_MASK skyStars=%u skyFraction=%.2f alignedFrames=%u", result.skyStars, double(result.skyFraction),
            result.alignedFrames));

    // ---- Blend and widen to the output codes.
    result.cfa.resize(P);
    std::atomic<std::uint32_t> clippedCount{0};
    parallelRows(H, T, [&](std::uint32_t y0, std::uint32_t y1) {
        for (std::uint32_t y = y0; y < y1; ++y)
            for (std::uint32_t x = 0; x < W; ++x) {
                const std::size_t p = std::size_t(y) * W + x;
                const float m = mask[std::size_t(std::min(y / 2, H2 - 1)) * W2 + std::min(x / 2, W2 - 1)];
                const float v = m * sky[p] + (1.0f - m) * ground[p] + blackAt(int(x), int(y));
                // Clipped in the stack that decides this pixel: full scale (editors repair clipped highlights).
                if (!clipFlag.empty() && (clipFlag[p] & (m >= 0.5f ? 2 : 1))) {
                    result.cfa[p] = std::uint16_t(std::clamp(std::lround(cfg.white * cfg.outputScale), 0L, 65535L));
                    clippedCount.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                result.cfa[p] = std::uint16_t(std::clamp(std::lround(v * cfg.outputScale), 0L, 65535L));
            }
    });
    result.clippedOut = clippedCount.load();
    // ---- Astro look for the JPEG (a copy; the DNG keeps the linear stack). Needs the sky to have moved (else the
    // sky can't be told from the ground at all).
    if (cfg.look && !skyMoved) {
        say(fmt("ASTRO_LOOK applied=0 reason=no_sky_motion skyMotionPx=%.1f", skyMotion));
    } else if (cfg.look && result.alignedFrames >= 2) {
        result.lookCfa = result.cfa;
        float blackOut[4];
        for (int i = 0; i < 4; ++i) blackOut[i] = cfg.black[i] * cfg.outputScale;
        std::vector<std::pair<float, float>> starsPlane;
        for (const auto& st : skyStars) starsPlane.emplace_back(st.x, st.y);
        if (cfg.lookMode != 2) {
            GainGrid gain;
            if (cfg.lookGainCols >= 2 && cfg.lookGainRows >= 2) {
                bool ok = true;
                for (const auto& g : cfg.lookGain)
                    ok = ok && g.size() == std::size_t(cfg.lookGainCols) * cfg.lookGainRows;
                if (ok) {
                    gain.cols = cfg.lookGainCols;
                    gain.rows = cfg.lookGainRows;
                    gain.width = W;
                    gain.height = H;
                    for (int p = 0; p < 4; ++p) gain.g[p] = &cfg.lookGain[std::size_t(p)];
                }
            }
            GainGrid falloff;
            if (cfg.lookFalloffCols >= 2 && cfg.lookFalloffRows >= 2 &&
                cfg.lookFalloff.size() == std::size_t(cfg.lookFalloffCols) * cfg.lookFalloffRows) {
                falloff.cols = cfg.lookFalloffCols;
                falloff.rows = cfg.lookFalloffRows;
                falloff.width = W;
                falloff.height = H;
                for (auto& g : falloff.g) g = &cfg.lookFalloff;
            }
            const auto d = skyDarken(result.lookCfa, W, H, blackOut, mask, cfg.lookSkyLevel, starsPlane, cfg.wbGains,
                                     cfg.lookSkyColor, gain, falloff, cfg.lookEvenLevel * range * cfg.outputScale);
            result.lookBoxes = d.boxes;
            result.lookEven = d.applied && d.flattened;
            result.lookDegree = d.applied ? 0 : -1;
            result.lookApplied = d.applied ? 1.0f : 0.0f;
            if (!d.applied) std::vector<std::uint16_t>().swap(result.lookCfa);
            say(fmt("ASTRO_LOOK mode=global boxes=%u skyGreen=%.1f skyLevel=%.2f skyColor=%.2f flat=%d applied=%d shape=%d",
                    d.boxes, double(d.levelGreen), double(cfg.lookSkyLevel), double(cfg.lookSkyColor),
                    gain.empty() ? 0 : 1, d.applied ? 1 : 0, d.flattened ? 1 : 0));
        } else {
        const auto look = skyLook(result.lookCfa, W, H, blackOut, cfg.wbGains, mask, cfg.lookSkyLevel, starsPlane);
        result.lookBoxes = look.boxes;
        result.lookDegree = look.degree;
        result.lookGradient = look.gradient;
        result.lookApplied = look.applied;
        if (look.degree < 0) std::vector<std::uint16_t>().swap(result.lookCfa);
        say(fmt("ASTRO_LOOK mode=regional boxes=%u degree=%d gradient=%.2f pedestal=%.1f skyLevel=%.2f applied=%.2f "
                "wb=%.2f,%.2f,%.2f,%.2f",
                look.boxes, look.degree, double(look.gradient), double(look.pedestal), double(cfg.lookSkyLevel),
                double(look.applied), double(cfg.wbGains[0]), double(cfg.wbGains[1]), double(cfg.wbGains[2]),
                double(cfg.wbGains[3])));
        }
    }
    std::vector<float> skyLevels;
    for (std::size_t i = 0; i < mask.size(); i += 3)
        if (mask[i] > 0.9f) skyLevels.push_back(Ls0[i]);
    if (!skyLevels.empty()) result.skyBackground = medianOf(skyLevels) / range;
    result.totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    say(fmt("ASTRO_DONE frames=%u aligned=%u hot=%u skyFraction=%.2f skyBackground=%.4f noise=%.5f resample=%d "
            "clippedOut=%u readMB=%.0f totalMs=%.0f",
            N, result.alignedFrames, result.hotPixels, double(result.skyFraction), double(result.skyBackground),
            double(result.frameNoise), cfg.resample, result.clippedOut, double(result.bytesRead) / 1048576.0,
            result.totalMs));
    return result;
}

}  // namespace rawr::astro_stack
