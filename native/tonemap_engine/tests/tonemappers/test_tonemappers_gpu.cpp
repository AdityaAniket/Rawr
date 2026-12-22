// GPU tone mappers (shaders/tonemappers/*.glsl via tests/tonemappers/tonemappers_test.comp) vs their C++ references
// (tonemap/tonemappers/*.h, themselves verified against darktable's own code compiled unchanged). Errors in 8-bit
// sRGB codes (display-linear Rec.2020 -> sRGB, clipped, sRGB OETF) and in display-linear value.
// Usage: tonemap_tonemappers_gpu_test tonemappers_test.spv
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "../gpu/ComputeRunner.h"
#include "tonemap/tonemappers/BaseCurve.h"
#include "tonemap/tonemappers/FilmicRgb.h"
#include "tonemap/tonemappers/ProfileCurve.h"
#include "tonemap/tonemappers/Sigmoid.h"

using namespace tonemap;
namespace sg = tonemap::tonemappers::sigmoid;
namespace fm = tonemap::tonemappers::filmic;

namespace {

std::vector<color::Vec3> testColours() {
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(0.f, 1.f), ev(-14.f, 7.f);
    std::vector<color::Vec3> px;
    for (float e = -16.f; e <= 8.f; e += 0.125f) {
        const float y = std::exp2(e);
        px.push_back({y, y, y});
    }
    const auto s2w = color::linearGamutMatrix(color::Gamut::SRgbRec709, color::Gamut::Rec2020);
    for (int i = 0; i < 20000; ++i) {  // real colours (inside sRGB), 2^-14..2^7
        const float s = std::exp2(ev(rng));
        px.push_back(color::applyMatrix(s2w, {s * u(rng), s * u(rng), s * u(rng)}));
    }
    for (int i = 0; i < 8000; ++i) {  // Rec.2020 boundary and slightly outside (negative channels)
        const float s = std::exp2(ev(rng));
        color::Vec3 c{u(rng), u(rng), u(rng)};
        c[i % 3] = (i % 2) ? 0.f : -0.1f * u(rng);
        px.push_back({c[0] * s, c[1] * s, c[2] * s});
    }
    px.push_back({0, 0, 0});
    px.push_back({1e-6f, 2e-6f, 0});
    px.push_back({1e6f, 1e5f, 1e4f});
    return px;
}

float code(const color::Vec3& rec2020, int c) {
    static const auto toSrgb = color::linearGamutMatrix(color::Gamut::Rec2020, color::Gamut::SRgbRec709);
    float v = color::applyMatrix(toSrgb, rec2020)[c];
    v = std::clamp(v, 0.f, 1.f);
    v = v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f;
    return v * 255.f;
}

struct Err {
    double codes = 0, lin = 0, p999 = 0;
    int nonFinite = 0;
    size_t worst = 0;
};
Err compare(const std::vector<color::Vec3>& px, const std::vector<color::Vec3>& gpu,
            const std::vector<color::Vec3>& cpu) {
    Err e;
    std::vector<double> all;
    all.reserve(px.size());
    for (size_t i = 0; i < px.size(); ++i) {
        const auto &g = gpu[i], &c = cpu[i];
        if (!std::isfinite(g[0]) || !std::isfinite(g[1]) || !std::isfinite(g[2])) {
            ++e.nonFinite;
            continue;
        }
        for (int k = 0; k < 3; ++k) {
            e.lin = std::max(e.lin, std::fabs(double(g[k]) - c[k]));
            const double d = std::fabs(code(g, k) - code(c, k));
            if (d > e.codes) e.worst = i;
            e.codes = std::max(e.codes, d);
        }
        all.push_back(std::max({std::fabs(code(g, 0) - code(c, 0)), std::fabs(code(g, 1) - code(c, 1)),
                                std::fabs(code(g, 2) - code(c, 2))}));
    }
    std::sort(all.begin(), all.end());
    if (!all.empty()) e.p999 = all[size_t(0.999 * double(all.size() - 1))];
    return e;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: %s tonemappers_test.spv\n", argv[0]);
        return 2;
    }
    const auto px = testColours();
    gputest::ComputeRunner gpu(gputest::readSpv(argv[1]), px.size(),
                              sizeof(tonemap::tonemappers::profilecurve::ProfileCurveGpu));
    int failures = 0;
    // maxCodes bounds every pixel; p999Codes (when > 0) bounds the 99.9th percentile instead and maxCodes the rest.
    auto check = [&](const std::string& name, const Err& e, double maxCodes, double p999Codes = 0) {
        const bool ok = (p999Codes > 0 ? e.p999 <= p999Codes : true) && e.codes <= maxCodes && e.nonFinite == 0;
        std::printf("%-32s max %.4f codes (p99.9 %.4f), %.2e linear, non-finite %d %s\n", name.c_str(), e.codes,
                    e.p999, e.lin, e.nonFinite, ok ? "ok" : "FAIL");
        if (!ok) {
            ++failures;
            const auto& w = px[e.worst];
            std::printf("  worst input %g %g %g\n", w[0], w[1], w[2]);
        }
    };

    // Sigmoid: darktable presets + random settings over darktable's ranges.
    const char* names[] = {"default", "neutral gray", "ACES 100-nit like", "Reinhard", "smooth"};
    std::vector<std::pair<std::string, sg::Params>> sets;
    for (uint32_t k = 0; k < sg::kPresetCount; ++k) sets.push_back({names[k], sg::preset(sg::Preset(k))});
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(0.f, 1.f);
    for (int t = 0; t < 12; ++t) {
        sg::Params p;
        p.contrast = 0.5f + 4.f * u(rng);
        p.skew = -1.f + 2.f * u(rng);
        p.whiteTarget = 50.f + 150.f * u(rng);
        p.blackTarget = 2.f * u(rng) * u(rng);
        p.method = t % 4 == 3 ? sg::Method::RgbRatio : sg::Method::PerChannel;
        p.huePreservation = 100.f * u(rng);
        for (int i = 0; i < 3; ++i) {
            p.inset[i] = 0.4f * u(rng);
            p.rotation[i] = -0.3f + 0.6f * u(rng);
        }
        p.purity = u(rng);
        sets.push_back({"random " + std::to_string(t), p});
    }
    for (const auto& [name, p] : sets) {
        const sg::Compiled c = sg::compile(p);
        const sg::SigmoidGpu g = sg::packGpu(c);
        const auto out = gpu.run(px, &g, sizeof g, 0);
        std::vector<color::Vec3> ref(px.size());
        for (size_t i = 0; i < px.size(); ++i) ref[i] = sg::render(c, px[i]);
        check("sigmoid " + name, compare(px, out, ref), 0.5);
    }

    // filmic rgb: defaults per output, curve types, controls, random settings
    std::vector<std::tuple<std::string, fm::Params, fm::Output>> fsets;
    fsets.push_back({"default sRGB", fm::Params{}, fm::Output::SRgb});
    fsets.push_back({"default Display P3", fm::Params{}, fm::Output::DisplayP3});
    fsets.push_back({"default Adobe RGB", fm::Params{}, fm::Output::AdobeRgb});
    for (int a = 0; a < 3; ++a)
        for (int b = 0; b < 3; ++b) {
            fm::Params p;
            p.shadows = fm::Curve(a);
            p.highlights = fm::Curve(b);
            p.latitude = 25.f;
            fsets.push_back({"curves " + std::to_string(a) + "/" + std::to_string(b), p, fm::Output::SRgb});
        }
    for (int t = 0; t < 8; ++t) {
        fm::Params p;
        p.whitePointSource = 1.f + 9.f * u(rng);
        p.blackPointSource = -2.f - 12.f * u(rng);
        p.latitude = 0.01f + 60.f * u(rng);
        p.contrast = 0.3f + 2.5f * u(rng);
        p.saturation = -100.f + 200.f * u(rng);
        p.balance = -50.f + 100.f * u(rng);
        p.blackPointTarget = 2.f * u(rng) * u(rng);
        fsets.push_back({"random " + std::to_string(t), p, fm::Output(t % 3)});
    }
    // Random settings reach darktable's extremes (white +1 EV, hardness 10): the spline then has shoulder
    // coefficients in the thousands and float rounding of its own Horner evaluation, log2 and pow (GPU vs CPU)
    // shows up as a few codes near the shoulder. darktable's result there depends on compiler flags too.
    for (const auto& [name, p, out] : fsets) {
        const fm::Compiled c = fm::compile(p, out);
        const fm::FilmicGpu g = fm::packGpu(c);
        const auto res = gpu.run(px, &g, sizeof g, 1);
        std::vector<color::Vec3> ref(px.size());
        for (size_t i = 0; i < px.size(); ++i) ref[i] = fm::render(c, px[i]);
        const bool randomSet = name.rfind("random", 0) == 0;
        check("filmic " + name, compare(px, res, ref), randomSet ? 8.0 : 0.5, randomSet ? 0.5 : 0.0);
    }
    // base curve: darktable's neutral preset in every preserve mode, a measured 20-node camera curve, a curve not
    // spanning 0..1, random monotone node sets.
    {
        namespace bc = tonemap::tonemappers::basecurve;
        std::vector<std::pair<std::string, bc::Params>> bsets;
        for (int m = 0; m <= 6; ++m) {
            bc::Params p = bc::neutral();
            p.preserve = bc::Preserve(m);
            bsets.push_back({"neutral preserve " + std::to_string(m), p});
        }
        const float d800[20][2] = {{0.000000f, 0.000000f}, {0.001773f, 0.001936f}, {0.009671f, 0.009693f},
            {0.016754f, 0.020617f}, {0.024884f, 0.037309f}, {0.048174f, 0.107768f}, {0.056932f, 0.139532f},
            {0.085504f, 0.233303f}, {0.130378f, 0.349747f}, {0.155476f, 0.405445f}, {0.175245f, 0.445918f},
            {0.217657f, 0.516873f}, {0.308475f, 0.668608f}, {0.375381f, 0.754058f}, {0.459858f, 0.839909f},
            {0.509567f, 0.881543f}, {0.654394f, 0.960877f}, {0.783380f, 0.999161f}, {0.859310f, 1.000000f},
            {1.000000f, 1.000000f}};
        bc::Params p20;
        p20.count = 20;
        for (int k = 0; k < 20; ++k) p20.nodes[k] = {d800[k][0], d800[k][1]};
        bsets.push_back({"20 nodes", p20});
        bc::Params ps;
        ps.count = 3;
        ps.nodes[0] = {0.1f, 0.05f};
        ps.nodes[1] = {0.3f, 0.5f};
        ps.nodes[2] = {0.6f, 0.8f};
        ps.preserve = bc::Preserve::Max;
        bsets.push_back({"short range", ps});
        for (int t = 0; t < 10; ++t) {
            bc::Params p;
            p.count = 2 + t * 2 % 19;
            float xs[20], ys[20];
            for (int k = 0; k < p.count; ++k) {
                xs[k] = u(rng);
                ys[k] = u(rng);
            }
            std::sort(xs, xs + p.count);
            std::sort(ys, ys + p.count);
            for (int k = 0; k < p.count; ++k) p.nodes[k] = {xs[k], ys[k]};
            p.preserve = bc::Preserve(t % 7);
            if (bc::valid(p)) bsets.push_back({"random " + std::to_string(t), p});
        }
        for (const auto& [name, p] : bsets) {
            const bc::Compiled c = bc::compile(p);
            const bc::BaseCurveGpu g = bc::packGpu(c);
            const auto res = gpu.run(px, &g, sizeof g, 2);
            std::vector<color::Vec3> ref(px.size());
            for (size_t i = 0; i < px.size(); ++i) ref[i] = bc::render(c, px[i]);
            check("basecurve " + name, compare(px, res, ref), 0.5);
        }
    }
    // Profile curve (DNG SDK): ACR3 default, exposure / shadows, DCP-style tone curves.
    {
        namespace pcv = tonemap::tonemappers::profilecurve;
        std::vector<std::pair<std::string, pcv::Params>> psets;
        psets.push_back({"ACR3 default", pcv::Params{}});
        pcv::Params p;
        p.exposure = 1.3f;
        psets.push_back({"ACR3 +1.3 EV", p});
        p.exposure = -1.7f;
        p.shadows = 20.f;
        psets.push_back({"ACR3 -1.7 EV shadows 20", p});
        p = pcv::Params{};
        p.toneCurve = {0, 0, 0.1f, 0.06f, 0.25f, 0.22f, 0.5f, 0.6f, 0.75f, 0.86f, 1, 1};
        psets.push_back({"profile S curve", p});
        p.shadows = 0.f;
        p.exposure = 0.6f;
        p.toneCurve = {0, 0.02f, 0.4f, 0.55f, 1, 0.97f};
        psets.push_back({"profile 3 points", p});
        auto g = std::make_unique<pcv::ProfileCurveGpu>();
        for (const auto& [name, pp] : psets) {
            const pcv::Compiled c = pcv::compile(pp);
            pcv::packGpu(c, *g);
            const auto res = gpu.run(px, g.get(), sizeof *g, 3);
            std::vector<color::Vec3> ref(px.size());
            for (size_t i = 0; i < px.size(); ++i) ref[i] = pcv::render(c, px[i]);
            check("profilecurve " + name, compare(px, res, ref), 0.5);
        }
    }
    std::printf(failures ? "TONEMAPPERS_GPU_FAIL\n" : "TONEMAPPERS_GPU_PASS\n");
    return failures ? 1 : 0;
}
