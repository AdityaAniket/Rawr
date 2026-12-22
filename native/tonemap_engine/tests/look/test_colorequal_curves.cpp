// Fixture test for the colour equalizer and grading curves ports against reference values from independent
// ports of darktable's colorequal.c and curve_tools.c / rgbcurve.c (fixtures: tests/look_fixtures/*.bin).
// Usage: test_colorequal_curves [fixture_dir]
// Error metric: |cpp - ref| / max(1, |ref|), i.e. absolute for outputs <= 1, relative above. Pass: <= 1e-5.
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "tonemap/look/ColorEqualizer.h"
#include "tonemap/look/GradingCurves.h"

using namespace tonemap::look;

namespace {

constexpr double kTol = 1e-5;
int gFailures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++gFailures;
    }
}

std::string fixtureDir(int argc, char** argv) {
    if (argc > 1) return argv[1];
#ifdef TONEMAP_LOOK_FIXTURES_DIR
    return TONEMAP_LOOK_FIXTURES_DIR;
#else
    std::string f = __FILE__;
    const size_t s = f.find_last_of('/');
    return (s == std::string::npos ? std::string(".") : f.substr(0, s)) + "/../look_fixtures";
#endif
}

struct Set {
    std::vector<double> params;
    uint32_t offset = 0;
    std::vector<float> expected;  // count * 3
};
struct Fixture {
    std::vector<float> inputs;  // n * 3
    std::vector<Set> sets;
    uint32_t nInputs() const { return static_cast<uint32_t>(inputs.size() / 3); }
};

bool readFixture(const std::string& path, Fixture& fx) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    bool ok = true;
    auto rd = [&](void* dst, size_t bytes) {
        if (ok && std::fread(dst, 1, bytes, fp) != bytes) ok = false;
    };
    char magic[8] = {};
    rd(magic, 8);
    ok = ok && std::memcmp(magic, "RWLKFX01", 8) == 0;
    uint32_t n = 0;
    rd(&n, 4);
    if (ok) fx.inputs.resize(size_t(n) * 3);
    rd(fx.inputs.data(), fx.inputs.size() * 4);
    uint32_t nSets = 0;
    rd(&nSets, 4);
    for (uint32_t s = 0; ok && s < nSets; ++s) {
        Set set;
        uint32_t np = 0, count = 0;
        rd(&np, 4);
        if (ok) set.params.resize(np);
        rd(set.params.data(), size_t(np) * 8);
        rd(&set.offset, 4);
        rd(&count, 4);
        if (ok) set.expected.resize(size_t(count) * 3);
        rd(set.expected.data(), set.expected.size() * 4);
        fx.sets.push_back(std::move(set));
    }
    std::fclose(fp);
    return ok;
}

double err(float a, float b) {
    if (std::isnan(a) && std::isnan(b)) return 0;
    if (std::isinf(a) || std::isinf(b)) return a == b ? 0 : INFINITY;
    return std::fabs(double(a) - double(b)) / std::fmax(1.0, std::fabs(double(b)));
}

struct Stats {
    const char* bins[4] = {"out<=1", "out<=16", "out<=256", "out>256"};
    double maxErr[4] = {};
    long count[4] = {};
    double worst = 0;
    void add(const Vec3& got, const float* ref) {
        double m = 0;
        for (int c = 0; c < 3; ++c) m = std::fmax(m, std::fabs(double(ref[c])));
        const int bin = m <= 1 ? 0 : m <= 16 ? 1 : m <= 256 ? 2 : 3;
        for (int c = 0; c < 3; ++c) {
            const double e = err(got[c], ref[c]);
            maxErr[bin] = std::fmax(maxErr[bin], e);
            worst = std::fmax(worst, e);
        }
        ++count[bin];
    }
    void print(const char* name) const {
        std::printf("%s: max err", name);
        for (int b = 0; b < 4; ++b)
            if (count[b]) std::printf("  %s %.2e (%ld px)", bins[b], maxErr[b], count[b]);
        std::printf("\n");
    }
};

template <class Prep, class ApplyFn>
void runSet(const Fixture& fx, const Set& set, const Prep& P, ApplyFn fn, Stats& st) {
    const uint32_t n = fx.nInputs();
    const size_t count = set.expected.size() / 3;
    for (size_t i = 0; i < count; ++i) {
        const size_t k = (set.offset + i) % n;
        const Vec3 in{fx.inputs[3 * k], fx.inputs[3 * k + 1], fx.inputs[3 * k + 2]};
        st.add(fn(in, P), &set.expected[3 * i]);
    }
}

CurvePoints readPoints(const std::vector<double>& p, size_t& at) {
    CurvePoints c;
    c.n = static_cast<int>(p[at++]);
    for (int i = 0; i < c.n; ++i) {
        c.p[i].x = p[at++];
        c.p[i].y = p[at++];
    }
    return c;
}

template <class Fn>
double nsPer(Fn fn, int iters) {
    const auto t0 = std::chrono::steady_clock::now();
    fn(iters);
    const auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / iters;
}

volatile float gSink = 0;

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = fixtureDir(argc, argv);
    Fixture fce, fcv;
    if (!readFixture(dir + "/colorequal.bin", fce) || !readFixture(dir + "/grading_curves.bin", fcv)) {
        std::printf("FAIL: cannot read fixtures in %s\n", dir.c_str());
        return 1;
    }

    // ---------------- colour equalizer
    Stats sce;
    colorequal::Prepared lastCe;
    for (const Set& s : fce.sets) {
        colorequal::Params p;
        for (int k = 0; k < colorequal::kNodes; ++k) {
            p.hue[k] = float(s.params[1 + k]);
            p.sat[k] = float(s.params[9 + k]);
            p.bright[k] = float(s.params[17 + k]);
        }
        p.hueShift = float(s.params[25]);
        p.smoothingHue = float(s.params[26]);
        p.whiteLevel = float(s.params[27]);
        check(colorequal::isNeutral(p) == (s.params[0] != 0), "colorequal isNeutral matches the reference");
        lastCe = colorequal::prepare(p);
        runSet(fce, s, lastCe, colorequal::apply, sce);
    }
    sce.print("colorequal");
    check(sce.worst <= kTol, "colorequal within 1e-5");
    {
        const colorequal::Params def;
        check(colorequal::isNeutral(def), "colorequal defaults are neutral");
        const auto P = colorequal::prepare(def);
        double dev = 0;
        for (uint32_t k = 0; k < fce.nInputs(); ++k) {
            const Vec3 in{fce.inputs[3 * k], fce.inputs[3 * k + 1], fce.inputs[3 * k + 2]};
            float mx = std::fmax(in[0], std::fmax(in[1], in[2]));
            if (!(mx > 1e-3f && mx <= 1 && std::fmin(in[0], std::fmin(in[1], in[2])) >= 0)) continue;
            const Vec3 o = colorequal::apply(in, P);
            for (int c = 0; c < 3; ++c) dev = std::fmax(dev, std::fabs(o[c] - in[c]) / mx);
        }
        std::printf("colorequal at defaults (skipped in practice, isNeutral): max |out-in|/max(in) %.2e "
                    "(RBF ripple + gamut soft clip, as darktable)\n",
                    dev);
    }

    // ---------------- grading curves
    Stats scv;
    curves::Prepared lastCv;
    for (const Set& s : fcv.sets) {
        curves::Params p;
        size_t at = 1;
        for (int k = 0; k < curves::kChannels; ++k) p.ch[k] = readPoints(s.params, at);
        check(curves::isNeutral(p) == (s.params[0] != 0), "curves isNeutral matches the reference");
        const auto P = curves::prepare(p);
        if (!curves::isNeutral(p)) lastCv = P;
        runSet(fcv, s, P, curves::apply, scv);
    }
    scv.print("grading curves");
    check(scv.worst <= kTol, "grading curves within 1e-5");
    {
        const curves::Params def;
        check(curves::isNeutral(def), "curves defaults are neutral");
        const auto P = curves::prepare(def);
        bool exact = true;
        for (uint32_t k = 0; k < fcv.nInputs(); ++k) {
            const Vec3 in{fcv.inputs[3 * k], fcv.inputs[3 * k + 1], fcv.inputs[3 * k + 2]};
            const Vec3 o = curves::apply(in, P);
            exact = exact && o == in;
        }
        check(exact, "curves identity at defaults");
        std::printf("grading curves at defaults: %s identity\n", exact ? "exact" : "NOT");
        // invalid curve (duplicate x): channel stays identity, no crash
        curves::Params bad;
        bad.ch[curves::R].p[0] = {1.0, 2.0};
        bad.ch[curves::R].p[1] = {1.0, 3.0};
        bad.ch[curves::R].n = 2;
        const auto Pb = curves::prepare(bad);
        const Vec3 o = curves::apply({0.3f, 0.2f, 0.1f}, Pb);
        check(o == Vec3{0.3f, 0.2f, 0.1f}, "invalid curve -> identity");
    }

    // ---------------- speed (one pixel at a time, varied inputs)
    const uint32_t n = fce.nInputs();
    auto bench = [&](auto fnApply, const auto& P) {
        return nsPer(
            [&](int iters) {
                float acc = 0;
                for (int i = 0; i < iters; ++i) {
                    const uint32_t k = uint32_t(i) % n;
                    const Vec3 o = fnApply(Vec3{fce.inputs[3 * k], fce.inputs[3 * k + 1], fce.inputs[3 * k + 2]}, P);
                    acc += o[0] + o[1] + o[2];
                }
                gSink = acc;
            },
            400000);
    };
    {  // all four grading channels active, 5 points each
        curves::Params p;
        for (int k = 0; k < curves::kChannels; ++k) {
            const double ys[5] = {-8.2, -3.6, 0.1 * k, 2.4, 6.5};
            for (int i = 0; i < 5; ++i) p.ch[k].p[i] = {-8.0 + 3.5 * i, ys[i]};
            p.ch[k].n = 5;
        }
        lastCv = curves::prepare(p);
    }
    bench(colorequal::apply, lastCe);  // warm-up
    const double tPrep = nsPer(
        [&](int iters) {
            for (int i = 0; i < iters; ++i) {
                colorequal::Params p;
                p.sat[i % 8] = 1.3f;
                gSink = colorequal::prepare(p).lutSat[7];
            }
        },
        50);
    std::printf("speed: colorequal %.0f ns/apply, grading curves (L+RGB) %.0f ns/apply; "
                "colorequal prepare %.0f us\n",
                bench(colorequal::apply, lastCe), bench(curves::apply, lastCv),
                tPrep / 1000);

    std::printf(gFailures ? "FAILED (%d)\n" : "PASS\n", gFailures);
    return gFailures ? 1 : 0;
}
