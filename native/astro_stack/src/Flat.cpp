#include "rawr/astro_stack/Flat.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rawr::astro_stack {
namespace {

void terms(double u, double v, double* t) {
    const double u2 = u * u, v2 = v * v;
    t[0] = 1;
    t[1] = u;
    t[2] = v;
    t[3] = u2;
    t[4] = u * v;
    t[5] = v2;
    t[6] = u2 * u;
    t[7] = u2 * v;
    t[8] = u * v2;
    t[9] = v2 * v;
    t[10] = u2 * u2;
    t[11] = u2 * u * v;
    t[12] = u2 * v2;
    t[13] = u * v2 * v;
    t[14] = v2 * v2;
    const double r2 = u2 + v2;
    t[15] = r2 * r2 * r2;
}

double poly(const std::array<double, Flat::kTerms>& c, double u, double v) {
    double t[Flat::kTerms];
    terms(u, v, t);
    double s = 0;
    for (int k = 0; k < Flat::kTerms; ++k) s += c[std::size_t(k)] * t[k];
    return s;
}

// Weighted least squares by the normal equations (15 unknowns; Gaussian elimination with partial pivoting).
bool solve(const std::vector<std::array<double, Flat::kTerms>>& rows, const std::vector<double>& y,
           const std::vector<double>& w, std::array<double, Flat::kTerms>& out) {
    constexpr int n = Flat::kTerms;
    double a[n][n + 1] = {};
    for (std::size_t i = 0; i < rows.size(); ++i)
        for (int r = 0; r < n; ++r) {
            for (int c = 0; c < n; ++c) a[r][c] += w[i] * rows[i][std::size_t(r)] * rows[i][std::size_t(c)];
            a[r][n] += w[i] * rows[i][std::size_t(r)] * y[i];
        }
    for (int c = 0; c < n; ++c) {
        int p = c;
        for (int r = c + 1; r < n; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
        if (std::fabs(a[p][c]) < 1e-12) return false;
        if (p != c)
            for (int k = 0; k <= n; ++k) std::swap(a[p][k], a[c][k]);
        for (int r = 0; r < n; ++r) {
            if (r == c) continue;
            const double f = a[r][c] / a[c][c];
            for (int k = c; k <= n; ++k) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < n; ++r) out[std::size_t(r)] = a[r][n] / a[r][r];
    return true;
}

// Colour at each 2x2 position for a CFA code (0 R, 1 G, 2 B).
constexpr int kColours[4][4] = {{0, 1, 1, 2}, {1, 0, 2, 1}, {1, 2, 0, 1}, {2, 1, 1, 0}};

}  // namespace

void FlatAccumulator::reset(std::uint32_t width, std::uint32_t height) {
    width_ = width;
    height_ = height;
    frames_ = 0;
    clipped_ = samples_ = 0;
    for (auto& s : sum_) s.assign(std::size_t(kGridW) * kGridH, 0.0);
    count_.assign(std::size_t(kGridW) * kGridH, 0);
}

void FlatAccumulator::add(const std::uint16_t* raw, const float black[4], float white) {
    if (!raw || width_ < 4 || height_ < 4) return;
    white_ = white;
    const std::uint32_t W2 = width_ / 2, H2 = height_ / 2;
    std::vector<std::uint32_t> cellX(W2);
    for (std::uint32_t x = 0; x < W2; ++x) cellX[x] = std::min(kGridW - 1, x * kGridW / W2);
    const float clip = 0.98f * white;
    const bool firstFrame = frames_ == 0;
    std::array<std::vector<double>, 4> frameSum;
    for (auto& s : frameSum) s.assign(std::size_t(kGridW) * kGridH, 0.0);
    std::uint64_t clipped = 0;
    for (std::uint32_t py = 0; py < H2; ++py) {
        const std::uint32_t cy = std::min(kGridH - 1, py * kGridH / H2);
        for (int dy = 0; dy < 2; ++dy) {
            const std::uint16_t* row = raw + std::size_t(2 * py + std::uint32_t(dy)) * width_;
            for (std::uint32_t px = 0; px < W2; ++px) {
                const std::size_t cell = std::size_t(cy) * kGridW + cellX[px];
                for (int dx = 0; dx < 2; ++dx) {
                    const int p = dy * 2 + dx;
                    const float v = float(row[2 * px + std::uint32_t(dx)]);
                    if (v >= clip) ++clipped;
                    frameSum[std::size_t(p)][cell] += double(v - black[p]);
                }
                if (firstFrame && dy == 0) ++count_[cell];
            }
        }
    }
    for (int p = 0; p < 4; ++p)
        for (std::size_t i = 0; i < frameSum[std::size_t(p)].size(); ++i) sum_[std::size_t(p)][i] += frameSum[std::size_t(p)][i];
    clipped_ += clipped;
    samples_ += std::uint64_t(width_) * height_;
    ++frames_;
}

double Flat::relative(int phase, double x, double y) const {
    if (width == 0 || height == 0) return 1.0;
    const double u = (x + 0.5) / double(width) * 2 - 1, v = (y + 0.5) / double(height) * 2 - 1;
    return std::exp(poly(coef[std::size_t(phase & 3)], u, v)) * scale[std::size_t(phase & 3)];
}

FlatCheck fitFlat(const FlatAccumulator& acc, const float black[4], Flat& out, bool strict) {
    FlatCheck chk;
    chk.frames = acc.frames();
    chk.clipped = acc.clippedShare();
    out = Flat{};
    out.width = acc.width();
    out.height = acc.height();
    if (acc.frames() == 0 || acc.width() < 64 || acc.height() < 64) {
        chk.reason = "no_frames";
        return chk;
    }
    constexpr std::uint32_t gw = FlatAccumulator::kGridW, gh = FlatAccumulator::kGridH;
    // Cells per position as means; the count per cell is the same for every position.
    const std::uint32_t W2 = acc.width() / 2, H2 = acc.height() / 2;
    std::vector<std::array<double, Flat::kTerms>> rows(std::size_t(gw) * gh);
    std::vector<double> perCell(std::size_t(gw) * gh, 0);
    for (std::uint32_t py = 0; py < H2; ++py)
        for (std::uint32_t px = 0; px < W2; ++px)
            perCell[std::size_t(std::min(gh - 1, py * gh / H2)) * gw + std::min(gw - 1, px * gw / W2)] += 1;
    for (std::uint32_t j = 0; j < gh; ++j)
        for (std::uint32_t i = 0; i < gw; ++i) {
            terms((i + 0.5) / gw * 2 - 1, (j + 0.5) / gh * 2 - 1, rows[std::size_t(j) * gw + i].data());
        }
    std::array<std::vector<double>, 4> mean;
    for (int p = 0; p < 4; ++p) {
        mean[std::size_t(p)].resize(rows.size());
        for (std::size_t k = 0; k < rows.size(); ++k)
            mean[std::size_t(p)][k] = acc.sum(p)[k] / std::max(1.0, perCell[k] * acc.frames());
    }
    double rough = 0;
    for (int p = 0; p < 4; ++p) {
        auto& m = mean[std::size_t(p)];
        // The fit is on log light (a steep falloff is a gentle curve in log).
        std::vector<double> lm(m.size());
        for (std::size_t k = 0; k < m.size(); ++k) lm[k] = std::log(std::max(m[k], 1e-3));
        std::vector<double> w(m.size(), 1.0);
        std::array<double, Flat::kTerms> c{};
        // Robust (Cauchy) refits: a speck of dust or a thread on the cloth doesn't pull the surface.
        for (int it = 0; it < 6; ++it) {
            if (!solve(rows, lm, w, c)) {
                chk.reason = "fit_failed";
                return chk;
            }
            std::vector<double> rel(m.size());
            for (std::size_t k = 0; k < m.size(); ++k) rel[k] = lm[k] - poly(c, rows[k][1], rows[k][2]);
            std::vector<double> a(rel.size());
            for (std::size_t k = 0; k < rel.size(); ++k) a[k] = std::fabs(rel[k]);
            std::nth_element(a.begin(), a.begin() + std::ptrdiff_t(a.size() / 2), a.end());
            const double s = std::max(1e-4, 1.4826 * a[a.size() / 2]);
            for (std::size_t k = 0; k < rel.size(); ++k) w[k] = 1.0 / (1.0 + (rel[k] / (3 * s)) * (rel[k] / (3 * s)));
        }
        double ss = 0;
        for (std::size_t k = 0; k < m.size(); ++k) {
            const double r = std::exp(lm[k] - poly(c, rows[k][1], rows[k][2])) - 1;
            ss += r * r;
        }
        rough = std::max(rough, std::sqrt(ss / double(m.size())));
        out.coef[std::size_t(p)] = c;
        // Maximum over the frame.
        double best = -1e300, bu = 0, bv = 0;
        for (int j = 0; j <= 96; ++j)
            for (int i = 0; i <= 128; ++i) {
                const double u = i / 64.0 - 1, v = j / 48.0 - 1, f = std::exp(poly(c, u, v));
                if (f > best) {
                    best = f;
                    bu = u;
                    bv = v;
                }
            }
        if (!(best > 0)) {
            chk.reason = "dark";
            return chk;
        }
        out.scale[std::size_t(p)] = 1.0 / best;
        chk.offCentre = std::max(chk.offCentre, std::hypot(bu * W2, bv * H2) / std::hypot(double(W2), double(H2)));
    }
    chk.roughness = rough;
    // Greens: the two positions whose colour is green on any Bayer layout are the ones with the most light at the
    // centre after the red and blue (unknown CFA here): use the average of all four for level and the shape checks.
    auto relAll = [&](double u, double v) {
        double s = 0;
        for (int p = 0; p < 4; ++p) s += std::exp(poly(out.coef[std::size_t(p)], u, v)) * out.scale[std::size_t(p)];
        return s / 4;
    };
    double centre = 0;
    for (int p = 0; p < 4; ++p) centre += std::exp(poly(out.coef[std::size_t(p)], 0, 0));
    centre /= 4;
    double range = 0;
    for (int p = 0; p < 4; ++p) range += double(acc.white() - black[p]);
    range /= 4;
    chk.level = range > 0 ? centre / range : 0;
    const double l = relAll(-0.6, 0), r = relAll(0.6, 0), t = relAll(0, -0.6), b = relAll(0, 0.6);
    chk.tilt = std::max(std::fabs(l - r) / (0.5 * (l + r)), std::fabs(t - b) / (0.5 * (t + b)));
    chk.corner = std::min({relAll(-1, -1), relAll(1, -1), relAll(-1, 1), relAll(1, 1)});
    const double mid = relAll(0, 0);
    if (chk.level < 0.03) chk.reason = "too_dark";
    else if (chk.level > 0.92 || chk.clipped > 0.001) chk.reason = "too_bright";
    else if (chk.roughness > 0.02) chk.reason = "uneven";
    else if (chk.tilt > 0.10 || chk.offCentre > 0.35) chk.reason = "side_light";
    else if (!(chk.corner < 0.98 * mid)) chk.reason = "no_falloff";
    chk.ok = chk.reason.empty() || !strict;
    return chk;
}

std::vector<std::uint8_t> serializeFlat(const Flat& f) {
    std::vector<std::uint8_t> out;
    auto put = [&](const void* p, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(p);
        out.insert(out.end(), b, b + n);
    };
    put("RFLT", 4);
    const std::uint32_t version = 2;
    put(&version, 4);
    put(&f.width, 4);
    put(&f.height, 4);
    for (int p = 0; p < 4; ++p) {
        put(f.coef[std::size_t(p)].data(), sizeof(double) * Flat::kTerms);
        put(&f.scale[std::size_t(p)], sizeof(double));
    }
    return out;
}

bool deserializeFlat(const std::uint8_t* data, std::size_t size, Flat& out) {
    constexpr std::size_t need = 16 + 4 * (Flat::kTerms + 1) * sizeof(double);
    if (!data || size < need || std::memcmp(data, "RFLT", 4) != 0) return false;
    std::uint32_t version = 0;
    std::memcpy(&version, data + 4, 4);
    if (version != 2) return false;
    Flat f;
    std::memcpy(&f.width, data + 8, 4);
    std::memcpy(&f.height, data + 12, 4);
    const std::uint8_t* q = data + 16;
    for (int p = 0; p < 4; ++p) {
        std::memcpy(f.coef[std::size_t(p)].data(), q, sizeof(double) * Flat::kTerms);
        q += sizeof(double) * Flat::kTerms;
        std::memcpy(&f.scale[std::size_t(p)], q, sizeof(double));
        q += sizeof(double);
    }
    if (f.width < 64 || f.height < 64) return false;
    for (int p = 0; p < 4; ++p)
        if (!std::isfinite(f.scale[std::size_t(p)]) || f.scale[std::size_t(p)] <= 0) return false;
    out = f;
    return true;
}

void flatShadingMap(const Flat& f, std::uint32_t cfa, std::uint32_t cols, std::uint32_t rows,
                    std::vector<float>& camera2Gains, std::array<std::vector<float>, 4>& gainsByPhase) {
    cols = std::max(2u, cols);
    rows = std::max(2u, rows);
    camera2Gains.assign(std::size_t(cols) * rows * 4, 1.0f);
    for (auto& g : gainsByPhase) g.assign(std::size_t(cols) * rows, 1.0f);
    const auto& colours = kColours[cfa & 3];
    for (std::uint32_t j = 0; j < rows; ++j)
        for (std::uint32_t i = 0; i < cols; ++i) {
            const double x = double(i) / (cols - 1) * (f.width - 1), y = double(j) / (rows - 1) * (f.height - 1);
            for (int p = 0; p < 4; ++p) {
                const double rel = f.relative(p, x, y);
                const float g = float(std::clamp(1.0 / std::max(rel, 1e-3), 1.0, 64.0));
                gainsByPhase[std::size_t(p)][std::size_t(j) * cols + i] = g;
                const int colour = colours[p];
                const int ch = colour == 0 ? 0 : colour == 2 ? 3 : (p < 2 ? 1 : 2);
                camera2Gains[(std::size_t(j) * cols + i) * 4 + std::size_t(ch)] = g;
            }
        }
}

}  // namespace rawr::astro_stack
