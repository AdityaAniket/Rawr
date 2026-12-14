// Star detection (Siril-style, on a background-subtracted image) and matching by triangle invariants (astroalign).
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>

#include "ImageOps.h"
#include "rawr/astro_stack/AstroStack.h"

namespace rawr::astro_stack {
using namespace detail;

Affine Affine::inverse() const {
    const double det = a * e - b * d;
    Affine r;
    if (std::fabs(det) < 1e-12) return r;
    r.a = e / det;
    r.b = -b / det;
    r.d = -d / det;
    r.e = a / det;
    r.c = -(r.a * c + r.b * f);
    r.f = -(r.d * c + r.e * f);
    return r;
}

namespace {
constexpr std::uint32_t kCell = 32;  // background cell, binned pixels

std::vector<float> background(const std::vector<float>& img, std::uint32_t w, std::uint32_t h) {
    const std::uint32_t gw = std::max(1u, w / kCell), gh = std::max(1u, h / kCell);
    std::vector<float> grid(std::size_t(gw) * gh);
    std::vector<float> cell;
    for (std::uint32_t gy = 0; gy < gh; ++gy)
        for (std::uint32_t gx = 0; gx < gw; ++gx) {
            cell.clear();
            const std::uint32_t x1 = gx + 1 == gw ? w : (gx + 1) * kCell, y1 = gy + 1 == gh ? h : (gy + 1) * kCell;
            for (std::uint32_t y = gy * kCell; y < y1; y += 2)
                for (std::uint32_t x = gx * kCell; x < x1; x += 2) cell.push_back(img[std::size_t(y) * w + x]);
            grid[std::size_t(gy) * gw + gx] = medianOf(cell);
        }
    // 3x3 median on the grid: a bright object in one cell does not lift the background around it.
    std::vector<float> smooth(grid.size());
    for (std::uint32_t gy = 0; gy < gh; ++gy)
        for (std::uint32_t gx = 0; gx < gw; ++gx) {
            cell.clear();
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int yy = std::clamp(int(gy) + dy, 0, int(gh) - 1), xx = std::clamp(int(gx) + dx, 0, int(gw) - 1);
                    cell.push_back(grid[std::size_t(yy) * gw + std::size_t(xx)]);
                }
            smooth[std::size_t(gy) * gw + gx] = medianOf(cell);
        }
    return resize(smooth, gw, gh, w, h);
}
}  // namespace

std::vector<Star> detectStars(const std::vector<float>& luma, std::uint32_t w, std::uint32_t h, std::uint32_t maxStars,
                              float* noiseOut) {
    std::vector<Star> stars;
    if (w < 16 || h < 16) return stars;
    const auto bg = background(luma, w, h);
    std::vector<float> res(luma.size());
    for (std::size_t i = 0; i < res.size(); ++i) res[i] = luma[i] - bg[i];
    std::vector<float> sample;
    sample.reserve(res.size() / 16 + 1);
    for (std::size_t i = 0; i < res.size(); i += 16) sample.push_back(res[i]);
    const float sigma = std::max(robustSigma(sample), 1e-6f);
    if (noiseOut) *noiseOut = sigma;
    std::vector<float> sm = res;
    gaussianBlur(sm, w, h, 1.0f, 1);
    const auto peakMax = maxFilter(sm, w, h, 3);
    const float k = 6.0f;
    for (std::uint32_t y = 5; y + 5 < h; ++y)
        for (std::uint32_t x = 5; x + 5 < w; ++x) {
            const std::size_t i = std::size_t(y) * w + x;
            const float v = sm[i];
            if (v <= k * sigma || v != peakMax[i]) continue;
            // Centroid and spread on the 7x7 residual; extended objects (lit ground, edges) and flat plateaus are not stars.
            double s = 0, sx = 0, sy = 0, pmin = INFINITY, pmax = -INFINITY;
            for (int dy = -3; dy <= 3; ++dy)
                for (int dx = -3; dx <= 3; ++dx) {
                    const float p = res[std::size_t(int(y) + dy) * w + std::size_t(int(x) + dx)];
                    pmin = std::min<double>(pmin, p);
                    pmax = std::max<double>(pmax, p);
                    const double q = std::max(0.0f, p);
                    s += q;
                    sx += q * dx;
                    sy += q * dy;
                }
            if (s <= 0) continue;
            const double cx = sx / s, cy = sy / s;
            double m2 = 0;
            for (int dy = -3; dy <= 3; ++dy)
                for (int dx = -3; dx <= 3; ++dx) {
                    const double q = std::max(0.0f, res[std::size_t(int(y) + dy) * w + std::size_t(int(x) + dx)]);
                    m2 += q * ((dx - cx) * (dx - cx) + (dy - cy) * (dy - cy));
                }
            if (m2 / s > 4.0) continue;
            if (pmin > 0.5 * pmax) continue;
            stars.push_back({float(x + cx), float(y + cy), v});
        }
    std::sort(stars.begin(), stars.end(), [](const Star& a, const Star& b) { return a.flux > b.flux; });
    if (stars.size() > maxStars) stars.resize(maxStars);
    return stars;
}

namespace {
struct Tri {
    std::array<std::uint32_t, 3> idx;
    float i0, i1;  // L3/L2, L2/L1
};

std::vector<Tri> triangles(const std::vector<Star>& s, std::size_t n) {
    n = std::min(n, s.size());
    std::set<std::array<std::uint32_t, 3>> seen;
    std::vector<Tri> out;
    const std::size_t k = std::min<std::size_t>(5, n);
    std::vector<std::pair<float, std::uint32_t>> d(n);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            const float dx = s[i].x - s[j].x, dy = s[i].y - s[j].y;
            d[j] = {dx * dx + dy * dy, std::uint32_t(j)};
        }
        std::partial_sort(d.begin(), d.begin() + std::ptrdiff_t(k), d.end());
        for (std::size_t a = 0; a < k; ++a)
            for (std::size_t b = a + 1; b < k; ++b)
                for (std::size_t c = b + 1; c < k; ++c) {
                    std::array<std::uint32_t, 3> t{d[a].second, d[b].second, d[c].second};
                    std::sort(t.begin(), t.end());
                    if (!seen.insert(t).second) continue;
                    auto len = [&](std::uint32_t p, std::uint32_t q) {
                        return std::hypot(s[p].x - s[q].x, s[p].y - s[q].y);
                    };
                    std::array<float, 3> L{len(t[0], t[1]), len(t[1], t[2]), len(t[0], t[2])};
                    std::sort(L.begin(), L.end());
                    if (L[0] < 1e-3f) continue;
                    out.push_back({t, L[2] / L[1], L[1] / L[0]});
                }
    }
    return out;
}

// Vertices ordered by the sum of their two sides, so matching triangles list matching stars in the same order.
std::array<std::uint32_t, 3> ordered(const std::vector<Star>& s, const std::array<std::uint32_t, 3>& t) {
    auto len = [&](std::uint32_t p, std::uint32_t q) { return std::hypot(s[p].x - s[q].x, s[p].y - s[q].y); };
    std::array<std::pair<float, std::uint32_t>, 3> v{{{len(t[0], t[1]) + len(t[0], t[2]), t[0]},
                                                      {len(t[1], t[0]) + len(t[1], t[2]), t[1]},
                                                      {len(t[2], t[0]) + len(t[2], t[1]), t[2]}}};
    std::sort(v.begin(), v.end());
    return {v[0].second, v[1].second, v[2].second};
}

bool affineFrom3(const std::array<Star, 3>& p, const std::array<Star, 3>& q, Affine& m) {
    // Solve [x y 1] * coeffs = q for x and y separately.
    const double x0 = p[0].x, y0 = p[0].y, x1 = p[1].x, y1 = p[1].y, x2 = p[2].x, y2 = p[2].y;
    const double det = x0 * (y1 - y2) - y0 * (x1 - x2) + (x1 * y2 - x2 * y1);
    if (std::fabs(det) < 1e-9) return false;
    auto solve = [&](double r0, double r1, double r2, double& A, double& B, double& C) {
        A = (r0 * (y1 - y2) - y0 * (r1 - r2) + (r1 * y2 - r2 * y1)) / det;
        B = (x0 * (r1 - r2) - r0 * (x1 - x2) + (x1 * r2 - x2 * r1)) / det;
        C = (x0 * (y1 * r2 - y2 * r1) - y0 * (x1 * r2 - x2 * r1) + r0 * (x1 * y2 - x2 * y1)) / det;
    };
    solve(q[0].x, q[1].x, q[2].x, m.a, m.b, m.c);
    solve(q[0].y, q[1].y, q[2].y, m.d, m.e, m.f);
    return true;
}

// Nearest dst star to (x, y): index and squared distance (brute force; a few hundred stars).
std::pair<std::uint32_t, float> nearest(const std::vector<Star>& dst, double x, double y) {
    float best = std::numeric_limits<float>::max();
    std::uint32_t bi = 0;
    for (std::uint32_t j = 0; j < dst.size(); ++j) {
        const float dx = float(dst[j].x - x), dy = float(dst[j].y - y);
        const float d2 = dx * dx + dy * dy;
        if (d2 < best) {
            best = d2;
            bi = j;
        }
    }
    return {bi, best};
}

std::uint32_t countInliers(const std::vector<Star>& src, const std::vector<Star>& dst, const Affine& m, float tol) {
    std::uint32_t n = 0;
    for (const auto& s : src) {
        double x, y;
        m.apply(s.x, s.y, x, y);
        if (nearest(dst, x, y).second < tol * tol) ++n;
    }
    return n;
}

// Least-squares affine over pairs.
bool fitAffine(const std::vector<std::pair<Star, Star>>& pairs, Affine& m) {
    if (pairs.size() < 3) return false;
    double sxx = 0, sxy = 0, syy = 0, sx = 0, sy = 0, n = double(pairs.size());
    double bx[3] = {0, 0, 0}, by[3] = {0, 0, 0};
    for (const auto& [p, q] : pairs) {
        sxx += double(p.x) * p.x;
        sxy += double(p.x) * p.y;
        syy += double(p.y) * p.y;
        sx += p.x;
        sy += p.y;
        bx[0] += double(p.x) * q.x;
        bx[1] += double(p.y) * q.x;
        bx[2] += q.x;
        by[0] += double(p.x) * q.y;
        by[1] += double(p.y) * q.y;
        by[2] += q.y;
    }
    // Normal equations: [[sxx sxy sx][sxy syy sy][sx sy n]] * [A B C] = b
    const double M[3][3] = {{sxx, sxy, sx}, {sxy, syy, sy}, {sx, sy, n}};
    const double det = M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                       M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    if (std::fabs(det) < 1e-9) return false;
    auto solve = [&](const double* r, double& A, double& B, double& C) {
        auto d3 = [](const double a[3][3]) {
            return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                   a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
        };
        double t[3][3];
        double out[3];
        for (int col = 0; col < 3; ++col) {
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) t[i][j] = j == col ? r[i] : M[i][j];
            out[col] = d3(t) / det;
        }
        A = out[0];
        B = out[1];
        C = out[2];
    };
    solve(bx, m.a, m.b, m.c);
    solve(by, m.d, m.e, m.f);
    return true;
}
}  // namespace

bool matchStars(const std::vector<Star>& src, const std::vector<Star>& dst, Affine& out, std::uint32_t& inliersOut,
                float& residualOut) {
    inliersOut = 0;
    residualOut = 0;
    if (src.size() < 6 || dst.size() < 6) return false;
    constexpr std::size_t kBright = 60;
    constexpr float kInvTol = 0.03f, kTol = 2.0f;
    const auto ts = triangles(src, kBright), td = triangles(dst, kBright);
    if (ts.empty() || td.empty()) return false;
    Affine best;
    std::uint32_t bestN = 0;
    for (const auto& a : ts) {
        float bd = std::numeric_limits<float>::max();
        const Tri* bt = nullptr;
        for (const auto& b : td) {
            const float d = std::hypot(a.i0 - b.i0, a.i1 - b.i1);
            if (d < bd) {
                bd = d;
                bt = &b;
            }
        }
        if (!bt || bd > kInvTol) continue;
        const auto oa = ordered(src, a.idx), ob = ordered(dst, bt->idx);
        Affine m;
        if (!affineFrom3({src[oa[0]], src[oa[1]], src[oa[2]]}, {dst[ob[0]], dst[ob[1]], dst[ob[2]]}, m)) continue;
        const double scale = std::sqrt(std::fabs(m.a * m.e - m.b * m.d));
        if (scale < 0.9 || scale > 1.1) continue;
        // A pure reflection is never a tripod sequence.
        if (m.a * m.e - m.b * m.d < 0) continue;
        const std::uint32_t n = countInliers(src, dst, m, kTol);
        if (n > bestN) {
            bestN = n;
            best = m;
        }
    }
    if (bestN < 8) return false;
    // Refit on the inlier pairs twice (the second pass picks up stars the first fit brought into tolerance).
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<std::pair<Star, Star>> pairs;
        for (const auto& s : src) {
            double x, y;
            best.apply(s.x, s.y, x, y);
            const auto [j, d2] = nearest(dst, x, y);
            if (d2 < kTol * kTol) pairs.push_back({s, dst[j]});
        }
        Affine refit;
        if (!fitAffine(pairs, refit)) break;
        best = refit;
    }
    std::vector<float> res;
    for (const auto& s : src) {
        double x, y;
        best.apply(s.x, s.y, x, y);
        const auto [j, d2] = nearest(dst, x, y);
        (void)j;
        if (d2 < kTol * kTol) res.push_back(std::sqrt(d2));
    }
    inliersOut = std::uint32_t(res.size());
    residualOut = res.empty() ? 0.0f : medianOf(res);
    out = best;
    return inliersOut >= 8;
}

}  // namespace rawr::astro_stack
