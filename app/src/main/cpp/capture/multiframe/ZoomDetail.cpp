#include "capture/multiframe/ZoomDetail.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <thread>

namespace rawrcam::capture::multiframe {
namespace {
constexpr int kMargin = 32;         // raw pixels around the window: the hand's movement and the filters' reach
constexpr float kRadius = 0.8f;     // of the sample kernel, raw pixels
constexpr float kResidualScale = 16000.0f;  // residuals are kept as int16, normalised +-2
constexpr float kCellMiss = 0.05f;  // the share of its contrast (squared) an aligned cell may miss by
constexpr float kBoost = 1.75f;     // the pixels' own area and the kernel soften what is between the pixels
constexpr std::int16_t kNoSample = -32768;

template <class F>
void parallelRows(int rows, int threads, F&& f) {
    const int n = std::clamp(threads, 1, 8);
    // Small pieces, taken as each thread gets to them: a phone's cores are not equally fast.
    const int chunk = std::max(1, rows / (n * 8));
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    std::vector<std::exception_ptr> errors(static_cast<std::size_t>(n));
    for (int t = 0; t < n; ++t) {
        pool.emplace_back([&, t] {
            try {
                for (int a; (a = next.fetch_add(chunk, std::memory_order_relaxed)) < rows;) f(a, std::min(rows, a + chunk));
            } catch (...) {
                errors[static_cast<std::size_t>(t)] = std::current_exception();
            }
        });
    }
    for (auto& th : pool) th.join();
    for (auto& e : errors)
        if (e) std::rethrow_exception(e);
}

struct Cubic {
    int i;
    float w[4];
};
// Catmull-Rom taps, as the enlargement's (JpegAspectCrop.h resizePlanes).
inline Cubic cubic(float pos) {
    const float f = std::floor(pos), t = pos - f;
    const float t2 = t * t, t3 = t2 * t;
    return {int(f) - 1, {-0.5f * t3 + t2 - 0.5f * t, 1.5f * t3 - 2.5f * t2 + 1.0f, -1.5f * t3 + 2.0f * t2 + 0.5f * t,
                         0.5f * t3 - 0.5f * t2}};
}

struct Plane {
    int w = 0, h = 0;
    std::vector<float> v;
    Plane(int width, int height) : w(width), h(height), v(std::size_t(width) * std::size_t(height)) {}
    float* row(int y) { return v.data() + std::size_t(y) * std::size_t(w); }
    const float* row(int y) const { return v.data() + std::size_t(y) * std::size_t(w); }
    float at(const Cubic& cx, const Cubic& cy) const {
        float out = 0.0f;
        for (int j = 0; j < 4; ++j) {
            const float* r = row(std::clamp(cy.i + j, 0, h - 1));
            float line = 0.0f;
            if (cx.i >= 0 && cx.i + 3 < w)
                line = cx.w[0] * r[cx.i] + cx.w[1] * r[cx.i + 1] + cx.w[2] * r[cx.i + 2] + cx.w[3] * r[cx.i + 3];
            else
                for (int k = 0; k < 4; ++k) line += cx.w[k] * r[std::clamp(cx.i + k, 0, w - 1)];
            out += cy.w[j] * line;
        }
        return out;
    }
};

struct Frame {
    std::vector<std::uint16_t> raw;       // the cut-out area
    std::vector<std::int16_t> residual;   // green sites: sample minus the 12 MP picture there
    std::vector<float> flow;              // empty: the base frame
    int gw = 0, gh = 0;
    float gain = 1.0f;

    void shift(float x, float y, float& dx, float& dy) const {
        dx = dy = 0.0f;
        if (flow.empty()) return;
        const float u = std::clamp((x + 0.5f) / 16.0f - 0.5f, 0.0f, float(gw - 1));
        const float v = std::clamp((y + 0.5f) / 16.0f - 0.5f, 0.0f, float(gh - 1));
        const int i = std::min(int(u), std::max(gw - 2, 0)), j = std::min(int(v), std::max(gh - 2, 0));
        const int i1 = std::min(i + 1, gw - 1), j1 = std::min(j + 1, gh - 1);
        const float fu = u - float(i), fv = v - float(j);
        const float* a = &flow[2u * (std::size_t(j) * gw + i)];
        const float* b = &flow[2u * (std::size_t(j) * gw + i1)];
        const float* c = &flow[2u * (std::size_t(j1) * gw + i)];
        const float* d = &flow[2u * (std::size_t(j1) * gw + i1)];
        dx = (1 - fv) * ((1 - fu) * a[0] + fu * b[0]) + fv * ((1 - fu) * c[0] + fu * d[0]);
        dy = (1 - fv) * ((1 - fu) * a[1] + fu * b[1]) + fv * ((1 - fu) * c[1] + fu * d[1]);
    }
};

inline float luma(const unsigned char* p) { return 0.25f * p[0] + 0.65f * p[1] + 0.10f * p[2]; }
}  // namespace

ZoomDetail::Report ZoomDetail::apply(unsigned char* rgba, int width, int height, const unsigned char* source,
                                     const Window& window) const noexcept {
    const auto begin = std::chrono::steady_clock::now();
    Report r;
    try {
        r = run(rgba, width, height, source, window);
    } catch (const std::exception& e) {
        r = {};
        try {
            r.note = e.what();
        } catch (...) {
        }
    } catch (...) {
        r = {};
    }
    r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    return r;
}

ZoomDetail::Report ZoomDetail::run(unsigned char* rgba, int outW, int outH, const unsigned char* source,
                                   const Window& win) const {
    Report report;
    if (!rgba || !source || outW < 16 || outH < 16 || win.width < 64 || win.height < 64 || win.x < 0 || win.y < 0 ||
        win.x + win.width > in_.width || win.y + win.height > in_.height)
        throw std::runtime_error("unsupported window");
    if (in_.frames.size() < kZoomDetailMinFrames || in_.gain.size() != in_.frames.size() || !in_.read || !in_.makeAligner)
        throw std::runtime_error("fewer than three matching frames");
    // The cut-out: the window with a margin, on whole 16 px cells (which also keeps the CFA phase).
    const int x0 = std::max(0, win.x - kMargin) & ~15, y0 = std::max(0, win.y - kMargin) & ~15;
    const int x1 = std::min(in_.width, (win.x + win.width + kMargin + 15) & ~15);
    const int y1 = std::min(in_.height, (win.y + win.height + kMargin + 15) & ~15);
    const int w = (x1 - x0) & ~15, h = (y1 - y0) & ~15;
    if (w < 512 || h < 512) throw std::runtime_error("window too small to align");

    float scaleOf[4];
    for (int p = 0; p < 4; ++p) scaleOf[p] = 1.0f / std::max(in_.white - in_.black[std::size_t(p)], 1.0f);
    // Green sits where x + y is odd (RGGB, BGGR) or even (GRBG, GBRG).
    const int greenOdd = (in_.cfa == 0u || in_.cfa == 3u) ? 1 : 0;
    const float slope = std::max(in_.noiseSlope, 1.0e-6f), offset = std::max(in_.noiseOffset, 1.0e-8f);
    const int threads = in_.threads;

    // Frames, cut out and aligned. A wide window takes fewer (4 bytes a pixel each).
    const std::size_t most = std::clamp<std::size_t>(200'000'000u / (std::size_t(w) * std::size_t(h) * 4u),
                                                     kZoomDetailMinFrames, kZoomDetailMaxFrames);
    std::vector<Frame> frames;
    {
        auto aligner = in_.makeAligner(w, h);
        if (!aligner) throw std::runtime_error("no aligner");
        std::vector<std::uint8_t> bytes;
        const std::size_t want = std::size_t(in_.width) * std::size_t(in_.height) * 2u;
        for (std::size_t n = 0; n < in_.frames.size() && frames.size() < most; ++n) {
            in_.read(in_.frames[n], bytes);
            if (bytes.size() != want) throw std::runtime_error("frame size");
            const auto* full = reinterpret_cast<const std::uint16_t*>(bytes.data());
            Frame f;
            f.gain = in_.gain[n];
            f.raw.resize(std::size_t(w) * std::size_t(h));
            for (int y = 0; y < h; ++y) {
                const auto* from = full + std::size_t(y0 + y) * std::size_t(in_.width) + x0;
                std::copy(from, from + w, f.raw.begin() + std::ptrdiff_t(y) * w);
            }
            if (n == 0) {
                aligner->reference(f.raw.data());
            } else {
                if (!aligner->align(f.raw.data(), f.flow, f.gw, f.gh)) continue;
                if (f.gw < 1 || f.gh < 1 || f.flow.size() != 2u * std::size_t(f.gw) * std::size_t(f.gh)) continue;
                bool finite = true;
                for (float v : f.flow) finite = finite && std::isfinite(v);
                if (!finite) continue;
            }
            f.residual.resize(f.raw.size(), kNoSample);
            frames.push_back(std::move(f));
        }
    }
    if (frames.size() < kZoomDetailMinFrames) throw std::runtime_error("fewer than three frames aligned");
    report.frames = frames.size();

    const auto sample = [&](const Frame& f, int x, int y, bool& ok) {
        const int phase = ((y & 1) << 1) | (x & 1);
        const float code = float(f.raw[std::size_t(y) * std::size_t(w) + std::size_t(x)]);
        ok = code < in_.white - 0.02f * (in_.white - in_.black[std::size_t(phase)]);
        return (code - in_.black[std::size_t(phase)]) * scaleOf[phase] * f.gain;
    };

    // The 12 MP green picture: first the base frame's own, bilinear at the red and blue sites along the flatter way...
    Plane base(w, h);
    parallelRows(h, threads, [&](int a, int b) {
        const Frame& f = frames[0];
        bool ok = true;
        for (int y = a; y < b; ++y)
            for (int x = 0; x < w; ++x) {
                if (((x + y) & 1) == greenOdd) {
                    base.row(y)[x] = sample(f, x, y, ok);
                    continue;
                }
                const float l = sample(f, x > 0 ? x - 1 : x + 1, y, ok), r = sample(f, x + 1 < w ? x + 1 : x - 1, y, ok);
                const float u = sample(f, x, y > 0 ? y - 1 : y + 1, ok), d = sample(f, x, y + 1 < h ? y + 1 : y - 1, ok);
                const float gh = std::fabs(l - r) + 1.0e-4f, gv = std::fabs(u - d) + 1.0e-4f;
                base.row(y)[x] = (gv * 0.5f * (l + r) + gh * 0.5f * (u + d)) / (gh + gv);
            }
    });

    // What each frame saw beyond that picture, and how sure it is that it saw the same thing. Judged twice: each sample
    // against the noise and the contrast right there, and each 16 px cell as a whole. In a cell that lines up the samples
    // miss the picture by a small part of the cell's contrast; where something moved, by about all of it.
    const int cellsX = w / 16, cellsY = h / 16;
    const auto residuals = [&] {
        parallelRows(cellsY, threads, [&](int ca, int cb) {
            std::vector<float> miss(static_cast<std::size_t>(cellsX)), limit(static_cast<std::size_t>(cellsX));
            for (Frame& f : frames) {
                const bool still = f.flow.empty();  // the base frame
                for (int cy = ca; cy < cb; ++cy) {
                    std::fill(miss.begin(), miss.end(), 0.0f);
                    std::fill(limit.begin(), limit.end(), 0.0f);
                    for (int y = cy * 16; y < cy * 16 + 16; ++y) {
                        // This row's places in the base frame: o + flow(o) = here. The flow is linear between the middles of
                        // its cells, so it is worked out every 8 pixels and drawn straight between them.
                        float ax = 0, ay = 0, bx = 0, by = 0;
                        const auto back = [&](int x, float& dx, float& dy) {
                            f.shift(float(x), float(y), dx, dy);
                            f.shift(float(x) - dx, float(y) - dy, dx, dy);
                        };
                        if (!still) back(0, bx, by);
                        for (int x = (y & 1) ^ greenOdd; x < w; x += 2) {
                            if (!still && (x & 7) < 2) {
                                ax = bx;
                                ay = by;
                                back((x & ~7) + 8, bx, by);
                            }
                            std::int16_t& out = f.residual[std::size_t(y) * std::size_t(w) + std::size_t(x)];
                            out = kNoSample;
                            bool ok = false;
                            const float s = sample(f, x, y, ok);
                            if (!ok) continue;
                            const float part = float(x & 7) * 0.125f;
                            const float px = float(x) - (ax + (bx - ax) * part), py = float(y) - (ay + (by - ay) * part);
                            if (!(px >= 0.0f && py >= 0.0f && px <= float(w - 1) && py <= float(h - 1))) continue;
                            const float e = s - (still ? base.row(y)[x] : base.at(cubic(px), cubic(py)));
                            const int ix = std::clamp(int(px + 0.5f), 1, w - 2), iy = std::clamp(int(py + 0.5f), 1, h - 2);
                            float lo = 1.0e9f, hi = -1.0e9f;
                            for (int j = -1; j <= 1; ++j)
                                for (int i = -1; i <= 1; ++i) {
                                    const float v = base.row(iy + j)[ix + i];
                                    lo = std::min(lo, v);
                                    hi = std::max(hi, v);
                                }
                            const float var = slope * std::max(s, 0.0f) + offset, contrast2 = (hi - lo) * (hi - lo);
                            miss[std::size_t(x >> 4)] += e * e;
                            limit[std::size_t(x >> 4)] += 2.5f * var + kCellMiss * contrast2;
                            if (e * e >= 16.0f * var + 0.35f * contrast2) continue;
                            out = std::int16_t(std::clamp(e * kResidualScale, -32000.0f, 32000.0f));
                        }
                    }
                    if (still) continue;  // the base frame is the scene
                    for (int cx = 0; cx < cellsX; ++cx)
                        if (miss[std::size_t(cx)] > limit[std::size_t(cx)])
                            for (int y = cy * 16; y < cy * 16 + 16; ++y)
                                std::fill_n(f.residual.begin() + std::ptrdiff_t(y) * w + cx * 16, 16, kNoSample);
                }
            }
        });
    };

    // Kernel mean of the residuals at a place of the base frame. mass: summed weights; mass2: summed squares.
    struct Gather {
        float mean = 0.0f, mass = 0.0f, mass2 = 0.0f;
    };
    const auto gather = [&](float px, float py, const float* shifts) {
        Gather g;
        for (std::size_t n = 0; n < frames.size(); ++n) {
            const float qx = px + shifts[2 * n], qy = py + shifts[2 * n + 1];
            const int ix = int(std::lround(qx)), iy = int(std::lround(qy));
            if (ix < 1 || iy < 1 || ix > w - 2 || iy > h - 2) continue;
            const std::int16_t* row = frames[n].residual.data() + std::size_t(iy - 1) * std::size_t(w) + std::size_t(ix - 1);
            for (int j = 0; j < 3; ++j, row += w) {
                const float ey = float(iy - 1 + j) - qy, ey2 = ey * ey;
                for (int i = ((ix + iy + j) & 1) == greenOdd ? 0 : 1; i < 3; i += 2) {  // the green sites
                    if (row[i] == kNoSample) continue;
                    const float ex = float(ix - 1 + i) - qx, k = 1.0f - (ex * ex + ey2) / (kRadius * kRadius);
                    if (k <= 0.0f) continue;
                    const float wgt = k * k;
                    g.mean += wgt * float(row[i]);
                    g.mass += wgt;
                    g.mass2 += wgt * wgt;
                }
            }
        }
        if (g.mass > 0.0f) g.mean *= 1.0f / (kResidualScale * g.mass);
        return g;
    };

    // ... then fitted to all frames, so that what is left is only what a picture of this size cannot show.
    for (int pass = 0; pass < 3; ++pass) {
        residuals();
        parallelRows(h, threads, [&](int a, int b) {
            std::vector<float> shifts(2 * frames.size());
            for (int y = a; y < b; ++y)
                for (int x = 0; x < w; ++x) {
                    if ((x & 7) == 0)
                        for (std::size_t n = 0; n < frames.size(); ++n)
                            frames[n].shift(float(x) + 3.5f, float(y), shifts[2 * n], shifts[2 * n + 1]);
                    const Gather g = gather(float(x), float(y), shifts.data());
                    base.row(y)[x] += g.mean * g.mass / (g.mass + 0.15f);
                }
        });
    }
    residuals();

    // How the finished picture's contrast follows the raw's, measured where there is detail. It also proves the two show
    // the same thing at the same place: with a lens correction or a mirrored picture they would not, and nothing is done.
    {
        double sxx = 0, sxy = 0, syy = 0;
        std::size_t used = 0;
        for (int y = 2; y < win.height - 2; y += 3) {
            const float* g = base.row(win.y - y0 + y) + (win.x - x0);
            const unsigned char* s = source + std::size_t(y) * std::size_t(win.width) * 4u;
            for (int x = 2; x < win.width - 2; x += 3) {
                const float ga = g[x - 1], gb = g[x + 1], sa = luma(s + 4 * (x - 1)), sb = luma(s + 4 * (x + 1));
                if (!(ga > 0.004f && gb > 0.004f && ga < 0.9f && gb < 0.9f && sa > 12.0f && sb > 12.0f && sa < 235.0f &&
                      sb < 235.0f))
                    continue;
                const float dg = std::log(gb / ga);
                const float var = (slope * 0.5f * (ga + gb) + offset) / (0.25f * (ga + gb) * (ga + gb));
                if (dg * dg < 6.0f * var + 0.0004f) continue;
                const float ds = std::log(sb / sa);
                sxx += dg * dg;
                sxy += dg * ds;
                syy += ds * ds;
                ++used;
            }
        }
        if (used < 500) {
            report.note = "no fine detail";
            return report;
        }
        report.agreement = float(sxy / std::sqrt(std::max(sxx * syy, 1.0e-20)));
        report.slope = std::clamp(float(sxy / sxx), 0.25f, 1.0f);
        if (!(report.agreement >= 0.6f)) {
            report.note = "picture and raw do not match";
            return report;
        }
    }

    // The detail at every pixel of the enlarged picture, shrunk where it is no stronger than its own noise.
    const double stepX = double(win.width) / outW, stepY = double(win.height) / outH;
    Plane detail(outW, outH), noise(outW, outH);
    std::vector<Cubic> cols(static_cast<std::size_t>(outW));
    std::vector<float> posX(static_cast<std::size_t>(outW));
    for (int x = 0; x < outW; ++x) {
        posX[std::size_t(x)] = float((x + 0.5) * stepX - 0.5 + (win.x - x0));
        cols[std::size_t(x)] = cubic(posX[std::size_t(x)]);
    }
    parallelRows(outH, threads, [&](int a, int b) {
        std::vector<float> shifts(2 * frames.size());
        for (int y = a; y < b; ++y) {
            const float py = float((y + 0.5) * stepY - 0.5 + (win.y - y0));
            const Cubic cy = cubic(py);
            for (int x = 0; x < outW; ++x) {
                const float px = posX[std::size_t(x)];
                if ((x & 7) == 0)
                    for (std::size_t n = 0; n < frames.size(); ++n)
                        frames[n].shift(px + float(3.5 * stepX), py, shifts[2 * n], shifts[2 * n + 1]);
                const Gather g = gather(px, py, shifts.data());
                const float level = std::max(base.at(cols[std::size_t(x)], cy), 0.0f);
                const float var = slope * level + offset, denom = level + 2.0f * std::sqrt(var) + 0.002f;
                const float keep = g.mass / (g.mass + 0.25f) * std::clamp((0.95f - level) * 10.0f, 0.0f, 1.0f);
                detail.row(y)[x] = keep * g.mean / denom;
                noise.row(y)[x] = g.mass > 0.0f ? keep * keep * var * g.mass2 / (g.mass * g.mass) / (denom * denom) : 0.0f;
            }
        }
    });
    std::vector<double> change(static_cast<std::size_t>(outH), 0.0);
    parallelRows(outH, threads, [&](int a, int b) {
        // Five rows added up once per column, then five columns per pixel.
        std::vector<float> powers(static_cast<std::size_t>(outW)), floors(static_cast<std::size_t>(outW));
        for (int y = a; y < b; ++y) {
            double sum = 0.0;
            unsigned char* out = rgba + std::size_t(y) * std::size_t(outW) * 4u;
            const int ya = std::max(0, y - 2), yb = std::min(outH - 1, y + 2);
            std::fill(powers.begin(), powers.end(), 0.0f);
            std::fill(floors.begin(), floors.end(), 0.0f);
            for (int j = ya; j <= yb; ++j) {
                const float *d = detail.row(j), *n = noise.row(j);
                for (int x = 0; x < outW; ++x) {
                    powers[std::size_t(x)] += d[x] * d[x];
                    floors[std::size_t(x)] += n[x];
                }
            }
            for (int x = 0; x < outW; ++x) {
                const int xa = std::max(0, x - 2), xb = std::min(outW - 1, x + 2);
                float power = 0.0f, floor = 0.0f;
                for (int i = xa; i <= xb; ++i) {
                    power += powers[std::size_t(i)];
                    floor += floors[std::size_t(i)];
                }
                const float share = power > 0.0f ? std::max(0.0f, power - 1.5f * floor) / power : 0.0f;
                if (share <= 0.0f) continue;
                const float ratio =
                    std::pow(std::clamp(1.0f + kBoost * share * detail.row(y)[x], 0.6f, 1.6f), report.slope);
                sum += std::fabs(ratio - 1.0f);
                for (int c = 0; c < 3; ++c)
                    out[4 * x + c] = static_cast<unsigned char>(std::clamp(float(out[4 * x + c]) * ratio + 0.5f, 0.0f, 255.0f));
            }
            change[std::size_t(y)] = sum;
        }
    });
    double total = 0.0;
    for (double c : change) total += c;
    report.meanChange = float(total / (double(outW) * outH));
    report.applied = true;
    return report;
}

}  // namespace rawrcam::capture::multiframe
