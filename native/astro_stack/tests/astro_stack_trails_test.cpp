// Star trails (Dec 17): a synthetic tripod run of N frames, combined one at a time (TrailsStack).
// Scene: a sky with stars turning around a pole above the frame (about 2 px a frame, 90% of each frame exposed, so
// small gaps between frames), a textured ground below the horizon, read and shot noise, hot pixels that leak 30% into
// a neighbour, one star bright enough to clip.
// Checks: the trails drawn without breaks, the sky background and the ground at their averaged level (not lifted or
// grainy as with a plain maximum), hot pixels and their leak gone, the clipping star white, a result in the middle of
// the run, the live preview.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <random>
#include <vector>

#include "rawr/astro_stack/Trails.h"

using namespace rawr::astro_stack;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}
constexpr std::uint32_t W = 1024, H = 768, N = 120;
constexpr float kBlack = 64, kWhite = 1023;
constexpr double kSky = 25, kHorizon = 0.68 * H, kPsf = 1.0, kExposed = 0.9;
constexpr double kPoleX = 0.72 * W, kPoleY = -0.45 * H, kOmega = 2.0 / 900.0;  // rad per frame
constexpr std::uint32_t kSmeared = 70;
constexpr std::uint32_t kSatellite = 33;

double ground(std::uint32_t x, std::uint32_t y) {
    return 70 + 35 * std::sin(x * 0.045) * std::cos(y * 0.07) + 15 * std::sin((x + y) * 0.21);
}
double colour(std::uint32_t x, std::uint32_t y) {  // RGGB star colour
    const bool r = !(y & 1) && !(x & 1), b = (y & 1) && (x & 1);
    return r ? 0.8 : (b ? 0.9 : 1.0);
}
struct Star {
    double r, a0, flux;  // radius and angle around the pole, flux per frame (DN x px^2)
};
void at(const Star& s, double t, double& x, double& y) {
    const double a = s.a0 + kOmega * t;
    x = kPoleX + s.r * std::cos(a);
    y = kPoleY + s.r * std::sin(a);
}
// The peak of a frame's streak: `flux` spread evenly along a segment of the path's length, blurred by the PSF.
double expectedPeak(const Star& s) {
    const double len = s.r * kOmega * kExposed;
    return s.flux / (std::sqrt(2 * M_PI) * kPsf * len) * std::erf(len / (2 * std::sqrt(2.0) * kPsf));
}
// Rawr 17U fork (Dec 27): a phone sagging in its stand. It tilts, so the picture's edges move more than its centre, and
// it ends far from where it began. The ground (one end of the frame, as on a phone held upright) must stay followed.
void sagging() {
    constexpr double f = 700, total = 24;  // focal length and the centre's move at the end, px
    constexpr int frames = 40, cell = 6;
    std::mt19937 rng(5);
    std::normal_distribution<double> nrm(0, 1);
    std::uniform_real_distribution<double> u(0, 1);
    constexpr int gw = int(W) / cell + 24, gh = int(H) / cell + 24;
    std::vector<double> tex(std::size_t(gw) * gh);
    for (double& t : tex) t = 40 + 160 * u(rng);
    auto scene = [&](double x, double y) {
        if (x < 0.62 * W) return 25.0;  // the sky
        const double cx = std::clamp(x / cell + 8, 0.0, gw - 2.0), cy = std::clamp(y / cell + 8, 0.0, gh - 2.0);
        const int ix = int(cx), iy = int(cy);
        const double ax = cx - ix, ay = cy - iy;
        const auto t = [&](int a, int b) { return tex[std::size_t(b) * gw + std::size_t(a)]; };
        return (1 - ay) * ((1 - ax) * t(ix, iy) + ax * t(ix + 1, iy)) + ay * ((1 - ax) * t(ix, iy + 1) + ax * t(ix + 1, iy + 1));
    };
    for (const bool tilt : {false, true}) {
        TrailsConfig cfg;
        cfg.width = W;
        cfg.height = H;
        for (float& b : cfg.black) b = kBlack;
        cfg.white = kWhite;
        cfg.focalPx = tilt ? float(f) : 0.0f;
        TrailsStack stack(cfg);
        std::vector<std::uint16_t> frame(std::size_t(W) * H);
        double worst = 0;
        std::uint32_t found = 0;
        for (int i = 0; i < frames; ++i) {
            const double move = total * (1 - std::exp(-i / 9.0));
            for (std::uint32_t y = 0; y < H; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    // Where the first frame's point now at (x, y) was: the tilt undone (two steps are enough).
                    double x0 = x, y0 = y;
                    for (int k = 0; k < 4; ++k) {
                        const double rx = x0 - 0.5 * W, ry = y0 - 0.5 * H;
                        x0 = x - move * (1 + rx * rx / (f * f));
                        y0 = y - move * rx * ry / (f * f);
                    }
                    double v = scene(x0, y0);
                    v += nrm(rng) * std::sqrt(9.0 + v * 0.3);
                    frame[std::size_t(y) * W + x] = std::uint16_t(std::lround(std::clamp(kBlack + v, 0.0, double(kWhite))));
                }
            stack.add(frame.data());
            const auto& l = stack.lastFrame();
            found += l.shiftFound ? 1 : 0;
            worst = std::max(worst, std::hypot(double(l.dx) - move, double(l.dy)));
        }
        std::printf("sagging, tilt %s: ground found in %u of %d, worst centre error %.2f px\n", tilt ? "on" : "off", found, frames, worst);
        if (tilt) {
            check(found == frames, "a sagging phone's ground is followed in every frame");
            check(worst < 1.2, "its move is followed within 1.2 px");
        }
    }
}
}  // namespace

int main() {
    sagging();
    std::mt19937 rng(17);
    std::normal_distribution<double> nrm(0, 1);
    std::uniform_real_distribution<double> u(0, 1);

    std::vector<Star> stars;
    for (int i = 0; i < 260; ++i) {
        Star s;
        s.r = 420 + 950 * u(rng);
        s.a0 = M_PI * (0.25 + 0.6 * u(rng));
        s.flux = std::exp(std::log(400.0) + (std::log(6000.0) - std::log(400.0)) * u(rng));
        stars.push_back(s);
    }
    // One star that clips.
    stars.push_back({700, M_PI * 0.5, 90000});
    std::vector<std::pair<std::uint32_t, std::uint32_t>> hot;
    for (int i = 0; i < 150; ++i) hot.push_back({8 + 2 * std::uint32_t(u(rng) * (W / 2 - 8)), 8 + std::uint32_t(u(rng) * (H - 16))});

    // Truth: the ideal light-free scene, and where any star ever shone (for picking background pixels).
    std::vector<std::uint8_t> starMask(std::size_t(W) * H, 0);
    TrailsConfig cfg;
    cfg.width = W;
    cfg.height = H;
    for (float& b : cfg.black) b = kBlack;
    cfg.white = kWhite;
    std::vector<std::string> logs;
    TrailsStack stack(cfg, [&](const std::string& l) {
        std::printf("  %s\n", l.c_str());
        logs.push_back(l);
    });
    std::vector<float> plainMax(std::size_t(W) * H, -1e9f);
    std::vector<std::uint16_t> frame(std::size_t(W) * H);
    std::vector<float> light(std::size_t(W) * H);
    double addMs = 0, addMax = 0;
    TrailsResult mid;
    float sigma1 = 0;
    for (std::uint32_t i = 0; i < N; ++i) {
        std::fill(light.begin(), light.end(), 0.0f);
        for (const Star& s : stars) {
            const double len = s.r * kOmega * kExposed;
            const int steps = std::max(2, int(std::ceil(len / 0.25)));
            for (int k = 0; k < steps; ++k) {
                double x, y;
                at(s, i + kExposed * (k + 0.5) / steps, x, y);
                if (y >= kHorizon - 1 || x < -4 || x > W + 4 || y < -4) continue;
                const double f = s.flux / steps / (2 * M_PI * kPsf * kPsf);
                for (int yy = int(y) - 3; yy <= int(y) + 4; ++yy)
                    for (int xx = int(x) - 3; xx <= int(x) + 4; ++xx) {
                        if (xx < 0 || yy < 0 || xx >= int(W) || yy >= int(kHorizon)) continue;
                        const double d2 = (xx - x) * (xx - x) + (yy - y) * (yy - y);
                        light[std::size_t(yy) * W + xx] += float(f * std::exp(-d2 / (2 * kPsf * kPsf)));
                    }
            }
        }
        for (std::uint32_t y = 0; y < H; ++y)
            for (std::uint32_t x = 0; x < W; ++x) {
                const std::size_t p = std::size_t(y) * W + x;
                double v = y >= kHorizon ? ground(x, y) : kSky + light[p] * colour(x, y);
                if (light[p] > 0.5) starMask[p] = 1;
                v += nrm(rng) * std::sqrt(9.0 + std::max(v, 0.0) * 0.3);
                frame[p] = std::uint16_t(std::lround(std::clamp(kBlack + v, 0.0, double(kWhite))));
            }
        // Dec 18: the phone moved. The last four frames 2 px down (picked up at the end: the hook), and frame 70
        // smeared 8 px sideways while exposing (a touch). Hot pixels stay on the sensor (added after).
        if (i + 4 >= N) {
            for (std::uint32_t y = H - 1; y >= 2; --y)
                std::copy(frame.begin() + std::ptrdiff_t(std::size_t(y - 2) * W), frame.begin() + std::ptrdiff_t(std::size_t(y - 1) * W),
                          frame.begin() + std::ptrdiff_t(std::size_t(y) * W));
        }
        // Dec 18: a satellite across the sky in one frame (a straight line at its own angle, 2 px wide).
        if (i == kSatellite) {
            for (int k = 0; k < 4000; ++k) {
                const double t = k / 4000.0;
                const int x = int(40 + t * (W - 80)), y = int(30 + t * (H * 0.35));
                for (int d = 0; d < 2; ++d) {
                    const std::size_t p = std::size_t(y + d) * W + std::size_t(x);
                    frame[p] = std::uint16_t(std::min(int(kWhite), int(frame[p]) + 300));
                }
            }
        }
        if (i == kSmeared) {
            std::vector<std::uint16_t> src(frame);
            for (std::uint32_t y = 0; y < H; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    double acc = 0;
                    int cnt = 0;
                    for (std::uint32_t d = 0; d <= 8 && x + d < W; d += 2) {
                        acc += src[std::size_t(y) * W + x + d];
                        ++cnt;
                    }
                    frame[std::size_t(y) * W + x] = std::uint16_t(std::lround(acc / cnt));
                }
        }
        for (const auto& [hx, hy] : hot) {
            const std::size_t p = std::size_t(hy) * W + hx;
            frame[p] = std::uint16_t(std::min<double>(kWhite, frame[p] + 250));
            frame[p + 1] = std::uint16_t(std::min<double>(kWhite, frame[p + 1] + 75));  // leak
        }
        for (std::size_t p = 0; p < frame.size(); ++p) plainMax[p] = std::max(plainMax[p], float(frame[p]));
        const double ms = stack.add(frame.data());
        addMs += ms;
        addMax = std::max(addMax, ms);
        if (i == N / 2 - 1) mid = stack.render();
    }
    sigma1 = std::sqrt(9.0f + float(kSky) * 0.3f);
    const TrailsResult r = stack.render();
    std::printf("  add %.1f ms a frame (max %.1f), noise %.2f (true %.2f), hot %u (true %zu), trail groups %u\n",
                addMs / N, addMax, double(r.noise), double(sigma1), r.hotPixels, hot.size(), r.trailGroups);

    // Pixels near hot pixels are judged on their own.
    std::vector<std::uint8_t> nearHot(std::size_t(W) * H, 0);
    for (const auto& [hx, hy] : hot)
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 3; ++dx) {
                const int x = int(hx) + dx, y = int(hy) + dy;
                if (x >= 0 && y >= 0 && x < int(W) && y < int(H)) nearHot[std::size_t(y) * W + x] = 1;
            }
    // Dilate the star mask by 3.
    std::vector<std::uint8_t> nearStar(starMask);
    for (std::uint32_t y = 0; y < H; ++y)
        for (std::uint32_t x = 0; x < W; ++x)
            if (starMask[std::size_t(y) * W + x])
                for (int dy = -3; dy <= 3; ++dy)
                    for (int dx = -3; dx <= 3; ++dx) {
                        const int xx = int(x) + dx, yy = int(y) + dy;
                        if (xx >= 0 && yy >= 0 && xx < int(W) && yy < int(H)) nearStar[std::size_t(yy) * W + xx] |= 2;
                    }

    // Sky background and ground.
    double skySum = 0, skySq = 0, maxSum = 0, groundErr = 0, groundMaxErr = 0;
    std::size_t skyN = 0, groundN = 0;
    for (std::uint32_t y = 4; y + 4 < H; ++y)
        for (std::uint32_t x = 4; x + 4 < W; ++x) {
            const std::size_t p = std::size_t(y) * W + x;
            if (nearHot[p]) continue;
            const double v = double(r.cfa[p]) - kBlack;
            if (y + 3 < kHorizon && !nearStar[p]) {
                skySum += v - kSky;
                skySq += (v - kSky) * (v - kSky);
                maxSum += plainMax[p] - kBlack - kSky;
                ++skyN;
            } else if (y > kHorizon + 3) {
                groundErr += std::fabs(v - ground(x, y));
                groundMaxErr += std::fabs(plainMax[p] - kBlack - ground(x, y));
                ++groundN;
            }
        }
    const double skyLift = skySum / skyN, skyRms = std::sqrt(skySq / skyN), maxLift = maxSum / skyN;
    std::printf("  sky: %zu px, lift %.2f DN, rms %.2f DN (one frame %.2f; plain maximum lift %.2f)\n", skyN, skyLift,
                skyRms, double(sigma1), maxLift);
    std::printf("  ground: mean error %.2f DN (plain maximum %.2f)\n", groundErr / groundN, groundMaxErr / groundN);
    check(std::fabs(skyLift) < 0.3 * sigma1, "sky background not lifted (within 0.3 sigma)");
    check(skyRms < 0.5 * sigma1, "sky background smooth (rms under half a frame's noise)");
    check(groundErr / groundN < 0.5 * sigma1, "ground at its averaged level");

    // Trails: brightest stars that don't clip, sampled along their whole path, gaps between frames included.
    std::vector<const Star*> bright;
    for (const Star& s : stars)
        if (expectedPeak(s) > 15 * sigma1 && expectedPeak(s) < 0.6 * (kWhite - kBlack)) bright.push_back(&s);
    std::size_t samples = 0, lit = 0;
    std::size_t gapSamples = 0, gapLit = 0;
    for (const Star* s : bright)
        for (double t = 0.05; t < N - 0.1; t += 0.05) {
            double x, y;
            at(*s, t, x, y);
            if (x < 4 || y < 4 || x > W - 5 || y > kHorizon - 4) continue;
            const std::size_t p = std::size_t(std::lround(y)) * W + std::size_t(std::lround(x));
            if (nearHot[p]) continue;
            // The nearest pixel's best neighbour (the sample point falls between pixel centres).
            double best = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    best = std::max(best, double(r.cfa[p + std::size_t(dy * int(W) + dx)]) - kBlack - kSky);
            ++samples;
            const bool ok = best > 0.35 * expectedPeak(*s);
            if (ok) ++lit;
            if (t - std::floor(t) > kExposed) {  // between two frames' exposures
                ++gapSamples;
                if (ok) ++gapLit;
            }
        }
    std::printf("  trails: %zu stars, %zu samples, %.2f%% lit (between frames %.2f%%)\n", bright.size(), samples,
                100.0 * lit / samples, 100.0 * gapLit / std::max<std::size_t>(gapSamples, 1));
    check(bright.size() > 20 && double(lit) / samples > 0.97, "trails continuous (97% of path samples lit)");

    // Hot pixels and their leak.
    std::size_t hotOk = 0, hotTested = 0;
    for (const auto& [hx, hy] : hot) {
        const std::size_t p = std::size_t(hy) * W + hx;
        if (nearStar[p] || nearStar[p + 1] || hy + 3 >= kHorizon) continue;
        ++hotTested;
        const double v0 = double(r.cfa[p]) - kBlack - kSky, v1 = double(r.cfa[p + 1]) - kBlack - kSky;
        if (std::fabs(v0) < 3 * sigma1 && std::fabs(v1) < 3 * sigma1) ++hotOk;
    }
    std::printf("  hot pixels in the sky: %zu of %zu gone with their leak\n", hotOk, hotTested);
    check(hotTested > 30 && hotOk >= hotTested * 95 / 100, "hot pixels and their leak removed (95%)");
    check(r.hotPixels >= hot.size() * 95 / 100 && r.hotPixels < hot.size() * 2, "hot pixels found, few false ones");

    // The clipping star: white along its path.
    {
        const Star& s = stars.back();
        std::size_t white = 0, n = 0;
        for (double t = 0.2; t < N - 0.2; t += 0.5) {
            double x, y;
            at(s, t, x, y);
            if (x < 4 || y < 4 || x > W - 5 || y > kHorizon - 4) continue;
            ++n;
            const std::size_t p = std::size_t(std::lround(y)) * W + std::size_t(std::lround(x));
            if (r.cfa[p] >= std::uint16_t(kWhite) - 1) ++white;
        }
        std::printf("  clipping star: %zu of %zu path points white\n", white, n);
        check(n > 20 && white >= n * 9 / 10, "clipping star drawn white");
    }

    // Dec 18: the moved frames put back, the smeared one left out and rebuilt.
    std::printf("  moved %u (max %.2f px), dropped %u, filled %u, ground %d\n", r.moved, double(r.maxShift), r.dropped,
                r.filled, r.ground ? 1 : 0);
    check(r.ground && r.moved >= 4 && r.maxShift > 1.5f && r.maxShift < 2.6f, "frames moved at the end put back onto the first");
    check(r.dropped == 1 && r.filled == 1, "the smeared frame left out and rebuilt");

    // Dec 18: the satellite gone: along its line (away from star paths and the ground) the result is at the sky's level.
    {
        int samples = 0, bright = 0;
        for (int k = 0; k < 4000; k += 7) {
            const double t = k / 4000.0;
            const int x = int(40 + t * (W - 80)), y = int(30 + t * (H * 0.35));
            const std::size_t p = std::size_t(y) * W + std::size_t(x);
            if (nearStar[p] || nearHot[p]) continue;
            ++samples;
            if (double(r.cfa[p]) - kBlack - kSky > 60.0) ++bright;
        }
        std::printf("  satellite line: %d of %d samples still bright\n", bright, samples);
        check(samples > 50 && bright * 50 < samples, "a satellite in one frame removed");
    }

    // Mid-run result: half the run, fewer trail groups.
    check(mid.frames == N / 2 - (kSmeared < N / 2 ? 1 : 0) && mid.trailGroups > 0 && mid.trailGroups < r.trailGroups,
          "a result in the middle of the run (shorter trails)");

    // Live preview.
    const float wb[4] = {2.0f, 1.0f, 1.0f, 1.6f};
    const TrailsPreview pv = stack.preview(512, wb);
    std::printf("  preview %ux%u in %.1f ms, gain %.1f\n", pv.width, pv.height, pv.ms, double(pv.gain));
    bool previewOk = pv.width == 512 && pv.height == 384 && pv.rgba.size() == std::size_t(512) * 384 * 4;
    if (previewOk) {
        // A bright trail's preview pixel against the sky's.
        double sky = 0, trail = 0;
        int ns = 0, nt = 0;
        for (std::uint32_t y = 0; y < pv.height * 2 / 3 - 4; ++y)
            for (std::uint32_t x = 0; x < pv.width; ++x) {
                const std::size_t p = std::size_t(2 * y) * W + 2 * x;
                const double g = pv.rgba[(std::size_t(y) * pv.width + x) * 4 + 1];
                if (starMask[p] && double(r.cfa[p]) - kBlack > 200) {
                    trail += g;
                    ++nt;
                } else if (!nearStar[p]) {
                    sky += g;
                    ++ns;
                }
            }
        std::printf("  preview: sky %.1f, trails %.1f (of 255)\n", sky / ns, nt ? trail / nt : 0.0);
        previewOk = ns > 1000 && nt > 100 && trail / nt > 3 * (sky / ns) && sky / ns > 10 && sky / ns < 90;
    }
    check(previewOk, "live preview: dark sky, bright trails");
    check(addMs / N < 400, "adding a 1 MP frame stays quick");

    // Dec 19 (user's corner steps): the camera rolls 0.04% (frame 10 on) and on frames 20-26 only the left 30% of
    // the ground can be matched (the rest changes like swaying trees), too narrow to measure roll. The roll applied
    // must follow the change and then hold steady through those frames (it used to drop to 0 there and come back:
    // 1-1.6 px at the corners). (The measured roll itself reads low on so small a turn: ~0.2 px at the ground's ends.)
    {
        constexpr double kRoll = 4e-4;
        TrailsStack rs(cfg, [](const std::string& l) { if (std::getenv("ROLL_LOG")) std::printf("  R %s\n", l.c_str()); });
        std::vector<std::uint16_t> f(std::size_t(W) * H);
        std::vector<double> turn;
        for (std::uint32_t i = 0; i < 40; ++i) {
            const double a = i >= 10 ? kRoll : 0.0, ca = std::cos(a), sa = std::sin(a);
            const bool narrow = i >= 20 && i <= 26;
            for (std::uint32_t y = 0; y < H; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    // Where this pixel saw the scene before the roll (about the frame's centre).
                    const double cx = x - W / 2.0, cy = y - H / 2.0;
                    const double sx = ca * cx + sa * cy + W / 2.0, sy = -sa * cx + ca * cy + H / 2.0;
                    double v = kSky;
                    if (sy >= kHorizon) {
                        v = 70 + 35 * std::sin(sx * 0.045) * std::cos(sy * 0.07) + 15 * std::sin((sx + sy) * 0.21);
                        if (narrow && x > 0.3 * W)
                            v = 70 + 35 * std::sin(sx * 0.045 + 1.7 * i) * std::cos(sy * 0.07 + 0.9 * i) +
                                15 * std::sin((sx + sy) * 0.21 + 2.3 * i);
                    }
                    v += nrm(rng) * 3.0;
                    f[std::size_t(y) * W + x] = std::uint16_t(std::lround(std::clamp(kBlack + v, 0.0, double(kWhite))));
                }
            rs.add(f.data());
            turn.push_back(std::fabs(double(rs.lastFrame().turn)));
        }
        double jump = 0;
        for (std::size_t i = 15; i < turn.size(); ++i) jump = std::max(jump, std::fabs(turn[i] - turn[i - 1]));
        std::printf("  roll: %.5f before the narrow frames, %.5f … %.5f on them, largest step after frame 14 %.5f\n",
                    turn[19], *std::min_element(turn.begin() + 20, turn.begin() + 27),
                    *std::max_element(turn.begin() + 20, turn.begin() + 27), jump);
        check(turn[14] > 0.4 * kRoll && jump < 3e-5, "the roll followed, then held where it can't be measured");
    }

    // Rawr 17U fork (Paulo's run, Dec 24): the ground softer from frame 7 on and staying so. Only the first two of those
    // are left out (and rebuilt); the rest of the run is used.
    {
        TrailsStack ls(cfg);
        std::vector<std::uint16_t> f(std::size_t(W) * H);
        for (std::uint32_t i = 0; i < 30; ++i) {
            const double soft = i >= 7 ? 0.6 + 0.02 * (i % 3) : 1.0;  // the fine texture's contrast
            for (std::uint32_t y = 0; y < H; ++y)
                for (std::uint32_t x = 0; x < W; ++x) {
                    double v = kSky;
                    if (y >= kHorizon)
                        v = 90 + soft * (35 * std::sin(x * 0.045) * std::cos(y * 0.07) + 25 * std::sin((x + y) * 0.21));
                    v += nrm(rng) * 3.0;
                    f[std::size_t(y) * W + x] = std::uint16_t(std::lround(std::clamp(kBlack + v, 0.0, double(kWhite))));
                }
            ls.add(f.data());
        }
        std::printf("  softer for good: used %u of 30, dropped %u\n", ls.frames(), ls.dropped());
        check(ls.dropped() == 2 && ls.frames() == 28, "a run whose ground turns softer for good goes on");
    }

    std::printf("%s\n", failures ? "FAILED" : "ALL PASSED");
    return failures ? 1 : 0;
}
