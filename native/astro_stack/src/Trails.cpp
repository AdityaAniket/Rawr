// Rawr 17U fork: copied whole from apos-fandango's Rawr X14U (rawr-xiaomi14u x14u-2026.12.19).
// Star trails: a running combine (see include/rawr/astro_stack/Trails.h).
#include "rawr/astro_stack/Trails.h"

#include <algorithm>
#include <bitset>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <limits>
#include <stdexcept>

#include "ImageOps.h"

namespace rawr::astro_stack {

using detail::parallelRows;
using detail::threadCount;

namespace {
double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// Separable min (erode) or max (dilate) over a (2r+1) square.
std::vector<float> rankFilter(const std::vector<float>& img, std::uint32_t w, std::uint32_t h, int r, bool dilate,
                              unsigned T) {
    std::vector<float> tmp(img.size()), out(img.size());
    parallelRows(h, T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t y = a; y < b; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                float m = img[std::size_t(y) * w + x];
                for (int d = -r; d <= r; ++d) {
                    const int xx = std::clamp(int(x) + d, 0, int(w) - 1);
                    const float v = img[std::size_t(y) * w + std::size_t(xx)];
                    m = dilate ? std::max(m, v) : std::min(m, v);
                }
                tmp[std::size_t(y) * w + x] = m;
            }
    });
    parallelRows(h, T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t y = a; y < b; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                float m = tmp[std::size_t(y) * w + x];
                for (int d = -r; d <= r; ++d) {
                    const int yy = std::clamp(int(y) + d, 0, int(h) - 1);
                    const float v = tmp[std::size_t(yy) * w + x];
                    m = dilate ? std::max(m, v) : std::min(m, v);
                }
                out[std::size_t(y) * w + x] = m;
            }
    });
    return out;
}

// Bilinear sample of a w x h image (clamped).
inline float bilinear(const float* img, std::uint32_t w, std::uint32_t h, float x, float y) {
    x = std::clamp(x, 0.0f, float(w - 1));
    y = std::clamp(y, 0.0f, float(h - 1));
    const int x0 = int(x), y0 = int(y);
    const int x1 = std::min(x0 + 1, int(w) - 1), y1 = std::min(y0 + 1, int(h) - 1);
    const float fx = x - float(x0), fy = y - float(y0);
    const float a = img[std::size_t(y0) * w + std::size_t(x0)], b = img[std::size_t(y0) * w + std::size_t(x1)];
    const float c = img[std::size_t(y1) * w + std::size_t(x0)], d = img[std::size_t(y1) * w + std::size_t(x1)];
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy;
}

struct Tile {
    int x, y, size;  // top-left and edge, in the image the tile belongs to
};

// The offset d (integer search within +-range, then a parabola on each axis) at which cur(p + d) best matches ref(p)
// over the tile: zero-mean sum of squared differences (a sky glow or a light dimming doesn't move it). Returns false
// when the best match sits on the search edge or the minimum isn't clear.
bool matchTile(const std::vector<float>& ref, const std::vector<float>& cur, std::uint32_t w, std::uint32_t h,
               const Tile& t, int cx, int cy, int range, float& dx, float& dy) {
    const int S = t.size;
    if (t.x + cx - range < 0 || t.y + cy - range < 0 || t.x + cx + range + S > int(w) || t.y + cy + range + S > int(h))
        return false;
    double rm = 0;
    for (int y = 0; y < S; ++y)
        for (int x = 0; x < S; ++x) rm += ref[std::size_t(t.y + y) * w + std::size_t(t.x + x)];
    rm /= double(S) * S;
    const int side = 2 * range + 1;
    std::vector<double> cost(std::size_t(side) * side);
    double best = std::numeric_limits<double>::max();
    int bx = 0, by = 0;
    for (int oy = -range; oy <= range; ++oy)
        for (int ox = -range; ox <= range; ++ox) {
            const int sx = t.x + cx + ox, sy = t.y + cy + oy;
            double cm = 0;
            for (int y = 0; y < S; ++y) {
                const float* row = &cur[std::size_t(sy + y) * w + std::size_t(sx)];
                for (int x = 0; x < S; ++x) cm += row[x];
            }
            cm /= double(S) * S;
            double c = 0;
            for (int y = 0; y < S; ++y) {
                const float* rr = &ref[std::size_t(t.y + y) * w + std::size_t(t.x)];
                const float* cr = &cur[std::size_t(sy + y) * w + std::size_t(sx)];
                for (int x = 0; x < S; ++x) {
                    const double d = (double(cr[x]) - cm) - (double(rr[x]) - rm);
                    c += d * d;
                }
            }
            cost[std::size_t(oy + range) * side + std::size_t(ox + range)] = c;
            if (c < best) {
                best = c;
                bx = ox;
                by = oy;
            }
        }
    if (std::abs(bx) == range || std::abs(by) == range) return false;
    auto C = [&](int ox, int oy) { return cost[std::size_t(oy + range) * side + std::size_t(ox + range)]; };
    auto para = [](double l, double c, double r) {
        const double den = l - 2 * c + r;
        return den > 0 ? std::clamp(0.5 * (l - r) / den, -0.5, 0.5) : 0.0;
    };
    // The minimum must be clearly lower than the far offsets (texture, not a flat patch).
    double far = 0;
    for (double c : cost) far = std::max(far, c);
    if (!(best < 0.7 * far)) return false;
    dx = float(cx + bx + para(C(bx - 1, by), C(bx, by), C(bx + 1, by)));
    dy = float(cy + by + para(C(bx, by - 1), C(bx, by), C(bx, by + 1)));
    return true;
}

float median(std::vector<float> v) { return detail::medianOf(v); }

// Edge energy (squared differences to the right and below) over a tile of a w-wide image, its origin moved by (ox, oy).
double edgeEnergy(const std::vector<float>& img, std::uint32_t w, std::uint32_t h, int x0, int y0, int size) {
    double e = 0;
    for (int y = std::max(y0, 0); y < std::min(y0 + size, int(h) - 1); ++y)
        for (int x = std::max(x0, 0); x < std::min(x0 + size, int(w) - 1); ++x) {
            const std::size_t p = std::size_t(y) * w + std::size_t(x);
            const double dx = img[p + 1] - img[p], dy = img[p + w] - img[p];
            e += dx * dx + dy * dy;
        }
    return e;
}

// A turn about (cx, cy) by angle a, in full-resolution pixels.
struct Turn {
    double a = 0, cx = 0, cy = 0, tx = 0, ty = 0;  // pure shift (tx, ty) when the angle is ~0
    double ex = 0, ey = 0;                         // a shift added after the turn (the stars' correction)
    bool pure = true;
    // Where the point p goes after the share s of the turn.
    void apply(double s, double x, double y, double& ox, double& oy) const { at(s).apply(x, y, ox, oy); }
    // The share s of the turn, its sine and cosine worked out once (per pixel they cost more than the rest).
    struct At {
        double c = 1, sn = 0, cx = 0, cy = 0, tx = 0, ty = 0;
        void apply(double x, double y, double& ox, double& oy) const {
            ox = cx + c * (x - cx) - sn * (y - cy) + tx;
            oy = cy + sn * (x - cx) + c * (y - cy) + ty;
        }
    };
    At at(double s) const {
        At r;
        if (pure) {
            r.tx = s * tx;
            r.ty = s * ty;
        } else {
            r.c = std::cos(s * a);
            r.sn = std::sin(s * a);
            r.cx = cx;
            r.cy = cy;
        }
        r.tx += s * ex;
        r.ty += s * ey;
        return r;
    }
};

// Stars alone at half resolution: each group's white-balanced sum minus its opening (wider than a star).
std::vector<float> starsOf(const std::vector<float>& Y, std::uint32_t W, std::uint32_t H, unsigned T) {
    const std::uint32_t W2 = W / 2, H2 = H / 2;
    std::vector<float> h(std::size_t(W2) * H2);
    for (std::uint32_t gy = 0; gy < H2; ++gy)
        for (std::uint32_t gx = 0; gx < W2; ++gx) {
            float L = 0;
            for (int j = 0; j < 4; ++j) L += Y[std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1)];
            h[std::size_t(gy) * W2 + gx] = L;
        }
    const auto o = rankFilter(rankFilter(h, W2, H2, 2, false, T), W2, H2, 2, true, T);
    for (std::size_t i = 0; i < h.size(); ++i) h[i] = std::max(0.0f, h[i] - o[i]);
    return h;
}

// The sky's turn from the stars image A (earlier) to B (m frames later), fitted on star tiles: full resolution.
bool estimateTurn(const std::vector<float>& A, const std::vector<float>& B, std::uint32_t W2, std::uint32_t H2,
                  std::uint32_t m, float sigmaL, Turn& turn, std::size_t& tiles) {
    const int S = 64;
    const int range = std::clamp(int(std::ceil(2.0f * float(m))) + 3, 4, 24);
    std::vector<double> px, py, ddx, ddy;
    // Tiles with a few stars at least; up to 48 of them, spread over the frame (each match costs ~(2 range + 1)^2 x S^2).
    std::vector<std::pair<int, int>> cand;
    for (int y = range + 4; y + S + range + 4 <= int(H2); y += S)
        for (int x = range + 4; x + S + range + 4 <= int(W2); x += S) {
            double light = 0;
            for (int yy = 0; yy < S; yy += 2)
                for (int xx = 0; xx < S; xx += 2) light += A[std::size_t(y + yy) * W2 + std::size_t(x + xx)];
            if (light >= 4.0 * 12.0 * sigmaL) cand.emplace_back(x, y);
        }
    const std::size_t step = std::max<std::size_t>(1, cand.size() / 48);
    for (std::size_t ci = 0; ci < cand.size(); ci += step) {
        const int x = cand[ci].first, y = cand[ci].second;
        {
            float ox, oy;
            if (!matchTile(B, A, W2, H2, Tile{x, y, S}, 0, 0, range, ox, oy)) continue;
            // A(p + o) matches B(p): the point at p + o in the earlier frame is at p in this one.
            px.push_back(2.0 * (x + S / 2.0) + 2.0 * ox);
            py.push_back(2.0 * (y + S / 2.0) + 2.0 * oy);
            ddx.push_back(-2.0 * ox);
            ddy.push_back(-2.0 * oy);
        }
    }
    tiles = px.size();
    if (px.size() < 4) return false;
    // d = (-a (y - y0) + tx, a (x - x0) + ty) around the centroid, least squares, one pass without outliers.
    std::vector<std::uint8_t> use(px.size(), 1);
    double a = 0, tx = 0, ty = 0, x0 = 0, y0 = 0;
    bool ok = false;
    for (int pass = 0; pass < 2; ++pass) {
        double sx = 0, sy = 0, k = 0;
        for (std::size_t i = 0; i < px.size(); ++i)
            if (use[i]) {
                sx += px[i];
                sy += py[i];
                ++k;
            }
        if (k < 4) break;
        x0 = sx / k;
        y0 = sy / k;
        double num = 0, den = 0, mdx = 0, mdy = 0;
        for (std::size_t i = 0; i < px.size(); ++i)
            if (use[i]) {
                mdx += ddx[i];
                mdy += ddy[i];
            }
        mdx /= k;
        mdy /= k;
        for (std::size_t i = 0; i < px.size(); ++i)
            if (use[i]) {
                const double rx = px[i] - x0, ry = py[i] - y0;
                num += -(ddx[i] - mdx) * ry + (ddy[i] - mdy) * rx;
                den += rx * rx + ry * ry;
            }
        a = den > 0 ? num / den : 0;
        tx = mdx;
        ty = mdy;
        for (std::size_t i = 0; i < px.size(); ++i) {
            const double ex = -a * (py[i] - y0) + tx - ddx[i], ey = a * (px[i] - x0) + ty - ddy[i];
            use[i] = (ex * ex + ey * ey) < 1.0 ? 1 : 0;
        }
        ok = true;
    }
    if (!ok) return false;
    // As a turn about a centre: p' = x0 + R(a)(p - x0) + t  =>  centre c with (I - R) c = (I - R) x0 + t.
    turn = Turn{};
    if (std::fabs(a) < 1e-6) {
        turn.pure = true;
        turn.tx = tx;
        turn.ty = ty;
    } else {
        turn.pure = false;
        turn.a = a;
        const double ca = std::cos(a), sa = std::sin(a);
        const double m00 = 1 - ca, m01 = sa, m10 = -sa, m11 = 1 - ca;  // I - R
        const double bx = m00 * x0 + m01 * y0 + tx, by = m10 * x0 + m11 * y0 + ty;
        const double det = m00 * m11 - m01 * m10;
        turn.cx = (m11 * bx - m01 * by) / det;
        turn.cy = (-m10 * bx + m00 * by) / det;
    }
    return true;
}
}  // namespace

struct TrailsStack::State {
    TrailsConfig cfg;
    TrailsLog log;
    std::uint32_t W = 0, H = 0, W2 = 0, H2 = 0, W4 = 0, H4 = 0;
    unsigned T = 1;
    std::vector<float> sum;            // per pixel, black-subtracted, aligned
    std::vector<float> ymax;           // per pixel: the brightest white-balanced level, aligned
    std::vector<float> cmax;           // per group, 3 channels: R, G, B (white balanced, over 3 x 3 groups) of the frame
    std::vector<float> cmaxL;          // ...in which that patch was brightest
    std::vector<float> maxL;           // per group: the brightest summed white-balanced level
    std::vector<std::uint8_t> clip;    // per group: a site reached the clip level
    std::vector<std::uint8_t> lone;    // per pixel (sensor): frames in which it stood out alone
    std::uint32_t n = 0;
    double noiseSum = 0;
    float clipCode[4] = {0, 0, 0, 0};
    float wbNorm = 1;                  // sqrt of the sum of the four gains squared: a group's summed noise factor
    // Alignment on the ground.
    bool refSet = false, ground = false;
    std::vector<float> refQ, refH;     // structure (stars removed) at quarter and half resolution
    std::vector<Tile> tilesQ;
    std::vector<double> tileDetail;    // each tile's edge energy in the first frame (half resolution)
    // The last frame's move: offset (tx, ty) at the picture's centre, zoom k and turn r (small, as fractions):
    // the point p of the first frame is at p + d(p) in this one, d = t + k (p - c) + r perp(p - c).
    double lastTx = 0, lastTy = 0, lastK = 0, lastR = 0;
    // Sharpness of the recent frames.
    std::deque<float> sharpHist;
    // Rawr 17U fork: the sharpness of the frames left out in a row (see add(): a level that holds isn't a smear).
    std::deque<float> softRun;
    std::deque<double> zoomHist, rollHist;  // recent frames' zoom and roll (they change slowly)
    double zoomApplied = 0;            // the zoom the frames are moved by (rate-limited)
    double rollApplied = 0;            // the roll the frames are moved by (rate-limited, Dec 19)
    // Dec 19 (user: steps still in the trails; the log showed the ground's offset jumping up to 1 px and back on frames
    // where fewer tiles agreed): the recent measured offsets (the median of 3 is used) and, per tile, the last 10
    // frames' outcome (bit set: didn't match or disagreed with the fit), so tiles that keep disagreeing (branches)
    // stop counting.
    std::deque<double> offHistX, offHistY;
    std::vector<std::uint16_t> tileMiss;
    std::size_t tilesOut = 0;          // tiles left out this frame for disagreeing too often
    double lastGain = 1;               // how far this frame's offset followed its measurement (0.2 … 1)
    double measTx = 0, measTy = 0;     // this frame's offset as measured (before the median and the gain)
    std::deque<double> skyDx, skyDy;   // recent frames' sky step at the picture's centre (per frame)
    std::uint32_t starFixed = 0;       // frames whose trails were put where the stars said
    double pendFixX = 0, pendFixY = 0; // the pending frame's correction by the stars
    // Light that moves with the sky only (Dec 18, user: hot pixels and plane / satellite trails): a frame's light is
    // added once the next frame is in, kept where its neighbours (turned with the sky) also have light.
    std::vector<float> prevY;          // the used frame before the pending one, white balanced, aligned
    std::vector<float> pendY;          // the last used frame, not added to the trails yet
    std::vector<float> pendStars;      // its stars at half resolution
    bool hasPrev = false, hasPend = false;
    Turn prevTurn;                     // the sky's turn from prevY to pendY
    bool prevTurnOk = false;
    float pendSigmaL = 1;
    std::vector<std::uint8_t> warm;    // per pixel (sensor): frames in which it stood 2.5 sigma over its neighbours' median
    std::uint32_t pending = 0;         // frames left out since the last used one
    // Counters.
    std::uint32_t dropped = 0, filled = 0, moved = 0;
    float maxShift = 0;
    TrailsFrame last;

    int pos(std::uint32_t x, std::uint32_t y) const { return int((y & 1u) * 2u + (x & 1u)); }
    float noiseNow() const { return n ? float(noiseSum / n) : 0.0f; }
    std::uint32_t hotCount() const {
        return n < 3 ? 255u : std::max<std::uint32_t>(3u, std::uint32_t(std::ceil(cfg.hotShare * float(n))));
    }
    float kSigma() const { return std::sqrt(2.0f * std::log(float(std::max<std::uint32_t>(n, 2u)))) + cfg.marginSigma; }

    // The share of a group's rise over the average that counts as trail (0 = not a trail).
    float trailShare(std::size_t g, float avgL) const { return trailShareOf(maxL[g], avgL); }
    float trailShareOf(float maxLg, float avgL) const {
        if (n < 2) return 0;
        const float sigmaL = 2.0f * noiseNow() * wbNorm * 0.5f;  // four sites summed, each with its gain
        const float need = kSigma() * std::max(sigmaL, 1e-3f);
        const float rise = maxLg - avgL;
        if (rise <= need) return 0;
        return (rise - need) / rise;
    }
    // A group's average, white balanced and summed.
    float avgL(std::uint32_t gx, std::uint32_t gy) const {
        const float inv = 1.0f / float(std::max<std::uint32_t>(n, 1u));
        float L = 0;
        for (int j = 0; j < 4; ++j) {
            const std::size_t p = std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1);
            L += sum[p] * inv * cfg.wbGains[j];
        }
        return L;
    }
    // The trail's colour around a group: its light over the average, per channel, summed over the trail groups within
    // two groups (a star's light lands on different colour sites from frame to frame). As gains on the white-balanced
    // brightness (1 = neutral).
    // spread: the scatter of a channel's lift where no trail passed (the noise of one group's colour), measured on the sky.
    void trailColour(std::uint32_t gx, std::uint32_t gy, const std::vector<float>& share, const float spread[3],
                     float gain[3]) const {
        double c[3] = {0, 0, 0};
        const float inv = 1.0f / float(std::max<std::uint32_t>(n, 1u));
        int used = 0;
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) {
                const int x = int(gx) + dx, y = int(gy) + dy;
                if (x < 0 || y < 0 || x >= int(W2) || y >= int(H2)) continue;
                const std::size_t g = std::size_t(y) * W2 + std::size_t(x);
                if (share[g] <= 0) continue;
                ++used;
                double avg[3] = {0, 0, 0};
                int cnt[3] = {0, 0, 0};
                for (int j = 0; j < 4; ++j) {
                    const std::size_t p = std::size_t(2 * y + (j >> 1)) * W + std::size_t(2 * x + (j & 1));
                    avg[cfg.colorAt[j]] += sum[p] * inv * cfg.wbGains[j];
                    ++cnt[cfg.colorAt[j]];
                }
                // Not clipped at zero per group: noise must cancel, not pile up in the noisier (red, blue) channels.
                for (int ch = 0; ch < 3; ++ch)
                    c[ch] += double(cmax[g * 3 + ch]) - (cnt[ch] ? avg[ch] / cnt[ch] : 0.0);
            }
        // Faint trails toward white: the same neutral amount added to every channel, three times the sum's noise (real
        // star colours are subtle; a faint trail's colour was mostly noise: saturated cyan / purple / yellow trails).
        const double prior = 3.0 * std::sqrt(double(std::max(used, 1))) * std::max({spread[0], spread[1], spread[2], 1e-3f});
        for (int ch = 0; ch < 3; ++ch) c[ch] = std::max(0.0, c[ch]) + prior;
        const double mean = (c[0] + 2 * c[1] + c[2]) / 4;
        for (int ch = 0; ch < 3; ++ch) gain[ch] = mean > 0 ? float(std::clamp(c[ch] / mean, 0.0, 4.0)) : 1.0f;
    }

    // The pending frame kept where its neighbours, turned with the sky, also have light (3 x 3 slack for the turn's
    // error): stars stay; a plane, satellite or meteor (one frame, or moving its own way) and a hot pixel (still on the
    // sensor while frames are moved back and the sky turns) go. One side alone at the run's ends.
    std::vector<float> cleanPending(const std::vector<float>* nextY, const Turn* nextTurn) const {
        const std::size_t P = std::size_t(W) * H;
        const bool useA = hasPrev && prevTurnOk && cfg.removeStreaks;
        const bool useB = nextY && nextTurn && cfg.removeStreaks;
        if (!useA && !useB) return pendY;
        std::vector<float> m(P);
        const Turn::At back = prevTurn.at(-1.0), fwd = nextTurn ? nextTurn->at(1.0) : Turn::At{};
        parallelRows(H, T, [&](std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t y = a; y < b; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    float v = -std::numeric_limits<float>::infinity();
                    double sx, sy;
                    if (useA) {
                        back.apply(x, y, sx, sy);  // where this point was in the frame before
                        v = std::max(v, bilinear(prevY.data(), W, H, float(sx), float(sy)));
                    }
                    if (useB) {
                        fwd.apply(x, y, sx, sy);  // where it is in the frame after
                        v = std::max(v, bilinear(nextY->data(), W, H, float(sx), float(sy)));
                    }
                    m[std::size_t(y) * W + x] = v;
                }
        });
        // 3 x 3 slack, then the pending frame no brighter than its neighbours there.
        std::vector<float> d(P);
        parallelRows(H, T, [&](std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t y = a; y < b; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    float v = -std::numeric_limits<float>::infinity();
                    for (int dy = -1; dy <= 1; ++dy) {
                        const int yy = std::clamp(int(y) + dy, 0, int(H) - 1);
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int xx = std::clamp(int(x) + dx, 0, int(W) - 1);
                            v = std::max(v, m[std::size_t(yy) * W + std::size_t(xx)]);
                        }
                    }
                    const std::size_t p = std::size_t(y) * W + x;
                    d[p] = std::min(pendY[p], v);
                }
        });
        return d;
    }
    // A frame's (or a rebuilt frame's) light into the trails.
    static void commitInto(const std::vector<float>& Yc, std::vector<float>& ymaxTo, std::vector<float>& maxLTo,
                           std::uint32_t W, std::uint32_t H2, std::uint32_t W2, unsigned T) {
        parallelRows(H2, T, [&](std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t gy = a; gy < b; ++gy)
                for (std::uint32_t gx = 0; gx < W2; ++gx) {
                    float L = 0;
                    for (int j = 0; j < 4; ++j) {
                        const std::size_t p = std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1);
                        ymaxTo[p] = std::max(ymaxTo[p], Yc[p]);
                        L += Yc[p];
                    }
                    const std::size_t g = std::size_t(gy) * W2 + gx;
                    maxLTo[g] = std::max(maxLTo[g], L);
                }
        });
    }
};

TrailsStack::TrailsStack(const TrailsConfig& config, TrailsLog log) : s_(new State) {
    if (config.width < 16 || config.height < 16 || (config.width & 1u) || (config.height & 1u))
        throw std::runtime_error("trails: width and height must be even and at least 16");
    if (!(config.white > config.black[0]))
        throw std::runtime_error("trails: white must be above black");
    State& s = *s_;
    s.cfg = config;
    for (float& g : s.cfg.wbGains)
        if (!(g > 0) || !std::isfinite(g)) g = 1.0f;
    s.log = std::move(log);
    s.W = config.width;
    s.H = config.height;
    s.W2 = s.W / 2;
    s.H2 = s.H / 2;
    s.W4 = s.W2 / 2;
    s.H4 = s.H2 / 2;
    s.T = threadCount(config.threads);
    const std::size_t P = std::size_t(s.W) * s.H, G = std::size_t(s.W2) * s.H2;
    s.sum.assign(P, 0.0f);
    s.ymax.assign(P, -std::numeric_limits<float>::infinity());
    s.cmax.assign(G * 3, 0.0f);
    s.cmaxL.assign(G, -std::numeric_limits<float>::infinity());
    s.maxL.assign(G, -std::numeric_limits<float>::infinity());
    s.clip.assign(G, 0);
    s.lone.assign(P, 0);
    s.warm.assign(P, 0);
    double w2 = 0;
    for (int j = 0; j < 4; ++j) {
        s.clipCode[j] = config.clipFraction > 0 ? config.clipFraction * config.white : std::numeric_limits<float>::max();
        w2 += double(s.cfg.wbGains[j]) * s.cfg.wbGains[j];
    }
    s.wbNorm = float(std::sqrt(w2));
}

TrailsStack::~TrailsStack() = default;

std::uint32_t TrailsStack::frames() const { return s_->n; }
std::uint32_t TrailsStack::dropped() const { return s_->dropped; }
float TrailsStack::noise() const { return s_->noiseNow(); }
const TrailsFrame& TrailsStack::lastFrame() const { return s_->last; }

std::uint32_t TrailsStack::hotPixels() const {
    const State& s = *s_;
    const std::uint32_t need = s.hotCount();
    std::uint32_t c = 0;
    for (std::uint8_t v : s.lone) c += v >= need ? 1u : 0u;
    return c;
}

double TrailsStack::add(const std::uint16_t* frame) {
    const auto t0 = std::chrono::steady_clock::now();
    State& s = *s_;
    const std::uint32_t W = s.W, H = s.H, W2 = s.W2, H2 = s.H2;
    const TrailsConfig& c = s.cfg;
    const std::size_t P = std::size_t(W) * H, G = std::size_t(W2) * H2;
    s.last = TrailsFrame{};

    // Black-subtracted levels.
    std::vector<float> v(P);
    parallelRows(H, s.T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t y = a; y < b; ++y)
            for (std::uint32_t x = 0; x < W; ++x)
                v[std::size_t(y) * W + x] = float(frame[std::size_t(y) * W + x]) - c.black[s.pos(x, y)];
    });
    auto val = [&](std::uint32_t x, std::uint32_t y) { return v[std::size_t(y) * W + x]; };

    // This frame's noise: same-colour neighbours two pixels apart, on a sample of rows (robust: stars and edges are
    // few). Their difference has sqrt(2) times one pixel's noise.
    float sigmaFrame;
    {
        std::vector<float> d;
        d.reserve(std::size_t(W) * (H / 16 + 1));
        for (std::uint32_t y = 4; y + 4 < H; y += 16)
            for (std::uint32_t x = 4; x + 6 < W; x += 3) d.push_back(val(x, y) - val(x + 2, y));
        sigmaFrame = std::max(d.empty() ? 1.0f : detail::robustSigma(d) / std::sqrt(2.0f), 0.1f);
    }
    const float sigma = float((s.noiseSum + sigmaFrame) / (s.n + 1));
    const float hotRise = c.hotSigma * sigma;

    // Hot pixels, on the sensor (before any move): lone bright pixels (above all eight same-colour neighbours by
    // hotSigma, and its four different-colour neighbours not following: a star's light reaches them too) are counted.
    // A pixel counted in a fair share of the frames so far is hidden in this frame, with the neighbour it leaks into.
    std::vector<std::uint8_t> loneNow(P, 0), leakTo(P, 255);
    parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t gy = std::max(a, 1u); gy < std::min(b, H2 - 1); ++gy)
            for (std::uint32_t gx = 1; gx + 1 < W2; ++gx)
                for (int j = 0; j < 4; ++j) {
                    const std::uint32_t x = 2 * gx + (j & 1), y = 2 * gy + (j >> 1);
                    const float vv = val(x, y);
                    float m = -1e30f;
                    for (int dy = -2; dy <= 2; dy += 2)
                        for (int dx = -2; dx <= 2; dx += 2)
                            if (dx || dy) m = std::max(m, val(x + dx, y + dy));
                    // Warm pixels (Dec 18: red / green dashes once frames are moved): over its neighbours' mean by
                    // 2.5 sigma, frame after frame (noise: ~1% of frames; a passing star: 1-3 frames of a run).
                    {
                        // Against the neighbours' median: a hot partner two pixels away doesn't hide this one.
                        float nb8[8];
                        int k8 = 0;
                        for (int dy = -2; dy <= 2; dy += 2)
                            for (int dx = -2; dx <= 2; dx += 2)
                                if (dx || dy) nb8[k8++] = val(x + dx, y + dy);
                        std::nth_element(nb8, nb8 + 4, nb8 + 8);
                        const float ex = vv - nb8[4];
                        if (ex > 2.5f * sigma && x >= 3 && y >= 3 && x + 3 < W && y + 3 < H) {
                            // Real detail (a lit edge, a lamp) is seen by the different-colour neighbours too.
                            float follow = 0;
                            const int fx[4] = {-1, 1, 0, 0}, fy[4] = {0, 0, -1, 1};
                            for (int k = 0; k < 4; ++k) {
                                const int nx = int(x) + fx[k], ny = int(y) + fy[k];
                                float nm = 0;
                                for (int dy = -2; dy <= 2; dy += 2)
                                    for (int dx = -2; dx <= 2; dx += 2)
                                        if (dx || dy) nm += val(std::uint32_t(nx + dx), std::uint32_t(ny + dy));
                                follow = std::max(follow, val(std::uint32_t(nx), std::uint32_t(ny)) - 0.125f * nm);
                            }
                            if (follow < 0.4f * ex) {
                                std::uint8_t& w = s.warm[std::size_t(y) * W + x];
                                if (w < 255) ++w;
                                // Far over the median, alone: hidden at once in the first frames (a pair two pixels
                                // apart beats the brightest-neighbour test below, and the two first frames vouched for
                                // each other in the light check: the user's green dot).
                                if (ex > hotRise) loneNow[std::size_t(y) * W + x] = 1;
                            }
                        }
                    }
                    const float rise = vv - m;
                    if (rise <= hotRise) continue;
                    float follow = 0;
                    int fk = -1;
                    const int ox[4] = {-1, 1, 0, 0}, oy[4] = {0, 0, -1, 1};
                    for (int k = 0; k < 4; ++k) {
                        const int nx = int(x) + ox[k], ny = int(y) + oy[k];
                        if (nx < 2 || ny < 2 || nx + 2 >= int(W) || ny + 2 >= int(H)) continue;
                        const float pair = 0.5f * (val(std::uint32_t(nx + 2 * oy[k]), std::uint32_t(ny + 2 * ox[k])) +
                                                   val(std::uint32_t(nx - 2 * oy[k]), std::uint32_t(ny - 2 * ox[k])));
                        const float f = val(std::uint32_t(nx), std::uint32_t(ny)) - pair;
                        if (f > follow) {
                            follow = f;
                            fk = k;
                        }
                    }
                    // A hot pixel leaks a little into one neighbour (about 30% on the X14U's dark frames).
                    if (follow < 0.4f * rise) {
                        const std::size_t p = std::size_t(y) * W + x;
                        loneNow[p] = 1;
                        if (fk >= 0 && follow > 3.0f * sigma) leakTo[p] = std::uint8_t(fk);
                        std::uint8_t& l = s.lone[p];
                        if (l < 255) ++l;
                    }
                }
    });
    {
        const std::uint32_t seen = s.n + 1;
        const std::uint32_t need = std::max<std::uint32_t>(2u, std::uint32_t(std::ceil(c.hotShare * float(seen))));
        std::vector<std::size_t> hide;
        for (std::size_t p = 0; p < P; ++p) {
            const std::uint32_t warmNeed = std::max<std::uint32_t>(3u, std::uint32_t(std::ceil(0.4f * float(seen))));
            const bool hot = (s.n < 3 && loneNow[p] != 0) || (s.n > 0 && (s.lone[p] >= need || s.warm[p] >= warmNeed));
            if (!hot) continue;
            hide.push_back(p);
            const std::uint32_t x = std::uint32_t(p % W), y = std::uint32_t(p / W);
            if (leakTo[p] < 4) {
                const int ox[4] = {-1, 1, 0, 0}, oy[4] = {0, 0, -1, 1};
                const int nx = int(x) + ox[leakTo[p]], ny = int(y) + oy[leakTo[p]];
                hide.push_back(std::size_t(ny) * W + std::size_t(nx));
            }
        }
        std::vector<std::uint8_t> hidden(P, 0);
        for (std::size_t p : hide) hidden[p] = 1;
        for (std::size_t p : hide) {
            const int x = int(p % W), y = int(p / W);
            // The median of the same-colour neighbours not hidden (a flickering partner two pixels away, not hidden
            // this frame, pulled a mean up: the user's green dot, Dec 18).
            float nb[8];
            int cnt = 0;
            for (int dy = -2; dy <= 2; dy += 2)
                for (int dx = -2; dx <= 2; dx += 2) {
                    const int nx = x + dx, ny = y + dy;
                    if ((!dx && !dy) || nx < 0 || ny < 0 || nx >= int(W) || ny >= int(H)) continue;
                    const std::size_t q = std::size_t(ny) * W + std::size_t(nx);
                    if (hidden[q]) continue;
                    nb[cnt++] = v[q];
                }
            if (cnt) {
                std::nth_element(nb, nb + cnt / 2, nb + cnt);
                v[p] = nb[cnt / 2];
            }
        }
    }

    // White-balanced brightness of every site, and its half-resolution sum (stars and ground).
    std::vector<float> Y(P), Yh(G);
    parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t gy = a; gy < b; ++gy)
            for (std::uint32_t gx = 0; gx < W2; ++gx) {
                float L = 0;
                for (int j = 0; j < 4; ++j) {
                    const std::size_t p = std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1);
                    Y[p] = v[p] * c.wbGains[j];
                    L += Y[p];
                }
                Yh[std::size_t(gy) * W2 + gx] = L;
            }
    });
    // Structure: stars removed (an opening wider than a star), for the ground; the stars alone (the rest).
    const std::vector<float> Sh = rankFilter(rankFilter(Yh, W2, H2, 2, false, s.T), W2, H2, 2, true, s.T);
    std::vector<float> Sq(std::size_t(s.W4) * s.H4);
    for (std::uint32_t y = 0; y < s.H4; ++y)
        for (std::uint32_t x = 0; x < s.W4; ++x) {
            const std::size_t a = std::size_t(2 * y) * W2 + 2 * x;
            Sq[std::size_t(y) * s.W4 + x] = 0.25f * (Sh[a] + Sh[a + 1] + Sh[a + W2] + Sh[a + W2 + 1]);
        }
    const float sigmaL = 2.0f * sigma * s.wbNorm * 0.5f;

    // The ground's move from the first frame.
    double mTx = s.lastTx, mTy = s.lastTy, mK = s.lastK, mR = s.lastR;
    const double cxF = 0.5 * double(W), cyF = 0.5 * double(H);
    // Rawr 17U fork (Paulo's run, Dec 27: the phone sagged by ~0.6 degrees): a phone that tilts moves the picture's edges
    // more than its centre: a shift (tx, ty) at the centre is (tx, ty) + (tx * rx + ty * ry) * (rx, ry) / f^2 elsewhere.
    // At 32 px that was up to 4 px off a plain shift, too much for the tiles to agree on (0.75 px). iff2 = 0: a plain shift.
    const double iff2 = c.focalPx > 0 ? 1.0 / (double(c.focalPx) * double(c.focalPx)) : 0.0;
    if (c.align) {
        if (!s.refSet) {
            s.refSet = true;
            s.refQ = Sq;
            s.refH = Sh;
            // Tiles with texture well above the noise: the structure image's spread within 32 x 32 quarter pixels.
            const int S = 32;
            const float sigmaQ = sigmaL * 0.5f;  // four half-resolution values averaged
            std::vector<std::pair<float, Tile>> cand;
            for (int y = 8; y + S + 8 <= int(s.H4); y += S)
                for (int x = 8; x + S + 8 <= int(s.W4); x += S) {
                    double m = 0, m2 = 0;
                    for (int yy = 0; yy < S; ++yy)
                        for (int xx = 0; xx < S; ++xx) {
                            const double q = Sq[std::size_t(y + yy) * s.W4 + std::size_t(x + xx)];
                            m += q;
                            m2 += q * q;
                        }
                    m /= S * S;
                    const double sd = std::sqrt(std::max(0.0, m2 / (S * S) - m * m));
                    if (sd > 8.0 * sigmaQ) cand.push_back({float(sd), Tile{x, y, S}});
                }
            std::sort(cand.begin(), cand.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            s.last.sharpness = 1.0f;
            for (std::size_t i = 0; i < cand.size() && i < 32; ++i) {
                s.tilesQ.push_back(cand[i].second);
                const Tile& t = cand[i].second;
                s.tileDetail.push_back(edgeEnergy(Sh, W2, H2, 2 * t.x, 2 * t.y, 2 * t.size));
            }
            s.ground = s.tilesQ.size() >= 4;
            mTx = mTy = mK = mR = 0;
            s.last.shiftFound = s.ground;
        } else if (s.ground) {
            std::vector<double> qx, qy, tx, ty;  // tile centres (full resolution) and their offsets
            std::vector<std::size_t> tid;        // each offset's tile
            std::vector<float> detailRatio;
            if (s.tileMiss.size() != s.tilesQ.size()) s.tileMiss.assign(s.tilesQ.size(), 0);
            // Tiles that disagreed in 4 or more of the last 10 frames sit out: at most a third of them, those that
            // disagreed most (Dec 19: uncapped, up to 19 of 32 sat out on the user's run, and the few left agreeing
            // with each other passed for a strong fit).
            std::vector<std::uint8_t> out(s.tilesQ.size(), 0);
            {
                std::vector<std::pair<std::size_t, std::size_t>> misses;  // (count, tile)
                for (std::size_t ti = 0; ti < s.tilesQ.size(); ++ti) {
                    const std::size_t c = std::bitset<10>(s.tileMiss[ti] & 0x3FFu).count();
                    if (c >= 4) misses.emplace_back(c, ti);
                }
                std::sort(misses.begin(), misses.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                const std::size_t cap = s.tilesQ.size() / 3;
                if (misses.size() > cap) misses.resize(cap);
                for (const auto& m : misses) out[m.second] = 1;
                s.tilesOut = misses.size();
            }
            std::vector<std::uint8_t> matched(s.tilesQ.size(), 0);
            for (std::size_t ti = 0; ti < s.tilesQ.size(); ++ti) {
                const Tile& t = s.tilesQ[ti];
                float ox, oy;
                // Rawr 17U fork: looked for around where the last move puts it. Around zero, a ground more than 28 px
                // away from the first frame's was never found again.
                const double lrx = 4.0 * (t.x + t.size / 2.0) - cxF, lry = 4.0 * (t.y + t.size / 2.0) - cyF;
                const double tilt = (s.lastTx * lrx + s.lastTy * lry) * iff2;
                const int px = int(std::lround(0.25 * (s.lastTx + (s.lastK + tilt) * lrx - s.lastR * lry)));
                const int py = int(std::lround(0.25 * (s.lastTy + (s.lastK + tilt) * lry + s.lastR * lrx)));
                if (!matchTile(s.refQ, Sq, s.W4, s.H4, t, px, py, 7, ox, oy)) continue;
                // Refine at half resolution around the quarter estimate.
                const Tile th{2 * t.x, 2 * t.y, 2 * t.size};
                float hx, hy;
                if (!matchTile(s.refH, Sh, W2, H2, th, int(std::lround(2 * ox)), int(std::lround(2 * oy)), 2, hx, hy)) continue;
                qx.push_back(4.0 * (t.x + t.size / 2.0));
                qy.push_back(4.0 * (t.y + t.size / 2.0));
                if (s.tileDetail[ti] > 0)
                    detailRatio.push_back(float(edgeEnergy(Sh, W2, H2, th.x + int(std::lround(hx)), th.y + int(std::lround(hy)), th.size) /
                                                s.tileDetail[ti]));
                tx.push_back(2.0 * hx);
                ty.push_back(2.0 * hy);
                tid.push_back(ti);
                matched[ti] = 1;
            }
            std::size_t inPlay = 0;  // matched tiles not sitting out
            for (std::size_t i = 0; i < tid.size(); ++i) inPlay += out[tid[i]] ? 0 : 1;
            if (inPlay >= 3) {
                // Offset first (median), then zoom and turn when the tiles spread wide enough to tell, least squares on
                // the tiles that agree; tiles more than 0.75 px off the fit are left out (a tree in the wind, a cloud).
                std::vector<float> fx, fy;
                for (std::size_t i = 0; i < tx.size(); ++i)
                    if (!out[tid[i]]) {
                        // Against the last move, at the centre (the tiles lie along an edge, where a tilt moves more).
                        const double rx = qx[i] - cxF, ry = qy[i] - cyF;
                        const double tilt = (s.lastTx * rx + s.lastTy * ry) * iff2;
                        fx.push_back(float((tx[i] - (s.lastTx + (s.lastK + tilt) * rx - s.lastR * ry)) / (1.0 + rx * rx * iff2)));
                        fy.push_back(float((ty[i] - (s.lastTy + (s.lastK + tilt) * ry + s.lastR * rx)) / (1.0 + ry * ry * iff2)));
                    }
                double bx = s.lastTx + median(fx), by = s.lastTy + median(fy), k = s.lastK, r = s.lastR;
                // How far the fit is from tile i's offset.
                auto miss = [&](std::size_t i, double& ex, double& ey) {
                    const double rx = qx[i] - cxF, ry = qy[i] - cyF, z = k + (bx * rx + by * ry) * iff2;
                    ex = bx + z * rx - r * ry - tx[i];
                    ey = by + z * ry + r * rx - ty[i];
                };
                bool fitKR = false;  // the last pass measured zoom and roll (tiles spread wide enough)
                std::vector<std::uint8_t> use(tx.size(), 0);
                double minX = 1e30, maxX = -1e30, minY = 1e30, maxY = -1e30;
                for (int pass = 0; pass < 3; ++pass) {
                    std::size_t agree = 0;
                    minX = minY = 1e30;
                    maxX = maxY = -1e30;
                    for (std::size_t i = 0; i < tx.size(); ++i) {
                        double ex, ey;
                        miss(i, ex, ey);
                        use[i] = (!out[tid[i]] && std::fabs(ex) < 0.75 && std::fabs(ey) < 0.75) ? 1 : 0;
                        if (use[i]) {
                            ++agree;
                            minX = std::min(minX, qx[i]);
                            maxX = std::max(maxX, qx[i]);
                            minY = std::min(minY, qy[i]);
                            maxY = std::max(maxY, qy[i]);
                        }
                    }
                    if (agree < 3) break;
                    const bool wide = (maxX - minX) > 0.35 * double(W) || (maxY - minY) > 0.35 * double(H);
                    // Normal equations for (bx, by, k, r) or just (bx, by).
                    double A[4][5] = {};
                    for (std::size_t i = 0; i < tx.size(); ++i) {
                        if (!use[i]) continue;
                        const double rx = qx[i] - cxF, ry = qy[i] - cyF;
                        const double rowx[4] = {1 + rx * rx * iff2, rx * ry * iff2, rx, -ry};
                        const double rowy[4] = {rx * ry * iff2, 1 + ry * ry * iff2, ry, rx};
                        for (int a = 0; a < 4; ++a) {
                            for (int b = 0; b < 4; ++b) A[a][b] += rowx[a] * rowx[b] + rowy[a] * rowy[b];
                            A[a][4] += rowx[a] * tx[i] + rowy[a] * ty[i];
                        }
                    }
                    const int nUnk = wide ? 4 : 2;
                    // Gauss-Jordan on the nUnk x nUnk system.
                    bool okSolve = true;
                    for (int col = 0; col < nUnk && okSolve; ++col) {
                        int piv = col;
                        for (int rr = col + 1; rr < nUnk; ++rr)
                            if (std::fabs(A[rr][col]) > std::fabs(A[piv][col])) piv = rr;
                        if (std::fabs(A[piv][col]) < 1e-12) {
                            okSolve = false;
                            break;
                        }
                        std::swap(A[piv], A[col]);
                        for (int rr = 0; rr < nUnk; ++rr) {
                            if (rr == col) continue;
                            const double f = A[rr][col] / A[col][col];
                            for (int cc = col; cc < 4; ++cc) A[rr][cc] -= f * A[col][cc];
                            A[rr][4] -= f * A[col][4];
                        }
                    }
                    if (!okSolve) break;
                    bx = A[0][4] / A[0][0];
                    by = A[1][4] / A[1][1];
                    k = wide ? std::clamp(A[2][4] / A[2][2], -0.003, 0.003) : 0.0;
                    r = wide ? std::clamp(A[3][4] / A[3][3], -0.003, 0.003) : 0.0;
                    fitKR = wide;
                }
                std::size_t agree = 0;
                for (std::uint8_t u : use) agree += u;
                if (detailRatio.size() >= 3) s.last.sharpness = median(detailRatio);
                // Dec 18 (user: steps all along the trails): needing half the tiles to agree failed on frames where
                // trees swayed, the last move was kept while the camera crept on, and the next good frame jumped
                // (~1-1.4 px). A quarter (the house, the horizon) is enough. Zoom and roll change slowly (focus
                // breathing, sag).
                // Each tile's outcome against this fit (tiles sitting out too: one that calms down comes back).
                {
                    std::vector<std::uint8_t> ok(s.tilesQ.size(), 0);
                    for (std::size_t i = 0; i < tx.size(); ++i) {
                        double ex, ey;
                        miss(i, ex, ey);
                        ok[tid[i]] = (std::fabs(ex) < 0.75 && std::fabs(ey) < 0.75) ? 1 : 0;
                    }
                    for (std::size_t ti = 0; ti < s.tilesQ.size(); ++ti)
                        s.tileMiss[ti] = std::uint16_t(((s.tileMiss[ti] << 1) | (matched[ti] && ok[ti] ? 0u : 1u)) & 0x3FFu);
                }
                if (agree >= 3 && agree * 4 >= inPlay) {
                    // Dec 19 (user's corner steps): a fit over tiles too close together has no zoom or roll; it used to
                    // go in as 0, and the roll flipped between ~-0.00045 and 0 (1.1-1.6 px at the corners). Such a frame
                    // keeps the last ones.
                    if (fitKR) {
                        s.zoomHist.push_back(k);
                        s.rollHist.push_back(r);
                        if (s.zoomHist.size() > 3) s.zoomHist.pop_front();
                        if (s.rollHist.size() > 3) s.rollHist.pop_front();
                    }
                    // The median of the last 3: one odd frame left out, a real change followed within two (a median
                    // of 9 switched over late and at once: 2 px at the corner, frame 30 of the user's run; raw values
                    // scatter only ~0.1 px at the corners).
                    auto med = [](const std::deque<double>& d) {
                        std::vector<double> v(d.begin(), d.end());
                        std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
                        return v[v.size() / 2];
                    };
                    // The zoom is focus breathing as the phone cools: ~0.08% over 35 min on the user's run (~0.0004% a
                    // frame). Measured on the ground along the bottom, trees swaying at its ends read as zoom: frame to
                    // frame it jumped up to 0.045% (over 1 px at the top corners: the steps that stayed, Dec 18 21:16).
                    // The zoom applied follows the measurement by at most 0.002% a frame.
                    const double kTarget = s.zoomHist.empty() ? s.zoomApplied : med(s.zoomHist);
                    const double kS = s.zoomApplied + std::clamp(kTarget - s.zoomApplied, -2e-5, 2e-5);
                    s.zoomApplied = kS;
                    // The roll (Dec 19): when the last 3 measured agree (within 5e-5 rad, ~0.1 px at the corners) it
                    // is real (a knock that turned the phone) and is taken at once; else it moves by at most 2e-5 rad
                    // a frame (0.05 px at the corners), so a stray reading can't kink the corners.
                    const double rTarget = s.rollHist.empty() ? s.rollApplied : med(s.rollHist);
                    const bool rollSteady = s.rollHist.size() == 3 &&
                        *std::max_element(s.rollHist.begin(), s.rollHist.end()) -
                            *std::min_element(s.rollHist.begin(), s.rollHist.end()) < 5e-5;
                    const double rS = rollSteady ? rTarget : s.rollApplied + std::clamp(rTarget - s.rollApplied, -2e-5, 2e-5);
                    s.rollApplied = rS;
                    // The offset at the centre refitted with the smoothed zoom / roll (mean over the agreeing tiles).
                    double a00 = 0, a01 = 0, a11 = 0, b0 = 0, b1 = 0;
                    for (std::size_t i = 0; i < tx.size(); ++i)
                        if (use[i]) {
                            const double rx = qx[i] - cxF, ry = qy[i] - cyF;
                            const double u = 1 + rx * rx * iff2, v = rx * ry * iff2, w = 1 + ry * ry * iff2;
                            const double dx = tx[i] - (kS * rx - rS * ry), dy = ty[i] - (kS * ry + rS * rx);
                            a00 += u * u + v * v;
                            a01 += v * (u + w);
                            a11 += v * v + w * w;
                            b0 += u * dx + v * dy;
                            b1 += v * dx + w * dy;
                        }
                    const double det = a00 * a11 - a01 * a01;
                    // Dec 19: a strong fit (90% or more of the tiles in play agree) is taken as measured (a knock is
                    // followed at once). A weaker one (the user's frames 122-186: ~20 of 25, the offset jumping up to
                    // 1 px and back) goes through the median of the last 3 and is followed by a share that falls with
                    // the agreement, down to a fifth at 60% or fewer: a weak fit can't jump the trails, slow sag is
                    // still followed.
                    s.measTx = (a11 * b0 - a01 * b1) / det;
                    s.measTy = (a00 * b1 - a01 * b0) / det;
                    s.offHistX.push_back(s.measTx);
                    s.offHistY.push_back(s.measTy);
                    if (s.offHistX.size() > 3) {
                        s.offHistX.pop_front();
                        s.offHistY.pop_front();
                    }
                    // Agreement over the reference's tiles not sitting out, found or not (Dec 19: frame 124 of the
                    // user's run found 22 of 32, all agreeing on a 1.7 px jump the stars only partly showed).
                    const double frac = double(agree) / double(std::max<std::size_t>(s.tilesQ.size() - s.tilesOut, 1));
                    // Rawr 17U fork: also as measured when it goes on as the two before did (within 0.5 px): a phone that
                    // sags moves by 2 px a frame, which a median of 3 followed by a share of it trails behind.
                    bool steady = false;
                    if (s.offHistX.size() == 3 && frac >= 0.5)
                        steady = std::fabs(s.offHistX[2] - 2 * s.offHistX[1] + s.offHistX[0]) < 0.5 &&
                                 std::fabs(s.offHistY[2] - 2 * s.offHistY[1] + s.offHistY[0]) < 0.5;
                    // And when three quarters agree on a move of more than 1.2 px: more than the stray readings above.
                    const bool jumped = frac >= 0.75 && std::hypot(s.measTx - s.lastTx, s.measTy - s.lastTy) > 1.2;
                    const bool strong = frac >= 0.9 || steady || jumped || s.offHistX.size() < 3;
                    const double gain = strong ? 1.0 : std::clamp((frac - 0.6) / 0.3, 0.2, 1.0);
                    const double tX = strong ? s.measTx : med(s.offHistX);
                    const double tY = strong ? s.measTy : med(s.offHistY);
                    mTx = s.lastTx + gain * (tX - s.lastTx);
                    mTy = s.lastTy + gain * (tY - s.lastTy);
                    s.lastGain = gain;
                    mK = kS;
                    mR = rS;
                    s.last.shiftFound = true;
                }
                s.last.tiles = std::uint32_t(tx.size());
                s.last.agree = std::uint32_t(agree);
            }
        }
    }
    s.last.dx = float(mTx);
    s.last.dy = float(mTy);
    s.last.zoom = float(mK);
    s.last.turn = float(mR);
    if (s.log) {
        char line[220];
        std::snprintf(line, sizeof line,
                      "TRAILS_FRAME i=%u found=%d tiles=%u agree=%u out=%zu dx=%.2f dy=%.2f meas=%.2f,%.2f g=%.2f zoom=%.4f%% "
                      "roll=%.5f sharp=%.3f",
                      s.n + s.dropped, s.last.shiftFound ? 1 : 0, s.last.tiles, s.last.agree, s.tilesOut, mTx, mTy,
                      s.measTx, s.measTy, s.lastGain, mK * 100.0, mR, double(s.last.sharpness));
        s.log(line);
    }
    const float dx = float(mTx), dy = float(mTy);
    // The move at a full-resolution point.
    auto moveAt = [&](double x, double y, double& ox, double& oy) {
        const double rx = x - cxF, ry = y - cyF;
        const double z = mK + (mTx * rx + mTy * ry) * iff2;
        ox = x + mTx + z * rx - mR * ry;
        oy = y + mTy + z * ry + mR * rx;
    };

    // Left out: the ground's edges clearly softer than in the recent frames (the phone moved while this frame was
    // exposing). Without ground in view there is nothing steady to tell by: every frame is used.
    if (c.smearRatio > 0 && s.last.sharpness > 0 && s.sharpHist.size() >= 3) {
        std::vector<float> h(s.sharpHist.begin(), s.sharpHist.end());
        const float ref = median(std::move(h));
        // Last night's frames scattered ~1% around the recent median; an 8 px smear took 24% off.
        if (s.last.sharpness < c.smearRatio * ref) s.last.smeared = true;
        // Rawr 17U fork (Paulo's run, Dec 24, 120 x 10 s): the ground went from ~1.00 to ~0.68 at frame 7 and stayed
        // there (wind, haze on the lens, focus settling). The recent frames' level only followed used frames, so every
        // frame after it was left out: 113 of 120, a 20 min run with 1.5 min of trails. A knock is one or two frames,
        // each at its own level; three in a row within 10% of each other are how the run looks now: used from here on
        // (the two before are rebuilt as any gap).
        if (s.last.smeared) {
            s.softRun.push_back(s.last.sharpness);
            if (s.softRun.size() > 3) s.softRun.pop_front();
            const auto [lo, hi] = std::minmax_element(s.softRun.begin(), s.softRun.end());
            if (s.softRun.size() == 3 && *hi - *lo <= 0.1f * *hi) {
                s.last.smeared = false;
                s.sharpHist.assign(s.softRun.begin(), s.softRun.end());
                if (s.log) {
                    char line[120];
                    std::snprintf(line, sizeof line, "TRAILS_LEVEL ground softer for good: %.3f -> %.3f", double(ref),
                                  double(median(std::vector<float>(s.softRun.begin(), s.softRun.end()))));
                    s.log(line);
                }
            }
        }
    }
    if (!s.last.smeared) s.softRun.clear();
    if (s.last.smeared) {
        ++s.dropped;
        ++s.pending;
        if (s.log) {
            char line[200];
            std::snprintf(line, sizeof line, "TRAILS_DROP smeared sharpness=%.3f shift=%.2f,%.2f", double(s.last.sharpness),
                          mTx, mTy);
            s.log(line);
        }
        return msSince(t0);
    }
    if (s.last.sharpness > 0) {
        s.sharpHist.push_back(s.last.sharpness);
        if (s.sharpHist.size() > 8) s.sharpHist.pop_front();
    }
    s.lastTx = mTx;
    s.lastTy = mTy;
    s.lastK = mK;
    s.lastR = mR;

    // Move the frame back onto the first: the levels per colour plane (for the average), the brightness on the full
    // grid (for the trails; white balanced, so neighbours of any colour belong to the same picture).
    // Largest move anywhere in the picture (corners).
    double far = 0;
    for (int corner = 0; corner < 4; ++corner) {
        const double x = (corner & 1) ? double(W) : 0.0, y = (corner & 2) ? double(H) : 0.0;
        double ox, oy;
        moveAt(x, y, ox, oy);
        far = std::max(far, std::hypot(ox - x, oy - y));
    }
    // Under 0.3 px anywhere: left as it is (the ground's fit scatters ~0.1-0.2 px; resampling would soften the frame).
    const bool move = far > 0.3 || std::fabs(dx) > 0.3f || std::fabs(dy) > 0.3f;
    std::vector<float> vs, Ys;
    if (move) {
        ++s.moved;
        s.maxShift = std::max(s.maxShift, float(far));
        vs.resize(P);
        Ys.resize(P);
        // Colour planes: (W2 x H2) each, sample at (x + dx) / 2.
        std::vector<float> plane(G);
        for (int j = 0; j < 4; ++j) {
            const std::uint32_t ox = std::uint32_t(j & 1), oy = std::uint32_t(j >> 1);
            for (std::uint32_t gy = 0; gy < H2; ++gy)
                for (std::uint32_t gx = 0; gx < W2; ++gx) plane[std::size_t(gy) * W2 + gx] = v[std::size_t(2 * gy + oy) * W + 2 * gx + ox];
            parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
                for (std::uint32_t gy = a; gy < b; ++gy)
                    for (std::uint32_t gx = 0; gx < W2; ++gx) {
                        double sx, sy;
                        moveAt(double(2 * gx + ox), double(2 * gy + oy), sx, sy);
                        vs[std::size_t(2 * gy + oy) * W + 2 * gx + ox] =
                            bilinear(plane.data(), W2, H2, float(0.5 * (sx - ox)), float(0.5 * (sy - oy)));
                    }
            });
        }
        parallelRows(H, s.T, [&](std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t y = a; y < b; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    double sx, sy;
                    moveAt(double(x), double(y), sx, sy);
                    Ys[std::size_t(y) * W + x] = bilinear(Y.data(), W, H, float(sx), float(sy));
                }
        });
    }
    const std::vector<float>& V = move ? vs : v;
    const std::vector<float>& YY = move ? Ys : Y;

    // Combine.
    std::vector<float> colPlane(G * 3);
    parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t gy = a; gy < b; ++gy)
            for (std::uint32_t gx = 0; gx < W2; ++gx) {
                const std::size_t g = std::size_t(gy) * W2 + gx;
                float col[3] = {0, 0, 0};
                int cnt[3] = {0, 0, 0};
                for (int j = 0; j < 4; ++j) {
                    const std::size_t p = std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1);
                    s.sum[p] += V[p];
                    col[c.colorAt[j]] += V[p] * c.wbGains[j];
                    ++cnt[c.colorAt[j]];
                    if (V[p] + c.black[j] >= s.clipCode[j]) s.clip[g] = 1;
                }
                for (int ch = 0; ch < 3; ++ch) colPlane[g * 3 + ch] = cnt[ch] ? col[ch] / float(cnt[ch]) : 0.0f;
            }
    });
    // The trail's colour in this frame: each channel over 3 x 3 groups (6 x 6 px), so all of a star's light counts
    // whichever colour sites it fell on (one group's red or blue site alone catches a star's peak only when centred on
    // it: their maximum came out too high, the trails blue / magenta).
    {
        std::vector<float> rowBox(G * 3);
        parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t gy = a; gy < b; ++gy)
                for (std::uint32_t gx = 0; gx < W2; ++gx)
                    for (int ch = 0; ch < 3; ++ch) {
                        float acc = 0;
                        for (int d = -1; d <= 1; ++d) {
                            const std::uint32_t xx = std::uint32_t(std::clamp(int(gx) + d, 0, int(W2) - 1));
                            acc += colPlane[(std::size_t(gy) * W2 + xx) * 3 + ch];
                        }
                        rowBox[(std::size_t(gy) * W2 + gx) * 3 + ch] = acc;
                    }
        });
        parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t gy = a; gy < b; ++gy)
                for (std::uint32_t gx = 0; gx < W2; ++gx) {
                    float box[3];
                    for (int ch = 0; ch < 3; ++ch) {
                        float acc = 0;
                        for (int d = -1; d <= 1; ++d) {
                            const std::uint32_t yy = std::uint32_t(std::clamp(int(gy) + d, 0, int(H2) - 1));
                            acc += rowBox[(std::size_t(yy) * W2 + gx) * 3 + ch];
                        }
                        box[ch] = acc / 9.0f;
                    }
                    // All three channels from the frame in which the patch was brightest (a maximum per channel
                    // picks each channel's noise peak: the noisier red and blue came out too strong).
                    const std::size_t g = std::size_t(gy) * W2 + gx;
                    const float L = box[0] + 2 * box[1] + box[2];
                    if (L > s.cmaxL[g]) {
                        s.cmaxL[g] = L;
                        for (int ch = 0; ch < 3; ++ch) s.cmax[g * 3 + ch] = box[ch];
                    }
                }
        });
    }

    // The sky's turn from the pending frame to this one (m steps: frames left out in between).
    // Stars of this frame as moved by the ground (the sky's turn is measured between these, before any correction).
    const std::vector<float> curStars = starsOf(YY, W, H, s.T);
    Turn turn;
    bool turnOk = false;
    std::size_t turnTiles = 0;
    const std::uint32_t m = s.pending + 1;
    if (s.hasPend) turnOk = estimateTurn(s.pendStars, curStars, W2, H2, m, sigmaL, turn, turnTiles);
    // The stars check the ground (Dec 18, user: steps all along the trails; the log showed the ground's move jumping
    // 0.5-1 px between frames mid-run): after the ground's move the stars should have stepped as the sky turns, the
    // same as in the recent frames. This frame's error e = the step's difference from the recent median plus the
    // pending frame's own correction (both were moved by the ground). Over 0.3 px: the ground misled (trees in a
    // gust, a light changing) and this frame's trails are put where the stars say; the average (house, trees) keeps
    // the ground's move.
    std::vector<float> Yfixed;
    double fixX = 0, fixY = 0;
    if (turnOk && turnTiles >= 12) {
        const double midX = 0.5 * double(W), midY = 0.5 * double(H);
        double ox, oy;
        turn.apply(1.0, midX, midY, ox, oy);
        const double stepX = (ox - midX) / m, stepY = (oy - midY) / m;  // ground-moved to ground-moved, per frame
        if (s.skyDx.size() >= 4 && c.align) {
            std::vector<double> hx(s.skyDx.begin(), s.skyDx.end()), hy(s.skyDy.begin(), s.skyDy.end());
            std::nth_element(hx.begin(), hx.begin() + std::ptrdiff_t(hx.size() / 2), hx.end());
            std::nth_element(hy.begin(), hy.begin() + std::ptrdiff_t(hy.size() / 2), hy.end());
            // A jump of the stars over 0.3 px starts a correction; corrections fade back to the ground's move by
            // 15% a frame (the ground stays the long-term reference: a correction from noise mustn't stay, and a
            // jump undone gradually leaves no step).
            double ix = (stepX - hx[hx.size() / 2]) * m, iy = (stepY - hy[hy.size() / 2]) * m;
            if (std::hypot(ix, iy) < 0.3) ix = iy = 0;
            const double keep = std::pow(0.85, double(m));
            fixX = keep * s.pendFixX + ix;
            fixY = keep * s.pendFixY + iy;
            if (std::hypot(fixX, fixY) < 0.05) fixX = fixY = 0;
        }
        // The sky's own step joins the history: the measured one less the two frames' corrections.
        s.skyDx.push_back(stepX - (fixX - s.pendFixX) / m);
        s.skyDy.push_back(stepY - (fixY - s.pendFixY) / m);
        if (s.skyDx.size() > 9) {
            s.skyDx.pop_front();
            s.skyDy.pop_front();
        }
        if (fixX != 0 || fixY != 0) {
            // This frame's stars are fix too far along: sample them from there.
            Yfixed.resize(P);
            parallelRows(H, s.T, [&](std::uint32_t a, std::uint32_t b) {
                for (std::uint32_t y = a; y < b; ++y)
                    for (std::uint32_t x = 0; x < W; ++x)
                        Yfixed[std::size_t(y) * W + x] = bilinear(YY.data(), W, H, float(x + fixX), float(y + fixY));
            });
            ++s.starFixed;
            s.last.starFixX = float(fixX);
            s.last.starFixY = float(fixY);
            if (s.log) {
                char line[160];
                std::snprintf(line, sizeof line, "TRAILS_STARFIX i=%u by=%.2f,%.2f tiles=%zu", s.n + s.dropped, fixX, fixY,
                              turnTiles);
                s.log(line);
            }
        }
        // The turn from the pending frame as it went into the trails to this one as it will.
        turn.ex += s.pendFixX - fixX;
        turn.ey += s.pendFixY - fixY;
        if (s.log) {
            char line[200];
            std::snprintf(line, sizeof line, "TRAILS_STARCHECK i=%u ok=1 tiles=%zu step=%.2f,%.2f fix=%.2f,%.2f",
                          s.n + s.dropped, turnTiles, stepX, stepY, fixX, fixY);
            s.log(line);
        }
    } else if (s.log && s.hasPend) {
        // Dec 19: why a frame went unchecked (too few stars matched: haze, cloud, a dim frame).
        char line[160];
        std::snprintf(line, sizeof line, "TRAILS_STARCHECK i=%u ok=0 found=%d tiles=%zu", s.n + s.dropped, turnOk ? 1 : 0,
                      turnTiles);
        s.log(line);
    }
    const std::vector<float>& YT = Yfixed.empty() ? YY : Yfixed;  // this frame for the trails
    if (s.hasPend) {
        // The pending frame into the trails, kept where its neighbours have light too.
        State::commitInto(s.cleanPending(&YT, turnOk ? &turn : nullptr), s.ymax, s.maxL, W, H2, W2, s.T);
        // Frames left out between the two: rebuilt along the turn, the darker of the two neighbours (a plane or meteor
        // in one of them isn't copied).
        if (s.pending > 0 && turnOk && c.fillGaps > 0 && s.pending <= c.fillGaps) {
            std::vector<float> fill(P);
            for (std::uint32_t k = 1; k < m; ++k) {
                const double sk = double(k) / m;
                const Turn::At ta = turn.at(-sk), tb = turn.at(1.0 - sk);
                parallelRows(H, s.T, [&](std::uint32_t a, std::uint32_t b) {
                    for (std::uint32_t y = a; y < b; ++y)
                        for (std::uint32_t x = 0; x < W; ++x) {
                            // Where this point was in the earlier frame, and where it is in this one.
                            double ax, ay, bx, by;
                            ta.apply(x, y, ax, ay);
                            tb.apply(x, y, bx, by);
                            const float va = bilinear(s.pendY.data(), W, H, float(ax), float(ay));
                            const float vb = bilinear(YT.data(), W, H, float(bx), float(by));
                            fill[std::size_t(y) * W + x] = std::min(va, vb);
                        }
                });
                State::commitInto(fill, s.ymax, s.maxL, W, H2, W2, s.T);
            }
            s.last.filled = m - 1;
            s.filled += m - 1;
            if (s.log) {
                char line[200];
                std::snprintf(line, sizeof line, "TRAILS_FILL frames=%u turnDeg=%.4f tiles=%zu", m - 1,
                              double(turn.a) * 180.0 / M_PI, turnTiles);
                s.log(line);
            }
        }
        s.prevY = std::move(s.pendY);
        s.hasPrev = true;
        s.prevTurn = turn;
        s.prevTurnOk = turnOk;
    }
    s.pendY = YT;
    s.pendFixX = fixX;
    s.pendFixY = fixY;
    s.pendStars = curStars;
    s.pendSigmaL = sigmaL;
    s.hasPend = true;
    s.pending = 0;
    s.noiseSum += sigmaFrame;
    ++s.n;
    s.last.used = true;
    return msSince(t0);
}

TrailsResult TrailsStack::render() const {
    const auto t0 = std::chrono::steady_clock::now();
    const State& s = *s_;
    if (s.n == 0) throw std::runtime_error("trails: no frames");
    const std::uint32_t W = s.W, H = s.H, W2 = s.W2, H2 = s.H2;
    const std::size_t P = std::size_t(W) * H, G = std::size_t(W2) * H2;
    const float inv = 1.0f / float(s.n);
    // The last frame isn't in the trails yet (it waits for its next neighbour): added here with the one before.
    std::vector<float> ymax = s.ymax, maxL = s.maxL;
    if (s.hasPend) State::commitInto(s.cleanPending(nullptr, nullptr), ymax, maxL, W, H2, W2, s.T);
    // Trail groups and their share.
    std::vector<float> share(G, 0.0f);
    std::atomic<std::uint32_t> trails{0};
    parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
        std::uint32_t t = 0;
        for (std::uint32_t gy = a; gy < b; ++gy)
            for (std::uint32_t gx = 0; gx < W2; ++gx) {
                const std::size_t g = std::size_t(gy) * W2 + gx;
                share[g] = s.trailShareOf(maxL[g], s.avgL(gx, gy));
                if (share[g] > 0) ++t;
            }
        trails.fetch_add(t, std::memory_order_relaxed);
    });
    // The trails' light over the average (white balanced), then softened by a 3 x 3 binomial: a 1-2 px trail running
    // almost along the sensor's rows lights one colour row more than the next, which a demosaic reads as colour (blue /
    // magenta / yellow trails); the old way demosaiced every frame and the errors averaged out.
    std::vector<float> rise(P, 0.0f), tmp(P, 0.0f);
    parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t gy = a; gy < b; ++gy)
            for (std::uint32_t gx = 0; gx < W2; ++gx) {
                const std::size_t g = std::size_t(gy) * W2 + gx;
                if (share[g] <= 0) continue;
                for (int j = 0; j < 4; ++j) {
                    const std::size_t p = std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1);
                    rise[p] = share[g] * std::max(0.0f, ymax[p] - s.sum[p] * inv * s.cfg.wbGains[j]);
                }
            }
    });
    if (s.cfg.trailSoften) {
        parallelRows(H, s.T, [&](std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t y = a; y < b; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    const std::size_t p = std::size_t(y) * W + x;
                    const float l = x ? rise[p - 1] : rise[p], r = x + 1 < W ? rise[p + 1] : rise[p];
                    tmp[p] = 0.25f * l + 0.5f * rise[p] + 0.25f * r;
                }
        });
        parallelRows(H, s.T, [&](std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t y = a; y < b; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    const std::size_t p = std::size_t(y) * W + x;
                    const float u = y ? tmp[p - W] : tmp[p], d = y + 1 < H ? tmp[p + W] : tmp[p];
                    rise[p] = 0.25f * u + 0.5f * tmp[p] + 0.25f * d;
                }
        });
    }
    // The scatter of each channel's lift where no trail passed.
    float spread[3] = {1, 1, 1};
    {
        std::vector<float> d[3];
        for (std::uint32_t gy = 2; gy + 2 < H2; gy += 5)
            for (std::uint32_t gx = 2; gx + 2 < W2; gx += 5) {
                const std::size_t g = std::size_t(gy) * W2 + gx;
                if (share[g] > 0 || s.clip[g]) continue;
                double avg[3] = {0, 0, 0};
                int cnt[3] = {0, 0, 0};
                for (int j = 0; j < 4; ++j) {
                    const std::size_t p = std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1);
                    avg[s.cfg.colorAt[j]] += s.sum[p] * inv * s.cfg.wbGains[j];
                    ++cnt[s.cfg.colorAt[j]];
                }
                for (int ch = 0; ch < 3; ++ch)
                    if (cnt[ch]) d[ch].push_back(s.cmax[g * 3 + ch] - float(avg[ch] / cnt[ch]));
            }
        for (int ch = 0; ch < 3; ++ch)
            if (d[ch].size() > 50) spread[ch] = std::max(detail::robustSigma(d[ch]), 1e-3f);
    }
    std::vector<float> out(P);
    std::vector<std::uint8_t> full(P, 0);
    parallelRows(H2, s.T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t gy = a; gy < b; ++gy)
            for (std::uint32_t gx = 0; gx < W2; ++gx) {
                const std::size_t g = std::size_t(gy) * W2 + gx;
                bool any = false;
                for (int j = 0; j < 4; ++j) any |= rise[std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1)] > 0;
                float gain[3] = {1, 1, 1};
                if (any) s.trailColour(gx, gy, share, spread, gain);
                bool steadyClip = false;
                for (int j = 0; j < 4; ++j) {
                    const std::size_t p = std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1);
                    const float avg = s.sum[p] * inv;
                    if (avg + s.cfg.black[j] >= s.clipCode[j]) steadyClip = true;
                    // The trail's light in this site's own units, in the trail's colour.
                    out[p] = avg + rise[p] * gain[s.cfg.colorAt[j]] / s.cfg.wbGains[j];
                }
                const bool white = steadyClip || (share[g] > 0 && s.clip[g]);
                for (int j = 0; j < 4; ++j) full[std::size_t(2 * gy + (j >> 1)) * W + 2 * gx + (j & 1)] = white ? 1 : 0;
            }
    });
    // Hot and warm pixels found over the run, hidden at their own place too: in the first frames they weren't known
    // yet, and the first frame is where the others are moved to (a pair two pixels apart, the stars' step, also gets
    // past the neighbours' check: user's green dash, Dec 18).
    {
        const std::uint32_t needHot = s.hotCount();
        const std::uint32_t needWarm = std::max<std::uint32_t>(3u, std::uint32_t(std::ceil(0.4f * float(s.n))));
        std::vector<std::uint8_t> bad(P, 0);
        for (std::size_t p = 0; p < P; ++p) bad[p] = (s.lone[p] >= needHot || s.warm[p] >= needWarm) ? 1 : 0;
        for (std::uint32_t y = 2; y + 2 < H; ++y)
            for (std::uint32_t x = 2; x + 2 < W; ++x) {
                const std::size_t p = std::size_t(y) * W + x;
                if (!bad[p]) continue;
                float nb[8];
                int cnt = 0;
                for (int dy = -2; dy <= 2; dy += 2)
                    for (int dx = -2; dx <= 2; dx += 2) {
                        if (!dx && !dy) continue;
                        const std::size_t q = std::size_t(int(y) + dy) * W + std::size_t(int(x) + dx);
                        if (bad[q]) continue;
                        nb[cnt++] = out[q];
                    }
                if (cnt) {
                    std::nth_element(nb, nb + cnt / 2, nb + cnt);
                    out[p] = nb[cnt / 2];
                }
            }
    }
    TrailsResult r;
    r.frames = s.n;
    r.hotPixels = hotPixels();
    r.trailGroups = trails.load();
    r.noise = s.noiseNow();
    r.thresholdSigma = s.kSigma();
    r.dropped = s.dropped;
    r.filled = s.filled;
    r.moved = s.moved;
    r.maxShift = s.maxShift;
    r.ground = s.ground;
    r.starFixed = s.starFixed;
    r.cfa.resize(P);
    const auto fullScale = std::uint16_t(std::clamp(std::lround(s.cfg.white * s.cfg.outputScale), 0L, 65535L));
    std::uint32_t clippedOut = 0;
    for (std::uint32_t y = 0; y < H; ++y)
        for (std::uint32_t x = 0; x < W; ++x) {
            const std::size_t p = std::size_t(y) * W + x;
            if (full[p]) {
                r.cfa[p] = fullScale;
                ++clippedOut;
            } else {
                r.cfa[p] = std::uint16_t(
                    std::clamp(std::lround((out[p] + s.cfg.black[s.pos(x, y)]) * s.cfg.outputScale), 0L, 65535L));
            }
        }
    r.clippedOut = clippedOut;
    r.ms = msSince(t0);
    if (s.log) {
        char line[320];
        std::snprintf(line, sizeof line,
                      "TRAILS_RENDER frames=%u dropped=%u filled=%u moved=%u starFixed=%u maxShift=%.2f ground=%d hot=%u trailGroups=%u "
                      "clippedOut=%u noise=%.2f k=%.2f ms=%.0f",
                      r.frames, r.dropped, r.filled, r.moved, r.starFixed, double(r.maxShift), r.ground ? 1 : 0, r.hotPixels,
                      r.trailGroups, r.clippedOut, double(r.noise), double(r.thresholdSigma), r.ms);
        s.log(line);
    }
    return r;
}

TrailsPreview TrailsStack::preview(std::uint32_t maxWidth, const float wbGains[4], float gain) const {
    const auto t0 = std::chrono::steady_clock::now();
    const State& s = *s_;
    TrailsPreview pv;
    if (s.n == 0 || maxWidth == 0) return pv;
    const std::uint32_t f = std::max<std::uint32_t>(1u, (s.W2 + maxWidth - 1) / maxWidth);  // groups per side
    pv.width = s.W2 / f;
    pv.height = s.H2 / f;
    const float range = s.cfg.white - 0.25f * (s.cfg.black[0] + s.cfg.black[1] + s.cfg.black[2] + s.cfg.black[3]);
    const float inv = 1.0f / float(s.n);
    std::vector<float> rgb(std::size_t(pv.width) * pv.height * 3);
    parallelRows(pv.height, s.T, [&](std::uint32_t a, std::uint32_t b) {
        for (std::uint32_t py = a; py < b; ++py)
            for (std::uint32_t px = 0; px < pv.width; ++px) {
                double acc[3] = {0, 0, 0};
                int cnt[3] = {0, 0, 0};
                for (std::uint32_t gy = py * f; gy < (py + 1) * f; ++gy)
                    for (std::uint32_t gx = px * f; gx < (px + 1) * f; ++gx) {
                        const std::size_t g = std::size_t(gy) * s.W2 + gx;
                        const float sh = s.trailShare(g, s.avgL(gx, gy));
                        for (int j = 0; j < 4; ++j) {
                            const std::size_t p = std::size_t(2 * gy + (j >> 1)) * s.W + 2 * gx + (j & 1);
                            const float avg = s.sum[p] * inv;
                            float o = avg;
                            // The preview takes the trail's brightness as grey (its colour costs a neighbourhood).
                            if (sh > 0) o = avg + sh * std::max(0.0f, s.ymax[p] - avg * s.cfg.wbGains[j]) / s.cfg.wbGains[j];
                            const int ch = s.cfg.colorAt[j];
                            acc[ch] += double((sh > 0 && s.clip[g]) ? range : o) * wbGains[j];
                            ++cnt[ch];
                        }
                    }
                float* d = &rgb[(std::size_t(py) * pv.width + px) * 3];
                for (int ch = 0; ch < 3; ++ch) d[ch] = cnt[ch] ? float(acc[ch] / cnt[ch]) / range : 0.0f;
            }
    });
    // Brightness: the given gain, or the median's luma to a dark grey (0.02 linear, about 15% on screen), within 1x–64x.
    if (gain <= 0) {
        std::vector<float> luma;
        luma.reserve(rgb.size() / 3 / 4 + 1);
        for (std::size_t i = 0; i < rgb.size(); i += 12) luma.push_back(0.25f * rgb[i] + 0.5f * rgb[i + 1] + 0.25f * rgb[i + 2]);
        const float med = luma.empty() ? 0.0f : detail::medianOf(luma);
        gain = std::clamp(0.02f / std::max(med, 1e-6f), 1.0f, 64.0f);
    }
    pv.gain = gain;
    auto srgb = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        const float e = v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
        return std::uint8_t(std::lround(e * 255.0f));
    };
    pv.rgba.resize(std::size_t(pv.width) * pv.height * 4);
    for (std::size_t i = 0, n = std::size_t(pv.width) * pv.height; i < n; ++i) {
        pv.rgba[4 * i + 0] = srgb(rgb[3 * i + 0] * gain);
        pv.rgba[4 * i + 1] = srgb(rgb[3 * i + 1] * gain);
        pv.rgba[4 * i + 2] = srgb(rgb[3 * i + 2] * gain);
        pv.rgba[4 * i + 3] = 255;
    }
    pv.ms = msSince(t0);
    return pv;
}

}  // namespace rawr::astro_stack
