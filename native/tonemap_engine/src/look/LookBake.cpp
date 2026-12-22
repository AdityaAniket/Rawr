#include "tonemap/look/LookBake.h"
#include "tonemap/look/LookPixelStage.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>

namespace tonemap::look {

bool isNeutral(const LookParams& look) {
    return colorbalance::isNeutral(look.colorBalance) && curves::isNeutral(look.curves) &&
           !(!look.equalizerPerPixel && !colorequal::isNeutral(look.colorEqualizer)) && gamutlimit::isNeutral(look.limit);
}

namespace {

struct PreparedLook {
    bool ceOn = false, cbOn = false, cvOn = false, glOn = false, limitA = false, any = false;
    colorequal::Prepared ce{};
    colorbalance::Prepared cb{};
    curves::Prepared cv{};
    gamutlimit::Prepared gl{};
    color::Mat3 dwgToWork{}, workToDwg{};
};

PreparedLook prepareLook(const LookParams& look) {
    PreparedLook p;
    p.ceOn = !colorequal::isNeutral(look.colorEqualizer) && !look.equalizerPerPixel;  // else the per-pixel stage
    p.cbOn = !colorbalance::isNeutral(look.colorBalance);
    p.cvOn = !curves::isNeutral(look.curves);
    p.glOn = !gamutlimit::isNeutral(look.limit);
    p.limitA = p.glOn && !needsPixelStage(look);  // else colour limit (A) runs in the per-pixel stage
    p.any = p.ceOn || p.cbOn || p.cvOn || p.glOn;
    if (p.ceOn) p.ce = colorequal::prepare(look.colorEqualizer);
    if (p.cbOn) p.cb = colorbalance::prepare(look.colorBalance);
    if (p.cvOn) p.cv = curves::prepare(look.curves);
    if (p.glOn) p.gl = gamutlimit::prepare(look.limit);
    p.dwgToWork = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::Rec2020);
    p.workToDwg = color::linearGamutMatrix(color::Gamut::Rec2020, color::Gamut::DaVinciWideGamut);
    return p;
}

// Scene-linear Rec.2020 through the baked tools, in darktable v5 order: colour limit (A), colour equalizer, colour
// balance, grading curves, colour limit (B). With a per-pixel equalizer, (A) and the equalizer ran in the stage.
inline color::Vec3 grade(color::Vec3 rgb, const PreparedLook& p) {
    if (p.limitA) rgb = gamutlimit::apply(rgb, p.gl);
    if (p.ceOn) rgb = colorequal::apply(rgb, p.ce);
    if (p.cbOn) rgb = colorbalance::apply(rgb, p.cb);
    if (p.cvOn) rgb = curves::apply(rgb, p.cv);
    if (p.glOn) rgb = gamutlimit::apply(rgb, p.gl);
    return rgb;
}

inline float clamp01(float v) { return v > 0.f ? (v < 1.f ? v : 1.f) : 0.f; }  // NaN -> 0

// The look tools on one DWG / DI value, encoded in `out` (DWG / DI for the base tables) and clamped to the next
// table's domain [lo, hi] (NaN -> lo).
struct LookOutput {
    color::ColorSpace space{color::Gamut::DaVinciWideGamut, color::TransferFunction::DaVinciIntermediate};
    color::Vec3 lo{0.f, 0.f, 0.f}, hi{1.f, 1.f, 1.f};
    bool di = true;  // space is DWG / DI
    color::Mat3 dwgToOut{};
};
inline color::Vec3 lookDi(const PreparedLook& p, const LookOutput& o, color::Vec3 di) {
    if (p.any || !o.di) {
        const color::Vec3 dwg = color::decodeTransfer(di, color::TransferFunction::DaVinciIntermediate);
        color::Vec3 lin = p.any ? color::applyMatrix(p.workToDwg, grade(color::applyMatrix(p.dwgToWork, dwg), p)) : dwg;
        for (float& v : lin) v = std::max(v, 0.f);  // DI is defined for linear >= 0: negative light clips to 0
        di = o.di ? color::encodeTransfer(lin, color::TransferFunction::DaVinciIntermediate)
                  : color::encodeTransfer(color::applyMatrix(o.dwgToOut, lin), o.space.transfer);
    }
    for (int c = 0; c < 3; ++c) di[c] = di[c] > o.lo[c] ? (di[c] < o.hi[c] ? di[c] : o.hi[c]) : o.lo[c];
    return di;
}

lut::Lut3D bakeLookTable(const LookParams& look, const LookOutput& o, uint32_t size, uint32_t threads);

// Fills out (size^3, unit domain) with node(DWG / DI grid point), the B planes split across threads.
template <class Node>
void bakeGrid(lut::Lut3D& out, uint32_t size, uint32_t threads, const Node& node) {
    out.size = size;
    out.values.resize(static_cast<size_t>(size) * size * size);
    const float step = 1.f / static_cast<float>(size - 1);
    auto planes = [&](uint32_t b0, uint32_t b1) {
        for (uint32_t b = b0; b < b1; ++b)
            for (uint32_t g = 0; g < size; ++g)
                for (uint32_t r = 0; r < size; ++r)
                    out.values[(static_cast<size_t>(b) * size + g) * size + r] =
                        node(color::Vec3{static_cast<float>(r) * step, static_cast<float>(g) * step,
                                         static_cast<float>(b) * step});
    };
    threads = std::max(1u, std::min(threads, size));
    if (threads == 1) {
        planes(0, size);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(threads - 1);
    const uint32_t per = (size + threads - 1) / threads;
    for (uint32_t t = 1; t < threads; ++t) {
        const uint32_t b0 = t * per, b1 = std::min(size, b0 + per);
        if (b0 < b1) pool.emplace_back(planes, b0, b1);
    }
    planes(0, std::min(size, per));
    for (auto& th : pool) th.join();
}

}  // namespace

namespace {
lut::Lut3D bakeLookTable(const LookParams& look, const LookOutput& o, uint32_t size, uint32_t threads) {
    if (size < 2 || size > 129) throw std::invalid_argument("bakeLook: size must be 2..129");
    const PreparedLook p = prepareLook(look);
    lut::Lut3D out;
    bakeGrid(out, size, p.any || !o.di ? threads : 1, [&](color::Vec3 di) { return lookDi(p, o, di); });
    return out;
}
}  // namespace

lut::Lut3D bakeLook(const LookParams& look, uint32_t size, uint32_t threads) {
    return bakeLookTable(look, LookOutput{}, size, threads);
}

lut::LutChain bakeLookChain(const LookParams& look, const lut::LutChain& baseChain, uint32_t size, uint32_t threads,
                            const lut::Lut3D* lookLut) {
    const color::ColorSpace dwgDi{color::Gamut::DaVinciWideGamut, color::TransferFunction::DaVinciIntermediate};
    lut::LutChain chain{};
    chain.placement = lut::LutPlacement::RenderTransform;
    chain.intensity = baseChain.intensity;
    chain.inputSpace = dwgDi;
    if (baseChain.stages.empty()) {  // the look table alone, in front of a scene-linear tonemap
        chain.outputSpace = dwgDi;
        chain.afterAction = lut::LutAfterAction::UseDirectly;
        chain.stages.push_back(bakeLook(look, size, threads));
    } else {
        // In front of a render chain (RAWR NTRL, or a Technical LUT in any declared input): the look table
        // writes that input, clamped to the first table's domain, so the chain needs no CST between stages.
        LookOutput o;
        o.space = baseChain.inputSpace;
        o.di = o.space == dwgDi;
        o.dwgToOut = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, o.space.gamut);
        for (int c = 0; c < 3; ++c) {
            o.lo[c] = baseChain.stages[0].domainMin[c];
            o.hi[c] = baseChain.stages[0].domainMax[c];
        }
        chain.outputSpace = baseChain.outputSpace;
        chain.afterAction = baseChain.afterAction;
        chain.stages.push_back(bakeLookTable(look, o, size, threads));
        chain.stages.insert(chain.stages.end(), baseChain.stages.begin(), baseChain.stages.end());
    }
    if (lookLut) chain.stages.push_back(*lookLut);
    if (chain.stages.size() > lut::kMaxGpuLutStages) throw std::invalid_argument("bakeLookChain: too many stages");
    return chain;
}

bool needsPixelStage(const LookParams& look) {
    return look.equalizerPerPixel && !colorequal::isNeutral(look.colorEqualizer);
}

bool tableSkippable(const LookParams& look, const lut::LutChain& baseChain) {
    const color::ColorSpace dwgDi{color::Gamut::DaVinciWideGamut, color::TransferFunction::DaVinciIntermediate};
    return colorbalance::isNeutral(look.colorBalance) && curves::isNeutral(look.curves) &&
           (look.equalizerPerPixel || colorequal::isNeutral(look.colorEqualizer)) &&
           (baseChain.stages.empty() || baseChain.inputSpace == dwgDi);
}

namespace {
LookPixelStageGpu packStage(const LookParams& look, bool tableless) {
    LookPixelStageGpu g{};
    auto put3 = [&](int at, auto&& M) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) g.m[at * 3 + r][c] = static_cast<float>(M(r, c));
    };
    const auto toWork = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::Rec2020);
    const auto toDwg = color::linearGamutMatrix(color::Gamut::Rec2020, color::Gamut::DaVinciWideGamut);
    put3(0, [&](int r, int c) { return toWork[r * 3 + c]; });
    put3(1, [&](int r, int c) { return toDwg[r * 3 + c]; });
    put3(2, [&](int r, int c) { return workingRgbToXyzD50()[r][c]; });
    put3(3, [&](int r, int c) { return workingXyzD50ToRgb()[r][c]; });
    put3(4, [&](int r, int c) { return colorequal::rgbToXyzD65()[r][c]; });
    put3(5, [&](int r, int c) { return colorequal::xyzD65ToRgb()[r][c]; });
    if (tableless) g.flags[0] |= kLookStageNoTable;
    else if (!needsPixelStage(look)) return g;  // bypass: the table holds every tool (colour limit A included)
    if (!gamutlimit::isNeutral(look.limit)) {
        const auto gl = gamutlimit::prepare(look.limit);
        g.flags[0] |= kLookStageLimit | (gl.clip ? kLookStageLimitClip : 0u) | (tableless ? kLookStageLimitAfter : 0u);
        g.params[0] = static_cast<float>(gl.c);
    }
    if (!needsPixelStage(look)) return g;  // table-free, no equalizer: the colour limit alone
    const auto ce = colorequal::prepare(look.colorEqualizer);
    g.flags[0] |= kLookStageEqualizer;
    g.params[1] = static_cast<float>(ce.white);
    g.params[2] = static_cast<float>(1.0 / ce.white);
    g.params[3] = static_cast<float>(std::log2(15.932993652962535 / ce.white));
    bool hue = false;
    for (int i = 0; i < colorequal::kLutSize; ++i) {
        g.curve[i] = {ce.lutHue[i], ce.lutSat[i], ce.lutBright[i], static_cast<float>(ce.gamut[i])};
        g.rot[i] = {static_cast<float>(std::cos(static_cast<double>(ce.lutHue[i]))),
                    static_cast<float>(std::sin(static_cast<double>(ce.lutHue[i])))};
        hue = hue || ce.lutHue[i] != 0.f;
    }
    // A hue curve that is exactly 0 everywhere (every hue node 0) leaves the hue untouched: the shader skips it.
    if (hue) g.flags[0] |= kLookStageHue;
    return g;
}
}  // namespace

LookPixelStageGpu packPixelStage(const LookParams& look) { return packStage(look, false); }

LookPixelStageGpu packEngineStage(const LookParams& look, const lut::LutChain& baseChain) {
    return packStage(look, tableSkippable(look, baseChain));
}

color::Vec3 tablelessStageDwg(const LookParams& look, color::Vec3 dwg) {
    // DaVinci Intermediate 1.0 as linear light: the table's input domain ends there.
    const float diMax = color::decodeTransfer(color::Vec3{1.f, 1.f, 1.f}, color::TransferFunction::DaVinciIntermediate)[0];
    const auto toWork = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::Rec2020);
    const auto toDwg = color::linearGamutMatrix(color::Gamut::Rec2020, color::Gamut::DaVinciWideGamut);
    const bool limit = !gamutlimit::isNeutral(look.limit), equalizer = needsPixelStage(look);
    const auto clip = [&](color::Vec3 v) {
        for (float& c : v) c = std::clamp(c, 0.f, diMax);
        return v;
    };
    if (!equalizer) dwg = clip(dwg);  // the table's input clamp; the equalizer stage takes the colour unclipped
    if (!limit && !equalizer) return dwg;
    const auto gl = gamutlimit::prepare(limit ? look.limit : gamutlimit::Params{});
    color::Vec3 lin = color::applyMatrix(toWork, dwg);
    if (limit) lin = gamutlimit::apply(lin, gl);
    if (equalizer) {  // the equalizer stage is clipped to the table's domain before the table (colour limit B)
        lin = colorequal::apply(lin, colorequal::prepare(look.colorEqualizer));
        lin = color::applyMatrix(toWork, clip(color::applyMatrix(toDwg, lin)));
    }
    if (limit) lin = gamutlimit::apply(lin, gl);
    return clip(color::applyMatrix(toDwg, lin));
}

color::Vec3 pixelStageDi(const LookParams& look, color::Vec3 di) {
    if (!needsPixelStage(look)) return di;
    const auto toWork = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::Rec2020);
    const auto toDwg = color::linearGamutMatrix(color::Gamut::Rec2020, color::Gamut::DaVinciWideGamut);
    color::Vec3 lin = color::applyMatrix(toWork, color::decodeTransfer(di, color::TransferFunction::DaVinciIntermediate));
    if (!gamutlimit::isNeutral(look.limit)) lin = gamutlimit::apply(lin, gamutlimit::prepare(look.limit));
    lin = colorequal::apply(lin, colorequal::prepare(look.colorEqualizer));
    lin = color::applyMatrix(toDwg, lin);
    for (float& v : lin) v = std::max(v, 0.f);
    color::Vec3 e = color::encodeTransfer(lin, color::TransferFunction::DaVinciIntermediate);
    for (float& v : e) v = clamp01(v);
    return e;
}

std::vector<float> packLookTap(const lut::Lut3D& lookTable, const color::Mat3& linearToDwg,
                               const color::Mat3& dwgToLinear) {
    const size_t n3 = size_t(lookTable.size) * lookTable.size * lookTable.size;
    if (lookTable.size < 2 || lookTable.values.size() != n3) throw std::invalid_argument("packLookTap: bad table");
    for (int c = 0; c < 3; ++c)
        if (lookTable.domainMin[c] != 0.f || lookTable.domainMax[c] != 1.f)
            throw std::invalid_argument("packLookTap: table must have the unit domain");
    std::vector<float> out(28 + 4 * n3, 0.f);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            out[size_t(r * 4 + c)] = linearToDwg[size_t(r * 3 + c)];
            out[size_t(12 + r * 4 + c)] = dwgToLinear[size_t(r * 3 + c)];
        }
    const uint32_t n = lookTable.size;
    std::memcpy(&out[24], &n, sizeof(n));  // uvec4 info.x
    for (size_t i = 0; i < n3; ++i)
        for (int c = 0; c < 3; ++c) out[28 + 4 * i + size_t(c)] = lookTable.values[i][c];
    return out;
}

color::Vec3 lookTapLinear(const LookParams& look, const lut::Lut3D& lookTable, const color::Mat3& linearToDwg,
                          const color::Mat3& dwgToLinear, color::Vec3 linear) {
    color::Vec3 di = color::encodeTransfer(color::applyMatrix(linearToDwg, linear),
                                           color::TransferFunction::DaVinciIntermediate);
    if (needsPixelStage(look)) di = pixelStageDi(look, di);
    for (float& v : di) v = std::clamp(v, 0.f, 1.f);
    const auto dwg = color::decodeTransfer(lookTable.sampleTetrahedral(di), color::TransferFunction::DaVinciIntermediate);
    return color::applyMatrix(dwgToLinear, dwg);
}

}  // namespace tonemap::look
