// Rawr 17U fork: from apos-fandango's rawr-xiaomi14u (as of his main 98b070c, Dec 13), unchanged.
// X14U Pano (Dec 3): see PanoStitchCore.h.
//
// Steps:
//  1. Match SIFT features (about 1 MP per frame) and solve the cameras. With the phone's orientation for every frame
//     the cameras start from the gyro (real focal length from the lens's field of view), the bundle adjustment refines
//     them and the result is turned back onto the gyro's level (gravity: verticals stand straight, the horizon is
//     level); frames that matched nothing keep their gyro place. Without orientation: OpenCV's homography estimate,
//     bundle adjustment and wave correction, as before.
//  2. Exposure and vignetting from the overlaps: one gain per frame and a shared radial fall-off
//     (log L = log L_true + g_i + a r^2 + b r^4), fitted in linear light and applied to the frames when it clearly
//     helps.
//  3. Seams (graph cut, colour + gradient) on small copies, with each frame's outer 10% given to a neighbour where one
//     covers it: lens edges are softer than the centre.
//  4. Full-size warp with Lanczos, then a two-band blend: the fine detail (image minus a ~6 px blur) is taken whole
//     from the frame that owns the pixel (the seam), the rest is blended across a wide band (~3% of the frame), which
//     hides exposure and tone differences without softening detail.

#include "pano/PanoStitchCore.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <numeric>

#include <opencv2/calib3d.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>
#ifndef __ANDROID__
#include <opencv2/imgcodecs.hpp>
#endif
#include <opencv2/stitching/detail/autocalib.hpp>
#include <opencv2/stitching/detail/camera.hpp>
#include <opencv2/stitching/detail/matchers.hpp>
#include <opencv2/stitching/detail/motion_estimators.hpp>
#include <opencv2/stitching/detail/seam_finders.hpp>
#include <opencv2/stitching/detail/util.hpp>
#include <opencv2/stitching/warpers.hpp>

#ifdef __ANDROID__
#include <android/log.h>
#define PANO_LOG(...) __android_log_print(ANDROID_LOG_INFO, "RawrPano", __VA_ARGS__)
#else
#define PANO_LOG(...)                 \
    do {                              \
        std::fprintf(stderr, __VA_ARGS__); \
        std::fprintf(stderr, "\n");   \
    } while (0)
#endif

namespace rawrpano {
namespace {

using cv::detail::CameraParams;

constexpr double kPi = 3.14159265358979323846;
// Composing: low band 3 floats + weight 1 float + fine detail 3 int16 + output 3 bytes per canvas pixel.
constexpr double kBytesPerCanvasPixel = 25.0;
// Per frame being composed: warped 8-bit + mask + full-size weight + a strip of floats.
constexpr double kBytesPerWarpedPixel = 12.0;
constexpr double kMaxCanvasPixels = 150e6;
// Seams and the photometric fit run on copies of about this many pixels per frame.
constexpr double kSeamMegapixels = 0.25;
constexpr double kWorkMegapixels = 1.0;

cv::Matx33d toMatx(const cv::Mat& m) {
    cv::Mat d;
    m.convertTo(d, CV_64F);
    return cv::Matx33d(d.ptr<double>());
}

cv::Mat toMat32(const cv::Matx33d& m) {
    cv::Mat out;
    cv::Mat(m).convertTo(out, CV_32F);
    return out;
}

double angleBetween(const cv::Matx33d& a, const cv::Matx33d& b) {
    const cv::Matx33d d = a.t() * b;
    const double c = std::clamp((cv::trace(d) - 1.0) * 0.5, -1.0, 1.0);
    return std::acos(c) * 180.0 / kPi;
}

cv::Matx33d rotY(double rad) {
    const double c = std::cos(rad), s = std::sin(rad);
    return {c, 0, s, 0, 1, 0, -s, 0, c};
}

cv::Matx33d rotX(double rad) {
    const double c = std::cos(rad), s = std::sin(rad);
    return {1, 0, 0, 0, c, -s, 0, s, c};
}

// The rotation closest to sum(target_i * source_i^T) (orthogonal Procrustes): turns the solved cameras onto the
// gyro's level and heading.
cv::Matx33d procrustes(const std::vector<cv::Matx33d>& target, const std::vector<cv::Matx33d>& source) {
    cv::Matx33d s = cv::Matx33d::zeros();
    for (size_t i = 0; i < target.size(); ++i) s += target[i] * source[i].t();
    cv::Mat w, u, vt;
    cv::SVD::compute(cv::Mat(s), w, u, vt);
    cv::Mat r = u * vt;
    if (cv::determinant(r) < 0) {
        cv::Mat d = cv::Mat::eye(3, 3, CV_64F);
        d.at<double>(2, 2) = -1.0;
        r = u * d * vt;
    }
    return toMatx(r);
}

// The camera (OpenCV axes: x right, y down, z forward, as the upright frame is seen) to the panorama's world (x east-ish,
// y down = -gravity, z north-ish), from Android's device-to-world matrix and the frame's turn on the phone.
cv::Matx33d gyroCamera(const std::vector<float>& m, int quarter) {
    const cv::Matx33d dev(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8]);
    // World (Android: x east, y north, z up) to the panorama's axes.
    const cv::Matx33d world(1, 0, 0, 0, 0, -1, 0, 1, 0);
    const double t = quarter * kPi / 2.0;
    const double c = std::cos(t), s = std::sin(t);
    // Columns: the frame's x, y and z axes in device coordinates (z = x × y = -device Z, the lens looks along -Z).
    const cv::Matx33d axes(c, s, 0, s, -c, 0, 0, 0, -1);
    return world * dev * axes;
}

// How the frame is turned on the phone (0..3 quarter turns): its "up" is gravity's up on the screen, and a portrait
// frame (taller than wide) goes with an upright or upside-down phone.
int frameQuarter(const std::vector<float>& m, const cv::Size& size) {
    // World up (Android z) in device coordinates: the third row of the device-to-world matrix.
    const double ux = m[6], uy = m[7];
    const bool tall = size.height > size.width;
    int best = 0;
    double bestScore = -1e9;
    for (int q = 0; q < 4; ++q) {
        const bool portraitTurn = q % 2 == 0;
        if (portraitTurn != tall) continue;
        const double t = q * kPi / 2.0;
        // The frame's up (-y) in device coordinates.
        const double score = -std::sin(t) * ux + std::cos(t) * uy;
        if (score > bestScore) {
            bestScore = score;
            best = q;
        }
    }
    return best;
}

std::vector<float> srgbToLinearLut() {
    std::vector<float> lut(256);
    for (int i = 0; i < 256; ++i) {
        const double v = i / 255.0;
        lut[i] = float(v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
    }
    return lut;
}

uchar linearToSrgb(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    const double s = v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(double(v), 1.0 / 2.4) - 0.055;
    return cv::saturate_cast<uchar>(s * 255.0 + 0.5);
}

// Radius from the frame centre (0 centre .. 1 corner) for every pixel of a frame of [size].
cv::Mat radiusMap(const cv::Size& size) {
    cv::Mat r(size, CV_32F);
    const double cx = size.width * 0.5, cy = size.height * 0.5, half = std::hypot(cx, cy);
    for (int y = 0; y < size.height; ++y) {
        float* row = r.ptr<float>(y);
        for (int x = 0; x < size.width; ++x) row[x] = float(std::hypot(x + 0.5 - cx, y + 0.5 - cy) / half);
    }
    return r;
}

struct Photometric {
    std::vector<double> gain;  // log gain per frame
    double a = 0.0, b = 0.0;   // log fall-off a r^2 + b r^4
    bool vignette = false;
    double cornerStops = 0.0;
    int samples = 0;
};

// One gain per frame and a shared radial fall-off from the overlaps of the warped small copies.
Photometric fitPhotometric(const std::vector<cv::Mat>& images, const std::vector<cv::Mat>& masks,
                           const std::vector<cv::Mat>& radii, const std::vector<cv::Point>& corners) {
    const int n = int(images.size());
    Photometric out;
    out.gain.assign(size_t(n), 0.0);
    if (n < 2) return out;
    const auto lut = srgbToLinearLut();
    struct Sample {
        int i, j;
        float y, ri, rj;
    };
    std::vector<Sample> samples;
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            const cv::Rect ri(corners[size_t(i)], images[size_t(i)].size());
            const cv::Rect rj(corners[size_t(j)], images[size_t(j)].size());
            const cv::Rect both = ri & rj;
            if (both.area() <= 0) continue;
            const int step = std::max(1, int(std::sqrt(double(both.area()) / 20000.0)));
            for (int y = both.y; y < both.y + both.height; y += step) {
                for (int x = both.x; x < both.x + both.width; x += step) {
                    const cv::Point pi(x - ri.x, y - ri.y), pj(x - rj.x, y - rj.y);
                    if (!masks[size_t(i)].at<uchar>(pi) || !masks[size_t(j)].at<uchar>(pj)) continue;
                    const cv::Vec3b a = images[size_t(i)].at<cv::Vec3b>(pi), b = images[size_t(j)].at<cv::Vec3b>(pj);
                    const double la = 0.0722 * lut[a[0]] + 0.7152 * lut[a[1]] + 0.2126 * lut[a[2]];
                    const double lb = 0.0722 * lut[b[0]] + 0.7152 * lut[b[1]] + 0.2126 * lut[b[2]];
                    if (la < 0.004 || lb < 0.004 || la > 0.85 || lb > 0.85) continue;
                    samples.push_back({i, j, float(std::log(la / lb)), radii[size_t(i)].at<float>(pi),
                                       radii[size_t(j)].at<float>(pj)});
                }
            }
        }
    }
    out.samples = int(samples.size());
    if (samples.size() < 2000) return out;
    // Unknowns: gains 1..n-1 (frame 0 is the reference), a, b. A little ridge keeps an ill-posed set near zero.
    auto solve = [&](bool radial, std::vector<double>& x, double& residual) {
        const int k = (n - 1) + (radial ? 2 : 0);
        cv::Mat ata = cv::Mat::zeros(k, k, CV_64F), atb = cv::Mat::zeros(k, 1, CV_64F);
        std::vector<double> row(static_cast<size_t>(k));
        for (const auto& s : samples) {
            std::fill(row.begin(), row.end(), 0.0);
            if (s.i > 0) row[size_t(s.i - 1)] += 1.0;
            if (s.j > 0) row[size_t(s.j - 1)] -= 1.0;
            if (radial) {
                row[size_t(n - 1)] = double(s.ri) * s.ri - double(s.rj) * s.rj;
                row[size_t(n)] = std::pow(double(s.ri), 4) - std::pow(double(s.rj), 4);
            }
            for (int p = 0; p < k; ++p) {
                if (row[size_t(p)] == 0.0) continue;
                atb.at<double>(p) += row[size_t(p)] * s.y;
                for (int q = 0; q < k; ++q) ata.at<double>(p, q) += row[size_t(p)] * row[size_t(q)];
            }
        }
        for (int p = 0; p < k; ++p) ata.at<double>(p, p) += 1e-3 * double(samples.size()) * 1e-3;
        cv::Mat sol;
        cv::solve(ata, atb, sol, cv::DECOMP_SVD);
        x.assign(sol.begin<double>(), sol.end<double>());
        residual = 0.0;
        for (const auto& s : samples) {
            double pred = 0.0;
            if (s.i > 0) pred += x[size_t(s.i - 1)];
            if (s.j > 0) pred -= x[size_t(s.j - 1)];
            if (radial)
                pred += x[size_t(n - 1)] * (double(s.ri) * s.ri - double(s.rj) * s.rj) +
                        x[size_t(n)] * (std::pow(double(s.ri), 4) - std::pow(double(s.rj), 4));
            residual += (s.y - pred) * (s.y - pred);
        }
    };
    double total = 0.0, mean = 0.0;
    for (const auto& s : samples) mean += s.y;
    mean /= double(samples.size());
    for (const auto& s : samples) total += (s.y - mean) * (s.y - mean);
    std::vector<double> xg, xr;
    double resG = 0.0, resR = 0.0;
    solve(false, xg, resG);
    solve(true, xr, resR);
    const double gainR2 = total > 0.0 ? 1.0 - resG / total : 0.0;
    const double radialR2 = total > 0.0 ? 1.0 - resR / total : 0.0;
    const double a = xr[size_t(n - 1)], b = xr[size_t(n)];
    const double corner = (a + b) / std::log(2.0);
    // A believable fall-off: darker toward the corners all the way out, between 0.1 and 1.5 stops at the corner, and a
    // clear gain in fit over gains alone.
    bool monotone = true;
    for (double r = 0.1; r <= 1.0; r += 0.05)
        if (2.0 * a * r + 4.0 * b * r * r * r > 0.05) monotone = false;
    out.vignette = monotone && corner <= -0.1 && corner >= -1.5 && radialR2 - gainR2 >= 0.05;
    const auto& x = out.vignette ? xr : xg;
    out.gain[0] = 0.0;
    for (int i = 1; i < n; ++i) out.gain[size_t(i)] = x[size_t(i - 1)];
    if (out.vignette) {
        out.a = a;
        out.b = b;
        out.cornerStops = corner;
    }
    // Centre the gains (the panorama keeps the set's average brightness) and keep them sane (±1 stop).
    const double avg = std::accumulate(out.gain.begin(), out.gain.end(), 0.0) / n;
    for (auto& g : out.gain) g = std::clamp(g - avg, -std::log(2.0), std::log(2.0));
    PANO_LOG("PANO_PHOTOMETRIC samples=%d r2gain=%.3f r2radial=%.3f a=%.3f b=%.3f corner=%.2fEV vignette=%d",
             out.samples, gainR2, radialR2, a, b, corner, int(out.vignette));
    return out;
}

// Divides a frame by its gain and fall-off (in linear light): its pixels as frame 0 would have seen them at the centre.
void applyPhotometric(cv::Mat& frame, double logGain, double a, double b) {
    if (std::abs(logGain) < 1e-3 && a == 0.0 && b == 0.0) return;
    const auto lut = srgbToLinearLut();
    std::vector<uchar> inverse(4096);
    for (int i = 0; i < 4096; ++i) inverse[size_t(i)] = linearToSrgb(float(i) / 4095.0f);
    const double cx = frame.cols * 0.5, cy = frame.rows * 0.5, half = std::hypot(cx, cy);
    cv::parallel_for_(cv::Range(0, frame.rows), [&](const cv::Range& range) {
        for (int y = range.start; y < range.end; ++y) {
            auto* row = frame.ptr<cv::Vec3b>(y);
            const double dy = (y + 0.5 - cy) / half;
            for (int x = 0; x < frame.cols; ++x) {
                const double dx = (x + 0.5 - cx) / half;
                const double r2 = dx * dx + dy * dy;
                const float f = float(std::min(2.0, std::exp(-logGain - a * r2 - b * r2 * r2)));
                for (int c = 0; c < 3; ++c) {
                    const float v = lut[row[x][c]] * f;
                    row[x][c] = inverse[size_t(std::clamp(int(v * 4095.0f + 0.5f), 0, 4095))];
                }
            }
        }
    });
}

cv::Ptr<cv::detail::RotationWarper> makeWarper(int projection, float scale) {
    switch (projection) {
        case 1: return cv::makePtr<cv::PlaneWarper>()->create(scale);
        case 2: return cv::makePtr<cv::CylindricalWarper>()->create(scale);
        case 3: return cv::makePtr<cv::PaniniWarper>(1.5f, 1.0f)->create(scale);
        default: {
            return cv::makePtr<cv::SphericalWarper>()->create(scale);
        }
    }
}

// ---- Rotation averaging (Dec 3) ------------------------------------------------------------------------------
// OpenCV 4.10's bundle adjuster (CvLevMarq) diverged to NaN on a 3x3 whose frames matched well (OpenCV 5's solver
// handled the same matches). For a camera that only turns, every matched pair already gives the turn between its two
// frames (K^-1 H^-1 K); the frames' turns are the rotations that agree best with all pairs at once. With the gyro,
// pairs that disagree with it by more than a few degrees (false matches on repeating beams or tiles) are dropped.

cv::Matx33d nearestRotation(const cv::Matx33d& a) {
    cv::Mat w, u, vt;
    cv::SVD::compute(cv::Mat(a), w, u, vt);
    cv::Mat r = u * vt;
    if (cv::determinant(r) < 0) {
        cv::Mat d = cv::Mat::eye(3, 3, CV_64F);
        d.at<double>(2, 2) = -1.0;
        r = u * d * vt;
    }
    return toMatx(r);
}

struct PairTurn {
    int i = 0, j = 0;
    cv::Matx33d m;  // R_i^T R_j: frame j's turn seen from frame i
    double w = 0.0;
    double misfit = 0.0;  // how far the pair's homography is from a pure turn at this focal length
};

// OpenCV's matcher fits each pair's homography on points measured from the frame centre, so K has no offset here.
std::vector<PairTurn> pairTurns(const std::vector<cv::detail::MatchesInfo>& pairwise, int n, double focal, double,
                                double, float minConf) {
    const cv::Matx33d k(focal, 0, 0, 0, focal, 0, 0, 0, 1);
    const cv::Matx33d kInv = k.inv();
    std::vector<PairTurn> out;
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j) {
            const auto& m = pairwise[size_t(i * n + j)];
            if (m.confidence <= minConf || m.num_inliers < 12 || m.H.empty()) continue;
            const cv::Matx33d h = toMatx(m.H);
            cv::Matx33d a = kInv * h.inv() * k;
            const double det = cv::determinant(a);
            if (!(det > 0.0)) continue;
            a *= 1.0 / std::cbrt(det);
            PairTurn t;
            t.i = i;
            t.j = j;
            t.m = nearestRotation(a);
            t.w = double(m.num_inliers);
            t.misfit = cv::norm(a * a.t() - cv::Matx33d::eye());
            out.push_back(t);
        }
    return out;
}

// Mean distance (work-scale pixels) between each pair's inlier points and where the frames' turns put them.
double reprojectionError(const std::vector<cv::detail::ImageFeatures>& features,
                         const std::vector<cv::detail::MatchesInfo>& pairwise, int n, const std::vector<PairTurn>& pairs,
                         const std::vector<cv::Matx33d>& rotations, double focal, double ppx, double ppy) {
    // Points from the frame centre ([ppx], [ppy]), as the pairs' homographies were fitted.
    const cv::Matx33d k(focal, 0, 0, 0, focal, 0, 0, 0, 1);
    const cv::Matx33d kInv = k.inv();
    const cv::Point2f centre{float(ppx), float(ppy)};
    double sum = 0.0;
    long count = 0;
    for (const auto& t : pairs) {
        const auto& m = pairwise[size_t(t.i * n + t.j)];
        const cv::Matx33d h = k * rotations[size_t(t.j)].t() * rotations[size_t(t.i)] * kInv;
        for (size_t q = 0; q < m.matches.size(); ++q) {
            if (q < m.inliers_mask.size() && !m.inliers_mask[q]) continue;
            const cv::Point2f a = features[size_t(t.i)].keypoints[size_t(m.matches[q].queryIdx)].pt - centre;
            const cv::Point2f b = features[size_t(t.j)].keypoints[size_t(m.matches[q].trainIdx)].pt - centre;
            const cv::Vec3d p = h * cv::Vec3d(a.x, a.y, 1.0);
            if (p[2] <= 1e-9) continue;
            sum += std::hypot(p[0] / p[2] - b.x, p[1] / p[2] - b.y);
            ++count;
        }
#ifndef __ANDROID__
        if (std::getenv("PANO_DEBUG_PAIRS")) {
            const cv::Matx33d hm = toMatx(m.H);
            double s2 = 0.0;
            int c2 = 0;
            for (size_t q = 0; q < m.matches.size(); ++q) {
                if (q < m.inliers_mask.size() && !m.inliers_mask[q]) continue;
                const cv::Point2f a = features[size_t(t.i)].keypoints[size_t(m.matches[q].queryIdx)].pt - centre;
                const cv::Point2f b = features[size_t(t.j)].keypoints[size_t(m.matches[q].trainIdx)].pt - centre;
                const cv::Vec3d p = hm * cv::Vec3d(a.x, a.y, 1.0);
                s2 += std::hypot(p[0] / p[2] - b.x, p[1] / p[2] - b.y);
                ++c2;
            }
            std::fprintf(stderr, "pair %d-%d inl=%d ownH=%.2f\n", t.i + 1, t.j + 1, c2, c2 ? s2 / c2 : -1.0);
        }
#endif
    }
    return count > 0 ? sum / double(count) : 1e9;
}

// Frames' turns that agree best with the pairs (weighted by inliers), starting from [rotations]; only frames in
// [members] move.
void averageTurns(const std::vector<PairTurn>& pairs, const std::vector<int>& members, std::vector<cv::Matx33d>& rotations) {
    std::vector<char> in(rotations.size(), 0);
    for (int i : members) in[size_t(i)] = 1;
    for (int iteration = 0; iteration < 200; ++iteration) {
        double moved = 0.0;
        for (int i : members) {
            cv::Matx33d sum = cv::Matx33d::zeros();
            double weight = 0.0;
            for (const auto& t : pairs) {
                if (t.i == i && in[size_t(t.j)]) {
                    sum += t.w * (rotations[size_t(t.j)] * t.m.t());
                    weight += t.w;
                } else if (t.j == i && in[size_t(t.i)]) {
                    sum += t.w * (rotations[size_t(t.i)] * t.m);
                    weight += t.w;
                }
            }
            if (weight <= 0.0) continue;
            const cv::Matx33d next = nearestRotation(sum);
            moved = std::max(moved, angleBetween(next, rotations[size_t(i)]));
            rotations[size_t(i)] = next;
        }
        if (moved < 1e-4) break;
    }
}

// The turns and focal length refined on the matched points themselves (Levenberg-Marquardt, ours: OpenCV 4.10's
// diverged): each inlier point of frame i, turned into frame j, should land on its match. Huber weighting keeps
// points off at another depth (parallax from a hand-held turn) from pulling everything. Frame [members][0] stays put.
void refineByPoints(const std::vector<cv::detail::ImageFeatures>& features,
                    const std::vector<cv::detail::MatchesInfo>& pairwise, int n, const std::vector<PairTurn>& pairs,
                    const std::vector<int>& members, std::vector<cv::Matx33d>& rotations, double& focal, double ppx,
                    double ppy) {
    struct Obs {
        int i, j;
        cv::Point2d a, b;
    };
    std::vector<int> slot(static_cast<size_t>(n), -1);
    for (size_t k = 1; k < members.size(); ++k) slot[size_t(members[k])] = int(k - 1);
    std::vector<char> in(static_cast<size_t>(n), 0);
    for (int i : members) in[size_t(i)] = 1;
    std::vector<Obs> obs;
    const cv::Point2d centre(ppx, ppy);
    for (const auto& t : pairs) {
        if (!in[size_t(t.i)] || !in[size_t(t.j)]) continue;
        const auto& m = pairwise[size_t(t.i * n + t.j)];
        std::vector<size_t> inl;
        for (size_t q = 0; q < m.matches.size(); ++q)
            if (q >= m.inliers_mask.size() || m.inliers_mask[q]) inl.push_back(q);
        const size_t step = std::max<size_t>(1, inl.size() / 150);
        for (size_t k = 0; k < inl.size(); k += step) {
            const auto& mm = m.matches[inl[k]];
            const cv::Point2f a = features[size_t(t.i)].keypoints[size_t(mm.queryIdx)].pt;
            const cv::Point2f b = features[size_t(t.j)].keypoints[size_t(mm.trainIdx)].pt;
            obs.push_back({t.i, t.j, cv::Point2d(a.x, a.y) - centre, cv::Point2d(b.x, b.y) - centre});
        }
    }
    const int frames = int(members.size()) - 1;
    const int params = 3 * frames + 1;
    if (frames < 1 || obs.size() < size_t(params) * 2) return;
    const std::vector<cv::Matx33d> base = rotations;
    auto turned = [&](const std::vector<double>& x, int k) {
        if (slot[size_t(k)] < 0) return base[size_t(k)];
        const int s0 = 3 * slot[size_t(k)];
        cv::Mat r;
        cv::Rodrigues(cv::Vec3d(x[size_t(s0)], x[size_t(s0 + 1)], x[size_t(s0 + 2)]), r);
        return toMatx(r) * base[size_t(k)];
    };
    auto residuals = [&](const std::vector<double>& x, std::vector<double>& out) {
        const double f = focal * (1.0 + x[size_t(params - 1)]);
        std::vector<cv::Matx33d> r(static_cast<size_t>(n));
        for (int k : members) r[size_t(k)] = turned(x, k);
        out.resize(obs.size() * 2);
        for (size_t q = 0; q < obs.size(); ++q) {
            const auto& o = obs[q];
            const cv::Vec3d ray = r[size_t(o.j)].t() * (r[size_t(o.i)] * cv::Vec3d(o.a.x / f, o.a.y / f, 1.0));
            const double z = ray[2] > 1e-6 ? ray[2] : 1e-6;
            out[2 * q] = f * ray[0] / z - o.b.x;
            out[2 * q + 1] = f * ray[1] / z - o.b.y;
        }
    };
    std::vector<double> x(static_cast<size_t>(params), 0.0), r0, r1;
    residuals(x, r0);
    const double delta = 3.0 * focal / 1000.0;  // Huber: about 3 px at 1 MP
    auto cost = [&](const std::vector<double>& r) {
        double c = 0.0;
        for (size_t q = 0; q < r.size(); q += 2) {
            const double e = std::hypot(r[q], r[q + 1]);
            c += e <= delta ? 0.5 * e * e : delta * (e - 0.5 * delta);
        }
        return c;
    };
    double current = cost(r0), lambda = 1e-3;
    const double start = current;
    for (int iteration = 0; iteration < 20; ++iteration) {
        // Numeric Jacobian (few parameters, many points).
        cv::Mat jtj = cv::Mat::zeros(params, params, CV_64F), jtr = cv::Mat::zeros(params, 1, CV_64F);
        std::vector<std::vector<double>> cols(static_cast<size_t>(params));
        for (int p = 0; p < params; ++p) {
            std::vector<double> xp = x;
            const double h = p == params - 1 ? 1e-5 : 1e-6;
            xp[size_t(p)] += h;
            residuals(xp, r1);
            cols[size_t(p)].resize(r0.size());
            for (size_t q = 0; q < r0.size(); ++q) cols[size_t(p)][q] = (r1[q] - r0[q]) / h;
        }
        std::vector<double> weight(r0.size());
        for (size_t q = 0; q < r0.size(); q += 2) {
            const double e = std::hypot(r0[q], r0[q + 1]);
            weight[q] = weight[q + 1] = e <= delta ? 1.0 : delta / e;
        }
        for (int a = 0; a < params; ++a) {
            for (int b = a; b < params; ++b) {
                double v = 0.0;
                for (size_t q = 0; q < r0.size(); ++q) v += weight[q] * cols[size_t(a)][q] * cols[size_t(b)][q];
                jtj.at<double>(a, b) = jtj.at<double>(b, a) = v;
            }
            double v = 0.0;
            for (size_t q = 0; q < r0.size(); ++q) v += weight[q] * cols[size_t(a)][q] * r0[q];
            jtr.at<double>(a) = v;
        }
        bool stepped = false;
        for (int tries = 0; tries < 8 && !stepped; ++tries) {
            cv::Mat a = jtj.clone();
            for (int d = 0; d < params; ++d) a.at<double>(d, d) *= 1.0 + lambda;
            cv::Mat dx;
            if (!cv::solve(a, -jtr, dx, cv::DECOMP_CHOLESKY)) cv::solve(a, -jtr, dx, cv::DECOMP_SVD);
            std::vector<double> xn = x;
            for (int p = 0; p < params; ++p) xn[size_t(p)] += dx.at<double>(p);
            if (std::abs(xn[size_t(params - 1)]) > 0.15) {
                lambda *= 10.0;
                continue;
            }
            residuals(xn, r1);
            const double c = cost(r1);
            if (std::isfinite(c) && c < current) {
                x = xn;
                r0 = r1;
                const double gain = (current - c) / std::max(current, 1e-12);
                current = c;
                lambda = std::max(1e-7, lambda * 0.3);
                stepped = true;
                if (gain < 1e-6) iteration = 1000;
            } else {
                lambda *= 10.0;
            }
        }
        if (!stepped) break;
    }
    for (int k : members) rotations[size_t(k)] = turned(x, k);
    focal *= 1.0 + x[size_t(params - 1)];
    PANO_LOG("PANO_REFINE points=%zu frames=%zu cost %.1f -> %.1f focal=%.1f", obs.size(), members.size(), start, current,
             focal);
}

std::vector<std::vector<int>> groupsOf(const std::vector<PairTurn>& pairs, int n) {
    std::vector<int> parent(static_cast<size_t>(n));
    std::iota(parent.begin(), parent.end(), 0);
    std::function<int(int)> root = [&](int i) { return parent[size_t(i)] == i ? i : parent[size_t(i)] = root(parent[size_t(i)]); };
    for (const auto& t : pairs) parent[size_t(root(t.i))] = root(t.j);
    std::vector<std::vector<int>> groups;
    std::vector<int> slot(static_cast<size_t>(n), -1);
    for (int i = 0; i < n; ++i) {
        const int r = root(i);
        if (slot[size_t(r)] < 0) {
            slot[size_t(r)] = int(groups.size());
            groups.emplace_back();
        }
        groups[size_t(slot[size_t(r)])].push_back(i);
    }
    return groups;
}

// ---- Local alignment (Dec 4) -----------------------------------------------------------------------------------
// One turn per frame can't line up near and far things at once when the phone also moved between frames (hand-held:
// it turns around the hand, not the lens). Seen in an outdoor set with paving 1-3 m away and a shore road far off: with
// the ground lined up, the road was ~9 px apart where the seam crossed it. After the turns are solved, each pair's
// matched points still apart pull both frames toward their midpoint, by half the gap each, smoothly: a displacement
// field per frame on the work-scale canvas, fading to nothing away from the matched points.

/** Per frame, on the work-scale canvas: [corner] of the frame's area there, and how far to move its content (px). */
struct LocalShift {
    cv::Point corner;
    cv::Mat dx, dy;  // CV_32F, empty when there is nothing to move
};

/**
 * Warps [src] like warper->warp (same corner, same pixels when [shift] is empty), with the content moved by [shift]
 * (work-scale canvas, [ratio] = work scale / this warp's scale). [valid] (optional, CV_8U) marks the pixels inside the
 * frame, as warping a frame of 255s with nearest-neighbour would.
 */
cv::Point warpShifted(cv::detail::RotationWarper& warper, const cv::Mat& src, const cv::Mat& k, const cv::Mat& r,
                      const LocalShift& shift, double ratio, int interpolation, int border, cv::Mat& dst,
                      cv::Mat* valid) {
    cv::Mat xmap, ymap;
    // The maps (and warper.warp's output) are one pixel larger than the returned rect.
    const cv::Point tl = warper.buildMaps(src.size(), k, r, xmap, ymap).tl();
    const cv::Rect roi(tl, xmap.size());
    dst.create(roi.size(), src.type());
    if (valid) valid->create(roi.size(), CV_8U);
    const float maxX = float(src.cols) - 0.5f, maxY = float(src.rows) - 0.5f;
    const bool moved = !shift.dx.empty();
    const int strip = 256;
    for (int y0 = 0; y0 < roi.height; y0 += strip) {
        const int rows = std::min(strip, roi.height - y0);
        cv::Mat xs, ys;
        if (moved) {
            // The shift at these pixels (this warp's scale): work canvas = (corner + pixel) * ratio.
            const cv::Matx23d m(ratio, 0.0, (roi.x) * ratio - shift.corner.x, 0.0, ratio,
                                (roi.y + y0) * ratio - shift.corner.y);
            cv::Mat dx, dy;
            cv::warpAffine(shift.dx, dx, m, cv::Size(roi.width, rows), cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
                           cv::BORDER_CONSTANT, cv::Scalar(0));
            cv::warpAffine(shift.dy, dy, m, cv::Size(roi.width, rows), cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
                           cv::BORDER_CONSTANT, cv::Scalar(0));
            // Where to read the frame's maps: this pixel minus the shift (content at p - D shows at p).
            cv::Mat sx(rows, roi.width, CV_32F), sy(rows, roi.width, CV_32F);
            const float inv = float(1.0 / ratio);
            for (int y = 0; y < rows; ++y) {
                const float* px = dx.ptr<float>(y);
                const float* py = dy.ptr<float>(y);
                float* ox = sx.ptr<float>(y);
                float* oy = sy.ptr<float>(y);
                for (int x = 0; x < roi.width; ++x) {
                    ox[x] = float(x) - px[x] * inv;
                    oy[x] = float(y0 + y) - py[x] * inv;
                }
            }
            cv::remap(xmap, xs, sx, sy, cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(-1e6));
            cv::remap(ymap, ys, sx, sy, cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(-1e6));
        } else {
            xs = xmap.rowRange(y0, y0 + rows);
            ys = ymap.rowRange(y0, y0 + rows);
        }
        cv::Mat out = dst.rowRange(y0, y0 + rows);
        cv::remap(src, out, xs, ys, interpolation, border);
        if (valid) {
            cv::Mat v = valid->rowRange(y0, y0 + rows);
            for (int y = 0; y < rows; ++y) {
                const float* px = xs.ptr<float>(y);
                const float* py = ys.ptr<float>(y);
                uchar* o = v.ptr<uchar>(y);
                for (int x = 0; x < roi.width; ++x)
                    o[x] = (px[x] >= -0.5f && px[x] < maxX && py[x] >= -0.5f && py[x] < maxY) ? 255 : 0;
            }
            if (border == cv::BORDER_CONSTANT) out.setTo(cv::Scalar::all(0), ~v);
        }
    }
    return roi.tl();
}

/**
 * The local shifts: [cameras] at full size, [work] the features' scale, [warpScale] the projection's scale at full size.
 * Returns empty shifts (and logs why) when there's too little to go on.
 */
std::vector<LocalShift> localShifts(const std::vector<cv::detail::ImageFeatures>& features,
                                    const std::vector<cv::detail::MatchesInfo>& pairwise,
                                    const std::vector<cv::detail::CameraParams>& cameras, int projection, double work,
                                    double warpScale, const cv::Size& full, float minConf) {
    const int n = int(cameras.size());
    std::vector<LocalShift> shifts(static_cast<size_t>(n));
    auto warper = makeWarper(projection, float(warpScale * work));
    const cv::Size workSize(cvRound(full.width * work), cvRound(full.height * work));
    std::vector<cv::Mat> ks(static_cast<size_t>(n)), rs(static_cast<size_t>(n));
    std::vector<cv::Rect> rois(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        cv::detail::CameraParams c = cameras[size_t(i)];
        c.focal *= work;
        c.ppx *= work;
        c.ppy *= work;
        c.K().convertTo(ks[size_t(i)], CV_32F);
        c.R.convertTo(rs[size_t(i)], CV_32F);
        rois[size_t(i)] = warper->warpRoi(workSize, ks[size_t(i)], rs[size_t(i)]);
        shifts[size_t(i)].corner = rois[size_t(i)].tl();
    }
    const double shortSide = std::min(workSize.width, workSize.height);
    // ~35 px at full size on a 12 MP frame: close enough that a far road and the near ground a little below it get their
    // own shifts (at 0.02 the road kept half its step), wide enough to stay smooth.
    const double sigma = std::max(4.0, 0.012 * shortSide);
    const double broad = sigma * 4.0;
    const double maxGap = 0.012 * shortSide;  // larger gaps are wrong matches, not parallax
    struct Point {
        int frame;
        cv::Point2f at;  // on the frame's own area (work canvas minus its corner)
        cv::Point2f move;
    };
    std::vector<Point> points;
    std::vector<double> gaps;
    int pairsUsed = 0;
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j) {
            const auto& m = pairwise[size_t(i * n + j)];
            if (m.confidence <= minConf || m.matches.empty()) continue;
            int used = 0;
            // All of the pair's matches, not only the homography's inliers: points a different distance away don't fit
            // one homography, and those are the ones this is for. Wrong matches are far off and dropped by the gap.
            for (const auto& d : m.matches) {
                const cv::Point2f a = features[size_t(i)].keypoints[size_t(d.queryIdx)].pt;
                const cv::Point2f b = features[size_t(j)].keypoints[size_t(d.trainIdx)].pt;
                const cv::Point2f ca = warper->warpPoint(a, ks[size_t(i)], rs[size_t(i)]);
                const cv::Point2f cb = warper->warpPoint(b, ks[size_t(j)], rs[size_t(j)]);
                const cv::Point2f gap = cb - ca;
                const double g = std::hypot(gap.x, gap.y);
                if (!(g <= maxGap)) continue;
                const cv::Point2f mid = (ca + cb) * 0.5f;
                points.push_back({i, mid - cv::Point2f(rois[size_t(i)].tl()), gap * 0.5f});
                points.push_back({j, mid - cv::Point2f(rois[size_t(j)].tl()), -gap * 0.5f});
                gaps.push_back(g);
                ++used;
            }
            if (used > 0) ++pairsUsed;
        }
    if (gaps.size() < 30) {
        PANO_LOG("PANO_LOCAL skipped points=%zu", gaps.size());
        return shifts;
    }
    // Splat, blur (normalised convolution), at a close and a wide reach. Close where there are points enough, else the
    // wide one, fading out where there are none (outside the overlaps).
    const double peakClose = 1.0 / (2.0 * kPi * sigma * sigma), peakBroad = 1.0 / (2.0 * kPi * broad * broad);
    auto build = [&](const std::vector<char>& keep) {
        for (int i = 0; i < n; ++i) {
            const cv::Size s = rois[size_t(i)].size();
            cv::Mat nx = cv::Mat::zeros(s, CV_32F), ny = cv::Mat::zeros(s, CV_32F), w = cv::Mat::zeros(s, CV_32F);
            int count = 0;
            for (size_t p = 0; p < points.size(); ++p) {
                const auto& q = points[p];
                if (q.frame != i || !keep[p]) continue;
                const int x = cvRound(q.at.x), y = cvRound(q.at.y);
                if (x < 0 || y < 0 || x >= s.width || y >= s.height) continue;
                nx.at<float>(y, x) += q.move.x;
                ny.at<float>(y, x) += q.move.y;
                w.at<float>(y, x) += 1.0f;
                ++count;
            }
            if (count == 0) {
                shifts[size_t(i)].dx.release();
                shifts[size_t(i)].dy.release();
                continue;
            }
            cv::Mat cx, cy, cw, bx, by, bw;
            cv::GaussianBlur(nx, cx, cv::Size(), sigma, sigma, cv::BORDER_CONSTANT);
            cv::GaussianBlur(ny, cy, cv::Size(), sigma, sigma, cv::BORDER_CONSTANT);
            cv::GaussianBlur(w, cw, cv::Size(), sigma, sigma, cv::BORDER_CONSTANT);
            cv::GaussianBlur(nx, bx, cv::Size(), broad, broad, cv::BORDER_CONSTANT);
            cv::GaussianBlur(ny, by, cv::Size(), broad, broad, cv::BORDER_CONSTANT);
            cv::GaussianBlur(w, bw, cv::Size(), broad, broad, cv::BORDER_CONSTANT);
            cv::Mat dx(s, CV_32F), dy(s, CV_32F);
            const float kc = float(2.0 * peakClose), kb = float(3.0 * peakBroad);
            for (int y = 0; y < s.height; ++y)
                for (int x = 0; x < s.width; ++x) {
                    const float wc = cw.at<float>(y, x), wb = bw.at<float>(y, x);
                    const float alpha = wc / (wc + kc);
                    const float lx = wc > 1e-12f ? cx.at<float>(y, x) / wc : 0.0f;
                    const float ly = wc > 1e-12f ? cy.at<float>(y, x) / wc : 0.0f;
                    const float gx = bx.at<float>(y, x) / (wb + kb), gy = by.at<float>(y, x) / (wb + kb);
                    dx.at<float>(y, x) = alpha * lx + (1.0f - alpha) * gx;
                    dy.at<float>(y, x) = alpha * ly + (1.0f - alpha) * gy;
                }
            shifts[size_t(i)].dx = dx;
            shifts[size_t(i)].dy = dy;
        }
    };
    std::vector<char> keep(points.size(), 1);
    build(keep);
    // Second pass without the points that disagree with their surroundings (wrong matches that happened to be close).
    int dropped = 0;
    const float tolerance = float(std::max(1.0, 0.003 * shortSide));
    for (size_t p = 0; p < points.size(); p += 2) {
        bool bad = false;
        for (size_t h = p; h < p + 2; ++h) {
            const auto& q = points[h];
            const auto& s = shifts[size_t(q.frame)];
            if (s.dx.empty()) continue;
            const int x = std::clamp(cvRound(q.at.x), 0, s.dx.cols - 1), y = std::clamp(cvRound(q.at.y), 0, s.dx.rows - 1);
            if (std::hypot(s.dx.at<float>(y, x) - q.move.x, s.dy.at<float>(y, x) - q.move.y) > tolerance) bad = true;
        }
        if (bad) {
            keep[p] = keep[p + 1] = 0;
            ++dropped;
        }
    }
    build(keep);
    std::vector<double> sorted = gaps;
    std::sort(sorted.begin(), sorted.end());
    double largest = 0.0;
    for (const auto& s : shifts) {
        if (s.dx.empty()) continue;
        cv::Mat mag;
        cv::magnitude(s.dx, s.dy, mag);
        double mx = 0.0;
        cv::minMaxLoc(mag, nullptr, &mx);
        largest = std::max(largest, mx);
    }
    PANO_LOG("PANO_LOCAL pairs=%d points=%zu dropped=%d gap median=%.1f p90=%.1f largestMove=%.1f px (full size)",
             pairsUsed, gaps.size(), dropped, sorted[sorted.size() / 2] / work,
             sorted[sorted.size() * 9 / 10] / work, largest / work);
    return shifts;
}


// ---- Mercator for tall sets (Dec 4) ---------------------------------------------------------------------------
// A 3x3 is stitched on a sphere laid on its side (Spherical: equal angles, so toward the top and bottom of the set the
// picture is squeezed, and the largest clean rectangle is tall and narrow). A desktop stitcher (StopBath) gave the
// same frames as a transverse Mercator on that sideways sphere (it lined up with ours to ~2 px): conformal, so shapes
// stay natural, and the clean crop around the horizon is wider (a pot at the right edge was in). The finished
// spherical canvas is re-projected with one remap, computed only for the crop.

/** The largest box in [valid] (0 / 255) with width <= maxWide x height and height <= maxTall x width, at most [gap]
 *  of it outside the picture, centred on [target] if it can be: the largest box is often far off to one side (a 3x3's
 *  ground stretches wide in Mercator), so a box up to 25% smaller that sits on the set's middle wins. Empty if none. */
cv::Rect largestBox(const cv::Mat& valid, double maxWide, double maxTall, double gap, cv::Point2d target) {
    cv::Mat ones = valid / 255, sum;
    cv::integral(ones, sum, CV_32S);
    const int W = valid.cols, H = valid.rows;
    auto fits = [&](int w, int h, cv::Rect* at) {
        const int need = int(std::ceil(double(w) * h * (1.0 - gap) - 1e-9));
        for (int y = 0; y + h <= H; ++y) {
            const int* top = sum.ptr<int>(y);
            const int* bottom = sum.ptr<int>(y + h);
            for (int x = 0; x + w <= W; ++x) {
                if (bottom[x + w] - top[x + w] - bottom[x] + top[x] >= need) {
                    if (at) *at = cv::Rect(x, y, w, h);
                    return true;
                }
            }
        }
        return false;
    };
    cv::Rect best;
    double bestArea = 0.0;
    for (int h = H; h >= 4; --h) {
        const int wMax = std::min(W, int(maxWide * h));
        if (double(wMax) * h <= bestArea) break;  // smaller heights can't do better
        const int wMin = std::max(4, int(std::ceil(h / maxTall)));
        if (wMax < wMin || !fits(wMin, h, nullptr)) continue;
        int lo = wMin, hi = wMax;  // lo fits
        while (lo < hi) {
            const int mid = (lo + hi + 1) / 2;
            if (fits(mid, h, nullptr)) lo = mid;
            else hi = mid - 1;
        }
        if (double(lo) * h > bestArea) {
            bestArea = double(lo) * h;
            fits(lo, h, &best);
        }
    }
    if (best.empty()) return best;
    // The same shape, as large as it can be with the set's middle near its centre.
    for (double k = 1.0; k >= 0.865; k -= 0.01) {  // area down to 75%
        const int w = std::max(4, int(best.width * k)), h = std::max(4, int(best.height * k));
        const int need = int(std::ceil(double(w) * h * (1.0 - gap) - 1e-9));
        const double near = 0.1 * std::min(w, h);
        cv::Rect pick;
        double pickDist = 1e18;
        for (int y = 0; y + h <= H; ++y) {
            const int* top = sum.ptr<int>(y);
            const int* bottom = sum.ptr<int>(y + h);
            for (int x = 0; x + w <= W; ++x) {
                const double d = std::hypot(x + w / 2.0 - target.x, y + h / 2.0 - target.y);
                if (d >= pickDist || d > near) continue;
                if (bottom[x + w] - top[x + w] - bottom[x] + top[x] >= need) {
                    pick = cv::Rect(x, y, w, h);
                    pickDist = d;
                }
            }
        }
        if (!pick.empty()) return pick;
    }
    return best;
}

/** [sphere]: the composed spherical canvas, on its side ([origin] its top-left in warp pixels, [scale] the warper's
 *  scale). Returns the crop of its transverse Mercator re-projection (still on its side), or empty if unsuitable. */
cv::Mat mercatorCrop(const cv::Mat& sphere, cv::Point origin, double scale, double gap) {
    // Where the picture is, small.
    const double f = std::min(1.0, 500.0 / std::max(sphere.cols, sphere.rows));
    cv::Mat grey, small;
    cv::cvtColor(sphere, grey, cv::COLOR_BGR2GRAY);
    cv::resize(grey, small, cv::Size(), f, f, cv::INTER_AREA);
    grey.release();
    cv::Mat have = small > 2;
    cv::erode(have, have, cv::Mat(), cv::Point(-1, -1), 1);
    // The set's middle: the centre of the picture on the sphere.
    const cv::Moments mo = cv::moments(have, true);
    if (mo.m00 <= 0.0) return {};
    const double midLon = (mo.m10 / mo.m00 / f + origin.x) / scale;
    const double midLat = (mo.m01 / mo.m00 / f + origin.y) / scale - kPi / 2.0;
    // The picture's extent in Mercator units (X = u / scale, Y = v / scale).
    double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9;
    for (int y = 0; y < have.rows; ++y)
        for (int x = 0; x < have.cols; ++x) {
            if (!have.at<uchar>(y, x)) continue;
            const double lon = ((x + 0.5) / f + origin.x) / scale;
            const double lat = ((y + 0.5) / f + origin.y) / scale - kPi / 2.0;
            const double b = std::clamp(std::cos(lat) * std::sin(lon), -0.9999, 0.9999);
            const double X = std::atanh(b), Y = std::atan2(std::tan(lat), std::cos(lon));
            x0 = std::min(x0, X);
            x1 = std::max(x1, X);
            y0 = std::min(y0, Y);
            y1 = std::max(y1, Y);
        }
    if (x1 <= x0 || y1 <= y0) return {};
    // Mercator stretches without end toward its sides: keep within ±2.5 (about 80° from the middle).
    x0 = std::max(x0, -2.5);
    x1 = std::min(x1, 2.5);
    // From Mercator (X, Y) to the sphere canvas (pixels).
    auto toSphere = [&](double X, double Y, float& sx, float& sy) {
        const double lat = std::asin(std::clamp(std::sin(Y) / std::cosh(X), -1.0, 1.0));
        const double lon = std::atan2(std::sinh(X), std::cos(Y));
        sx = float(lon * scale - origin.x);
        sy = float((lat + kPi / 2.0) * scale - origin.y);
    };
    // Small Mercator copy of the picture mask, the same pixel size as the small sphere.
    const double unit = scale * f;  // small pixels per Mercator unit
    const cv::Size ms(std::max(8, int((x1 - x0) * unit)), std::max(8, int((y1 - y0) * unit)));
    if (double(ms.area()) > 4e6) return {};
    cv::Mat mx(ms, CV_32F), my(ms, CV_32F);
    for (int y = 0; y < ms.height; ++y)
        for (int x = 0; x < ms.width; ++x) {
            float sx, sy;
            toSphere(x0 + (x + 0.5) / unit, y0 + (y + 0.5) / unit, sx, sy);
            mx.at<float>(y, x) = sx * float(f) - 0.5f;
            my.at<float>(y, x) = sy * float(f) - 0.5f;
        }
    cv::Mat valid;
    cv::remap(have, valid, mx, my, cv::INTER_NEAREST, cv::BORDER_CONSTANT, cv::Scalar(0));
    // On its side, this width is the upright height: upright at most 5:4 tall (StopBath's was 3321 x 4136) and at
    // most 3:1 wide.
    const double midX = std::atanh(std::clamp(std::cos(midLat) * std::sin(midLon), -0.9999, 0.9999));
    const double midY = std::atan2(std::tan(midLat), std::cos(midLon));
    const cv::Rect box = largestBox(valid, 1.25, 3.0, gap, cv::Point2d((midX - x0) * unit, (midY - y0) * unit));
    if (box.width < 8 || box.height < 8) return {};
    // The same box at full size.
    const double up = 1.0 / f;  // full pixels per small pixel
    const cv::Size out(int(box.width * up), int(box.height * up));
    cv::Mat fx(out, CV_32F), fy(out, CV_32F);
    cv::parallel_for_(cv::Range(0, out.height), [&](const cv::Range& range) {
        for (int y = range.start; y < range.end; ++y) {
            float* px = fx.ptr<float>(y);
            float* py = fy.ptr<float>(y);
            const double Y = y0 + (box.y + (y + 0.5) / up) / unit;
            for (int x = 0; x < out.width; ++x) toSphere(x0 + (box.x + (x + 0.5) / up) / unit, Y, px[x], py[x]);
        }
    });
    cv::Mat result;
    cv::remap(sphere, result, fx, fy, cv::INTER_LANCZOS4, cv::BORDER_CONSTANT, cv::Scalar::all(0));
    PANO_LOG("PANO_MERCATOR box=%dx%d of %dx%d small, out=%dx%d, gaps allowed %.0f%%", box.width, box.height,
             ms.width, ms.height, out.width, out.height, gap * 100.0);
    return result;
}
}  // namespace

int resolveProjection(int asked, double span, bool vertical) {
    int p = asked;
    // Dec 3: Rectilinear (every straight line straight) up to 120° across (was 100°).
    if (p == 0) p = (span > 0.0 && span <= 120.0) ? 1 : (vertical ? 4 : 2);
    else if (vertical && (p == 2 || p == 3)) p = (span > 0.0 && span <= 120.0) ? 1 : 4;
    return p;
}

StitchResult stitchDetailed(StitchInput& in) {
    StitchResult result;
    const int n = int(in.frames.size());
    if (n < 2) {
        result.error = "fewer than two frames";
        return result;
    }
    const cv::Size full = in.frames[0].size();
    for (const auto& f : in.frames)
        if (f.size() != full) {
            result.error = "frames differ in size";
            return result;
        }
    const double area = double(full.area());
    int projection = resolveProjection(in.projection, in.spanDegrees, in.vertical);
    result.projection = projection;

    // 1. Features and matches.
    const double work = std::min(1.0, std::sqrt(kWorkMegapixels * 1e6 / area));
    std::vector<cv::detail::ImageFeatures> features(static_cast<size_t>(n));
    {
        // Dec 3: up to 10000 features, lower contrast threshold. With 4000, a frame full of texture (paving, branches)
        // spent them all away from its overlap with a plain sky / sea neighbour, so that pair didn't match (a 5-frame
        // outdoor set matched 3 of 5; with these, every neighbour pair matches with confidence 1.6-2.6).
        // Frames in parallel (9 frames took ~35 s one after another on the phone).
        cv::parallel_for_(cv::Range(0, n), [&](const cv::Range& range) {
            auto sift = cv::SIFT::create(10000, 3, 0.02);
            for (int i = range.start; i < range.end; ++i) {
                cv::Mat small;
                cv::resize(in.frames[size_t(i)], small, cv::Size(), work, work, cv::INTER_AREA);
                cv::detail::computeImageFeatures(sift, small, features[size_t(i)]);
                features[size_t(i)].img_idx = i;
            }
        }, std::min(n, 4));
    }
    const bool gyro = int(in.orientations.size()) == n &&
                      std::all_of(in.orientations.begin(), in.orientations.end(),
                                  [](const std::vector<float>& m) { return m.size() == 9; }) &&
                      in.fovShortDeg > 1.0;
    const double knownFocal =
        in.fovShortDeg > 1.0 ? (std::min(full.width, full.height) * 0.5) / std::tan(in.fovShortDeg * kPi / 360.0) : 0.0;
    const int quarter = gyro ? frameQuarter(in.orientations[0], full) : 0;
    std::vector<cv::Matx33d> gyroR(static_cast<size_t>(n));
    if (gyro)
        for (int i = 0; i < n; ++i) gyroR[size_t(i)] = gyroCamera(in.orientations[size_t(i)], quarter);
    std::vector<cv::detail::MatchesInfo> pairwise;
    {
        // With the gyro, only frames whose views can overlap are matched (big sets: far fewer pairs).
        cv::Mat mask(n, n, CV_8U, cv::Scalar(1));
        if (gyro) {
            const double longSide = std::max(full.width, full.height) * 0.5;
            const double reach = 2.0 * std::atan(longSide * std::sqrt(2.0) / knownFocal) * 180.0 / kPi;
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < n; ++j)
                    if (i != j && angleBetween(gyroR[size_t(i)], gyroR[size_t(j)]) > reach) mask.at<uchar>(i, j) = 0;
        }
        cv::detail::BestOf2NearestMatcher matcher(false, 0.25f);
        matcher(features, pairwise, mask.getUMat(cv::ACCESS_READ));
        matcher.collectGarbage();
        std::string pairs;
        for (int i = 0; i < n; ++i)
            for (int j = i + 1; j < n; ++j) {
                const auto& m = pairwise[size_t(i * n + j)];
                if (m.confidence <= 0.0) continue;
                char text[48];
                std::snprintf(text, sizeof text, " %d-%d:%.2f/%d", i + 1, j + 1, m.confidence, m.num_inliers);
                pairs += text;
            }
        PANO_LOG("PANO_MATCHES%s", pairs.c_str());

    }

    // 2. Cameras.
    std::vector<CameraParams> cameras(static_cast<size_t>(n));
    std::string method;
    const float conf = 0.6f;
    if (gyro) {
        for (int i = 0; i < n; ++i) {
            auto& c = cameras[size_t(i)];
            c.focal = knownFocal * work;
            c.aspect = 1.0;
            c.ppx = full.width * work * 0.5;
            c.ppy = full.height * work * 0.5;
            c.R = toMat32(gyroR[size_t(i)]);
        }
        // Refine from the matches (rotation averaging, see above), each group of matched frames turned back onto the
        // gyro's level and heading; frames that matched nothing keep their gyro place.
        const double ppxWork = full.width * work * 0.5, ppyWork = full.height * work * 0.5;
        // The pairs at focal length [f], without those the gyro says are wrong (false matches on repeating beams or
        // tiles), and the frames' turns from them.
        auto pairsAt = [&](double f, int* dropped) {
            std::vector<PairTurn> kept;
            for (const auto& t : pairTurns(pairwise, n, f, ppxWork, ppyWork, conf)) {
                const double off = angleBetween(t.m, gyroR[size_t(t.i)].t() * gyroR[size_t(t.j)]);
                if (off > 5.0) {
                    if (dropped) {
                        ++*dropped;
                        PANO_LOG("PANO_PAIR_DROPPED %d-%d off the gyro by %.1f deg", t.i + 1, t.j + 1, off);
                    }
                    continue;
                }
                kept.push_back(t);
            }
            return kept;
        };
        auto turnsAt = [&](const std::vector<PairTurn>& kept) {
            std::vector<cv::Matx33d> rotations = gyroR;
            for (const auto& group : groupsOf(kept, n))
                if (group.size() >= 2) averageTurns(kept, group, rotations);
            return rotations;
        };
        // The focal length the matches agree on: the one where the turns put the matched points closest together,
        // within 12% of the lens's (its field of view from the zoom factor is only approximate).
        double focalWork = knownFocal * work;
        {
            auto errorAt = [&](double f) {
                const auto kept = pairsAt(f, nullptr);
                return reprojectionError(features, pairwise, n, kept, turnsAt(kept), f, ppxWork, ppyWork);
            };
            double bestError = errorAt(focalWork);
            const double guess = focalWork;
            for (double step : {0.02, 0.005, 0.001}) {
                const double centre = focalWork;
                for (int k = -4; k <= 4; ++k) {
                    const double f = centre * (1.0 + k * step);
                    if (k == 0 || f < guess * 0.88 || f > guess * 1.12) continue;
                    const double e = errorAt(f);
                    if (e < bestError) {
                        bestError = e;
                        focalWork = f;
                    }
                }
            }
            PANO_LOG("PANO_FOCAL_FIT error=%.2f px (work scale)", bestError);
        }
        int dropped = 0;
        const std::vector<PairTurn> pairs = pairsAt(focalWork, &dropped);
        std::vector<cv::Matx33d> averaged = turnsAt(pairs);
        // Then on the points themselves (the biggest group sets the focal length).
        {
            auto groups = groupsOf(pairs, n);
            std::sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
            for (size_t g = 0; g < groups.size(); ++g) {
                if (groups[g].size() < 2) continue;
                double f = focalWork;
                refineByPoints(features, pairwise, n, pairs, groups[g], averaged, f, ppxWork, ppyWork);
                if (g == 0 && std::abs(f / (knownFocal * work) - 1.0) <= 0.12) focalWork = f;
            }
        }
        int refined = 0;
        for (const auto& group : groupsOf(pairs, n)) {
            if (group.size() < 2) continue;
            std::vector<cv::Matx33d> solved, target;
            for (int idx : group) {
                solved.push_back(averaged[size_t(idx)]);
                target.push_back(gyroR[size_t(idx)]);
            }
            const cv::Matx33d align = procrustes(target, solved);
            double worstAngle = 0.0;
            for (size_t k = 0; k < group.size(); ++k)
                worstAngle = std::max(worstAngle, angleBetween(align * solved[k], target[k]));
            PANO_LOG("PANO_TURNS frames=%zu first=%d worstAngle=%.2f", group.size(), group[0] + 1, worstAngle);
            if (worstAngle > 6.0) continue;
            for (size_t k = 0; k < group.size(); ++k) {
                auto& c = cameras[size_t(group[k])];
                c.R = toMat32(align * solved[k]);
            }
            refined += int(group.size());
        }
        // The focal length the matches agree on (within 15% of the lens's), for every frame.
        if (refined >= 2)
            for (auto& c : cameras) c.focal = focalWork;
        PANO_LOG("PANO_FOCAL known=%.0f matched=%.0f pairs=%zu dropped=%d", knownFocal, focalWork / work, pairs.size(),
                 dropped);
        method = refined >= 2 ? (refined == n ? "gyro + SIFT features" : "gyro + SIFT features (" + std::to_string(refined) +
                                                                            " of " + std::to_string(n) + " matched)")
                              : "gyro placement (frames didn't match)";
        // Heading: the middle of the set faces forward. Up / down sweeps and sets aimed well up or down also tilt to
        // their middle (else the projection stretches without limit); the rest stay level (verticals upright).
        cv::Vec3d sum(0, 0, 0);
        for (const auto& c : cameras) {
            const cv::Matx33d r = toMatx(c.R);
            sum += cv::Vec3d(r(0, 2), r(1, 2), r(2, 2));
        }
        const double yaw = std::atan2(sum[0], sum[2]);
        cv::Matx33d turn = rotY(-yaw);
        const cv::Vec3d mid = turn * sum;
        const double pitch = std::atan2(-mid[1], std::hypot(mid[0], mid[2]));
        const bool tilt = in.vertical || std::abs(pitch) > 25.0 * kPi / 180.0;
        if (tilt) turn = rotX(-pitch) * turn;
        for (auto& c : cameras) c.R = toMat32(turn * toMatx(c.R));
        PANO_LOG("PANO_CAMERAS gyro=1 quarter=%d refined=%d pitch=%.1f tilted=%d focal=%.0f", quarter, refined,
                 pitch * 180.0 / kPi, int(tilt), knownFocal);
        method += tilt ? ", aimed at the set's middle" : ", levelled by gravity";
    } else {
        auto feats = features;
        auto pw = pairwise;
        const std::vector<int> component = cv::detail::leaveBiggestComponent(feats, pw, conf);
        if (int(component.size()) < n) {
            result.error = "frames didn't overlap enough to match";
            return result;
        }
        cv::detail::HomographyBasedEstimator estimator;
        if (!estimator(features, pairwise, cameras)) {
            result.error = "couldn't line the frames up";
            return result;
        }
        for (auto& c : cameras) {
            cv::Mat r;
            c.R.convertTo(r, CV_32F);
            c.R = r;
        }
        // As with the gyro: weak matches can make the adjustment diverge; try again with only the stronger ones.
        const std::vector<CameraParams> start = cameras;
        bool solvedOk = false;
        for (float threshold : {0.6f, 1.0f, 1.5f}) {
#ifndef __ANDROID__
            if (std::getenv("PANO_NO_BA")) break;  // desktop test: rotation averaging only
#endif
            cameras = start;
            cv::detail::BundleAdjusterRay adjuster;
            adjuster.setConfThresh(threshold);
            try {
                solvedOk = adjuster(features, pairwise, cameras);
            } catch (const cv::Exception&) {
                solvedOk = false;
            }
            PANO_LOG("PANO_BA all frames conf=%.1f ok=%d", threshold, int(solvedOk));
            if (solvedOk) break;
        }
        if (!solvedOk) {
            // Rotation averaging from the homography estimate (see above), at the focal length the matches agree on.
            cameras = start;
            const double ppxWork = full.width * work * 0.5, ppyWork = full.height * work * 0.5;
            double guess = 0.0;
            for (const auto& c : start) guess += c.focal / n;
            std::vector<cv::Matx33d> initial;
            for (const auto& c : cameras) initial.push_back(toMatx(c.R));
            std::vector<int> all(static_cast<size_t>(n));
            std::iota(all.begin(), all.end(), 0);
            auto solveAt = [&](double f, std::vector<PairTurn>& pairs) {
                pairs = pairTurns(pairwise, n, f, ppxWork, ppyWork, conf);
                std::vector<cv::Matx33d> r = initial;
                averageTurns(pairs, all, r);
                return r;
            };
            double focalWork = guess, bestError = 1e18;
            for (double step : {0.02, 0.005, 0.001}) {
                const double centre = focalWork;
                for (int k = -6; k <= 6; ++k) {
                    const double f = centre * (1.0 + k * step);
                    std::vector<PairTurn> pairs;
                    const auto r = solveAt(f, pairs);
                    const double e = reprojectionError(features, pairwise, n, pairs, r, f, ppxWork, ppyWork);
                    if (e < bestError) {
                        bestError = e;
                        focalWork = f;
                    }
                }
            }
            std::vector<PairTurn> pairs;
            std::vector<cv::Matx33d> rotations = solveAt(focalWork, pairs);
            refineByPoints(features, pairwise, n, pairs, all, rotations, focalWork, ppxWork, ppyWork);
            for (int i = 0; i < n; ++i) {
                cameras[size_t(i)].R = toMat32(rotations[size_t(i)]);
                cameras[size_t(i)].focal = focalWork;
                cameras[size_t(i)].ppx = ppxWork;
                cameras[size_t(i)].ppy = ppyWork;
                cameras[size_t(i)].aspect = 1.0;
            }
            PANO_LOG("PANO_TURNS all frames (bundle adjustment failed) focal=%.0f", focalWork / work);
        }
        if (!in.vertical) {
            std::vector<cv::Mat> rs;
            for (auto& c : cameras) rs.push_back(c.R.clone());
            cv::detail::waveCorrect(rs, cv::detail::WAVE_CORRECT_HORIZ);
            for (int i = 0; i < n; ++i) cameras[size_t(i)].R = rs[size_t(i)];
        }
        method = "SIFT features";
        PANO_LOG("PANO_CAMERAS gyro=0");
    }
#ifndef __ANDROID__
    // Desktop test: the solved turns as fake gyro readings (device-to-world, quarter 0) for a later run.
    if (const char* path = std::getenv("PANO_DUMP_R")) {
        if (FILE* f = std::fopen(path, "w")) {
            const cv::Matx33d world(1, 0, 0, 0, 0, -1, 0, 1, 0), axes(1, 0, 0, 0, -1, 0, 0, 0, -1);
            for (const auto& c : cameras) {
                const cv::Matx33d dev = world.t() * toMatx(c.R) * axes.t();
                for (int k = 0; k < 9; ++k) std::fprintf(f, "%.9f ", dev.val[k]);
                std::fprintf(f, "\n");
            }
            std::fclose(f);
        }
    }
#endif
    // Back to full size.
    for (auto& c : cameras) {
        c.focal /= work;
        c.ppx /= work;
        c.ppy /= work;
    }
    std::vector<double> focals;
    for (const auto& c : cameras) focals.push_back(c.focal);
    std::sort(focals.begin(), focals.end());
    const double warpScale = focals[focals.size() / 2];

    // Canvas and memory: the compose size shrinks (rarely) to fit.
    double compose = 1.0;
    std::vector<cv::Point> corners(static_cast<size_t>(n));
    std::vector<cv::Size> sizes(static_cast<size_t>(n));
    auto plan = [&](double s) {
        auto warper = makeWarper(projection, float(warpScale * s));
        for (int i = 0; i < n; ++i) {
            CameraParams c = cameras[size_t(i)];
            c.focal *= s;
            c.ppx *= s;
            c.ppy *= s;
            cv::Mat k;
            c.K().convertTo(k, CV_32F);
            const cv::Rect roi = warper->warpRoi(cv::Size(cvRound(full.width * s), cvRound(full.height * s)), k, c.R);
            corners[size_t(i)] = roi.tl();
            sizes[size_t(i)] = roi.size();
        }
        return cv::detail::resultRoi(corners, sizes);
    };
    const double framesArea = area * n;
    cv::Rect canvas;
    double largestWarped = 0.0;
    auto planOk = [&] {
        canvas = plan(1.0);
        largestWarped = 0.0;
        for (const auto& s : sizes) largestWarped = std::max(largestWarped, double(s.area()));
        PANO_LOG("PANO_CANVAS_NEW planned=%dx%d (%.1f MP) frames=%.1f MP largest=%.1f MP projection=%d", canvas.width,
                 canvas.height, double(canvas.width) * canvas.height / 1e6, framesArea / 1e6, largestWarped / 1e6,
                 projection);
        return canvas.width > 0 && canvas.height > 0 && canvas.width <= 32000 && canvas.height <= 32000 &&
               double(canvas.width) * canvas.height <= 3.0 * framesArea &&
               (largestWarped <= 6.0 * area || (projection == 4 && largestWarped <= 12.0 * area));
    };
    // Dec 3: a set too tall or wide for its projection (Rectilinear and Cylindrical stretch without limit toward
    // 90° from the middle; a 3x3 on the 1x reaches about ±88° up and down) is made Spherical instead of failing.
    // A set reaching nearly straight up or down (3x3 on the 1x: its top and bottom rows reach about ±89°, the corners
    // past the pole) covers a pole of the sphere too: such a frame would stretch across the whole canvas. Then the
    // sphere is laid on its side (the set's up / down runs along the sphere's equator) and the result turned upright
    // at the end.
    // A set taller than wide (3x3 on the 1x: 141° across, 177° up and down) goes on its side straight away: upright, its
    // top and bottom rows would spread across the whole width of the sphere near the poles.
    bool transverse = false;
    auto layOnSide = [&] {
        const cv::Matx33d side(0, -1, 0, 1, 0, 0, 0, 0, 1);  // up (-y) becomes +x
        for (auto& c : cameras) c.R = toMat32(side * toMatx(c.R));
        transverse = true;
        PANO_LOG("PANO_TRANSVERSE sphere on its side");
    };
    if (!planOk()) {
        if (projection != 4) {
            projection = 4;
            result.projection = 4;
        }
        double minYaw = 1e9, maxYaw = -1e9, minPitch = 1e9, maxPitch = -1e9;
        for (const auto& c : cameras) {
            const cv::Matx33d r = toMatx(c.R);
            const double yaw = std::atan2(r(0, 2), r(2, 2)), pitch = std::atan2(-r(1, 2), std::hypot(r(0, 2), r(2, 2)));
            minYaw = std::min(minYaw, yaw);
            maxYaw = std::max(maxYaw, yaw);
            minPitch = std::min(minPitch, pitch);
            maxPitch = std::max(maxPitch, pitch);
        }
        const bool tall = maxPitch - minPitch > maxYaw - minYaw;
        if (tall) layOnSide();
        if (!planOk()) {
            if (transverse) {
                result.error = "the frames' places came out wrong";
                return result;
            }
            layOnSide();
            if (!planOk()) {
                result.error = "the frames' places came out wrong";
                return result;
            }
        }
    }
    {
        const double need = double(canvas.area()) * kBytesPerCanvasPixel + largestWarped * kBytesPerWarpedPixel;
        const double budget =
            std::min(kMaxCanvasPixels * kBytesPerCanvasPixel, in.availableBytes > 0.0 ? 0.5 * in.availableBytes : 4e9);
        if (need > budget) {
            compose = std::sqrt(budget / need);
            if (compose < 0.3) {
                result.error = "not enough memory";
                return result;
            }
            canvas = plan(compose);
            largestWarped = 0.0;
            for (const auto& s : sizes) largestWarped = std::max(largestWarped, double(s.area()));
            PANO_LOG("PANO_CANVAS_REDUCED compose=%.2f canvas=%dx%d", compose, canvas.width, canvas.height);
        }
    }

    // 2a. Local alignment (see localShifts).
    std::vector<LocalShift> shifts(static_cast<size_t>(n));
    {
        bool local = true;
#ifndef __ANDROID__
        if (std::getenv("PANO_NO_LOCAL")) local = false;  // desktop test: before / after
#endif
        if (local) shifts = localShifts(features, pairwise, cameras, projection, work, warpScale, full, conf);
        if (std::any_of(shifts.begin(), shifts.end(), [](const LocalShift& s) { return !s.dx.empty(); }))
            method += ", local alignment";
    }

    // 2b. Small warped copies: photometric fit and seams.
    const double seamScale = std::min(1.0, std::sqrt(kSeamMegapixels * 1e6 / area));
    auto smallWarper = makeWarper(projection, float(warpScale * seamScale));
    std::vector<cv::Mat> smallK(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        CameraParams c = cameras[size_t(i)];
        c.focal *= seamScale;
        c.ppx *= seamScale;
        c.ppy *= seamScale;
        c.K().convertTo(smallK[size_t(i)], CV_32F);
    }
    const cv::Size smallSize(cvRound(full.width * seamScale), cvRound(full.height * seamScale));
    std::vector<cv::Point> smallCorners(static_cast<size_t>(n));
    std::vector<cv::Mat> smallImages(static_cast<size_t>(n)), smallMasks(static_cast<size_t>(n)), smallTrim(static_cast<size_t>(n));
    {
        const double smallRatio = work / seamScale;
        cv::Mat trim = cv::Mat::zeros(smallSize, CV_8U);
        const int tx = smallSize.width / 10, ty = smallSize.height / 10;
        trim(cv::Rect(tx, ty, smallSize.width - 2 * tx, smallSize.height - 2 * ty)).setTo(255);
        const cv::Mat radius = radiusMap(smallSize);
        std::vector<cv::Mat> radii(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            cv::Mat small;
            cv::resize(in.frames[size_t(i)], small, smallSize, 0, 0, cv::INTER_AREA);
            const auto& shift = shifts[size_t(i)];
            const cv::Mat& r = cameras[size_t(i)].R;
            smallCorners[size_t(i)] = warpShifted(*smallWarper, small, smallK[size_t(i)], r, shift, smallRatio,
                                                  cv::INTER_LINEAR, cv::BORDER_REFLECT, smallImages[size_t(i)],
                                                  &smallMasks[size_t(i)]);
            warpShifted(*smallWarper, trim, smallK[size_t(i)], r, shift, smallRatio, cv::INTER_NEAREST,
                        cv::BORDER_CONSTANT, smallTrim[size_t(i)], nullptr);
            warpShifted(*smallWarper, radius, smallK[size_t(i)], r, shift, smallRatio, cv::INTER_LINEAR,
                        cv::BORDER_CONSTANT, radii[size_t(i)], nullptr);
        }
        // Photometric fit on the inner part of the overlaps (masks eroded a little).
        std::vector<cv::Mat> eroded(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) cv::erode(smallMasks[size_t(i)], eroded[size_t(i)], cv::Mat(), cv::Point(-1, -1), 3);
        const Photometric fit = fitPhotometric(smallImages, eroded, radii, smallCorners);
        const bool correct = fit.vignette || std::any_of(fit.gain.begin(), fit.gain.end(),
                                                         [](double g) { return std::abs(g) > 0.01; });
        if (correct) {
            for (int i = 0; i < n; ++i) {
                applyPhotometric(in.frames[size_t(i)], fit.gain[size_t(i)], fit.a, fit.b);
                cv::Mat small;
                cv::resize(in.frames[size_t(i)], small, smallSize, 0, 0, cv::INTER_AREA);
                warpShifted(*smallWarper, small, smallK[size_t(i)], cameras[size_t(i)].R, shifts[size_t(i)], smallRatio,
                            cv::INTER_LINEAR, cv::BORDER_REFLECT, smallImages[size_t(i)], nullptr);
            }
        }
        if (fit.vignette) {
            char text[64];
            std::snprintf(text, sizeof text, ", vignetting %.1f EV corrected", fit.cornerStops);
            method += text;
        }
        if (fit.samples >= 2000) method += ", exposure matched";
    }

    // Where overlapping frames disagree in structure (parallax from a hand-held turn, a moving light or person), on the
    // small copies: grey minus its wide blur, so smooth tone differences don't count. 0 = agree, 1 = clearly differ.
    const double sigma = std::max(2.0, 0.035 * std::sqrt(double(smallSize.area())));
    const double narrowSigma = std::max(1.0, sigma / 12.0);
    cv::Rect conflictCanvas;
    cv::Mat conflict;
    std::vector<cv::Mat> validF(static_cast<size_t>(n));
    {
        std::vector<cv::Size> s;
        for (const auto& m : smallImages) s.push_back(m.size());
        const cv::Rect smallCanvas = cv::detail::resultRoi(smallCorners, s);
        conflictCanvas = smallCanvas;
        auto at = [&](int i) { return cv::Rect(smallCorners[size_t(i)] - smallCanvas.tl(), smallImages[size_t(i)].size()); };
        // Structure of each frame (grey minus its wide blur: smooth tone differences don't count), and where frames
        // disagree on it.
        std::vector<cv::Mat> structure(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            cv::Mat grey, smooth;
            cv::cvtColor(smallImages[size_t(i)], grey, cv::COLOR_BGR2GRAY);
            grey.convertTo(grey, CV_32F, 1.0 / 255.0);
            cv::GaussianBlur(grey, smooth, cv::Size(), sigma);
            structure[size_t(i)] = grey - smooth;
            smallMasks[size_t(i)].convertTo(validF[size_t(i)], CV_32F, 1.0 / 255.0);
        }
        conflict = cv::Mat::zeros(smallCanvas.size(), CV_32F);
        for (int i = 0; i < n; ++i)
            for (int j = i + 1; j < n; ++j) {
                const cv::Rect both = at(i) & at(j);
                if (both.area() <= 0) continue;
                const cv::Rect ri(both.tl() - at(i).tl(), both.size()), rj(both.tl() - at(j).tl(), both.size());
                cv::Mat d = cv::abs(structure[size_t(i)](ri) - structure[size_t(j)](rj));
                d = d.mul(validF[size_t(i)](ri)).mul(validF[size_t(j)](rj));
                cv::Mat c = conflict(both);
                cv::max(c, d, c);
            }
        cv::GaussianBlur(conflict, conflict, cv::Size(), narrowSigma * 2.0);
        // 0 below 3% of full scale (noise, small misfits), 1 from 8%.
        conflict = cv::min(cv::max((conflict - 0.03f) / 0.05f, 0.0f), 1.0f);
        cv::GaussianBlur(conflict, conflict, cv::Size(), narrowSigma * 4.0);
        structure.clear();
    }

    // 3. Seams. Each frame's outer 10% goes to a neighbour wherever one's inner part covers it.
    std::vector<cv::UMat> seamMasks(static_cast<size_t>(n)), seamImages(static_cast<size_t>(n));
    {
        const cv::Rect smallCanvas = cv::detail::resultRoi(smallCorners, [&] {
            std::vector<cv::Size> s;
            for (const auto& m : smallImages) s.push_back(m.size());
            return s;
        }());
        cv::Mat innerCount = cv::Mat::zeros(smallCanvas.size(), CV_8U);
        auto at = [&](int i) {
            return cv::Rect(smallCorners[size_t(i)] - smallCanvas.tl(), smallImages[size_t(i)].size());
        };
        for (int i = 0; i < n; ++i) {
            cv::Mat inner = smallTrim[size_t(i)] & smallMasks[size_t(i)];
            cv::Mat roi = innerCount(at(i));
            cv::add(roi, cv::Scalar(1), roi, inner);
        }
        for (int i = 0; i < n; ++i) {
            cv::Mat inner = smallTrim[size_t(i)] & smallMasks[size_t(i)];
            // Covered by someone else's inner part: count minus this frame's own.
            cv::Mat others = innerCount(at(i)).clone();
            cv::subtract(others, cv::Scalar(1), others, inner);
            cv::Mat outerOnly = smallMasks[size_t(i)] & ~inner;
            // Dec 3: only where the frames agree. Where they differ (parallax) the graph cut decides, so the seam can
            // go round the difference instead of being pushed through it (a roof edge over a wall).
            cv::Mat agree = conflict(at(i)) < 0.3f;
            cv::Mat give = outerOnly & (others > 0) & agree;
            cv::Mat mask = smallMasks[size_t(i)] & ~give;
            mask.copyTo(seamMasks[size_t(i)]);
            cv::Mat f;
            smallImages[size_t(i)].convertTo(f, CV_32F);
            f.copyTo(seamImages[size_t(i)]);
        }
        try {
            cv::detail::GraphCutSeamFinder finder(cv::detail::GraphCutSeamFinderBase::COST_COLOR_GRAD);
            finder.find(seamImages, smallCorners, seamMasks);
        } catch (const cv::Exception& e) {
            PANO_LOG("PANO_SEAMS graph cut threw %s; Voronoi instead", e.what());
            cv::detail::VoronoiSeamFinder voronoi;
            std::vector<cv::Size> s;
            for (const auto& m : smallImages) s.push_back(m.size());
            voronoi.find(s, smallCorners, seamMasks);
        }
        seamImages.clear();
    }

#ifndef __ANDROID__
    // Desktop test: who owns each pixel after the seams (colour per frame), over the small images.
    if (const char* path = std::getenv("PANO_DUMP_SEAMS")) {
        std::vector<cv::Size> sz;
        for (const auto& m : smallImages) sz.push_back(m.size());
        const cv::Rect sc = cv::detail::resultRoi(smallCorners, sz);
        cv::Mat vis(sc.size(), CV_8UC3, cv::Scalar::all(0));
        const cv::Scalar colours[] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}, {255, 0, 255},
                                      {0, 255, 255}, {255, 128, 0}, {128, 0, 255}, {0, 128, 255}};
        for (int i = 0; i < n; ++i) {
            const cv::Rect r(smallCorners[size_t(i)] - sc.tl(), smallImages[size_t(i)].size());
            cv::Mat own = seamMasks[size_t(i)].getMat(cv::ACCESS_READ);
            cv::Mat tint(r.size(), CV_8UC3, colours[i % 9]);
            cv::Mat blend;
            cv::addWeighted(smallImages[size_t(i)], 0.6, tint, 0.4, 0.0, blend);
            blend.copyTo(vis(r), own);
        }
        cv::imwrite(path, vis);
        // Each frame alone on the small canvas.
        for (int i = 0; i < n; ++i) {
            cv::Mat one(sc.size(), CV_8UC3, cv::Scalar::all(0));
            const cv::Rect r(smallCorners[size_t(i)] - sc.tl(), smallImages[size_t(i)].size());
            smallImages[size_t(i)].copyTo(one(r), smallMasks[size_t(i)]);
            cv::imwrite(std::string(path) + "_f" + std::to_string(i + 1) + ".png", one);
        }
    }
#endif
    // Low-band weights (small, normalised over all frames): each frame's seam area blurred by ~3% of a frame, which
    // hides exposure and tone differences. Dec 3: where the overlapping frames disagree in structure (parallax from a
    // hand-held turn, a moving lamp or person) a wide blend would mix both versions (a roof edge smeared over a white
    // wall, a doubled glow around a light), so there the low band follows the seam as closely as the fine detail does.
    std::vector<cv::Mat> wideWeights(static_cast<size_t>(n));
    {
        const cv::Rect& smallCanvas = conflictCanvas;
        auto at = [&](int i) { return cv::Rect(smallCorners[size_t(i)] - smallCanvas.tl(), smallImages[size_t(i)].size()); };

        cv::Mat sum = cv::Mat::zeros(smallCanvas.size(), CV_32F);
        for (int i = 0; i < n; ++i) {
            cv::Mat seam;
            seamMasks[size_t(i)].getMat(cv::ACCESS_READ).convertTo(seam, CV_32F, 1.0 / 255.0);
            // Blur on the whole small canvas, so the weight reaches past this frame's own seam into the overlap.
            cv::Mat placed = cv::Mat::zeros(smallCanvas.size(), CV_32F), narrow;
            const cv::Rect r = at(i);
            seam.copyTo(placed(r));
            cv::GaussianBlur(placed, narrow, cv::Size(), narrowSigma);
            cv::GaussianBlur(placed, placed, cv::Size(), sigma);
            const cv::Mat c = conflict(r);
            cv::Mat mixed = placed(r).mul(1.0f - c) + narrow(r).mul(c);
            cv::Mat w = mixed.mul(validF[size_t(i)]) + validF[size_t(i)] * 1e-4f;
            cv::Mat sumRoi = sum(r);
            sumRoi += w;
            wideWeights[size_t(i)] = w;
        }
        for (int i = 0; i < n; ++i) {
            const cv::Rect r = at(i);
            cv::Mat denom = cv::max(sum(r), 1e-6);
            cv::divide(wideWeights[size_t(i)], denom, wideWeights[size_t(i)]);
        }
        PANO_LOG("PANO_BLEND conflict=%.1f%% of the canvas", 100.0 * cv::countNonZero(conflict > 0.5f) /
                                                                   std::max(1, conflict.rows * conflict.cols));
    }
    smallImages.clear();
    smallTrim.clear();

    // 4. Compose at full size: Lanczos warp, fine detail from the seam owner, the rest blended wide.
    auto warper = makeWarper(projection, float(warpScale * compose));
    cv::Mat accLow(canvas.size(), CV_32FC3, cv::Scalar::all(0));
    cv::Mat accW(canvas.size(), CV_32F, cv::Scalar(0));
    cv::Mat accHigh(canvas.size(), CV_16SC3, cv::Scalar::all(0));
    const double lowSigma = std::max(1.5, 6.0 * std::sqrt(area / 12.6e6) * compose);
    // Fine detail crossover at seams: ~15 px at full size on a 12 MP frame (0.25% still showed a faint line).
    const double featherSigma = std::max(1.0, 0.005 * std::min(full.width, full.height) * compose);
    const cv::Size composeSize(cvRound(full.width * compose), cvRound(full.height * compose));
    for (int i = 0; i < n; ++i) {
        CameraParams c = cameras[size_t(i)];
        c.focal *= compose;
        c.ppx *= compose;
        c.ppy *= compose;
        cv::Mat k;
        c.K().convertTo(k, CV_32F);
        cv::Mat src = in.frames[size_t(i)];
        if (compose < 1.0) cv::resize(src, src, composeSize, 0, 0, cv::INTER_AREA);
        cv::Mat warped, valid;
        const cv::Point corner = warpShifted(*warper, src, k, c.R, shifts[size_t(i)], work / compose,
                                             cv::INTER_LANCZOS4, cv::BORDER_REFLECT, warped, &valid);
        shifts[size_t(i)] = LocalShift();
        src.release();
        in.frames[size_t(i)].release();
        // The seam (who owns the fine detail) and the wide weight, up to this size.
        cv::Mat owner, weight;
        cv::resize(seamMasks[size_t(i)].getMat(cv::ACCESS_READ), owner, warped.size(), 0, 0, cv::INTER_LINEAR);
        owner = (owner > 127) & valid;
        cv::dilate(owner, owner, cv::Mat());
        owner &= valid;
        cv::resize(wideWeights[size_t(i)], weight, warped.size(), 0, 0, cv::INTER_LINEAR);
        cv::Mat validF;
        valid.convertTo(validF, CV_32F, 1.0 / 255.0);
        weight = weight.mul(validF);
        // Dec 4: the fine detail crosses over in a few pixels instead of switching at once. With the frames lined up
        // (local alignment) the seam often runs straight along a frame's trimmed edge, and a hard switch there showed
        // as a line (one frame's texture a touch softer or brighter than the other's).
        cv::Mat ownerW;
        owner.convertTo(ownerW, CV_32F, 1.0 / 255.0);
        cv::GaussianBlur(ownerW, ownerW, cv::Size(), featherSigma);
        ownerW = ownerW.mul(validF);
        validF.release();
        owner.release();
        // Strips with a margin for the low-pass blur.
        const int margin = int(std::ceil(lowSigma * 3.0)) + 2;
        const int strip = 512;
        for (int y0 = 0; y0 < warped.rows; y0 += strip) {
            const int y1 = std::min(warped.rows, y0 + strip);
            const int a0 = std::max(0, y0 - margin), a1 = std::min(warped.rows, y1 + margin);
            cv::Mat f, low;
            warped.rowRange(a0, a1).convertTo(f, CV_32FC3);
            cv::GaussianBlur(f, low, cv::Size(), lowSigma, lowSigma, cv::BORDER_REFLECT);
            const cv::Rect inner(0, y0 - a0, warped.cols, y1 - y0);
            const cv::Mat fIn = f(inner), lowIn = low(inner);
            const cv::Mat w = weight.rowRange(y0, y1), own = ownerW.rowRange(y0, y1);
            const cv::Rect dst(corner.x - canvas.x, corner.y - canvas.y + y0, warped.cols, y1 - y0);
            cv::Mat accL = accLow(dst), accWW = accW(dst), accH = accHigh(dst);
            for (int y = 0; y < inner.height; ++y) {
                const auto* pf = fIn.ptr<cv::Vec3f>(y);
                const auto* pl = lowIn.ptr<cv::Vec3f>(y);
                const float* pw = w.ptr<float>(y);
                const float* po = own.ptr<float>(y);
                auto* al = accL.ptr<cv::Vec3f>(y);
                float* aw = accWW.ptr<float>(y);
                auto* ah = accH.ptr<cv::Vec3s>(y);
                for (int x = 0; x < inner.width; ++x) {
                    if (pw[x] > 0.0f) {
                        al[x] += pl[x] * pw[x];
                        aw[x] += pw[x];
                    }
                    if (po[x] > 0.002f) {
                        const cv::Vec3f h = (pf[x] - pl[x]) * po[x];
                        ah[x] = cv::Vec3s(cv::saturate_cast<short>(ah[x][0] + h[0]),
                                          cv::saturate_cast<short>(ah[x][1] + h[1]),
                                          cv::saturate_cast<short>(ah[x][2] + h[2]));
                    }
                }
            }
        }
        PANO_LOG("PANO_COMPOSED frame=%d size=%dx%d", i + 1, warped.cols, warped.rows);
    }
    seamMasks.clear();
    wideWeights.clear();

    cv::Mat pano(canvas.size(), CV_8UC3, cv::Scalar::all(0));
    cv::parallel_for_(cv::Range(0, canvas.height), [&](const cv::Range& range) {
        for (int y = range.start; y < range.end; ++y) {
            const auto* al = accLow.ptr<cv::Vec3f>(y);
            const float* aw = accW.ptr<float>(y);
            const auto* ah = accHigh.ptr<cv::Vec3s>(y);
            auto* out = pano.ptr<cv::Vec3b>(y);
            for (int x = 0; x < canvas.width; ++x) {
                if (aw[x] <= 1e-6f) continue;
                const float inv = 1.0f / aw[x];
                for (int ch = 0; ch < 3; ++ch) out[x][ch] = cv::saturate_cast<uchar>(al[x][ch] * inv + ah[x][ch]);
            }
        }
    });
    // Dec 4: tall sets in Auto become Mercator (see mercatorCrop); the crop is done here.
    if (transverse && in.projection == 0) {
        bool mercator = true;
#ifndef __ANDROID__
        if (std::getenv("PANO_NO_MERCATOR")) mercator = false;  // desktop test
#endif
        cv::Mat m = mercator ? mercatorCrop(pano, canvas.tl(), warpScale * compose, in.fillEdges ? 0.04 : 0.0)
                             : cv::Mat();
        if (!m.empty()) {
            pano = m;
            result.projection = 5;
        }
    }
    // The sphere on its side: the set's up is on the right; turn it upright.
    if (transverse) cv::rotate(pano, pano, cv::ROTATE_90_COUNTERCLOCKWISE);
    result.pano = pano;
    result.framesUsed = n;
    result.how = method + ", Lanczos warp, two-band blend" +
                 (compose < 1.0 ? ", composed at " + std::to_string(int(compose * 100.0 + 0.5)) + "%" : std::string());
    return result;
}

}  // namespace rawrpano
