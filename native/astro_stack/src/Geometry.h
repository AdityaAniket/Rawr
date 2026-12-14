#pragma once
// Astro stack geometry (Dec 7): the lens (focal, centre, radial distortion) and the sky's motion between frames.
//
// On a tripod the sky turns about the celestial pole; through a pinhole that is a homography of the image (K R K^-1),
// not an affine: on the X14U 1x (about 74 degrees across) the difference is several pixels in the corners after a few
// minutes. The lens's barrel distortion bends it further. So the stars are undistorted, each frame gets a homography
// to the reference in undistorted coordinates, and the distortion itself is estimated from the stars of the run
// (the camera reports none for the 1x: LENS_DISTORTION all zero). Sequator's "reduce distortion" is the same idea.
//
// Distortion model (Brown radial, OpenCV's k1 k2 on coordinates normalized by the focal): distorted = undistorted *
// (1 + k1 r^2 + k2 r^4), r the undistorted radius.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace rawr::astro_stack::detail {

struct Lens {
    double f = 1, cx = 0, cy = 0;  // CFA pixels
    double k1 = 0, k2 = 0;

    void distort(double xu, double yu, double& xd, double& yd) const {
        const double r2 = xu * xu + yu * yu;
        const double g = 1.0 + r2 * (k1 + r2 * k2);
        xd = xu * g;
        yd = yu * g;
    }
    // Fixed-point inverse of distort (converges for the mild distortion of a phone lens).
    void undistort(double xd, double yd, double& xu, double& yu) const {
        xu = xd;
        yu = yd;
        if (k1 == 0 && k2 == 0) return;
        for (int it = 0; it < 12; ++it) {
            const double r2 = xu * xu + yu * yu;
            const double g = 1.0 + r2 * (k1 + r2 * k2);
            if (g <= 0.2) break;
            xu = xd / g;
            yu = yd / g;
        }
    }
    // CFA pixel <-> normalized undistorted coordinates.
    void toNorm(double px, double py, double& xu, double& yu) const {
        undistort((px - cx) / f, (py - cy) / f, xu, yu);
    }
    void fromNorm(double xu, double yu, double& px, double& py) const {
        double xd, yd;
        distort(xu, yu, xd, yd);
        px = cx + f * xd;
        py = cy + f * yd;
    }
};

// 3x3 homography, row major, h[8] = 1.
struct Homography {
    double h[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool apply(double x, double y, double& ox, double& oy) const {
        const double w = h[6] * x + h[7] * y + h[8];
        if (std::fabs(w) < 1e-9) return false;
        ox = (h[0] * x + h[1] * y + h[2]) / w;
        oy = (h[3] * x + h[4] * y + h[5]) / w;
        return true;
    }
};

// Solves A x = b (n x n, row major) by Gaussian elimination with partial pivoting; false when singular.
inline bool solveLinear(std::vector<double> A, std::vector<double> b, int n, std::vector<double>& x) {
    for (int c = 0; c < n; ++c) {
        int piv = c;
        for (int r = c + 1; r < n; ++r)
            if (std::fabs(A[std::size_t(r) * n + c]) > std::fabs(A[std::size_t(piv) * n + c])) piv = r;
        if (std::fabs(A[std::size_t(piv) * n + c]) < 1e-14) return false;
        if (piv != c) {
            for (int k = 0; k < n; ++k) std::swap(A[std::size_t(c) * n + k], A[std::size_t(piv) * n + k]);
            std::swap(b[std::size_t(c)], b[std::size_t(piv)]);
        }
        for (int r = c + 1; r < n; ++r) {
            const double m = A[std::size_t(r) * n + c] / A[std::size_t(c) * n + c];
            if (m == 0) continue;
            for (int k = c; k < n; ++k) A[std::size_t(r) * n + k] -= m * A[std::size_t(c) * n + k];
            b[std::size_t(r)] -= m * b[std::size_t(c)];
        }
    }
    x.assign(std::size_t(n), 0.0);
    for (int r = n - 1; r >= 0; --r) {
        double s = b[std::size_t(r)];
        for (int k = r + 1; k < n; ++k) s -= A[std::size_t(r) * n + k] * x[std::size_t(k)];
        x[std::size_t(r)] = s / A[std::size_t(r) * n + r];
    }
    return true;
}

struct PointPair {
    double x, y;  // reference (normalized, undistorted)
    double X, Y;  // frame
};

// Least-squares homography x -> X (linear DLT with h[8] = 1, on normalized coordinates: well conditioned).
// projective = false fits an affine (h[6] = h[7] = 0).
inline bool fitHomography(const std::vector<PointPair>& pairs, Homography& out, bool projective = true) {
    const int n = projective ? 8 : 6;
    if (pairs.size() < std::size_t(projective ? 6 : 4)) return false;
    std::vector<double> AtA(std::size_t(n * n), 0.0), Atb(std::size_t(n), 0.0);
    auto add = [&](const double* row, double rhs) {
        for (int i = 0; i < n; ++i) {
            Atb[std::size_t(i)] += row[i] * rhs;
            for (int j = 0; j < n; ++j) AtA[std::size_t(i * n + j)] += row[i] * row[j];
        }
    };
    for (const auto& p : pairs) {
        double r1[8] = {p.x, p.y, 1, 0, 0, 0, -p.x * p.X, -p.y * p.X};
        double r2[8] = {0, 0, 0, p.x, p.y, 1, -p.x * p.Y, -p.y * p.Y};
        add(r1, p.X);
        add(r2, p.Y);
    }
    std::vector<double> sol;
    if (!solveLinear(AtA, Atb, n, sol)) return false;
    for (int i = 0; i < 6; ++i) out.h[i] = sol[std::size_t(i)];
    out.h[6] = projective ? sol[6] : 0.0;
    out.h[7] = projective ? sol[7] : 0.0;
    out.h[8] = 1.0;
    return true;
}

inline double pairResidual(const Homography& H, const PointPair& p) {
    double X, Y;
    if (!H.apply(p.x, p.y, X, Y)) return 1e9;
    return std::hypot(X - p.X, Y - p.Y);
}

// Fit, drop the pairs far off it (a lamp on the ground, a wrong match), fit again. Residuals in normalized units.
inline bool fitRobust(const std::vector<PointPair>& pairs, Homography& H, std::vector<double>& residuals,
                      double floorNorm, bool projective = true) {
    if (!fitHomography(pairs, H, projective)) return false;
    for (int pass = 0; pass < 2; ++pass) {
        residuals.clear();
        for (const auto& p : pairs) residuals.push_back(pairResidual(H, p));
        auto sorted = residuals;
        std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(sorted.size() / 2), sorted.end());
        const double cut = std::max(3.0 * sorted[sorted.size() / 2], floorNorm);
        std::vector<PointPair> kept;
        for (std::size_t i = 0; i < pairs.size(); ++i)
            if (residuals[i] <= cut) kept.push_back(pairs[i]);
        Homography refit;
        if (!fitHomography(kept, refit, projective)) break;
        H = refit;
    }
    residuals.clear();
    for (const auto& p : pairs) residuals.push_back(pairResidual(H, p));
    return true;
}

// Reference CFA pixel -> frame CFA pixel, sampled on a grid and interpolated (the mapping is smooth; the exact one
// per pixel would undistort by iteration 12 million times per frame).
struct WarpGrid {
    static constexpr int kStep = 32;
    int gw = 0, gh = 0;
    std::vector<float> qx, qy;

    template <class Map>
    void build(std::uint32_t W, std::uint32_t H, const Map& map) {
        gw = int((W + kStep - 1) / kStep) + 1;
        gh = int((H + kStep - 1) / kStep) + 1;
        qx.resize(std::size_t(gw) * gh);
        qy.resize(qx.size());
        for (int j = 0; j < gh; ++j)
            for (int i = 0; i < gw; ++i) {
                double ox, oy;
                map(double(i * kStep), double(j * kStep), ox, oy);
                qx[std::size_t(j) * gw + i] = float(ox);
                qy[std::size_t(j) * gw + i] = float(oy);
            }
    }
    void apply(double x, double y, double& ox, double& oy) const {
        const double u = std::clamp(x / kStep, 0.0, double(gw - 1) - 1e-6);
        const double v = std::clamp(y / kStep, 0.0, double(gh - 1) - 1e-6);
        const int i = int(u), j = int(v);
        const double fu = u - i, fv = v - j;
        const std::size_t a = std::size_t(j) * gw + i;
        const std::size_t c = a + std::size_t(gw);
        // Extrapolate linearly past the last grid point (x, y beyond the clamp).
        const double ex = x / kStep - u, ey = y / kStep - v;
        const double dxu = qx[a + 1] - qx[a], dyu = qy[a + 1] - qy[a];
        const double dxv = qx[c] - qx[a], dyv = qy[c] - qy[a];
        ox = (qx[a] * (1 - fu) + qx[a + 1] * fu) * (1 - fv) + (qx[c] * (1 - fu) + qx[c + 1] * fu) * fv + ex * dxu + ey * dxv;
        oy = (qy[a] * (1 - fu) + qy[a + 1] * fu) * (1 - fv) + (qy[c] * (1 - fu) + qy[c + 1] * fu) * fv + ex * dyu + ey * dyv;
    }
    // Range of frame rows that reference rows [y0, y1) map to (all columns).
    void rowRange(std::uint32_t y0, std::uint32_t y1, double& lo, double& hi) const {
        const int j0 = std::max(0, int(y0) / kStep), j1 = std::min(gh - 1, int(y1 + kStep - 1) / kStep);
        lo = 1e30;
        hi = -1e30;
        for (int j = j0; j <= j1; ++j)
            for (int i = 0; i < gw; ++i) {
                lo = std::min(lo, double(qy[std::size_t(j) * gw + i]));
                hi = std::max(hi, double(qy[std::size_t(j) * gw + i]));
            }
    }
};

}  // namespace rawr::astro_stack::detail
