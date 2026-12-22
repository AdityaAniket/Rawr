// Screen fit (darktable filmic rgb's gamut mapping after any tonemap). Sources: tonemap/tonemappers/ScreenFit.h.
#include "tonemap/tonemappers/ScreenFit.h"

#include "tonemap/look/ColorBalanceRgb.h"  // darktable's profile matrices (lcms, float-rounded)

namespace tonemap::tonemappers::screenfit {
namespace {

gamut::M3 toM3(const look::Mat3d& m) {
    gamut::M3 r{};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r[i][j] = float(m[i][j]);
    return r;
}

void put(float* dst, const gamut::M3& m) {  // row-major out = M * v -> column-major mat4
    for (int i = 0; i < 16; i++) dst[i] = 0.f;
    for (int col = 0; col < 3; col++)
        for (int row = 0; row < 3; row++) dst[4 * col + row] = m[row][col];
    dst[15] = 1.f;
}

// filmicrgb.c gamut_mapping (use_output_profile, saturation 0) with Ych_final = Ych_original; the output RGB.
std::array<float, 3> fitOutput(const Compiled& c, color::Vec3 rgb) {
    const gamut::Ych original = gamut::rgbToYch({rgb[0], rgb[1], rgb[2]}, c.work.rgbToLms);
    gamut::Ych final_ = original;
    const float lo = gamut::CIE_Y_1931_to_CIE_Y_2006(0.f), hi = gamut::CIE_Y_1931_to_CIE_Y_2006(c.white);
    final_.Y = final_.Y > hi ? hi : (final_.Y < lo ? lo : final_.Y);  // glib CLAMP
    gamut::desaturateV4(original, final_, 0.0f);
    gamut::gamutCheckYrg(final_);
    return gamut::gamutCheckRgb(c.output, 0.f, c.white, final_);
}

}  // namespace

Compiled compile(Output output, float displayWhite) {
    Compiled c;
    c.work = gamut::prepareRgbYrgMatrices(toM3(look::workingRgbToXyzD50()), toM3(look::workingXyzD50ToRgb()));
    const auto& pm = look::darktableProfile(output == Output::DisplayP3 ? look::DtProfile::DisplayP3
                                                                        : look::DtProfile::SRgb);
    c.output = gamut::prepareRgbYrgMatrices(toM3(pm.rgbToXyzD50), toM3(pm.xyzD50ToRgb));
    c.white = displayWhite;
    return c;
}

color::Vec3 fit(const Compiled& c, color::Vec3 rec2020) {
    const auto o = fitOutput(c, rec2020);
    return {o[0], o[1], o[2]};
}

color::Vec3 fitWork(const Compiled& c, color::Vec3 rec2020) {
    const auto lms = gamut::mulVec(c.output.rgbToLms, fitOutput(c, rec2020));
    const auto w = gamut::mulVec(c.work.lmsToRgb, lms);
    return {w[0], w[1], w[2]};
}

ScreenFitGpu packGpu(const Compiled& c) {
    ScreenFitGpu g{};
    put(g.workToLms, c.work.rgbToLms);
    put(g.lmsToOut, c.output.lmsToRgb);
    put(g.outToLms, c.output.rgbToLms);
    g.config[0] = c.white;
    return g;
}

}  // namespace tonemap::tonemappers::screenfit
