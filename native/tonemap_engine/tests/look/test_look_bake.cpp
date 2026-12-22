// Look bake: neutral identities, look-table and folded render-table accuracy against per-pixel evaluation,
// and bake time.
// Usage: tonemap_look_bake_test [rawr_ntrl.cube]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "tonemap/look/LookBake.h"
#include "tonemap/look/LookPixelStage.h"
#include "tonemap/lut/Lut3D.h"

#ifndef TONEMAP_NTRL_CUBE
#define TONEMAP_NTRL_CUBE "../../app/src/main/cpp/tonemap/luts/rawr_ntrl.cube"
#endif

using namespace tonemap;
using namespace tonemap::look;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

// Exact per-pixel path the look table approximates (same order as LookBake.cpp).
struct Direct {
    bool gl, cb, cv, ce;
    gamutlimit::Prepared glP;
    colorbalance::Prepared cbP{};
    curves::Prepared cvP{};
    colorequal::Prepared ceP{};
    color::Mat3 toWork = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::Rec2020);
    color::Mat3 toDwg = color::linearGamutMatrix(color::Gamut::Rec2020, color::Gamut::DaVinciWideGamut);
    explicit Direct(const LookParams& l)
        : gl(!gamutlimit::isNeutral(l.limit)), cb(!colorbalance::isNeutral(l.colorBalance)),
          cv(!curves::isNeutral(l.curves)), ce(!colorequal::isNeutral(l.colorEqualizer)),
          glP(gamutlimit::prepare(l.limit)) {
        if (cb) cbP = colorbalance::prepare(l.colorBalance);
        if (cv) cvP = curves::prepare(l.curves);
        if (ce) ceP = colorequal::prepare(l.colorEqualizer);
    }
    color::Vec3 look(color::Vec3 di) const {
        color::Vec3 lin = color::applyMatrix(toWork, color::decodeTransfer(di, color::TransferFunction::DaVinciIntermediate));
        if (gl) lin = gamutlimit::apply(lin, glP);
        if (ce) lin = colorequal::apply(lin, ceP);  // per-pixel stage (darktable order), for the study only
        if (cb) lin = colorbalance::apply(lin, cbP);
        if (cv) lin = curves::apply(lin, cvP);
        if (gl) lin = gamutlimit::apply(lin, glP);
        lin = color::applyMatrix(toDwg, lin);
        for (float& v : lin) v = std::max(v, 0.f);
        auto e = color::encodeTransfer(lin, color::TransferFunction::DaVinciIntermediate);
        for (float& v : e) v = std::clamp(v, 0.f, 1.f);
        return e;
    }
};

LookParams busyLook() {
    LookParams l;
    l.colorBalance.vibrance = 0.2;
    l.colorBalance.contrast = 0.15;
    l.colorBalance.saturation_global = 0.2;
    l.colorBalance.shadows_C = 0.15;
    l.colorBalance.shadows_H = 220;
    l.colorBalance.highlights_C = 0.1;
    l.colorBalance.highlights_H = 60;
    l.curves.ch[curves::L].n = 4;
    l.curves.ch[curves::L].p[0] = {-8, -8};
    l.curves.ch[curves::L].p[1] = {-2, -2.4};
    l.curves.ch[curves::L].p[2] = {1.5, 1.9};
    l.curves.ch[curves::L].p[3] = {6, 6};
    return l;
}

// Real colours: inside linear sRGB, chroma up to 80 %, 1/64 .. 16 x mid grey. Error in 8-bit codes of the
// final (NTRL) output: look table + NTRL vs exact tools + NTRL.
struct Err {
    double p99 = 0, max = 0;
};
Err realColourError(const LookParams& look, const lut::Lut3D& base, const lut::Lut3D& table, int samples = 20000) {
    const Direct direct(look);
    const auto srgbToDwg = color::linearGamutMatrix(color::Gamut::SRgbRec709, color::Gamut::DaVinciWideGamut);
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> u(0.f, 1.f);
    std::vector<double> e;
    e.reserve(static_cast<size_t>(samples));
    for (int i = 0; i < samples; ++i) {
        const float lum = 0.18f * std::exp2(-6.f + 10.f * u(rng));
        const color::Vec3 srgb{lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng))};
        const auto di = color::encodeTransfer(color::applyMatrix(srgbToDwg, srgb), color::TransferFunction::DaVinciIntermediate);
        const auto a = base.sampleTetrahedral(direct.look(di)), b = base.sampleTetrahedral(table.sampleTetrahedral(di));
        double d = 0;
        for (int c = 0; c < 3; ++c) d = std::max(d, std::fabs(double(a[c]) - double(b[c])) * 255.0);
        e.push_back(d);
    }
    std::sort(e.begin(), e.end());
    return {e[static_cast<size_t>(0.99 * (e.size() - 1))], e.back()};
}

// Look engine chain [look table, NTRL] vs the exact per-pixel chain (tools, NTRL), in 8-bit codes of the clamped
// output.
// edge: also Rec.2020-edge colours (chroma to 100 % of Rec.2020), not only real sRGB ones.
Err chainError(const LookParams& look, const lut::Lut3D& base, const lut::LutChain& chain,
              bool edge, int samples = 20000) {
    const Direct direct(look);
    const bool stage = needsPixelStage(look);
    const auto toDwg = color::linearGamutMatrix(edge ? color::Gamut::Rec2020 : color::Gamut::SRgbRec709,
                                                color::Gamut::DaVinciWideGamut);
    std::mt19937 rng(edge ? 13 : 11);
    std::uniform_real_distribution<float> u(0.f, 1.f);
    std::vector<double> e;
    for (int i = 0; i < samples; ++i) {
        const float lum = 0.18f * std::exp2(-6.f + 10.f * u(rng));
        const float lo = edge ? 0.f : 0.2f;
        const color::Vec3 rgb{lum * (lo + (1 - lo) * u(rng)), lum * (lo + (1 - lo) * u(rng)), lum * (lo + (1 - lo) * u(rng))};
        const auto di = color::encodeTransfer(color::applyMatrix(toDwg, rgb), color::TransferFunction::DaVinciIntermediate);
        auto a = base.sampleTetrahedral(direct.look(di));
        // The engine: with a per-pixel equalizer the shader runs the stage; the tables do the rest.
        const color::Vec3 in = stage ? pixelStageDi(look, di) : di;
        auto b = chain.stages[1].sampleTetrahedral(chain.stages[0].sampleTetrahedral(in));
        for (int c = 0; c < 3; ++c) {  // the look engine always clamps (tonemap.comp)
            a[c] = std::clamp(a[c], 0.f, 1.f);
            b[c] = std::clamp(b[c], 0.f, 1.f);
        }
        double d = 0;
        for (int c = 0; c < 3; ++c) d = std::max(d, std::fabs(double(a[c]) - double(b[c])) * 255.0);
        e.push_back(d);
    }
    std::sort(e.begin(), e.end());
    return {e[static_cast<size_t>(0.99 * (e.size() - 1))], e.back()};
}

double ms(std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

}  // namespace

int main(int argc, char** argv) {
    const lut::Lut3D base = lut::parseCubeFile(argc > 1 ? argv[1] : TONEMAP_NTRL_CUBE, 65);
    std::printf("base table %u^3\n", base.size);
    lut::LutChain chain;
    chain.placement = lut::LutPlacement::RenderTransform;
    chain.inputSpace = {color::Gamut::DaVinciWideGamut, color::TransferFunction::DaVinciIntermediate};
    chain.outputSpace = {color::Gamut::SRgbRec709, color::TransferFunction::SRgb};
    chain.afterAction = lut::LutAfterAction::UseDirectly;
    chain.stages.push_back(base);

    // 1. Neutral look (colour limit off): the look table is the identity lattice and the chain
    //    is [identity, NTRL], which renders NTRL exactly (tetrahedral interpolation reproduces a linear function).
    LookParams off;
    off.limit.on = false;
    check(isNeutral(off), "limit-off look is neutral");
    check(isNeutral(LookParams{}), "default look (colour limit off) is neutral");
    LookParams limitOnLook;
    limitOnLook.limit.on = true;
    check(!isNeutral(limitOnLook), "limit-on look is not neutral");
    {
        const auto c = bakeLookChain(off, chain);
        check(c.stages.size() == 2 && c.stages[0].size == kLookEngineTableSize && c.stages[1].values == base.values,
              "chain = [look 65^3, NTRL]");
        std::mt19937 rng(3);
        std::uniform_real_distribution<float> u(0.f, 1.f);
        double d = 0;
        for (int i = 0; i < 20000; ++i) {
            const color::Vec3 x{u(rng), u(rng), u(rng)};
            const auto y = c.stages[0].sampleTetrahedral(x);
            for (int k = 0; k < 3; ++k) d = std::max(d, std::fabs(double(y[k]) - double(x[k])));
        }
        std::printf("neutral look table vs identity: max %.3g\n", d);
        check(d < 1e-6, "neutral look table is the identity");
    }

    // 2. Default look (colour limit on): greys untouched.
    {
        const auto t = bakeLook(limitOnLook, 33);
        double grey = 0;
        for (uint32_t k = 0; k < 33; ++k) {
            const auto& v = t.values[(size_t(k) * 33 + k) * 33 + k];
            for (int c = 0; c < 3; ++c) grey = std::max(grey, std::fabs(double(v[c]) - k / 32.0));
        }
        std::printf("default look: grey nodes max shift %.3g DI\n", grey);
        check(grey < 1e-5, "colour limit leaves greys");
    }

    // 3. Look table accuracy on real colours, per control and combined.
    const LookParams busy = busyLook();
    std::vector<std::pair<const char*, LookParams>> looks;
    looks.push_back({"default (limit)", limitOnLook});
    { LookParams x; x.colorBalance.saturation_global = 0.2; looks.push_back({"cb saturation", x}); }
    { LookParams x; x.colorBalance.vibrance = 0.2; looks.push_back({"cb vibrance", x}); }
    { LookParams x; x.colorBalance.shadows_C = 0.15; x.colorBalance.shadows_H = 220; looks.push_back({"cb shadows lift", x}); }
    { LookParams x; x.curves = busy.curves; looks.push_back({"curves L", x}); }
    { LookParams x; x.colorBalance.contrast = 0.15; looks.push_back({"cb contrast", x}); }
    { LookParams x; x.colorBalance.highlights_C = 0.1; x.colorBalance.highlights_H = 60; looks.push_back({"cb highl gain", x}); }
    { LookParams x = busy; x.curves = LookParams{}.curves; looks.push_back({"busy cb only", x}); }
    { LookParams x = busy; x.colorBalance.contrast = 0; looks.push_back({"busy no contrast", x}); }
    { LookParams x = busy; x.colorBalance.saturation_global = 0; x.colorBalance.vibrance = 0; looks.push_back({"busy no sat/vib", x}); }
    looks.push_back({"busy", busy});
    for (const auto& [name, look] : looks)
        for (uint32_t n : {33u, 65u}) {
            const Err e = realColourError(look, base, bakeLook(look, n, 4));
            std::printf("  %-16s %u^3: real colours p99 %.2f  max %.2f codes\n", name, n, e.p99, e.max);
            // Single controls stay < 2 codes at 33^3; stacked chroma boosts (saturation + vibrance + wheels)
            // reach colour balance's gamut handling and need 65^3.
            const bool stacked = std::string(name).rfind("busy", 0) == 0;
            if (n == 65 || !stacked) check(e.p99 < 2.0, "look table p99 < 2 codes");
        }

    // 3b. Colour equalizer on. Per pixel (stage: limit A + equalizer, then a table without limit A) it gives the exact
    //     chain up to the table's interpolation. Baked into the table it is only as good as the grid: the sweep shows
    //     what each size costs (through RAWR NTRL, the steepest table).
    {
        LookParams x = busy;
        x.colorEqualizer.sat[colorequal::Blue] = 1.3f;
        x.colorEqualizer.hue[colorequal::Green] = -20.f;
        LookParams pix = x;
        pix.equalizerPerPixel = true;
        check(needsPixelStage(pix) && !needsPixelStage(x) && !needsPixelStage(busy), "pixel stage only with a per-pixel equalizer");
        LookParams eqBaked, eqPix;
        eqBaked.colorEqualizer.sat[colorequal::Blue] = 1.3f;
        eqPix = eqBaked;
        eqPix.equalizerPerPixel = true;
        check(!tableSkippable(eqBaked, lut::LutChain{}) && tableSkippable(eqPix, lut::LutChain{}),
              "a baked equalizer needs the table, a per-pixel one does not");
        const auto srgbToDwg = color::linearGamutMatrix(color::Gamut::SRgbRec709, color::Gamut::DaVinciWideGamut);
        for (int mode = 0; mode < 2; ++mode) {
            const LookParams& look = mode == 0 ? pix : x;
            for (uint32_t N : mode == 0 ? std::vector<uint32_t>{65u} : std::vector<uint32_t>{65u, 97u, 129u}) {
                const auto t = bakeLook(look, N, 4);
                const Direct direct(x);
                std::mt19937 rng(11);
                std::uniform_real_distribution<float> u(0.f, 1.f);
                std::vector<double> e;
                for (int i = 0; i < 20000; ++i) {
                    const float lum = 0.18f * std::exp2(-6.f + 10.f * u(rng));
                    const color::Vec3 srgb{lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng))};
                    const auto di = color::encodeTransfer(color::applyMatrix(srgbToDwg, srgb), color::TransferFunction::DaVinciIntermediate);
                    const auto a = base.sampleTetrahedral(direct.look(di));
                    const auto b = base.sampleTetrahedral(t.sampleTetrahedral(mode == 0 ? pixelStageDi(look, di) : di));
                    double d = 0;
                    for (int c = 0; c < 3; ++c) d = std::max(d, std::fabs(double(a[c]) - double(b[c])) * 255.0);
                    e.push_back(d);
                }
                std::sort(e.begin(), e.end());
                std::printf("  equalizer %s + colour balance + curves, table %u^3: real colours p99 %.2f  max %.2f codes\n",
                            mode == 0 ? "per pixel" : "baked", N, e[19800], e.back());
                if (mode == 0) check(e[19800] < 2.0, "equalizer stage + table p99 < 2 codes");
                else if (N == 129) check(e[19800] < 2.0, "baked equalizer on 129^3 p99 < 2 codes");
            }
        }
    }

    // 3c. Look engine chain (look in the 65^3 look table, then NTRL) vs the exact chain.
    {
        LookParams eq = busy;
        eq.colorEqualizer.sat[colorequal::Blue] = 1.3f;
        eq.colorEqualizer.hue[colorequal::Green] = -20.f;
        struct Case {
            const char* name;
            LookParams look;
        };
        LookParams vib80;
        vib80.colorBalance.vibrance = 0.8;
        LookParams sat10;
        sat10.colorBalance.saturation_global = 0.1;
        LookParams eqPix = eq;
        eqPix.equalizerPerPixel = true;
        const Case cases[] = {{"off", off}, {"default", LookParams{}}, {"busy", busy}, {"equalizer per pixel", eqPix},
                              {"equalizer baked", eq},
                              {"cb saturation +10", sat10}, {"cb vibrance +80", vib80}};
        for (const auto& k : cases) {
            const auto c = bakeLookChain(k.look, chain, kLookEngineTableSize, 4);
            const Err r = chainError(k.look, base, c, false), x = chainError(k.look, base, c, true);
            std::printf("  engine %-18s real p99 %.2f max %.2f | Rec.2020 edge p99 %.2f max %.2f codes\n", k.name,
                        r.p99, r.max, x.p99, x.max);
            if (!k.look.equalizerPerPixel && !colorequal::isNeutral(k.look.colorEqualizer)) continue;  // baked: see 3b
            check(r.p99 < 2.0, "look engine real colours p99");
        }
    }

    // 3d. In front of a Technical LUT with another declared input (here LogC3 / ARRI WG3): the look table writes
    //     that input, so [look, LUT] matches the LUT fed the graded colour directly.
    {
        lut::LutChain tech;
        tech.placement = lut::LutPlacement::RenderTransform;
        tech.inputSpace = {color::Gamut::ArriWideGamut3, color::TransferFunction::LogC3};
        tech.outputSpace = {color::Gamut::SRgbRec709, color::TransferFunction::SRgb};
        tech.afterAction = lut::LutAfterAction::UseDirectly;
        // a smooth log -> display table (stand-in for a camera LUT): LogC3 code -> its own sRGB-ish curve
        lut::Lut3D t;
        t.size = 33;
        t.values.resize(33 * 33 * 33);
        for (uint32_t b = 0; b < 33; ++b)
            for (uint32_t g = 0; g < 33; ++g)
                for (uint32_t r = 0; r < 33; ++r) {
                    const color::Vec3 v{r / 32.f, g / 32.f, b / 32.f};
                    color::Vec3 o;
                    for (int q = 0; q < 3; ++q) o[q] = std::clamp(1.2f * v[q] - 0.08f, 0.f, 1.f);
                    t.values[(size_t(b) * 33 + g) * 33 + r] = o;
                }
        tech.stages.push_back(t);
        const LookParams look = busy;
        const auto c = bakeLookChain(look, tech, kLookEngineTableSize, 4);
        check(c.stages.size() == 2 && c.inputSpace == chain.inputSpace && c.outputSpace == tech.outputSpace,
              "Technical LUT chain: [look -> LogC3, LUT], DWG / DI in");
        const Direct direct(look);
        const auto srgbToDwg = color::linearGamutMatrix(color::Gamut::SRgbRec709, color::Gamut::DaVinciWideGamut);
        const auto dwgToAwg = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::ArriWideGamut3);
        std::mt19937 rng(5);
        std::uniform_real_distribution<float> u(0.f, 1.f);
        std::vector<double> e;
        for (int i = 0; i < 20000; ++i) {
            const float lum = 0.18f * std::exp2(-6.f + 10.f * u(rng));
            const color::Vec3 srgb{lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng))};
            const auto di = color::encodeTransfer(color::applyMatrix(srgbToDwg, srgb), color::TransferFunction::DaVinciIntermediate);
            color::Vec3 lin = color::decodeTransfer(direct.look(di), color::TransferFunction::DaVinciIntermediate);
            for (float& v : lin) v = std::max(v, 0.f);
            color::Vec3 logc = color::encodeTransfer(color::applyMatrix(dwgToAwg, lin), color::TransferFunction::LogC3);
            for (float& v : logc) v = std::clamp(v, 0.f, 1.f);
            const auto a = t.sampleTetrahedral(logc);
            const auto b = c.evaluateStages(di);
            double d = 0;
            for (int q = 0; q < 3; ++q) d = std::max(d, std::fabs(double(a[q]) - double(b[q])) * 255.0);
            e.push_back(d);
        }
        std::sort(e.begin(), e.end());
        std::printf("  Technical LUT (LogC3) behind the look: real colours p99 %.2f max %.2f codes\n", e[19800], e.back());
        check(e[19800] < 2.0, "look table in front of a Technical LUT p99 < 2 codes");
    }

    // 4. Threads give the same table.
    check(bakeLook(busy, 33, 1).values == bakeLook(busy, 33, 4).values, "threaded bake == single-thread bake");

    // 4b. Table-free looks (tableSkippable / packEngineStage / tablelessStageDwg).
    {
        lut::LutChain dwgBase;  // RAWR NTRL-like base: DWG / DI in
        dwgBase.inputSpace = {color::Gamut::DaVinciWideGamut, color::TransferFunction::DaVinciIntermediate};
        {
            LookParams id;
            id.limit.on = false;
            dwgBase.stages.push_back(bakeLook(id, 5));
        }
        lut::LutChain logBase = dwgBase;  // a Technical LUT declared in LogC3 / ARRI Wide Gamut
        logBase.inputSpace = {color::Gamut::ArriWideGamut3, color::TransferFunction::LogC3};
        const lut::LutChain none{};
        LookParams limitOnly, limitOff, withCb, withCurve, eqOnly, eqPix;
        limitOnly.limit.on = true;
        limitOff.limit.on = false;
        withCb.colorBalance.vibrance = 0.2;
        withCurve.curves.ch[curves::L].n = 3;
        withCurve.curves.ch[curves::L].p[0] = {-8, -8};
        withCurve.curves.ch[curves::L].p[1] = {1, 1.4};
        withCurve.curves.ch[curves::L].p[2] = {6, 6};
        eqOnly.colorEqualizer.sat[colorequal::Blue] = 1.3f;
        eqPix = eqOnly;
        eqPix.equalizerPerPixel = true;
        check(tableSkippable(limitOnly, none) && tableSkippable(limitOnly, dwgBase) && tableSkippable(limitOff, none) &&
                  tableSkippable(eqPix, dwgBase),
              "tableSkippable: colour limit / per-pixel equalizer only");
        check(!tableSkippable(withCb, none) && !tableSkippable(withCurve, dwgBase) && !tableSkippable(eqOnly, dwgBase),
              "tableSkippable: colour balance, curves, a baked equalizer");
        check(!tableSkippable(limitOnly, logBase), "tableSkippable: a Technical LUT outside DWG / DI keeps the table");
        auto fl = [](const LookParams& l, const lut::LutChain& b) { return packEngineStage(l, b).flags[0]; };
        check(fl(limitOnly, none) == (kLookStageNoTable | kLookStageLimit | kLookStageLimitClip | kLookStageLimitAfter),
              "packEngineStage: colour limit only = limit A + limit B, no table");
        check(fl(limitOff, none) == kLookStageNoTable, "packEngineStage: nothing on = no table, no stage");
        check((fl(eqPix, none) & (kLookStageEqualizer | kLookStageNoTable)) == (kLookStageEqualizer | kLookStageNoTable),
              "packEngineStage: per-pixel equalizer");
        check(fl(eqOnly, none) == 0 && fl(withCb, none) == packPixelStage(withCb).flags[0] &&
                  fl(limitOnly, logBase) == packPixelStage(limitOnly).flags[0],
              "packEngineStage: a table look is packPixelStage (a bypass without a per-pixel equalizer)");
        check((packPixelStage(limitOnly).flags[0] & (kLookStageNoTable | kLookStageLimitAfter)) == 0,
              "packPixelStage (HDR tap) never table-free");

        // The table-free stage against the baked table on real colours (the table interpolates the colour limit).
        const auto srgbToDwg = color::linearGamutMatrix(color::Gamut::SRgbRec709, color::Gamut::DaVinciWideGamut);
        std::mt19937 rng(11);
        std::uniform_real_distribution<float> u(0.f, 1.f);
        for (const LookParams* lk : {&limitOnly, &eqPix, &limitOff}) {
            const auto table = bakeLook(*lk, kLookEngineTableSize, 4);
            std::vector<double> e;
            for (int i = 0; i < 20000; ++i) {
                const float lum = 0.18f * std::exp2(-6.f + 10.f * u(rng));
                const color::Vec3 srgb{lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng))};
                const auto dwg = color::applyMatrix(srgbToDwg, srgb);
                auto di = color::encodeTransfer(dwg, color::TransferFunction::DaVinciIntermediate);
                if (needsPixelStage(*lk)) di = pixelStageDi(*lk, di);
                const auto viaTable = table.sampleTetrahedral(di);
                const auto free = color::encodeTransfer(tablelessStageDwg(*lk, dwg), color::TransferFunction::DaVinciIntermediate);
                double d = 0;
                for (int q = 0; q < 3; ++q) d = std::max(d, std::fabs(double(viaTable[q]) - double(free[q])) * 1023.0);
                e.push_back(d);
            }
            std::sort(e.begin(), e.end());
            std::printf("  table-free vs 65^3 table (%s), DI 10-bit codes: p99 %.3f max %.3f\n",
                        lk == &limitOnly ? "limit only" : lk == &eqPix ? "equalizer" : "limit off", e[19800], e.back());
            check(e.back() < (lk == &limitOff ? 0.01 : 1.5), "table-free stage matches the baked table within its interpolation");
        }
    }

    // 5. Bake time (best of 5).
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    for (const auto& [name, look] : {std::pair<const char*, LookParams>{"default", LookParams{}}, {"busy", busy}})
        for (uint32_t n : {33u, 65u})
            for (uint32_t th : {1u, std::min(hw, 4u)}) {
                double best = 1e9;
                for (int r = 0; r < 5; ++r) {
                    const auto t0 = std::chrono::steady_clock::now();
                    const auto t = bakeLook(look, n, th);
                    best = std::min(best, ms(std::chrono::steady_clock::now() - t0));
                    if (t.values.empty()) return 2;
                }
                std::printf("bake %-7s %u^3 threads %u: %.1f ms\n", name, n, th, best);
            }
    std::printf(failures ? "LOOK_BAKE_FAIL %d\n" : "LOOK_BAKE_PASS\n", failures);
    return failures ? 1 : 0;
}
