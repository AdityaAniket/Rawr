// Look engine tonemaps + Look LUT bake. Sources: tonemap/look/LookTonemap.h.
#include "tonemap/look/LookTonemap.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace tonemap::look {
namespace {

namespace sg = tonemappers::sigmoid;
namespace fm = tonemappers::filmic;
namespace bc = tonemappers::basecurve;
namespace pc = tonemappers::profilecurve;
namespace sf = tonemappers::screenfit;

bool sameSigmoid(const sg::Params& a, const sg::Params& b) {
    return a.contrast == b.contrast && a.skew == b.skew && a.whiteTarget == b.whiteTarget &&
           a.blackTarget == b.blackTarget && a.method == b.method && a.huePreservation == b.huePreservation &&
           a.inset == b.inset && a.rotation == b.rotation && a.purity == b.purity;
}
bool sameFilmic(const fm::Params& a, const fm::Params& b) {
    return a.greyPointSource == b.greyPointSource && a.blackPointSource == b.blackPointSource &&
           a.whitePointSource == b.whitePointSource && a.greyPointTarget == b.greyPointTarget &&
           a.blackPointTarget == b.blackPointTarget && a.whitePointTarget == b.whitePointTarget &&
           a.outputPower == b.outputPower && a.latitude == b.latitude && a.contrast == b.contrast &&
           a.saturation == b.saturation && a.balance == b.balance && a.autoHardness == b.autoHardness &&
           a.customGrey == b.customGrey && a.shadows == b.shadows && a.highlights == b.highlights;
}
bool sameCurve(const bc::Params& a, const bc::Params& b) {
    if (a.count != b.count || a.preserve != b.preserve) return false;
    for (int i = 0; i < a.count && i < bc::kMaxNodes; ++i)
        if (a.nodes[i].x != b.nodes[i].x || a.nodes[i].y != b.nodes[i].y) return false;
    return true;
}
bool sameProfile(const pc::Params& a, const pc::Params& b) {
    return a.exposure == b.exposure && a.shadows == b.shadows && a.toneCurve == b.toneCurve;
}

}  // namespace

bool operator==(const TonemapperSettings& a, const TonemapperSettings& b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case Tonemapper::None: return true;
        case Tonemapper::Sigmoid: return sameSigmoid(a.sigmoid, b.sigmoid);
        case Tonemapper::Filmic: return sameFilmic(a.filmic, b.filmic);
        case Tonemapper::CustomCurve: return sameCurve(a.curve, b.curve);
        case Tonemapper::ProfileCurve: return sameProfile(a.profile, b.profile);
    }
    return false;
}

bool valid(const TonemapperSettings& s) noexcept {
    switch (s.kind) {
        case Tonemapper::None: return true;
        case Tonemapper::Sigmoid: return sg::valid(s.sigmoid);
        case Tonemapper::Filmic: return fm::valid(s.filmic);
        case Tonemapper::CustomCurve: return bc::valid(s.curve);
        case Tonemapper::ProfileCurve:
            return std::isfinite(s.profile.exposure) && std::isfinite(s.profile.shadows) &&
                   std::all_of(s.profile.toneCurve.begin(), s.profile.toneCurve.end(),
                               [](float v) { return std::isfinite(v); });
    }
    return false;
}

namespace {
// darktable sigmoid.c _pipe_data: white target x headroom, capped at the slider maximum.
sg::Params sigmoidForHeadroom(sg::Params p, float headroom) {
    p.whiteTarget = std::min(p.whiteTarget * headroom, 1600.0f);
    return p;
}
fm::Params filmicForHeadroom(fm::Params p, float headroom) {
    p.whitePointTarget = std::min(p.whitePointTarget * headroom, 1600.0f);
    return p;
}
float luma2020(const color::Vec3& c) { return 0.2627f * c[0] + 0.6780f * c[1] + 0.0593f * c[2]; }
std::vector<std::byte> packImpl(const TonemapperSettings& s, float headroom, bool hdr);
}  // namespace

std::vector<std::byte> packTonemapper(const TonemapperSettings& s) { return packImpl(s, 1.0f, false); }
std::vector<std::byte> packTonemapperHdr(const TonemapperSettings& s, float headroom) {
    return packImpl(s, headroom, true);
}

namespace {
std::vector<std::byte> packImpl(const TonemapperSettings& s, float headroom, bool hdr) {
    if (!valid(s)) throw std::invalid_argument("packTonemapper: invalid tonemap settings");
    if (hdr && !(headroom > 1.0f && std::isfinite(headroom))) throw std::invalid_argument("packTonemapperHdr: headroom <= 1");
    const float white = hdr ? headroom : 1.0f;
    std::vector<std::byte> out(kTonemapperGpuBytes);
    const auto put = [&](size_t at, const void* src, size_t n) { std::memcpy(out.data() + at, src, n); };
    sf::ScreenFitGpu fit[2] = {sf::packGpu(sf::compile(sf::Output::SRgb, white)),
                               sf::packGpu(sf::compile(sf::Output::DisplayP3, white))};
    if (hdr)
        for (auto& f : fit) {
            f.config[3] = float(static_cast<uint32_t>(s.kind));  // gain map tonemap tap: which tonemap
            if (s.kind == Tonemapper::CustomCurve || s.kind == Tonemapper::ProfileCurve) {
                f.config[1] = kHdrCurveKnee;
                f.config[2] = headroom;
            }
        }
    static_assert(2 * sizeof(sf::ScreenFitGpu) <= kTonemapperPayloadOffset);
    put(0, fit, sizeof fit);
    std::byte* payload = out.data() + kTonemapperPayloadOffset;
    switch (s.kind) {
        case Tonemapper::None: break;
        case Tonemapper::Sigmoid: {
            const sg::SigmoidGpu g = sg::packGpu(sg::compile(hdr ? sigmoidForHeadroom(s.sigmoid, headroom) : s.sigmoid));
            std::memcpy(payload, &g, sizeof g);
            break;
        }
        case Tonemapper::Filmic: {
            const fm::Params fp = hdr ? filmicForHeadroom(s.filmic, headroom) : s.filmic;
            const fm::FilmicGpu g[2] = {fm::packGpu(fm::compile(fp, fm::Output::SRgb)),
                                        fm::packGpu(fm::compile(fp, fm::Output::DisplayP3))};
            std::memcpy(payload, g, sizeof g);
            break;
        }
        case Tonemapper::CustomCurve: {
            const bc::BaseCurveGpu g = bc::packGpu(bc::compile(s.curve));
            std::memcpy(payload, &g, sizeof g);
            break;
        }
        case Tonemapper::ProfileCurve: {
            auto g = std::make_unique<pc::ProfileCurveGpu>();
            pc::packGpu(pc::compile(s.profile), *g);
            std::memcpy(payload, g.get(), sizeof *g);
            break;
        }
    }
    return out;
}
}  // namespace

namespace {
CompiledTonemapper compileImpl(const TonemapperSettings& s, float headroom, bool hdr) {
    if (!valid(s)) throw std::invalid_argument("compileTonemapper: invalid tonemap settings");
    if (hdr && !(headroom > 1.0f && std::isfinite(headroom))) throw std::invalid_argument("compileTonemapperHdr: headroom <= 1");
    const float white = hdr ? headroom : 1.0f;
    CompiledTonemapper c;
    c.kind = s.kind;
    c.fit[0] = sf::compile(sf::Output::SRgb, white);
    c.fit[1] = sf::compile(sf::Output::DisplayP3, white);
    if (hdr && (s.kind == Tonemapper::CustomCurve || s.kind == Tonemapper::ProfileCurve)) {
        c.stretchKnee = kHdrCurveKnee;
        c.stretchWhite = headroom;
    }
    switch (s.kind) {
        case Tonemapper::None: break;
        case Tonemapper::Sigmoid: c.sigmoid = sg::compile(hdr ? sigmoidForHeadroom(s.sigmoid, headroom) : s.sigmoid); break;
        case Tonemapper::Filmic: {
            const fm::Params fp = hdr ? filmicForHeadroom(s.filmic, headroom) : s.filmic;
            c.filmic[0] = fm::compile(fp, fm::Output::SRgb);
            c.filmic[1] = fm::compile(fp, fm::Output::DisplayP3);
            break;
        }
        case Tonemapper::CustomCurve: c.curve = bc::compile(s.curve); break;
        case Tonemapper::ProfileCurve: c.profile = pc::compile(s.profile); break;
    }
    return c;
}
}  // namespace
CompiledTonemapper compileTonemapper(const TonemapperSettings& s) { return compileImpl(s, 1.0f, false); }
CompiledTonemapper compileTonemapperHdr(const TonemapperSettings& s, float headroom) {
    return compileImpl(s, headroom, true);
}

color::Vec3 tonemapperOutput(const CompiledTonemapper& c, color::Vec3 rec2020, bool displayP3) {
    const int o = displayP3 ? 1 : 0;
    color::Vec3 display = rec2020;
    switch (c.kind) {
        case Tonemapper::None: break;
        case Tonemapper::Sigmoid: display = sg::render(c.sigmoid, rec2020); break;
        case Tonemapper::Filmic: {
            // filmic ends in its own gamut mapping; its Rec.2020 result is already inside the output gamut
            const auto& f = c.filmic[o];
            const auto w = fm::render(f, rec2020);
            const auto lms = tonemappers::gamut::mulVec(f.work.rgbToLms, {w[0], w[1], w[2]});
            const auto out = tonemappers::gamut::mulVec(f.output.lmsToRgb, lms);
            const float top = c.fit[o].white;
            return {std::clamp(out[0], 0.f, top), std::clamp(out[1], 0.f, top), std::clamp(out[2], 0.f, top)};
        }
        case Tonemapper::CustomCurve: display = bc::render(c.curve, rec2020); break;
        case Tonemapper::ProfileCurve: display = pc::render(c.profile, rec2020); break;
    }
    if (c.stretchKnee > 0.0f) {
        // HDR render of the curve tonemaps: luminance gain above the knee (LookTonemap.h)
        const float y = luma2020(display);
        float t = std::clamp((y - c.stretchKnee) / (1.0f - c.stretchKnee), 0.0f, 1.0f);
        t = t * t * (3.0f - 2.0f * t);
        const float g = 1.0f + (c.stretchWhite - 1.0f) * t;
        for (auto& v : display) v *= g;
    }
    return sf::fit(c.fit[o], display);
}

lut::Lut3D bakeLookLut(const lut::LutChain& user, float strength) {
    if (user.stages.empty()) throw std::invalid_argument("bakeLookLut: empty chain");
    if (!(strength >= 0.f && strength <= 1.f)) throw std::invalid_argument("bakeLookLut: strength outside 0..1");
    uint32_t size = 17;
    for (const auto& s : user.stages) size = std::max(size, s.size);
    size = std::min<uint32_t>(size, 65);
    const color::ColorSpace srgb{color::Gamut::SRgbRec709, color::TransferFunction::SRgb};
    lut::Lut3D out;
    out.size = size;
    out.values.resize(size_t(size) * size * size);
    const float step = 1.0f / float(size - 1);
    for (uint32_t b = 0; b < size; ++b)
        for (uint32_t g = 0; g < size; ++g)
            for (uint32_t r = 0; r < size; ++r) {
                const color::Vec3 e{r * step, g * step, b * step};
                color::Vec3 v = color::convert(e, srgb, user.inputSpace);
                v = user.evaluateStages(v);
                if (user.afterAction == lut::LutAfterAction::ConvertToSrgb) v = color::convert(v, user.outputSpace, srgb);
                color::Vec3& o = out.values[(size_t(b) * size + g) * size + r];
                for (int c = 0; c < 3; ++c) {
                    const float x = std::isfinite(v[c]) ? std::clamp(v[c], 0.f, 1.f) : e[c];
                    o[c] = e[c] + strength * (x - e[c]);
                }
            }
    return out;
}

}  // namespace tonemap::look
