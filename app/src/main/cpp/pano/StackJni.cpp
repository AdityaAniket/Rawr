// Rawr 17U fork: copied whole from apos-fandango's rawr-xiaomi14u (main 656564fe): Stack, exposure-fusion HDR with deghosting, bracket RAW merge.
// X14U Stack (Nov 17): a burst's or timed run's JPEGs into one photo.
//   Average  every frame's mean: a long exposure (smooth water, blurred clouds), and less noise.
//   Lighten  the brightest value per pixel: star trails, light trails.
//   Clean    the mean of each pixel without the frames where it strays (> 2.5 sigma in luma from its own mean):
//            people and cars that pass go, the empty scene stays. Two passes, memory independent of frame count.
// Align (handheld runs): each frame is matched to the middle one (ORB features, RANSAC homography on a ~1.5 MP
// copy; 4 MP since Dec 13), refined at full size on textured patches (Dec 13) and warped onto it (Lanczos); a frame that can't be
// matched is left out. Built into librawrcam_pano (OpenCV).
// Align tripod (Dec 13, user's timed runs: OIS jitter and a tripod head's settle of 1-4 px left the average soft,
// and the handheld warp softened it more): each frame is only shifted, by a sub-pixel amount measured on 256 px
// patches of the scene that stay put (patches whose content still matches between the first, middle and last
// frames: land, not clouds or water), the patches' agreeing median; Lanczos resampling. The same measurement
// steadies the video export (shifts()).
#include <android/log.h>
#include "convert/DngConverter.h"
#include "pano/JpegParams.h"
#include <jni.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include <opencv2/calib3d.hpp>
#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#define STACK_LOG(...) __android_log_print(ANDROID_LOG_INFO, "RawrStack", __VA_ARGS__)

namespace {

// The [n] most textured kPatch-sized cells of a CV_32F gray (texture measured on an 1/8 copy, where grain averages
// out), top-left corners, at least [margin] from the edges.
std::vector<cv::Point> texturedCells(const cv::Mat& gray, int patch, int margin, size_t n) {
    std::vector<std::pair<double, cv::Point>> scored;
    if (gray.cols < patch + 2 * margin || gray.rows < patch + 2 * margin) return {};
    cv::Mat small, gx, gy;
    cv::resize(gray, small, cv::Size(gray.cols / 8, gray.rows / 8), 0, 0, cv::INTER_AREA);
    cv::Sobel(small, gx, CV_32F, 1, 0);
    cv::Sobel(small, gy, CV_32F, 0, 1);
    const cv::Mat energy = gx.mul(gx) + gy.mul(gy);
    for (int y = margin; y + patch + margin <= gray.rows; y += patch)
        for (int x = margin; x + patch + margin <= gray.cols; x += patch)
            scored.push_back({cv::mean(energy(cv::Rect(x / 8, y / 8, patch / 8, patch / 8)))[0], cv::Point(x, y)});
    std::sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<cv::Point> out;
    for (size_t i = 0; i < scored.size() && i < n; ++i) out.push_back(scored[i].second);
    return out;
}

struct Aligner {
    // Dec 13: 6000 features on a 4 MP copy (was 3000 on 1.5 MP): ~0.07 px on detail vs ~0.36 in a test on the
    // user's frame (0.35° turn + shift).
    cv::Ptr<cv::ORB> orb = cv::ORB::create(6000);
    cv::BFMatcher matcher{cv::NORM_HAMMING};
    double scale = 1.0;
    std::vector<cv::KeyPoint> refPoints;
    cv::Mat refDescriptors;
    cv::Size size;
    // Dec 13 refine: the reference at full size and its most textured patches.
    static constexpr int kPatch = 256;
    cv::Mat refGray;
    std::vector<cv::Point> cells;
    cv::Mat window;

    static cv::Mat small(const cv::Mat& bgr, double scale) {
        cv::Mat gray;
        cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
        if (scale < 1.0) cv::resize(gray, gray, cv::Size(), scale, scale, cv::INTER_AREA);
        return gray;
    }

    void reference(const cv::Mat& bgr) {
        size = bgr.size();
        scale = std::min(1.0, std::sqrt(4.0e6 / double(bgr.total())));
        orb->detectAndCompute(small(bgr, scale), cv::noArray(), refPoints, refDescriptors);
        cv::Mat g;
        cv::cvtColor(bgr, g, cv::COLOR_BGR2GRAY);
        g.convertTo(refGray, CV_32F);
        cells = texturedCells(refGray, kPatch, 64, 24);
        cv::createHanningWindow(window, cv::Size(kPatch, kPatch), CV_32F);
    }

    // Dec 13 (user: a handheld-aligned stack came out softer than none): the 1.5 MP homography leaves sub-pixel to
    // pixel errors at full size. The frame's gray is warped with [h], each textured patch's leftover shift against
    // the reference is measured (phase correlation), and an affine correction fitted to them (RANSAC, 0.5 px: patches
    // on moving clouds or water drop out) is folded into [h]. Unchanged when too few patches agree.
    cv::Mat refine(const cv::Mat& bgr, const cv::Mat& h) const {
        if (cells.size() < 6) return h;
        cv::Mat g, g32, warped;
        cv::cvtColor(bgr, g, cv::COLOR_BGR2GRAY);
        g.convertTo(g32, CV_32F);
        cv::warpPerspective(g32, warped, h, size, cv::INTER_LINEAR, cv::BORDER_REPLICATE);
        std::vector<cv::Point2f> from, to;
        for (const auto& c : cells) {
            const cv::Rect r(c.x, c.y, kPatch, kPatch);
            double response = 0.0;
            const cv::Point2d d = cv::phaseCorrelate(refGray(r), warped(r), window, &response);
            if (response < 0.2 || std::abs(d.x) > 24 || std::abs(d.y) > 24) continue;
            const cv::Point2f centre(float(c.x + kPatch / 2), float(c.y + kPatch / 2));
            // The patch's content sits at centre + d in the warped frame; it belongs at centre.
            from.push_back(centre + cv::Point2f(float(d.x), float(d.y)));
            to.push_back(centre);
        }
        if (from.size() < 6) return h;
        std::vector<unsigned char> inliers;
        cv::Mat a = cv::estimateAffine2D(from, to, inliers, cv::RANSAC, 0.5);
        if (a.empty() || cv::countNonZero(inliers) < 5) return h;
        cv::Mat a3 = cv::Mat::eye(3, 3, CV_64F);
        a.copyTo(a3(cv::Rect(0, 0, 3, 2)));
        return a3 * h;
    }

    // The full-size homography that puts [bgr] onto the reference; empty when it can't be matched well.
    cv::Mat transform(const cv::Mat& bgr) const {
        if (refDescriptors.empty() || bgr.size() != size) return {};
        std::vector<cv::KeyPoint> points;
        cv::Mat descriptors;
        orb->detectAndCompute(small(bgr, scale), cv::noArray(), points, descriptors);
        if (descriptors.empty()) return {};
        std::vector<std::vector<cv::DMatch>> knn;
        matcher.knnMatch(descriptors, refDescriptors, knn, 2);
        std::vector<cv::Point2f> from, to;
        for (const auto& m : knn) {
            if (m.size() == 2 && m[0].distance < 0.75f * m[1].distance) {
                from.push_back(points[m[0].queryIdx].pt);
                to.push_back(refPoints[m[0].trainIdx].pt);
            }
        }
        if (from.size() < 30) return {};
        std::vector<unsigned char> inliers;
        cv::Mat h = cv::findHomography(from, to, cv::RANSAC, 3.0, inliers);
        if (h.empty() || cv::countNonZero(inliers) < 25) return {};
        // To full size: S^-1 H S, then refined at full size.
        cv::Mat s = (cv::Mat_<double>(3, 3) << scale, 0, 0, 0, scale, 0, 0, 0, 1);
        return refine(bgr, s.inv() * h * s);
    }

    // [bgr] warped onto the reference; false when it can't be matched well.
    bool align(cv::Mat& bgr) const {
        const cv::Mat full = transform(bgr);
        if (full.empty()) return false;
        cv::Mat warped;
        // Lanczos (Dec 13): linear resampling softened fine detail in the stack.
        cv::warpPerspective(bgr, warped, full, size, cv::INTER_LANCZOS4, cv::BORDER_REPLICATE);
        bgr = warped;
        return true;
    }
};

// Tripod alignment: shift only (see the top).
struct ShiftAligner {
    static constexpr int kPatch = 256;
    static constexpr int kMargin = 96;
    cv::Mat ref;  // CV_32F gray of the reference
    std::vector<cv::Point> anchors;
    cv::Mat window;

    static cv::Mat gray32(const cv::Mat& img) {
        cv::Mat g;
        if (img.channels() == 3) cv::cvtColor(img, g, cv::COLOR_BGR2GRAY); else g = img;
        cv::Mat f;
        g.convertTo(f, CV_32F);
        return f;
    }

    cv::Point2d correlate(const cv::Mat& a, const cv::Mat& b, cv::Point p, double* response) const {
        const cv::Rect r(p.x, p.y, kPatch, kPatch);
        return cv::phaseCorrelate(a(r), b(r), window, response);
    }

    // [probes]: grays of a few frames (first, last) that tell still patches from moving ones. False: too few.
    bool reference(const cv::Mat& gray, const std::vector<cv::Mat>& probes) {
        ref = gray;
        window.release();
        cv::createHanningWindow(window, cv::Size(kPatch, kPatch), CV_32F);
        anchors.clear();
        if (gray.cols < kPatch + 2 * kMargin || gray.rows < kPatch + 2 * kMargin) return false;
        // Texture on an 1/8 copy (the grain averages out there): the patches' mean gradient energy.
        cv::Mat small, gx, gy, energy;
        cv::resize(gray, small, cv::Size(gray.cols / 8, gray.rows / 8), 0, 0, cv::INTER_AREA);
        cv::Sobel(small, gx, CV_32F, 1, 0);
        cv::Sobel(small, gy, CV_32F, 0, 1);
        energy = gx.mul(gx) + gy.mul(gy);
        std::vector<std::pair<double, cv::Point>> scored;
        for (int y = kMargin; y + kPatch + kMargin <= gray.rows; y += kPatch) {
            for (int x = kMargin; x + kPatch + kMargin <= gray.cols; x += kPatch) {
                const cv::Rect cell(x / 8, y / 8, kPatch / 8, kPatch / 8);
                const double e = cv::mean(energy(cell))[0];
                double still = 1.0;
                for (const auto& probe : probes) {
                    double r = 0.0;
                    correlate(ref, probe, {x, y}, &r);
                    still = std::min(still, r);
                }
                if (still > 0.3) scored.push_back({e * still, cv::Point(x, y)});
            }
        }
        std::sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (size_t i = 0; i < scored.size() && i < 24; ++i) anchors.push_back(scored[i].second);
        STACK_LOG("STACK_SHIFT_ANCHORS %d of %d cells", int(anchors.size()), int(scored.size()));
        return anchors.size() >= 4;
    }

    // The shift that puts [gray] onto the reference (reference = frame shifted by it); false when the patches disagree.
    bool measure(const cv::Mat& gray, cv::Point2d& shift) const {
        if (anchors.size() < 4 || gray.size() != ref.size()) return false;
        std::vector<cv::Point2d> found;
        for (const auto& p : anchors) {
            double r = 0.0;
            const auto d = correlate(ref, gray, p, &r);
            if (r > 0.15) found.push_back(d);
        }
        if (found.size() < 4) return false;
        std::vector<double> xs, ys;
        for (const auto& d : found) { xs.push_back(d.x); ys.push_back(d.y); }
        auto median = [](std::vector<double> v) {
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            return v[v.size() / 2];
        };
        const cv::Point2d med(median(xs), median(ys));
        cv::Point2d sum(0, 0);
        int agree = 0;
        for (const auto& d : found) {
            if (std::abs(d.x - med.x) <= 0.75 && std::abs(d.y - med.y) <= 0.75) { sum += d; ++agree; }
        }
        if (agree < 3) return false;
        // phaseCorrelate gives how far the frame's content moved from the reference: undo it.
        shift = -sum / agree;
        return true;
    }
};

// Every frame's shift onto [mid] (full-size grays); frames that can't be measured take the shift between their
// measured neighbours (linear; the nearest at the ends): a tripod's drift is smooth. [tick] false = stop (empty).
std::vector<cv::Point2d> tripodShifts(const std::vector<std::string>& paths, size_t mid, const ShiftAligner& shifter,
                                      const std::function<bool(int, int)>& tick, int* measured, int* filled) {
    const size_t count = paths.size();
    std::vector<cv::Point2d> shift(count, {0, 0});
    std::vector<bool> ok(count, false);
    ok[mid] = true;
    *measured = 0;
    *filled = 0;
    for (size_t i = 0; i < count; ++i) {
        if (i != mid) {
            cv::Mat g = cv::imread(paths[i], cv::IMREAD_GRAYSCALE);
            cv::Point2d d;
            if (!g.empty() && g.size() == shifter.ref.size() && shifter.measure(ShiftAligner::gray32(g), d)) {
                shift[i] = d;
                ok[i] = true;
                ++*measured;
            }
        }
        if (tick && !tick(int(i + 1), int(count))) return {};
    }
    for (size_t i = 0; i < count; ++i) {
        if (ok[i]) continue;
        long before = long(i) - 1, after = long(i) + 1;
        while (before >= 0 && !ok[size_t(before)]) --before;
        while (after < long(count) && !ok[size_t(after)]) ++after;
        if (before >= 0 && after < long(count)) {
            const double t = double(long(i) - before) / double(after - before);
            shift[i] = shift[size_t(before)] * (1.0 - t) + shift[size_t(after)] * t;
        } else {
            shift[i] = shift[size_t(before >= 0 ? before : after)];
        }
        ++*filled;
        STACK_LOG("STACK_SHIFT_FILLED frame=%d dx=%.2f dy=%.2f", int(i), shift[i].x, shift[i].y);
    }
    return shift;
}

std::string jstr(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out(c ? c : "");
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

}  // namespace

// paths: the frames (JPEG); mode 0 Average, 1 Lighten, 2 Clean; alignMode 0 off, 1 handheld, 2 tripod (shift only);
// progress.onProgress(done, total) false = stop. Returns "OK|<frames used> of <frames>[, <aligned> aligned]" or why not.
extern "C" JNIEXPORT jstring JNICALL Java_com_rawr_camera_burst_FrameStackNative_stack(
    JNIEnv* env, jobject, jobjectArray jpaths, jint mode, jint alignMode, jstring jout, jint quality, jobject progress) {
    std::vector<std::string> paths;
    const jsize n = env->GetArrayLength(jpaths);
    for (jsize i = 0; i < n; ++i) {
        auto s = static_cast<jstring>(env->GetObjectArrayElement(jpaths, i));
        paths.push_back(jstr(env, s));
        env->DeleteLocalRef(s);
    }
    const std::string out = jstr(env, jout);
    if (paths.size() < 2) return env->NewStringUTF("Needs at least 2 frames");
    jmethodID onProgress = nullptr;
    if (progress) {
        jclass cls = env->GetObjectClass(progress);
        onProgress = env->GetMethodID(cls, "onProgress", "(II)Z");
        env->DeleteLocalRef(cls);
    }
    const int passes = mode == 2 ? 2 : 1;
    const int total = int(paths.size()) * passes;
    int done = 0;
    auto tick = [&]() -> bool {
        ++done;
        return !onProgress || env->CallBooleanMethod(progress, onProgress, done, total) == JNI_TRUE;
    };
    try {
        // The middle frame is the reference (alignment and the size every frame must have).
        cv::Mat reference = cv::imread(paths[paths.size() / 2], cv::IMREAD_COLOR);
        if (reference.empty()) return env->NewStringUTF("Can't read the frames");
        const cv::Size size = reference.size();
        const bool align = alignMode != 0;
        const bool tripod = alignMode == 2;
        Aligner aligner;
        ShiftAligner shifter;
        bool shiftReady = false;
        if (align && !tripod) aligner.reference(reference);
        if (tripod) {
            std::vector<cv::Mat> probes;
            for (size_t i : {size_t(0), paths.size() - 1}) {
                cv::Mat g = cv::imread(paths[i], cv::IMREAD_GRAYSCALE);
                if (!g.empty() && g.size() == size) probes.push_back(ShiftAligner::gray32(g));
            }
            shiftReady = shifter.reference(ShiftAligner::gray32(reference), probes);
        }
        // Tripod: every frame measured first, gaps filled from the neighbours, then applied as the frames load.
        std::vector<cv::Point2d> tripodShift;
        if (tripod && shiftReady) {
            int measured = 0, filled = 0;
            tripodShift = tripodShifts(paths, paths.size() / 2, shifter, {}, &measured, &filled);
            STACK_LOG("STACK_SHIFTS %d of %d frames measured, %d filled", measured, int(paths.size()) - 1, filled);
        }
        int aligned = 0, skipped = 0;
        // Reads frame i (aligned when asked); empty when it can't be used.
        auto load = [&](size_t i, bool countAlign) -> cv::Mat {
            cv::Mat f = cv::imread(paths[i], cv::IMREAD_COLOR);
            if (f.empty() || f.size() != size) return {};
            if (align && i != paths.size() / 2) {
                if (tripod) {
                    // Too few still patches in the scene: the frames stay as they are (a tripod run is close).
                    if (i < tripodShift.size()) {
                        const cv::Point2d d = tripodShift[i];
                        if (std::abs(d.x) >= 0.02 || std::abs(d.y) >= 0.02) {
                            const cv::Mat m = (cv::Mat_<double>(2, 3) << 1, 0, d.x, 0, 1, d.y);
                            cv::Mat moved;
                            cv::warpAffine(f, moved, m, f.size(), cv::INTER_LANCZOS4, cv::BORDER_REPLICATE);
                            f = moved;
                        }
                        if (countAlign) {
                            ++aligned;
                            STACK_LOG("STACK_SHIFT frame=%d dx=%.2f dy=%.2f", int(i), d.x, d.y);
                        }
                    }
                } else {
                    if (!aligner.align(f)) return {};
                    if (countAlign) ++aligned;
                }
            }
            return f;
        };
        cv::Mat result;
        int used = 0;
        if (mode == 1) {
            // Lighten.
            result = cv::Mat::zeros(size, CV_8UC3);
            for (size_t i = 0; i < paths.size(); ++i) {
                cv::Mat f = load(i, true);
                if (f.empty()) ++skipped; else { cv::max(result, f, result); ++used; }
                if (!tick()) return env->NewStringUTF("Stopped");
            }
        } else {
            // Average (and Clean's first pass: the mean, and luma mean / variance per pixel).
            cv::Mat sum = cv::Mat::zeros(size, CV_32FC3);
            cv::Mat lumaSum, lumaSq;
            if (mode == 2) {
                lumaSum = cv::Mat::zeros(size, CV_32F);
                lumaSq = cv::Mat::zeros(size, CV_32F);
            }
            for (size_t i = 0; i < paths.size(); ++i) {
                cv::Mat f = load(i, true);
                if (f.empty()) {
                    ++skipped;
                } else {
                    cv::accumulate(f, sum);
                    if (mode == 2) {
                        cv::Mat gray;
                        cv::cvtColor(f, gray, cv::COLOR_BGR2GRAY);
                        cv::accumulate(gray, lumaSum);
                        cv::accumulateSquare(gray, lumaSq);
                    }
                    ++used;
                }
                if (!tick()) return env->NewStringUTF("Stopped");
            }
            if (used == 0) return env->NewStringUTF("No frame could be used");
            if (mode == 0) {
                sum.convertTo(result, CV_8UC3, 1.0 / used);
            } else {
                // Clean: per pixel, keep only the frames whose luma is within 2.5 sigma (at least 6 levels) of its mean.
                cv::Mat mean = lumaSum / used;
                cv::Mat var = lumaSq / used - mean.mul(mean);
                cv::Mat positive = cv::max(var, 0.0);
                cv::Mat sigma;
                cv::sqrt(positive, sigma);
                cv::Mat scaled = sigma * 2.5;
                cv::Mat limit = cv::max(scaled, 6.0);
                lumaSum.release();
                lumaSq.release();
                cv::Mat fallback;
                sum.convertTo(fallback, CV_8UC3, 1.0 / used);
                sum.setTo(cv::Scalar::all(0));
                cv::Mat count = cv::Mat::zeros(size, CV_32F);
                for (size_t i = 0; i < paths.size(); ++i) {
                    cv::Mat f = load(i, false);
                    if (!f.empty()) {
                        cv::Mat gray, diff, mask;
                        cv::cvtColor(f, gray, cv::COLOR_BGR2GRAY);
                        gray.convertTo(gray, CV_32F);
                        cv::absdiff(gray, mean, diff);
                        cv::compare(diff, limit, mask, cv::CMP_LE);
                        cv::accumulate(f, sum, mask);
                        cv::accumulate(cv::Mat::ones(size, CV_32F), count, mask);
                    }
                    if (!tick()) return env->NewStringUTF("Stopped");
                }
                cv::Mat counts3;
                cv::Mat channels[] = {count, count, count};
                cv::merge(channels, 3, counts3);
                cv::Mat safe = cv::max(counts3, 1.0);
                cv::Mat cleaned;
                cv::divide(sum, safe, cleaned);
                cleaned.convertTo(result, CV_8UC3);
                // A pixel no frame kept: the plain mean.
                cv::Mat none;
                cv::compare(count, 0.5, none, cv::CMP_LT);
                fallback.copyTo(result, none);
            }
        }
        if (used < 2) return env->NewStringUTF("Fewer than 2 frames could be used (they didn't line up)");
        const std::vector<int> params = x14u::jpegParams(int(quality));
        if (!cv::imwrite(out, result, params)) return env->NewStringUTF("Can't write the photo");
        std::string summary = "OK|" + std::to_string(used) + " of " + std::to_string(paths.size()) + " frames";
        if (align) summary += ", " + std::to_string(aligned) + (tripod ? " shifted" : " aligned");
        STACK_LOG("STACK mode=%d %s skipped=%d", int(mode), summary.c_str(), skipped);
        return env->NewStringUTF(summary.c_str());
    } catch (const cv::Exception& e) {
        STACK_LOG("STACK_FAIL %s", e.what());
        return env->NewStringUTF((std::string("Stack failed: ") + e.what()).c_str());
    } catch (const std::exception& e) {
        return env->NewStringUTF((std::string("Stack failed: ") + e.what()).c_str());
    }
}

// Video export (Dec 13): each frame's tripod shift onto the middle frame, measured at full size like the stack (the
// first version read half-size grays: on the user's 15:53 run a thin strip of land gave 5 usable patches and the
// drifting frames at the end failed, so nothing was steadied). A frame that still can't be measured takes the shift
// between its measured neighbours (a tripod's drift is smooth), not zero. Returns [width, height, dx0, dy0, ...] in
// full-size pixels, or an empty array when the scene has too few still patches. progress false = stop (empty).
extern "C" JNIEXPORT jfloatArray JNICALL Java_com_rawr_camera_burst_FrameStackNative_shifts(
    JNIEnv* env, jobject, jobjectArray jpaths, jobject progress) {
    std::vector<std::string> paths;
    const jsize n = env->GetArrayLength(jpaths);
    for (jsize i = 0; i < n; ++i) {
        auto s = static_cast<jstring>(env->GetObjectArrayElement(jpaths, i));
        paths.push_back(jstr(env, s));
        env->DeleteLocalRef(s);
    }
    jmethodID onProgress = nullptr;
    if (progress) {
        jclass cls = env->GetObjectClass(progress);
        onProgress = env->GetMethodID(cls, "onProgress", "(II)Z");
        env->DeleteLocalRef(cls);
    }
    auto empty = [&]() { return env->NewFloatArray(0); };
    if (paths.size() < 2) return empty();
    try {
        auto read = [&](size_t i) {
            cv::Mat g = cv::imread(paths[i], cv::IMREAD_GRAYSCALE);
            return g.empty() ? cv::Mat() : ShiftAligner::gray32(g);
        };
        const size_t mid = paths.size() / 2;
        const cv::Mat ref = read(mid);
        if (ref.empty()) return empty();
        std::vector<cv::Mat> probes;
        for (size_t i : {size_t(0), paths.size() - 1}) {
            cv::Mat g = read(i);
            if (!g.empty() && g.size() == ref.size()) probes.push_back(g);
        }
        ShiftAligner shifter;
        if (!shifter.reference(ref, probes)) {
            STACK_LOG("STACK_VIDEO_SHIFTS none: too few still patches");
            return empty();
        }
        const size_t count = paths.size();
        int measured = 0, filled = 0;
        const auto shift = tripodShifts(paths, mid, shifter, [&](int done, int total) {
            return !onProgress || env->CallBooleanMethod(progress, onProgress, done, total) == JNI_TRUE;
        }, &measured, &filled);
        if (shift.size() != count) return empty();
        std::vector<float> out = {float(ref.cols), float(ref.rows)};
        for (const auto& d : shift) {
            out.push_back(float(d.x));
            out.push_back(float(d.y));
        }
        STACK_LOG("STACK_VIDEO_SHIFTS %d of %d frames measured, %d filled", measured, int(count) - 1, filled);
        jfloatArray arr = env->NewFloatArray(jsize(out.size()));
        env->SetFloatArrayRegion(arr, 0, jsize(out.size()), out.data());
        return arr;
    } catch (const cv::Exception& e) {
        STACK_LOG("STACK_VIDEO_SHIFTS_FAIL %s", e.what());
        return empty();
    }
}

// ---- X14U HDR merge of an exposure bracket set (Dec 13) --------------------------------------------------------------
// User: no desktop HDR software, so the phone merges the set. Exposure fusion (T. Mertens, J. Kautz, F. Van Reeth,
// "Exposure Fusion", Pacific Graphics 2007): each frame's pixels weighted by contrast (|Laplacian| of luma),
// saturation (spread of R, G, B) and well-exposedness (closeness to mid grey, sigma 0.2, per channel), the weights
// normalised over the set and blended in a Laplacian pyramid. The result needs no tone mapping. Checked against
// OpenCV's MergeMertens (1, 1, 1): mean difference 0.0004. Two changes: the pyramid stops when its top level is
// ~24 px (to 1 px it left dark halos around big tonal edges: a test's shadows came out darker than any frame), and it
// streams: weights summed in a first pass, then each frame's pyramid added in a second, so a 9-frame 12 MP set
// never holds every frame (about 0.6 GB at most).
// Alignment: each frame to its neighbour (one step apart, so the measurement isn't thrown by the change of
// exposure), chained back to the reference (the frame nearest the meter). Tripod = shift only; Handheld = the
// homography above; Off = none. A frame that can't be measured keeps its neighbour's place (logged).
namespace {

cv::Mat fusionWeight(const cv::Mat& f) {  // f: CV_32FC3 in [0, 1]
    cv::Mat gray, lap, contrast;
    cv::cvtColor(f, gray, cv::COLOR_BGR2GRAY);
    cv::Laplacian(gray, lap, CV_32F);
    contrast = cv::abs(lap);
    std::vector<cv::Mat> c;
    cv::split(f, c);
    const cv::Mat mean = (c[0] + c[1] + c[2]) / 3.0;
    cv::Mat saturation = cv::Mat::zeros(f.size(), CV_32F);
    cv::Mat well = cv::Mat::ones(f.size(), CV_32F);
    for (const auto& ch : c) {
        cv::Mat d = ch - mean;
        saturation += d.mul(d);
        cv::Mat e = ch - 0.5;
        e = e.mul(e) * (-1.0 / 0.08);
        cv::exp(e, e);
        well = well.mul(e);
    }
    cv::sqrt(saturation, saturation);
    cv::Mat w = contrast.mul(saturation).mul(well);
    w += 1e-12;
    return w;
}

// Dec 13 (user: deghosting next): where something moved between the frames of a bracket set. [light]: each frame's
// light at one scale (the reference's), [valid]: 8-bit masks where a frame isn't clipped (its light can be trusted),
// [floors]: each frame's noise floor in the same light units (a darker frame's is higher). Each frame is compared
// with the reference, or where the reference is clipped with its neighbour toward the reference, in log light with
// the pair's noise floor added (so noise in the dark doesn't count as motion, but a dark object over a bright
// background does); the frame's typical difference (median: the tone curve's or exposure's small bias) is taken out
// first. Differences over [threshold] mark the frame moved there: speckles opened away, grown by a few pixels and
// feathered. Returns per frame a CV_32F mask (1 = don't use this frame here; the reference's stays empty) and the
// share of the picture marked in any frame.
std::vector<cv::Mat> ghostMasks(const std::vector<cv::Mat>& light, const std::vector<cv::Mat>& valid,
                                const std::vector<double>& floors, size_t ref, double threshold, double* percent) {
    const size_t count = light.size();
    std::vector<cv::Mat> masks(count);
    cv::Mat any = cv::Mat::zeros(light[ref].size(), CV_8U);
    const cv::Mat open = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(3, 3));
    const cv::Mat grow = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(9, 9));
    for (size_t k = 0; k < count; ++k) {
        if (k == ref || light[k].empty() || light[ref].empty()) continue;
        const size_t towards = k < ref ? k + 1 : k - 1;
        // The comparison: the reference where it isn't clipped, else the neighbour toward it.
        cv::Mat target = light[ref].clone(), targetValid = valid[ref].clone();
        double targetFloor = floors[ref];
        if (towards != ref && !light[towards].empty()) {
            const cv::Mat use = (valid[ref] == 0) & (valid[towards] != 0);
            light[towards].copyTo(target, use);
            targetValid.setTo(255, use);
            targetFloor = std::max(targetFloor, floors[towards]);
        }
        const cv::Mat both = (valid[k] != 0) & (targetValid != 0);
        if (cv::countNonZero(both) < 100) continue;
        const double e = std::max(floors[k], targetFloor);
        cv::Mat a = light[k] + e, b = target + e, la, lb;
        cv::log(a, la);
        cv::log(b, lb);
        cv::Mat diff = la - lb;
        // The frame's own bias (median over the trusted points).
        std::vector<float> samples;
        samples.reserve(size_t(cv::countNonZero(both)) / 4 + 1);
        for (int y = 0; y < diff.rows; y += 2) {
            const float* d = diff.ptr<float>(y);
            const uchar* t = both.ptr<uchar>(y);
            for (int x = 0; x < diff.cols; x += 2)
                if (t[x]) samples.push_back(d[x]);
        }
        if (samples.empty()) continue;
        std::nth_element(samples.begin(), samples.begin() + long(samples.size() / 2), samples.end());
        const double bias = samples[samples.size() / 2];
        cv::Mat away = cv::abs(diff - bias);
        cv::Mat moved = (away > threshold) & both;
        cv::morphologyEx(moved, moved, cv::MORPH_OPEN, open);
        cv::dilate(moved, moved, grow);
        any |= moved;
        cv::Mat soft;
        moved.convertTo(soft, CV_32F, 1.0 / 255.0);
        cv::GaussianBlur(soft, soft, cv::Size(0, 0), 2.0);
        soft *= 1.5;
        soft = cv::min(soft, 1.0);
        masks[k] = soft;
    }
    if (percent) *percent = 100.0 * double(cv::countNonZero(any)) / double(any.total());
    return masks;
}

}  // namespace

// paths: the set in EV order; ref: the frame nearest the meter; alignMode 0 off, 1 handheld, 2 tripod.
// progress.onProgress(done, total) false = stop. Returns "OK|<frames> frames[, <n> aligned]" or why not.
extern "C" JNIEXPORT jstring JNICALL Java_com_rawr_camera_burst_FrameStackNative_fuseHdr(
    JNIEnv* env, jobject, jobjectArray jpaths, jint jref, jint alignMode, jstring jout, jint quality, jfloat jstrength,
    jdoubleArray jevs, jstring jgain, jboolean jdeghost, jobject progress) {
    std::vector<std::string> paths;
    const jsize n = env->GetArrayLength(jpaths);
    for (jsize i = 0; i < n; ++i) {
        auto s = static_cast<jstring>(env->GetObjectArrayElement(jpaths, i));
        paths.push_back(jstr(env, s));
        env->DeleteLocalRef(s);
    }
    const std::string out = jstr(env, jout);
    if (paths.size() < 2) return env->NewStringUTF("Needs at least 2 frames");
    const size_t count = paths.size();
    const size_t ref = size_t(std::clamp(int(jref), 0, int(count) - 1));
    jmethodID onProgress = nullptr;
    if (progress) {
        jclass cls = env->GetObjectClass(progress);
        onProgress = env->GetMethodID(cls, "onProgress", "(II)Z");
        env->DeleteLocalRef(cls);
    }
    const int total = int(count) * 4;
    int done = 0;
    auto tick = [&]() -> bool {
        ++done;
        return !onProgress || env->CallBooleanMethod(progress, onProgress, done, total) == JNI_TRUE;
    };
    try {
        const cv::Mat first = cv::imread(paths[ref], cv::IMREAD_COLOR);
        if (first.empty()) return env->NewStringUTF("Can't read the frames");
        const cv::Size size = first.size();
        // 1. Each frame's transform onto the reference, chained through its neighbours.
        std::vector<cv::Mat> toRef(count);
        toRef[ref] = cv::Mat::eye(3, 3, CV_64F);
        int aligned = 0;
        auto step = [&](size_t i, size_t towards) {
            cv::Mat m = cv::Mat::eye(3, 3, CV_64F);
            if (alignMode != 0) {
                cv::Mat neighbour = cv::imread(paths[towards], cv::IMREAD_COLOR);
                cv::Mat frame = cv::imread(paths[i], cv::IMREAD_COLOR);
                bool ok = false;
                if (!neighbour.empty() && !frame.empty() && frame.size() == size && neighbour.size() == size) {
                    // Dec 13 (a 9-frame ±4 EV handheld set: frames −4..−2 EV found nothing to match): the darker of
                    // the pair is brightened to the other's level before measuring, so dark frames show their detail.
                    {
                        const double mf = cv::mean(frame)[0] + cv::mean(frame)[1] + cv::mean(frame)[2];
                        const double mn = cv::mean(neighbour)[0] + cv::mean(neighbour)[1] + cv::mean(neighbour)[2];
                        if (mf > 1.0 && mn > 1.0) {
                            if (mf < mn) frame.convertTo(frame, -1, std::min(32.0, mn / mf));
                            else if (mn < mf) neighbour.convertTo(neighbour, -1, std::min(32.0, mf / mn));
                        }
                    }
                    if (alignMode == 2) {
                        ShiftAligner shifter;
                        if (shifter.reference(ShiftAligner::gray32(neighbour), {})) {
                            cv::Point2d d;
                            if (shifter.measure(ShiftAligner::gray32(frame), d)) {
                                m.at<double>(0, 2) = d.x;
                                m.at<double>(1, 2) = d.y;
                                ok = true;
                            }
                        }
                    } else {
                        Aligner aligner;
                        aligner.reference(neighbour);
                        const cv::Mat h = aligner.transform(frame);
                        if (!h.empty()) { m = h; ok = true; }
                    }
                }
                if (ok) ++aligned;
                STACK_LOG("HDR_ALIGN frame=%d onto=%d ok=%d dx=%.2f dy=%.2f", int(i), int(towards), ok ? 1 : 0,
                          m.at<double>(0, 2), m.at<double>(1, 2));
            }
            toRef[i] = toRef[towards] * m;
        };
        for (size_t i = ref; i-- > 0;) {
            step(i, i + 1);
            if (!tick()) return env->NewStringUTF("Stopped");
        }
        for (size_t i = ref + 1; i < count; ++i) {
            step(i, i - 1);
            if (!tick()) return env->NewStringUTF("Stopped");
        }
        if (!tick()) return env->NewStringUTF("Stopped");  // the reference's own step
        // The frame onto the reference, as floats in [0, 1].
        auto load = [&](size_t i) -> cv::Mat {
            cv::Mat f = cv::imread(paths[i], cv::IMREAD_COLOR);
            if (f.empty() || f.size() != size) return {};
            if (i != ref && alignMode != 0) {
                cv::Mat moved;
                cv::warpPerspective(f, moved, toRef[i], size, cv::INTER_LANCZOS4, cv::BORDER_REPLICATE);
                f = moved;
            }
            cv::Mat out32;
            f.convertTo(out32, CV_32FC3, 1.0 / 255.0);
            return out32;
        };
        // Dec 13 (user: UltraHDR for every JPEG): the scene's light at quarter size for the gain map, from the
        // brightest frame not clipped at each point (frames' EVs from the manifest; display gamma taken as sRGB).
        const std::string gainPath = jgain ? jstr(env, jgain) : std::string();
        std::vector<double> evs;
        if (jevs && env->GetArrayLength(jevs) == jsize(count)) {
            evs.resize(count);
            env->GetDoubleArrayRegion(jevs, 0, jsize(count), evs.data());
        }
        const bool wantGain = !gainPath.empty() && !evs.empty();
        const cv::Size quarter(std::max(1, size.width / 4), std::max(1, size.height / 4));
        cv::Mat light, lightRatio;
        auto toLinear = [](const cv::Mat& gray) {  // sRGB decode of [0, 1]
            cv::Mat low = gray / 12.92, shifted = (gray + 0.055) / 1.055, high;
            cv::pow(shifted, 2.4, high);
            cv::Mat out = high.clone();
            low.copyTo(out, gray <= 0.04045);
            return out;
        };
        // Dec 13: deghosting: each aligned frame's light at quarter size (JPEG decoded as sRGB, / its exposure),
        // compared with the reference's; where a frame moved, its weight goes (the reference's stays).
        std::vector<cv::Mat> ghost(count);
        double ghostPercent = 0.0;
        if (jdeghost && !evs.empty()) {
            std::vector<cv::Mat> lights(count), valids(count);
            for (size_t i = 0; i < count; ++i) {
                const cv::Mat f = load(i);
                if (!f.empty()) {
                    cv::Mat small, gray;
                    cv::resize(f, small, quarter, 0, 0, cv::INTER_AREA);
                    cv::cvtColor(small, gray, cv::COLOR_BGR2GRAY);
                    lights[i] = toLinear(gray) / std::pow(2.0, evs[i] - evs[ref]);
                    valids[i] = gray < 0.92f;
                }
                if (!tick()) return env->NewStringUTF("Stopped");
            }
            if (!lights[ref].empty()) {
                // Noise floor: ~1 % of a frame's white (an 8-bit JPEG's dark end), in the reference's light.
                std::vector<double> floors(count);
                for (size_t i = 0; i < count; ++i) floors[i] = 0.01 / std::pow(2.0, evs[i] - evs[ref]);
                const auto masks = ghostMasks(lights, valids, floors, ref, 0.4, &ghostPercent);
                for (size_t i = 0; i < count; ++i) {
                    if (masks[i].empty()) continue;
                    cv::Mat keep = 1.0 - masks[i];
                    cv::resize(keep, ghost[i], size, 0, 0, cv::INTER_LINEAR);
                }
            }
        } else {
            done += int(count);
        }
        auto weightOf = [&](size_t i, const cv::Mat& f) {
            cv::Mat w = fusionWeight(f);
            if (!ghost[i].empty()) w = w.mul(ghost[i]) + 1e-12;
            return w;
        };
        // 2. The weights' sum.
        cv::Mat sum = cv::Mat::zeros(size, CV_32F);
        std::vector<bool> usable(count, false);
        for (size_t i = 0; i < count; ++i) {
            const cv::Mat f = load(i);
            if (!f.empty()) {
                sum += weightOf(i, f);
                usable[i] = true;
                if (wantGain) {
                    cv::Mat small, gray;
                    cv::resize(f, small, quarter, 0, 0, cv::INTER_AREA);
                    cv::cvtColor(small, gray, cv::COLOR_BGR2GRAY);
                    cv::Mat maxc;
                    {
                        std::vector<cv::Mat> ch;
                        cv::split(small, ch);
                        maxc = cv::max(cv::max(ch[0], ch[1]), ch[2]);
                    }
                    const double ratio = std::pow(2.0, evs[i] - evs[ref]);
                    cv::Mat here = toLinear(gray) / ratio;
                    if (light.empty()) {
                        light = here;
                        lightRatio = cv::Mat(quarter, CV_32F, cv::Scalar(float(ratio)));
                    } else {
                        // A brighter frame that isn't clipped here is cleaner.
                        cv::Mat take = (maxc < 0.92f) & (lightRatio < float(ratio));
                        here.copyTo(light, take);
                        lightRatio.setTo(float(ratio), take);
                    }
                }
            }
            if (!tick()) return env->NewStringUTF("Stopped");
        }
        const int used = int(std::count(usable.begin(), usable.end(), true));
        if (used < 2) return env->NewStringUTF("Fewer than 2 frames could be read");
        // 3. Each frame's Laplacian pyramid, weighted by its normalised weight's Gaussian pyramid, into the result.
        const int levels = std::max(1, int(std::floor(std::log2(std::min(size.width, size.height) / 24.0))) + 1);
        std::vector<cv::Mat> result;
        for (size_t i = 0; i < count; ++i) {
            if (usable[i]) {
                cv::Mat f = load(i);
                cv::Mat w = weightOf(i, f) / sum;
                std::vector<cv::Mat> lap;
                std::vector<cv::Mat> gw{w};
                cv::Mat cur = f;
                f.release();
                for (int l = 0; l < levels - 1; ++l) {
                    cv::Mat down, up, wDown;
                    cv::pyrDown(cur, down);
                    cv::pyrUp(down, up, cur.size());
                    lap.push_back(cur - up);
                    cur = down;
                    cv::pyrDown(gw.back(), wDown);
                    gw.push_back(wDown);
                }
                lap.push_back(cur);
                if (result.empty()) {
                    for (const auto& l : lap) result.push_back(cv::Mat::zeros(l.size(), CV_32FC3));
                }
                for (int l = 0; l < levels; ++l) {
                    cv::Mat w3;
                    cv::Mat ws[] = {gw[size_t(l)], gw[size_t(l)], gw[size_t(l)]};
                    cv::merge(ws, 3, w3);
                    result[size_t(l)] += lap[size_t(l)].mul(w3);
                }
            }
            if (!tick()) return env->NewStringUTF("Stopped");
        }
        sum.release();
        cv::Mat fused = result.back();
        for (int l = levels - 2; l >= 0; --l) {
            cv::Mat up;
            cv::pyrUp(fused, up, result[size_t(l)].size());
            fused = up + result[size_t(l)];
        }
        result.clear();
        cv::Mat out8;
        fused.convertTo(out8, CV_8UC3, 255.0);
        // Dec 13 (user: many frames looked flat, "HDR-ish"): Strength blends the fusion back toward the reference
        // frame (the one nearest the meter, never warped), which keeps the scene's own contrast.
        const double strength = std::clamp(double(jstrength), 0.0, 1.0);
        if (strength < 0.999) {
            cv::Mat refImg = cv::imread(paths[ref], cv::IMREAD_COLOR);
            if (!refImg.empty() && refImg.size() == out8.size()) cv::addWeighted(out8, strength, refImg, 1.0 - strength, 0.0, out8);
        }
        const std::vector<int> params = x14u::jpegParams(int(quality));
        if (!cv::imwrite(out, out8, params)) return env->NewStringUTF("Can't write the photo");
        // The gain map: how much brighter than the photo the scene was (>= 1), log-encoded over [1, max] in a
        // quarter-size 8-bit gray PNG. Only highlights past the photo's white gain; the rest stays at 1.
        double gainMax = 1.0;
        if (wantGain && !light.empty()) {
            cv::Mat small, gray;
            cv::resize(out8, small, quarter, 0, 0, cv::INTER_AREA);
            cv::cvtColor(small, gray, cv::COLOR_BGR2GRAY);
            gray.convertTo(gray, CV_32F, 1.0 / 255.0);
            cv::Mat sdr = toLinear(gray);
            sdr = cv::max(sdr, 1e-3);
            cv::Mat ratioMap = light / sdr;
            ratioMap = cv::max(ratioMap, 1.0);
            cv::Mat logGain;
            cv::log(ratioMap, logGain);
            cv::GaussianBlur(logGain, logGain, cv::Size(0, 0), 1.5);
            double lo = 0.0, hi = 0.0;
            cv::minMaxLoc(logGain, &lo, &hi);
            // At most the set's range above the reference (and 3 stops).
            const double span = std::min(evs[ref] - *std::min_element(evs.begin(), evs.end()), 3.0);
            const double cap = std::log(std::pow(2.0, std::max(span, 0.0)));
            hi = std::min(hi, cap);
            if (hi > std::log(1.05)) {
                cv::Mat enc;
                cv::Mat(cv::min(logGain, hi) / hi).convertTo(enc, CV_8U, 255.0);
                // Dec 13 (a user's merge failed: this OpenCV has no PNG writer): a JPEG at 100, and a gain map that
                // can't be written only means no UltraHDR, never a failed merge.
                try {
                    if (cv::imwrite(gainPath, enc, {cv::IMWRITE_JPEG_QUALITY, 100})) gainMax = std::exp(hi);
                } catch (const cv::Exception& e) {
                    STACK_LOG("HDR_GAIN_WRITE_FAIL %s", e.what());
                }
            }
        }
        std::string summary = "OK|" + std::to_string(used) + " frames";
        if (alignMode != 0) summary += ", " + std::to_string(aligned) + " of " + std::to_string(count - 1) + " aligned";
        if (jdeghost && !evs.empty()) {
            char g[48];
            std::snprintf(g, sizeof g, ", deghosted %.1f%%", ghostPercent);
            summary += g;
        }
        STACK_LOG("HDR_FUSE %s levels=%d ref=%d mode=%d strength=%.2f gainMax=%.2f", summary.c_str(), levels, int(ref),
                  int(alignMode), strength, gainMax);
        // The gain map's top ratio rides after a tab (none: 1).
        if (gainMax > 1.0) summary += "\tGAIN=" + std::to_string(gainMax);
        return env->NewStringUTF(summary.c_str());
    } catch (const cv::Exception& e) {
        STACK_LOG("HDR_FUSE_FAIL %s", e.what());
        return env->NewStringUTF((std::string("HDR merge failed: ") + e.what()).c_str());
    } catch (const std::exception& e) {
        return env->NewStringUTF((std::string("HDR merge failed: ") + e.what()).c_str());
    }
}

// Dec 13 (user: "DNG later in post"): the bracket set's DNGs merged into one linear 16-bit DNG with the whole set's
// range (convert::mergeBracketDng). Alignment as the HDR merge (each frame onto its neighbour, chained to the
// reference), measured on the frames' half-size raw green brought to the same light and clip level per pair.
// [evs]: the manifest's EV per frame, used when a DNG has no exposure in its EXIF. Returns "OK|<summary>" or an error.
extern "C" JNIEXPORT jstring JNICALL Java_com_rawr_camera_burst_FrameStackNative_mergeRawHdr(
    JNIEnv* env, jobject, jobjectArray jpaths, jdoubleArray jevs, jint jref, jint alignMode, jstring jout, jboolean jdeghost,
    jobject progress) {
    std::vector<std::string> paths;
    const jsize n = env->GetArrayLength(jpaths);
    for (jsize i = 0; i < n; ++i) {
        auto s = static_cast<jstring>(env->GetObjectArrayElement(jpaths, i));
        paths.push_back(jstr(env, s));
        env->DeleteLocalRef(s);
    }
    std::vector<double> evs(size_t(n), 0.0);
    if (jevs && env->GetArrayLength(jevs) == n) env->GetDoubleArrayRegion(jevs, 0, n, evs.data());
    const std::string out = jstr(env, jout);
    if (paths.size() < 2) return env->NewStringUTF("Needs at least 2 DNG frames");
    const size_t count = paths.size();
    const size_t ref = size_t(std::clamp(int(jref), 0, int(count) - 1));
    jmethodID onProgress = nullptr;
    if (progress) {
        jclass cls = env->GetObjectClass(progress);
        onProgress = env->GetMethodID(cls, "onProgress", "(II)Z");
        env->DeleteLocalRef(cls);
    }
    const int total = int(count) * 3 + 1;
    int done = 0;
    auto tick = [&](int steps) -> bool {
        done += steps;
        return !onProgress || env->CallBooleanMethod(progress, onProgress, std::min(done, total), total) == JNI_TRUE;
    };
    try {
        // 1. Half-size raw green and exposure of every frame.
        std::vector<rawrcam::convert::BracketGreen> greens(count);
        for (size_t i = 0; i < count; ++i) {
            std::string error;
            if (!rawrcam::convert::readBracketGreen(paths[i], &greens[i], &error))
                return env->NewStringUTF(("Can't read a DNG: " + error).c_str());
            if (greens[i].width != greens[0].width || greens[i].height != greens[0].height)
                return env->NewStringUTF("The DNGs' sizes differ");
            if (!tick(1)) return env->NewStringUTF("Stopped");
        }
        // Exposure relative to the reference: the EXIF's (shutter x ISO), else the manifest's EVs.
        bool exif = true;
        for (const auto& g : greens) exif = exif && g.exposure > 0;
        std::vector<double> ratio(count);
        for (size_t i = 0; i < count; ++i)
            ratio[i] = exif ? greens[i].exposure / greens[ref].exposure : std::pow(2.0, evs[i] - evs[ref]);
        const int gw = int(greens[0].width), gh = int(greens[0].height);
        auto view = [&](size_t i, double cap) {
            cv::Mat g(gh, gw, CV_32F, greens[i].green.data());
            cv::Mat light = g / ratio[i];
            cv::Mat clipped = cv::min(light, cap);
            clipped = cv::max(clipped / cap, 0.0);
            cv::Mat gamma;
            cv::pow(clipped, 1.0 / 2.2, gamma);
            cv::Mat u8;
            gamma.convertTo(u8, CV_8U, 255.0);
            return u8;
        };
        // 2. Each frame onto the reference through its neighbours (half-size coordinates, frame -> reference).
        std::vector<cv::Mat> toRef(count);
        toRef[ref] = cv::Mat::eye(3, 3, CV_64F);
        int aligned = 0;
        auto step = [&](size_t i, size_t towards) {
            cv::Mat m = cv::Mat::eye(3, 3, CV_64F);
            bool ok = false;
            if (alignMode != 0) {
                // Both at the light both can hold (the brighter frame's white), so they look alike.
                const double cap = 0.95 * std::min(1.0 / ratio[i], 1.0 / ratio[towards]);
                const cv::Mat a = view(towards, cap), b = view(i, cap);
                if (alignMode == 2) {
                    ShiftAligner shifter;
                    if (shifter.reference(ShiftAligner::gray32(a), {})) {
                        cv::Point2d d;
                        if (shifter.measure(ShiftAligner::gray32(b), d)) {
                            m.at<double>(0, 2) = d.x;
                            m.at<double>(1, 2) = d.y;
                            ok = true;
                        }
                    }
                } else {
                    cv::Mat abgr, bbgr;
                    cv::cvtColor(a, abgr, cv::COLOR_GRAY2BGR);
                    cv::cvtColor(b, bbgr, cv::COLOR_GRAY2BGR);
                    Aligner aligner;
                    aligner.reference(abgr);
                    const cv::Mat h = aligner.transform(bbgr);
                    if (!h.empty()) { m = h; ok = true; }
                }
                if (ok) ++aligned;
                STACK_LOG("RAW_HDR_ALIGN frame=%d onto=%d ok=%d dx=%.2f dy=%.2f (half size)", int(i), int(towards),
                          ok ? 1 : 0, m.at<double>(0, 2), m.at<double>(1, 2));
            }
            toRef[i] = toRef[towards] * m;
        };
        for (size_t i = ref; i-- > 0;) {
            step(i, i + 1);
            if (!tick(1)) return env->NewStringUTF("Stopped");
        }
        for (size_t i = ref + 1; i < count; ++i) {
            step(i, i - 1);
            if (!tick(1)) return env->NewStringUTF("Stopped");
        }
        // Dec 13: deghosting on the half-size green, in the reference's place (each frame warped onto it).
        std::vector<std::vector<float>> ghost(count);
        double ghostPercent = 0.0;
        if (jdeghost) {
            std::vector<cv::Mat> lights(count), valids(count);
            for (size_t i = 0; i < count; ++i) {
                cv::Mat g(gh, gw, CV_32F, greens[i].green.data()), placed;
                if (i == ref) placed = g.clone();
                else cv::warpPerspective(g, placed, toRef[i], cv::Size(gw, gh), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
                valids[i] = placed < 0.9f;
                lights[i] = placed / ratio[i];
            }
            // Noise floor: ~0.5 % of a frame's white on the half-size green, in the reference's light.
            std::vector<double> floors(count);
            for (size_t i = 0; i < count; ++i) floors[i] = 0.005 / ratio[i];
            const auto masks = ghostMasks(lights, valids, floors, ref, 0.3, &ghostPercent);
            for (size_t i = 0; i < count; ++i) {
                if (masks[i].empty()) continue;
                ghost[i].assign(size_t(gw) * size_t(gh), 0.f);
                for (int y = 0; y < gh; ++y) std::memcpy(ghost[i].data() + size_t(y) * size_t(gw), masks[i].ptr<float>(y), size_t(gw) * 4);
            }
        }
        greens.clear();
        // Half size -> full size: a half-size green pixel (u, v) sits at (2u + 0.5, 2v + 0.5).
        const cv::Mat a = (cv::Mat_<double>(3, 3) << 2, 0, 0.5, 0, 2, 0.5, 0, 0, 1);
        std::vector<std::array<double, 9>> refToFrame(count);
        for (size_t i = 0; i < count; ++i) {
            cv::Mat full = a * toRef[i].inv() * a.inv();
            full /= full.at<double>(2, 2);
            for (int k = 0; k < 9; ++k) refToFrame[i][size_t(k)] = full.at<double>(k / 3, k % 3);
            if (i == ref) refToFrame[i] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        }
        // 3. The merge (progress: one step per frame, the last for writing).
        bool stop = false;
        const auto merged = rawrcam::convert::mergeBracketDng(
            paths, ratio, refToFrame, ref, out,
            [&](uint32_t, uint32_t) { if (!tick(1)) stop = true; },
            [&]() { return stop; }, {}, jdeghost ? &ghost : nullptr, uint32_t(gw), uint32_t(gh));
        if (!merged.ok) return env->NewStringUTF(merged.cancelled ? "Stopped" : ("RAW merge failed: " + merged.error).c_str());
        char summary[200];
        std::snprintf(summary, sizeof summary, "OK|%d frames%s, %.1f EV more highlight room, %.2f%% still clipped",
                      int(count), alignMode != 0 ? (", " + std::to_string(aligned) + " of " + std::to_string(count - 1) + " aligned").c_str() : "",
                      merged.headroomEv, merged.clippedPercent);
        if (jdeghost) {
            const size_t len = std::strlen(summary);
            std::snprintf(summary + len, sizeof summary - len, ", deghosted %.1f%%", ghostPercent);
        }
        STACK_LOG("RAW_HDR_MERGE %s ref=%d exif=%d mode=%d", summary, int(ref), exif ? 1 : 0, int(alignMode));
        return env->NewStringUTF(summary);
    } catch (const cv::Exception& e) {
        STACK_LOG("RAW_HDR_FAIL %s", e.what());
        return env->NewStringUTF((std::string("RAW merge failed: ") + e.what()).c_str());
    } catch (const std::exception& e) {
        return env->NewStringUTF((std::string("RAW merge failed: ") + e.what()).c_str());
    }
}

// Dec 13: Settings' chroma subsampling for this library's JPEGs (0 = 4:4:4, 1 = 4:2:2, 2 = 4:2:0).
extern "C" JNIEXPORT void JNICALL Java_com_rawr_camera_burst_FrameStackNative_setJpegSampling(JNIEnv*, jobject, jint sampling) {
    x14u::jpegSampling().store(std::clamp(int(sampling), 0, 2));
}
