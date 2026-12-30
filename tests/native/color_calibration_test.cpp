#include "color/ColorCalibration.h"
#include "color/ColorMath.h"
#include "color/WbDisplayEstimate.h"

#include <array>
#include <cassert>
#include <cmath>
#include <memory>
#include <string>

namespace {
using rawrcam::metadata::Matrix3x3;

Matrix3x3 matrix(std::array<float,9> values) {
    Matrix3x3 out{};
    out.rowMajor = values;
    out.valid = true;
    return out;
}

bool near(float a, float b, float tolerance) { return std::abs(a-b) <= tolerance; }

rawrcam::metadata::FrameMetadataSnapshot fixture(
    const char* id,
    const char* lens,
    uint32_t width,
    uint32_t height,
    const std::array<float,9>& color1,
    const std::array<float,9>& color2,
    const std::array<float,9>& calibration1,
    const std::array<float,9>& calibration2,
    const std::array<float,9>& forward1,
    const std::array<float,9>& forward2,
    const std::array<float,4>& gains,
    const std::array<float,3>& neutral) {
    auto c = std::make_shared<rawrcam::metadata::CameraContextMetadata>();
    c->cameraContextGeneration = 1;
    c->cameraId = id;
    c->lensId = lens;
    c->geometry.rawBufferWidth = width;
    c->geometry.rawBufferHeight = height;
    c->rawPreviewCfa = 0;
    c->baselineBlackLevelPhysicalRggb = {64,64,64,64};
    c->baselineWhiteLevel = 1023;
    c->color.referenceIlluminant1 = 21; // D65
    c->color.referenceIlluminant2 = 17; // Standard A
    c->color.colorTransform1 = matrix(color1);
    c->color.colorTransform2 = matrix(color2);
    c->color.calibrationTransform1 = matrix(calibration1);
    c->color.calibrationTransform2 = matrix(calibration2);
    c->color.forwardMatrix1 = matrix(forward1);
    c->color.forwardMatrix2 = matrix(forward2);

    rawrcam::metadata::FrameMetadataSnapshot f{};
    f.cameraContext = c;
    f.frameOrdinal = 1;
    f.timestampNs = 1;
    f.blackLevelPhysicalRggb = {64,64,64,64};
    f.staticWhiteLevel = 1023;
    f.effectiveWhiteLevel = 1023;
    f.colorCorrectionGainsRggb = gains;
    f.neutralColorPoint = neutral;
    f.hasNeutralColorPoint = true;
    return f;
}

rawrcam::metadata::FrameMetadataSnapshot mainFixture() {
    return fixture(
        "3", "main", 4080, 3064,
        {0.921875f,-0.34375f,-0.109375f,-0.421875f,1.25781f,0.132812f,-0.132812f,0.28125f,0.398438f},
        {1.35156f,-0.703125f,-0.242188f,-0.664062f,1.75781f,-0.0703125f,-0.117188f,0.242188f,0.578125f},
        {1.03906f,0,0,0,1,0,0,0,0.976562f},
        {1.02344f,0,0,0,1,0,0,0,0.992188f},
        {0.539062f,0.351562f,0.078125f,0.179688f,0.960938f,-0.140625f,0.0390625f,-0.421875f,1.21094f},
        {0.554688f,0.15625f,0.257812f,0.203125f,0.6875f,0.117188f,0.078125f,-0.578125f,1.32031f},
        {2.06348f,1,1,1.68262f}, {0.484375f,1,0.594727f});
}

rawrcam::metadata::FrameMetadataSnapshot wideFixture() {
    return fixture(
        "4", "wide", 4096, 3072,
        {0.945312f,-0.351562f,-0.132812f,-0.476562f,1.32812f,0.117188f,-0.132812f,0.289062f,0.4375f},
        {1.53125f,-0.835938f,-0.351562f,-0.632812f,1.71875f,-0.0625f,-0.0625f,0.179688f,0.648438f},
        {0.796875f,0,0,0,1,0,0,0,0.976562f},
        {1.13281f,0,0,0,1,0,0,0,0.671875f},
        {0.523438f,0.3125f,0.125f,0.1875f,0.898438f,-0.0859375f,0.0234375f,-0.375f,1.17188f},
        {0.5f,0.195312f,0.273438f,0.171875f,0.710938f,0.117188f,0,-0.429688f,1.25781f},
        {2.41406f,1,1,1.55176f}, {0.414062f,1,0.644531f});
}

rawrcam::metadata::FrameMetadataSnapshot teleFixture() {
    return fixture(
        "5", "tele", 4080, 3072,
        {1.14062f,-0.46875f,-0.179688f,-0.3125f,1.30469f,-0.0078125f,-0.046875f,0.234375f,0.398438f},
        {1.60156f,-0.898438f,-0.367188f,-0.5625f,1.67188f,-0.15625f,-0.0234375f,0.148438f,0.625f},
        {0.875f,0,0,0,1,0,0,0,0.96875f},
        {1.19531f,0,0,0,1,0,0,0,0.65625f},
        {0.429688f,0.320312f,0.210938f,0.109375f,0.835938f,0.0546875f,-0.015625f,-0.335938f,1.17969f},
        {0.460938f,0.210938f,0.289062f,0.140625f,0.71875f,0.148438f,-0.0390625f,-0.40625f,1.27344f},
        {2.06738f,1,1,1.57812f}, {0.483398f,1,0.633789f});
}

void assertNeutralInvariant(const rawrcam::metadata::FrameMetadataSnapshot& frame,
                            const rawrcam::color::FrameColorTransform& state) {
    const std::array<float,3> wbNeutral{
        frame.colorCorrectionGainsRggb[0] * frame.neutralColorPoint[0],
        0.5f * (frame.colorCorrectionGainsRggb[1] + frame.colorCorrectionGainsRggb[2]) * frame.neutralColorPoint[1],
        frame.colorCorrectionGainsRggb[3] * frame.neutralColorPoint[2]};
    const auto rgb = rawrcam::color::math::multiply(state.cameraToLinearSrgbRowMajor, wbNeutral);
    const float mean = (rgb[0]+rgb[1]+rgb[2])/3.0f;
    assert(std::abs(rgb[0]-mean) < 0.035f);
    assert(std::abs(rgb[1]-mean) < 0.035f);
    assert(std::abs(rgb[2]-mean) < 0.035f);
}

} // namespace

int main() {
    using namespace rawrcam::color;

    assert(near(math::reciprocalTemperatureWeight1(6504,6504,2856), 1.0f, 1e-6f));
    assert(near(math::reciprocalTemperatureWeight1(2856,6504,2856), 0.0f, 1e-6f));
    assert(near(math::correlatedColorTemperatureKelvin({0.3127f,0.3290f,true}), 6504.0f, 250.0f));
    assert(near(math::correlatedColorTemperatureKelvin({0.44757f,0.40745f,true}), 2856.0f, 180.0f));

    const auto main = mainFixture();
    const auto wide = wideFixture();
    const auto tele = teleFixture();
    const auto mainState = deriveFrameColorTransform(main, PreviewColorMode::Auto);
    const auto wideState = deriveFrameColorTransform(wide, PreviewColorMode::Auto);
    const auto teleState = deriveFrameColorTransform(tele, PreviewColorMode::Auto);

    for (const auto* state : {&mainState, &wideState, &teleState}) {
        assert(state->source == "DUAL_ILLUMINANT_FORWARD_POST_WB");
        assert(state->hasEstimatedWhite);
        assert(state->estimatedCctKelvin > 2500.0f && state->estimatedCctKelvin < 8000.0f);
        assert(state->calibrationWeight1 >= 0.0f && state->calibrationWeight1 <= 1.0f);
    }

    // Real audit fixtures: main ~5900K; wide/tele ~5550K. Wide/tele must not
    // collapse to D65 endpoint 1 as r2.13 did.
    assert(mainState.estimatedCctKelvin > 5400.0f && mainState.estimatedCctKelvin < 6504.0f);
    assert(wideState.estimatedCctKelvin > 5000.0f && wideState.estimatedCctKelvin < 6200.0f);
    assert(teleState.estimatedCctKelvin > 5000.0f && teleState.estimatedCctKelvin < 6200.0f);
    assert(wideState.calibrationWeight1 < 0.95f);
    assert(teleState.calibrationWeight1 < 0.95f);

    assertNeutralInvariant(main, mainState);
    assertNeutralInvariant(wide, wideState);
    assertNeutralInvariant(tele, teleState);

    // Manual WB (AWB off): the requested gains are the white. The HAL still
    // reports its own neutral point, which must not be used: a raw that the
    // manual gains make neutral has to render neutral.
    {
        auto manual = wide;
        manual.awbMode = 0;
        manual.colorCorrectionGainsRggb = {2.0f, 1, 1, 1.85f};  // differs from 1/neutral
        const auto manualState = deriveFrameColorTransform(manual, PreviewColorMode::Auto);
        const auto rgb = math::multiply(manualState.cameraToLinearSrgbRowMajor, std::array<float,3>{1, 1, 1});
        const float mean = (rgb[0]+rgb[1]+rgb[2])/3.0f;
        assert(std::abs(rgb[0]-mean) < 0.035f);
        assert(std::abs(rgb[1]-mean) < 0.035f);
        assert(std::abs(rgb[2]-mean) < 0.035f);
    }

    // DNG SDK temperatures: Adobe's illuminant table and Robertson's method.
    assert(*math::referenceIlluminantCctKelvin(17) == 2850.0f);
    assert(*math::referenceIlluminantCctKelvin(21) == 6500.0f);
    assert(*math::referenceIlluminantCctKelvin(23) == 5000.0f);
    assert(*math::referenceIlluminantCctKelvin(1) == 5500.0f);
    assert(*math::referenceIlluminantCctKelvin(12) == 6400.0f);
    assert(*math::referenceIlluminantCctKelvin(16) == 2925.0f);
    assert(*math::referenceIlluminantCctKelvin(24) == 3200.0f);
    assert(!math::referenceIlluminantCctKelvin(0));
    assert(!math::referenceIlluminantCctKelvin(255));
    assert(near(math::dngTemperatureKelvin({0.3127f,0.3290f,true}), 6504.0f, 20.0f));
    assert(near(math::dngTemperatureKelvin({0.44757f,0.40745f,true}), 2856.0f, 10.0f));

    // Forward matrices are normalised so camera white lands exactly on D50.
    {
        const auto fm = math::normalizeForwardMatrix(main.cameraContext->color.forwardMatrix1.rowMajor);
        const auto xyz = math::multiply(fm, std::array<float,3>{1, 1, 1});
        assert(near(xyz[0], 0.9643f, 1e-4f) && near(xyz[1], 1.0f, 1e-4f) && near(xyz[2], 0.8251f, 1e-4f));
    }

    const auto withContext = [](const rawrcam::metadata::FrameMetadataSnapshot& base, auto edit) {
        auto frame = base;
        auto context = std::make_shared<rawrcam::metadata::CameraContextMetadata>(*base.cameraContext);
        edit(context->color);
        frame.cameraContext = context;
        return frame;
    };
    const Matrix3x3 absent{};

    // Only one calibration: single-illuminant forward path.
    {
        const auto frame = withContext(main, [&](auto& c) {
            c.colorTransform2 = absent; c.calibrationTransform2 = absent; c.forwardMatrix2 = absent; });
        const auto state = deriveFrameColorTransform(frame, PreviewColorMode::Auto);
        assert(state.source == "SINGLE_ILLUMINANT_FORWARD_POST_WB");
        assertNeutralInvariant(frame, state);
    }
    // No forward matrices: the colour-matrix path, still neutral-correct.
    {
        const auto frame = withContext(main, [&](auto& c) { c.forwardMatrix1 = absent; c.forwardMatrix2 = absent; });
        const auto state = deriveFrameColorTransform(frame, PreviewColorMode::Auto);
        assert(state.source == "DUAL_ILLUMINANT_COLOR_MATRIX_POST_WB");
        assertNeutralInvariant(frame, state);
    }
    // No camera calibration: identity calibration, forward path kept.
    {
        const auto frame = withContext(main, [&](auto& c) { c.calibrationTransform1 = absent; c.calibrationTransform2 = absent; });
        const auto state = deriveFrameColorTransform(frame, PreviewColorMode::Auto);
        assert(state.source == "DUAL_ILLUMINANT_FORWARD_POST_WB");
        assertNeutralInvariant(frame, state);
    }
    // Placeholder data (sRGB forward matrix, no colour matrix): use the ISP's
    // colour correction when it carries real colour, otherwise say identity.
    {
        const std::array<float,9> srgbD50{0.4360747f,0.3850649f,0.1430804f,0.2225045f,0.7168786f,
                                          0.0606169f,0.0139322f,0.0971045f,0.7141733f};
        const auto frame = withContext(main, [&](auto& c) {
            c.colorTransform1 = absent; c.colorTransform2 = absent;
            c.forwardMatrix1 = matrix(srgbD50); c.forwardMatrix2 = matrix(srgbD50); });
        const auto bare = deriveFrameColorTransform(frame, PreviewColorMode::Auto);
        assert(bare.source == "NO_COLOR_CALIBRATION_IDENTITY");

        auto withIsp = frame;
        withIsp.colorCorrectionTransform = matrix({1.6f,-0.5f,-0.1f,-0.2f,1.5f,-0.3f,0.0f,-0.6f,1.6f});
        const auto isp = deriveFrameColorTransform(withIsp, PreviewColorMode::Auto);
        assert(isp.source == "ISP_COLOR_CORRECTION_FALLBACK");
        const auto white = math::multiply(isp.cameraToLinearSrgbRowMajor, std::array<float,3>{1, 1, 1});
        assert(near(white[0], 1.0f, 1e-5f) && near(white[1], 1.0f, 1e-5f) && near(white[2], 1.0f, 1e-5f));

        auto identityIsp = frame;
        identityIsp.colorCorrectionTransform = matrix({1,0,0,0,1,0,0,0,1});
        assert(deriveFrameColorTransform(identityIsp, PreviewColorMode::Auto).source == "NO_COLOR_CALIBRATION_IDENTITY");
    }

    // DNG temperature/tint (dng_temperature) both ways; positive tint = above the locus (greenish light).
    for (float t : {2400.0f, 3200.0f, 5000.0f, 6500.0f, 9000.0f})
        for (float tint : {-40.0f, 0.0f, 25.0f}) {
            const auto back = math::dngTemperatureTint(math::xyFromDngTemperatureTint(t, tint));
            assert(back && near(back->temperatureKelvin, t, t * 1e-4f) && near(back->tint, tint, 0.05f));
        }
    {
        const auto onLocus = math::xyFromDngTemperatureTint(5000, 0);
        const auto above = math::dngTemperatureTint({onLocus.x, onLocus.y + 0.01f, true});
        assert(above && above->tint > 0);
    }

    // Only one forward matrix of two: the DNG SDK still takes the forward path with it.
    {
        const auto frame = withContext(main, [&](auto& c) { c.forwardMatrix2 = absent; });
        const auto state = deriveFrameColorTransform(frame, PreviewColorMode::Auto);
        assert(state.source == "DUAL_ILLUMINANT_FORWARD_POST_WB");
        assertNeutralInvariant(frame, state);
    }

    // WB readout and Manual WB share the render's solve: the readout's white is
    // the render's white, and a temperature/tint round-trips through a lens.
    {
        const auto& cal = main.cameraContext->color;
        const auto readout = estimateWbDisplayTempTint(main.neutralColorPoint, cal);
        assert(readout);
        assert(std::abs((*readout)[0] - int(std::lround(mainState.estimatedCctKelvin))) <= 1);
        for (auto [t, tint] : {std::array<int,2>{5200, 7}, {3100, -12}, {7400, 20}}) {
            const auto neutral = cameraNeutralForWbTempTint(t, tint, cal);
            assert(neutral);
            const auto back = estimateWbDisplayTempTint(*neutral, cal);
            assert(back && std::abs((*back)[0] - t) <= 2 && std::abs((*back)[1] - tint) <= 1);
        }
        // Single illuminant and missing calibration matrices still give a readout.
        const auto single = withContext(main, [&](auto& c) {
            c.colorTransform2 = absent; c.calibrationTransform1 = absent; c.calibrationTransform2 = absent; });
        assert(estimateWbDisplayTempTint(main.neutralColorPoint, single.cameraContext->color));
        assert(!estimateWbDisplayTempTint(main.neutralColorPoint, rawrcam::metadata::StaticColorCalibration{}));
    }

    const auto f1 = deriveFrameColorTransform(wide, PreviewColorMode::Forward1);
    const auto f2 = deriveFrameColorTransform(wide, PreviewColorMode::Forward2);
    assert(f1.source == "FORWARD_MATRIX1_POST_WB_DIAGNOSTIC");
    assert(f2.source == "FORWARD_MATRIX2_POST_WB_DIAGNOSTIC");

    // DEF-003: singular Camera2 colour matrices fall back to an invertible
    // identity transform with an explicit source instead of reaching render
    // stages as a degenerate matrix.
    {
        auto result = wideFixture();
        result.colorCorrectionTransform = matrix({1, 0, 0, 2, 0, 0, 0, 1, 1});
        const auto state = deriveFrameColorTransform(result, PreviewColorMode::Result);
        assert(state.source == "COLOR_CORRECTION_TRANSFORM_RESULT_DIAGNOSTIC_SINGULAR_FALLBACK");
        assert(math::inverse(state.cameraToLinearSrgbRowMajor).has_value());
        const auto identity = math::identity3();
        for (size_t i = 0; i < 9; ++i) assert(near(state.cameraToLinearSrgbRowMajor[i], identity[i], 1e-6f));
    }
    {
        auto singularEndpoint = wideFixture();
        auto singularContext =
            std::make_shared<rawrcam::metadata::CameraContextMetadata>(*singularEndpoint.cameraContext);
        const auto rank2 = matrix({1, 0, 0, 0, 1, 0, 0, 0, 0});
        singularContext->color.forwardMatrix1 = rank2;
        singularEndpoint.cameraContext = singularContext;
        const auto diag = deriveFrameColorTransform(singularEndpoint, PreviewColorMode::Forward1);
        assert(diag.source == "FORWARD_MATRIX1_POST_WB_DIAGNOSTIC_SINGULAR_FALLBACK");
        assert(math::inverse(diag.cameraToLinearSrgbRowMajor).has_value());
        singularContext->color.forwardMatrix2 = rank2;
        const auto autoState = deriveFrameColorTransform(singularEndpoint, PreviewColorMode::Auto);
        assert(autoState.source == "SINGULAR_COLOR_CALIBRATION_IDENTITY");
        assert(math::inverse(autoState.cameraToLinearSrgbRowMajor).has_value());
        const auto identity = math::identity3();
        for (size_t i = 0; i < 9; ++i) assert(near(autoState.cameraToLinearSrgbRowMajor[i], identity[i], 1e-6f));
        const auto diag2 = deriveFrameColorTransform(singularEndpoint, PreviewColorMode::Forward2);
        assert(diag2.source == "FORWARD_MATRIX2_POST_WB_DIAGNOSTIC_SINGULAR_FALLBACK");
    }
    // Missing forward data is reported as unavailable, not singular, and keeps
    // the identity fallback.
    {
        const auto missingForward = withContext(wide, [&](auto& c) { c.forwardMatrix1 = absent; });
        const auto state = deriveFrameColorTransform(missingForward, PreviewColorMode::Forward1);
        assert(state.source == "FORWARD_MATRIX1_POST_WB_DIAGNOSTIC_UNAVAILABLE");
        const auto identity = math::identity3();
        for (size_t i = 0; i < 9; ++i) assert(near(state.cameraToLinearSrgbRowMajor[i], identity[i], 1e-6f));

        auto zeroWb = wideFixture();
        zeroWb.colorCorrectionGainsRggb = {0, 0, 0, 0};
        const auto wbState = deriveFrameColorTransform(zeroWb, PreviewColorMode::Forward2);
        assert(wbState.source == "FORWARD_MATRIX2_POST_WB_DIAGNOSTIC_UNAVAILABLE");
    }
    // A singular Camera2 colour matrix (ColorMatrix1/2) fails in neutralToXy
    // and is still reported as a singular calibration.
    {
        auto singularColor = wideFixture();
        auto context = std::make_shared<rawrcam::metadata::CameraContextMetadata>(*singularColor.cameraContext);
        context->color.colorTransform1 = matrix({1, 0, 0, 0, 1, 0, 0, 0, 0});
        context->color.colorTransform2 = absent;
        singularColor.cameraContext = context;
        const auto state = deriveFrameColorTransform(singularColor, PreviewColorMode::Auto);
        assert(state.source == "SINGULAR_COLOR_CALIBRATION_IDENTITY");
        const auto identity = math::identity3();
        for (size_t i = 0; i < 9; ++i) assert(near(state.cameraToLinearSrgbRowMajor[i], identity[i], 1e-6f));
    }
    // The lens's colour matrix choice. A 17 Ultra Tele frame: one forward matrix for both lights and a real
    // per-frame colour transform from the camera.
    {
        const auto oneCalibration = [&](const char* choice, bool identicalForward, bool validTransform) {
            auto frame = teleFixture();
            auto context = std::make_shared<rawrcam::metadata::CameraContextMetadata>(*frame.cameraContext);
            if (identicalForward) context->color.forwardMatrix2 = context->color.forwardMatrix1;
            context->colourMatrix = choice;
            frame.cameraContext = context;
            if (validTransform)
                frame.colorCorrectionTransform = matrix({1.703125f, -0.6328125f, -0.0703125f, -0.109375f, 1.0078125f,
                                                         0.1015625f, 0.109375f, -0.7890625f, 1.671875f});
            return deriveFrameColorTransform(frame, PreviewColorMode::Auto);
        };
        const auto rowSums = [](const FrameColorTransform& s) {
            for (size_t r = 0; r < 3; ++r) {
                const auto& m = s.cameraToLinearSrgbRowMajor;
                assert(near(m[r * 3] + m[r * 3 + 1] + m[r * 3 + 2], 1.0f, 1e-4f));
            }
        };
        const auto hal = oneCalibration("auto", true, true);
        assert(hal.source == "ISP_COLOR_CORRECTION_ONE_CALIBRATION");
        rowSums(hal);
        assert(oneCalibration("auto", false, true).source == "DUAL_ILLUMINANT_FORWARD_POST_WB");
        assert(oneCalibration("dng", true, true).source == "DUAL_ILLUMINANT_FORWARD_POST_WB" ||
               oneCalibration("dng", true, true).source == "SINGLE_ILLUMINANT_FORWARD_POST_WB");
        const auto chosen = oneCalibration("hal", false, true);
        assert(chosen.source == "ISP_COLOR_CORRECTION_LENS_CHOICE");
        rowSums(chosen);
        // An unusable transform (absent here) falls back to the DNG solve for every choice.
        assert(oneCalibration("hal", true, false).source == "DUAL_ILLUMINANT_FORWARD_POST_WB" ||
               oneCalibration("hal", true, false).source == "SINGLE_ILLUMINANT_FORWARD_POST_WB");
        assert(oneCalibration("auto", true, false).source != "ISP_COLOR_CORRECTION_ONE_CALIBRATION");
    }
    // STAR TRAILS' fixed daylight white: a 17 Ultra 1x frame the camera's AWB took for lamp light.
    {
        auto frame = fixture("2", "1x", 4096, 3072,
                             {0.8516f, -0.1875f, -0.1328f, -0.4062f, 1.3672f, 0.0156f, -0.0625f, 0.3281f, 0.3984f},
                             {1.3047f, -0.5156f, -0.2188f, -0.5312f, 1.5547f, 0.0703f, -0.0391f, 0.1719f, 0.6953f},
                             {1.0156f, 0, 0, 0, 1, 0, 0, 0, 0.9688f}, {1.0156f, 0, 0, 0, 1, 0, 0, 0, 0.9688f},
                             {0.6172f, 0.125f, 0.2266f, 0.1875f, 0.7656f, 0.0469f, -0.0391f, -0.4531f, 1.3203f},
                             {0.6172f, 0.125f, 0.2266f, 0.1875f, 0.7656f, 0.0469f, -0.0391f, -0.4531f, 1.3203f},
                             {1.4365f, 1, 1, 2.5537f}, {0.6961f, 1, 0.3916f});
        frame.awbMode = 1;
        frame.colorCorrectionTransform = matrix({1.65f, -0.88f, 0.23f, -0.07f, 1.0f, 0.07f, 0.02f, -0.88f, 1.86f});
        const auto before = deriveFrameColorTransform(frame, PreviewColorMode::Auto);
        assert(rawrcam::color::setDaylightWhite(frame, 5500.0f));
        const auto& g = frame.colorCorrectionGainsRggb;
        assert(near(g[0], 1.96f, 0.05f) && g[1] == 1.0f && near(g[3], 1.59f, 0.05f));
        assert(near(frame.neutralColorPoint[0] * g[0], 1.0f, 1e-4f) && near(frame.neutralColorPoint[2] * g[3], 1.0f, 1e-4f));
        const auto after = deriveFrameColorTransform(frame, PreviewColorMode::Auto);
        assert(near(after.baselineWbRggb[0], g[0], 1e-6f) && near(after.baselineWbRggb[3], g[3], 1e-6f));
        assert(after.source == before.source);
        // Without a calibration the frame stays as it was.
        rawrcam::metadata::FrameMetadataSnapshot bare{};
        assert(!rawrcam::color::setDaylightWhite(bare, 5500.0f));
        assert(bare.colorCorrectionGainsRggb[0] == 1.0f);
    }
    return 0;
}
