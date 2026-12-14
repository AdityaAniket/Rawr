// Synthetic tripod run: a star field turning about a point off the frame, a fixed textured ground in the lower part,
// read noise and a set of hot pixels. Checks alignment, hot-pixel removal, the sky/ground split and the noise.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "rawr/astro_stack/AstroStack.h"

using namespace rawr::astro_stack;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

constexpr std::uint32_t W = 1024, H = 768, N = 8;
constexpr float kBlack = 64, kWhite = 1023, kNoise = 4.0f, kSky = 40.0f;
constexpr double kRotDegPerFrame = 0.08;
constexpr double kCx = 300, kCy = -2000;  // celestial pole far above the frame
constexpr std::uint32_t kGroundY = 560;   // ground below this row (CFA)

struct StarT {
    double x, y, amp;
};

// A lit block on the ground (the Dec 6 candle shelf): bright, with 1 px specks 15% above it and a clipped band. Its
// detail must come through untouched (no hot-pixel concealment on lit texture: it left green / red dots).
constexpr std::uint32_t kLitX0 = 600, kLitX1 = 900, kLitY0 = 640, kLitY1 = 720;
bool litSpeck(std::uint32_t x, std::uint32_t y) { return (x * 7 + y * 13) % 29 == 0; }
double groundTexture(double x, double y) {
    const auto xi = std::uint32_t(x), yi = std::uint32_t(y);
    if (xi >= kLitX0 && xi < kLitX1 && yi >= kLitY0 && yi < kLitY1) {
        if (yi < kLitY0 + 12) return 990.0;  // clipped band (white 1023 - black 64)
        return 500.0 + (litSpeck(xi, yi) ? 75.0 : 0.0);
    }
    return 60.0 + 25.0 * std::sin(x * 0.21) * std::cos(y * 0.17) + 15.0 * ((int(x / 9) + int(y / 7)) % 2);
}

// Pixel value (above black) of frame i at CFA (x, y): stars rotated by i * rot about the pole, ground fixed.
std::vector<std::uint16_t> makeFrame(std::uint32_t i, const std::vector<StarT>& stars,
                                     const std::vector<std::pair<std::uint32_t, float>>& hot, std::mt19937& rng) {
    std::normal_distribution<float> nd(0.0f, kNoise);
    std::vector<float> img(std::size_t(W) * H, kSky);
    const double th = (double(i) - double(N / 2)) * kRotDegPerFrame * 3.14159265358979323846 / 180.0;
    const double c = std::cos(th), s = std::sin(th);
    for (const auto& st : stars) {
        const double x = kCx + c * (st.x - kCx) - s * (st.y - kCy);
        const double y = kCy + s * (st.x - kCx) + c * (st.y - kCy);
        for (int dy = -4; dy <= 4; ++dy)
            for (int dx = -4; dx <= 4; ++dx) {
                const int xx = int(std::floor(x)) + dx, yy = int(std::floor(y)) + dy;
                if (xx < 0 || yy < 0 || xx >= int(W) || yy >= int(H)) continue;
                const double r2 = (xx - x) * (xx - x) + (yy - y) * (yy - y);
                img[std::size_t(yy) * W + std::size_t(xx)] += float(st.amp * std::exp(-r2 / (2 * 1.4 * 1.4)));
            }
    }
    for (std::uint32_t y = kGroundY; y < H; ++y)
        for (std::uint32_t x = 0; x < W; ++x) img[std::size_t(y) * W + x] = float(groundTexture(x, y));
    for (const auto& [p, a] : hot) img[p] += a;
    std::vector<std::uint16_t> out(img.size());
    for (std::size_t p = 0; p < img.size(); ++p)
        out[p] = std::uint16_t(std::clamp<long>(std::lround(img[p] + kBlack + nd(rng)), 0, 1023));
    return out;
}
}  // namespace

int main() {
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> ux(10, W - 10), uy(10, kGroundY - 40), ua(40, 400);
    std::vector<StarT> stars(260);
    for (auto& s : stars) s = {ux(rng), uy(rng), ua(rng)};
    std::uniform_int_distribution<std::uint32_t> up(0, W * H - 1);
    std::vector<std::pair<std::uint32_t, float>> hot(400);
    for (auto& h : hot) h = {up(rng), float(60 + up(rng) % 300)};
    // X14U-style hot pixels that leak ~30% into one adjacent pixel (Dec 6 candle test).
    std::vector<std::pair<std::uint32_t, float>> leaks;
    for (int i = 0; i < 100; ++i) {
        const std::uint32_t p = W + 1 + up(rng) % (W * (H - 2) - 2);
        const float a = float(150 + up(rng) % 300);
        hot.push_back({p, a});
        leaks.push_back({p + 1, 0.3f * a});
    }
    hot.insert(hot.end(), leaks.begin(), leaks.end());
    std::vector<std::vector<std::uint16_t>> frames;
    for (std::uint32_t i = 0; i < N; ++i) frames.push_back(makeFrame(i, stars, hot, rng));

    Config cfg;
    cfg.width = W;
    cfg.height = H;
    for (auto& b : cfg.black) b = kBlack;
    cfg.white = kWhite;
    cfg.outputScale = 1.0f;
    cfg.reference = N / 2;
    if (std::getenv("ASTRO_MASK")) cfg.forceMask = std::atoi(std::getenv("ASTRO_MASK"));
    if (std::getenv("ASTRO_K")) cfg.clipSigma = float(std::atof(std::getenv("ASTRO_K")));
    std::uint64_t rowsRead = 0;
    auto res = stack(cfg, N, [&](std::uint32_t i, std::uint32_t y0, std::uint32_t rows, std::uint16_t* dst) {
        rowsRead += rows;
        std::copy(frames[i].begin() + std::ptrdiff_t(y0) * W, frames[i].begin() + std::ptrdiff_t(y0 + rows) * W, dst);
    }, [](const std::string& s) { std::printf("  %s\n", s.c_str()); });

    // Alignment: every frame, the right rotation.
    bool allAligned = true, rotOk = true;
    for (std::uint32_t i = 0; i < N; ++i) {
        allAligned &= res.frames[i].aligned;
        const double expect = -(double(i) - double(N / 2)) * kRotDegPerFrame;  // frame -> reference undoes the turn
        if (i != N / 2 && std::fabs(res.frames[i].rotationDeg - expect) > 0.01) rotOk = false;
    }
    check(allAligned, "all frames aligned");
    check(rotOk, "rotation within 0.01 deg");
    std::printf("  rows read %.1f x the frames\n", double(rowsRead) / double(N * H));
    check(rowsRead < 6ull * N * H, "frames read in strips, under 6 x");

    // Hot pixels found (those not under a star or the ground edge), and gone from the output.
    std::uint32_t remaining = 0;
    for (const auto& [p, a] : hot) {
        const float v = float(res.cfa[p]) - kBlack;
        const std::uint32_t y = p / W;
        const float truth = y >= kGroundY ? float(groundTexture(p % W, y)) : kSky;
        if (v - truth > 0.5f * a && v - truth > 20) ++remaining;
    }
    std::printf("  hot found=%u remaining-in-output=%u of %zu\n", res.hotPixels, remaining, hot.size());
    check(res.hotPixels >= 540, "hot pixels found, leaks included (>= 90% of 600)");
    check(remaining <= 12, "hot pixels and their leaks gone from the output");

    // Ground: matches the fixed texture (sharp, no rotation smear).
    double gErr = 0;
    std::uint32_t gN = 0;
    for (std::uint32_t y = kGroundY + 20; y < H - 4; ++y)
        for (std::uint32_t x = 4; x < W - 4; ++x) {
            if (x + 4 >= kLitX0 && x < kLitX1 + 4 && y + 4 >= kLitY0 && y < kLitY1 + 4) continue;  // checked below
            gErr += std::fabs(double(res.cfa[std::size_t(y) * W + x]) - kBlack - groundTexture(x, y));
            ++gN;
        }
    gErr /= gN;
    for (std::uint32_t y0 = kGroundY; y0 < H; y0 += 40) {
        double e = 0;
        std::uint32_t n = 0;
        for (std::uint32_t y = y0; y < std::min(H - 4, y0 + 40); ++y)
            for (std::uint32_t x = 4; x < W - 4; ++x) {
                e += std::fabs(double(res.cfa[std::size_t(y) * W + x]) - kBlack - groundTexture(x, y));
                ++n;
            }
        std::printf("  ground rows %u..%u error %.2f\n", y0, y0 + 40, n ? e / n : 0.0);
    }
    std::printf("  ground mean abs error %.2f (one frame's noise %.1f)\n", gErr, double(kNoise));
    check(gErr < 0.4 * kNoise, "ground sharp, near the stacked noise");

    // Lit block: specks kept, no concealment dots (error at the stacked noise, specks at their height).
    {
        double err = 0, speck = 0;
        std::uint32_t n = 0, sn = 0;
        for (std::uint32_t y = kLitY0 + 16; y < kLitY1 - 2; ++y)
            for (std::uint32_t x = kLitX0 + 2; x < kLitX1 - 2; ++x) {
                const double v = double(res.cfa[std::size_t(y) * W + x]) - kBlack;
                if (litSpeck(x, y)) {
                    speck += v - 500.0;
                    ++sn;
                } else {
                    err += std::fabs(v - 500.0);
                    ++n;
                }
            }
        std::printf("  lit block: mean abs error %.2f, specks %.1f of 75\n", err / n, speck / sn);
        check(speck / sn > 60.0, "lit specks kept (not taken for hot pixels)");
    }
    // Sky: stars at the reference positions keep their peak (aligned, not smeared or clipped away).
    double ratio = 0;
    std::uint32_t sn = 0;
    for (const auto& st : stars) {
        if (st.y > kGroundY - 60 || st.amp < 150) continue;
        const int x = int(std::lround(st.x)), y = int(std::lround(st.y));
        float peak = 0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                peak = std::max(peak, float(res.cfa[std::size_t(y + dy) * W + std::size_t(x + dx)]) - kBlack - kSky);
        // expected peak of a sigma 1.4 Gaussian sampled near its centre: >= ~0.6 amp
        ratio += peak / st.amp;
        ++sn;
    }
    ratio /= sn;
    std::printf("  star peak / amplitude %.2f over %u stars\n", ratio, sn);
    check(ratio > 0.55, "stars kept as points");

    // Sky noise lower than one frame.
    std::vector<float> d;
    for (std::uint32_t y = 40; y < 300; y += 3)
        for (std::uint32_t x = 40; x + 2 < W - 40; x += 3)
            d.push_back(float(res.cfa[std::size_t(y) * W + x + 2]) - float(res.cfa[std::size_t(y) * W + x]));
    std::sort(d.begin(), d.end());
    const float mad = d[d.size() / 2] < 0 ? -d[d.size() / 2] : d[d.size() / 2];
    (void)mad;
    std::vector<float> a;
    for (float v : d) a.push_back(std::fabs(v));
    std::nth_element(a.begin(), a.begin() + std::ptrdiff_t(a.size() / 2), a.end());
    const float skyNoise = 1.4826f * a[a.size() / 2] / std::sqrt(2.0f);
    std::printf("  sky noise %.2f vs one frame %.1f (sqrt(N) would give %.2f)\n", double(skyNoise), double(kNoise),
                double(kNoise / std::sqrt(float(N))));
    check(skyNoise < 0.6f * kNoise, "sky noise reduced");
    check(res.skyFraction > 0.70f && res.skyFraction < 0.78f, "sky fraction near the true 73%");

    std::printf("%s (%d failures), %.0f ms\n", failures ? "FAILED" : "OK", failures, res.totalMs);
    return failures ? 1 : 0;
}
