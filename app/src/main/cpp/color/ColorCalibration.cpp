#include "color/ColorCalibration.h"

#include <cmath>
#include <optional>
#include <sstream>

#include "color/ColorMath.h"

namespace rawrcam::color {
namespace {
using math::Matrix3;
using math::Vec3;

bool nearlyIdentity(const Matrix3& m) {
    const Matrix3 id = math::identity3();
    for (size_t i = 0; i < 9; ++i)
        if (std::abs(m[i] - id[i]) > 1.0e-4f) return false;
    return true;
}

bool finiteInvertible(const Matrix3& matrix) {
    const auto inverse = math::inverse(matrix);
    if (!inverse) return false;
    for (float value : *inverse)
        if (!std::isfinite(value)) return false;
    return true;
}

Vec3 frameCameraNeutral(const metadata::FrameMetadataSnapshot& f) {
    // With AWB off (Manual WB) the render's white is the requested gains. The
    // HAL's neutral point there is its own AWB guess, not our white; using it
    // left a colour cast that ignored the Manual WB. Same rule as AsShotNeutral
    // in DngMetadataAdapter, so the JPEG matches the DNG.
    const bool manualWb = f.awbMode == 0;
    if (f.hasNeutralColorPoint && !manualWb) {
        return {f.neutralColorPoint[0], f.neutralColorPoint[1], f.neutralColorPoint[2]};
    }
    const float greenGain = 0.5f * (f.colorCorrectionGainsRggb[1] + f.colorCorrectionGainsRggb[2]);
    const Vec3 gains{f.colorCorrectionGainsRggb[0], greenGain, f.colorCorrectionGainsRggb[3]};
    return {gains[0] > 1.0e-8f ? 1.0f / gains[0] : 1.0f, gains[1] > 1.0e-8f ? 1.0f / gains[1] : 1.0f,
            gains[2] > 1.0e-8f ? 1.0f / gains[2] : 1.0f};
}

Vec3 rawPreviewRgbGains(const std::array<float, 4>& wb) { return {wb[0], 0.5f * (wb[1] + wb[2]), wb[3]}; }

struct DngSolution {
    math::DngColorSpecResult spec;
    Matrix3 cameraToLinearSrgbAfterWb = math::identity3();
};

// The phone's DNG calibration through the DNG SDK colour spec. A placeholder
// forward matrix (sRGB primaries, no calibration) counts as absent, so the
// colour-matrix path runs instead, as for a DNG without forward matrices.
std::optional<DngSolution> solveDng(const metadata::FrameMetadataSnapshot& f, const std::array<float, 4>& wb,
                                    bool* singular = nullptr) {
    if (!f.cameraContext) return std::nullopt;
    const auto in = dngColorSpecInput(f.cameraContext->color);
    const auto spec = math::solveDngColorSpec(in, frameCameraNeutral(f), singular);
    if (!spec) return std::nullopt;
    // raw_preview has already multiplied the individual camera RGB by the
    // supplied WB gains, so compose their inverse: the DNG transform expects
    // unbalanced camera RGB.
    const auto inverseAppliedWb = math::inverseDiagonal(rawPreviewRgbGains(wb));
    if (!inverseAppliedWb) return std::nullopt;
    const Matrix3 d50ToLinearSrgb = math::multiply(math::kXyzD65ToLinearSrgb, math::kD50ToD65Bradford);
    DngSolution out{*spec, math::multiply(d50ToLinearSrgb, math::multiply(spec->cameraToXyzD50, *inverseAppliedWb))};
    if (!finiteInvertible(out.cameraToLinearSrgbAfterWb)) {
        if (singular) *singular = true;
        return std::nullopt;
    }
    return out;
}

bool farFromIdentity(const Matrix3& m, float tolerance) {
    const Matrix3 id = math::identity3();
    for (size_t i = 0; i < 9; ++i)
        if (std::abs(m[i] - id[i]) > tolerance) return true;
    return false;
}

// Both forward matrices present and equal: the phone publishes one calibration for both lights, so the DNG
// colour spec cannot adapt to the scene's light. Placeholder (sRGB-primary) matrices do not count.
bool forwardMatricesIdentical(const metadata::StaticColorCalibration& c) {
    if (!c.forwardMatrix1.valid || !c.forwardMatrix2.valid) return false;
    if (math::isSrgbPlaceholderForwardMatrix(c.forwardMatrix1.rowMajor)) return false;
    for (size_t i = 0; i < 9; ++i)
        if (std::abs(c.forwardMatrix1.rowMajor[i] - c.forwardMatrix2.rowMajor[i]) > 1.0e-4f) return false;
    return true;
}

// The ISP's per-frame colour correction (Camera2 COLOR_CORRECTION_TRANSFORM),
// usable only when it carries real colour: finite, not identity, more than a
// diagonal plus a stray term. Rows are normalised so white stays white.
std::optional<Matrix3> ispColorCorrection(const metadata::FrameMetadataSnapshot& f) {
    if (!f.colorCorrectionTransform.valid) return std::nullopt;
    const Matrix3& m = f.colorCorrectionTransform.rowMajor;
    int nonZero = 0;
    for (float v : m) {
        if (!std::isfinite(v)) return std::nullopt;
        if (std::abs(v) > 1.0e-3f) ++nonZero;
    }
    if (nonZero <= 4 || !farFromIdentity(m, 0.05f)) return std::nullopt;
    Matrix3 out = m;
    for (size_t r = 0; r < 3; ++r) {
        const float sum = m[r * 3] + m[r * 3 + 1] + m[r * 3 + 2];
        if (!(sum > 0.05f) || !std::isfinite(sum)) return std::nullopt;
        for (size_t col = 0; col < 3; ++col) out[r * 3 + col] = m[r * 3 + col] / sum;
    }
    if (!math::inverse(out)) return std::nullopt;
    return out;
}

std::optional<Matrix3> endpointForwardToLinearSrgbAfterWb(const metadata::FrameMetadataSnapshot& f,
                                                           const std::array<float, 4>& wb, bool second,
                                                           bool* singular = nullptr) {
    if (!f.cameraContext) return std::nullopt;
    const auto& c = f.cameraContext->color;
    const auto& forward = second ? c.forwardMatrix2 : c.forwardMatrix1;
    const auto& calibration = second ? c.calibrationTransform2 : c.calibrationTransform1;
    if (!forward.valid || !calibration.valid) return std::nullopt;
    const auto individualToReference = math::inverse(calibration.rowMajor);
    if (!individualToReference) {
        if (singular) *singular = true;
        return std::nullopt;
    }

    const Vec3 neutral = frameCameraNeutral(f);
    const Vec3 referenceNeutral = math::multiply(*individualToReference, neutral);
    const auto invReferenceNeutral = math::inverseDiagonal(referenceNeutral);
    const auto invAppliedWb = math::inverseDiagonal(rawPreviewRgbGains(wb));
    if (!invReferenceNeutral || !invAppliedWb) return std::nullopt;

    const Matrix3 cameraToD50AfterWb =
        math::multiply(math::normalizeForwardMatrix(forward.rowMajor),
                       math::multiply(*invReferenceNeutral, math::multiply(*individualToReference, *invAppliedWb)));
    const Matrix3 result =
        math::multiply(math::multiply(math::kXyzD65ToLinearSrgb, math::kD50ToD65Bradford), cameraToD50AfterWb);
    if (!finiteInvertible(result)) {
        if (singular) *singular = true;
        return std::nullopt;
    }
    return result;
}

}  // namespace

PreviewColorMode parsePreviewColorMode(const std::string& mode) {
    if (mode == "result") return PreviewColorMode::Result;
    if (mode == "forward1") return PreviewColorMode::Forward1;
    if (mode == "forward2") return PreviewColorMode::Forward2;
    if (mode == "identity") return PreviewColorMode::Identity;
    if (mode == "neutral_wb") return PreviewColorMode::NeutralWb;
    return PreviewColorMode::Auto;
}

FrameColorTransform deriveFrameColorTransform(const metadata::FrameMetadataSnapshot& f, PreviewColorMode mode) {
    FrameColorTransform out{};
    if (!f.cameraContext) {
        out.source = "MISSING_CAMERA_CONTEXT";
        return out;
    }

    out.baselineWbRggb =
        mode == PreviewColorMode::NeutralWb ? std::array<float, 4>{1, 1, 1, 1} : f.colorCorrectionGainsRggb;

    if (mode == PreviewColorMode::Identity) {
        out.cameraToLinearSrgbRowMajor = math::identity3();
        out.source = "IDENTITY_DIAGNOSTIC";
        return out;
    }

    if (mode == PreviewColorMode::Result && f.colorCorrectionTransform.valid &&
        !nearlyIdentity(f.colorCorrectionTransform.rowMajor)) {
        if (finiteInvertible(f.colorCorrectionTransform.rowMajor)) {
            out.cameraToLinearSrgbRowMajor = f.colorCorrectionTransform.rowMajor;
            out.source = "COLOR_CORRECTION_TRANSFORM_RESULT_DIAGNOSTIC";
        } else {
            out.cameraToLinearSrgbRowMajor = math::identity3();
            out.source = "COLOR_CORRECTION_TRANSFORM_RESULT_DIAGNOSTIC_SINGULAR_FALLBACK";
        }
        return out;
    }

    if (mode == PreviewColorMode::Forward1 || mode == PreviewColorMode::NeutralWb) {
        bool singular = false;
        if (const auto matrix = endpointForwardToLinearSrgbAfterWb(f, out.baselineWbRggb, false, &singular)) {
            out.cameraToLinearSrgbRowMajor = *matrix;
            out.source = "FORWARD_MATRIX1_POST_WB_DIAGNOSTIC";
        } else {
            out.cameraToLinearSrgbRowMajor = math::identity3();
            out.source = singular ? "FORWARD_MATRIX1_POST_WB_DIAGNOSTIC_SINGULAR_FALLBACK"
                                  : "FORWARD_MATRIX1_POST_WB_DIAGNOSTIC_UNAVAILABLE";
        }
        return out;
    }
    if (mode == PreviewColorMode::Forward2) {
        bool singular = false;
        if (const auto matrix = endpointForwardToLinearSrgbAfterWb(f, out.baselineWbRggb, true, &singular)) {
            out.cameraToLinearSrgbRowMajor = *matrix;
            out.source = "FORWARD_MATRIX2_POST_WB_DIAGNOSTIC";
        } else {
            out.cameraToLinearSrgbRowMajor = math::identity3();
            out.source = singular ? "FORWARD_MATRIX2_POST_WB_DIAGNOSTIC_SINGULAR_FALLBACK"
                                  : "FORWARD_MATRIX2_POST_WB_DIAGNOSTIC_UNAVAILABLE";
        }
        return out;
    }

    // The lens's colour matrix choice. "hal" uses the camera's colour transform of this frame; "auto" does
    // when the phone ships one forward matrix for both lights (no real two-light calibration), as the
    // DNG-spec solve then has nothing to interpolate. Both fall through to the DNG solve when the frame's
    // transform is unusable. A DCP's calibration is the user's own choice and always renders.
    {
        const std::string& choice = f.cameraContext->colourMatrix;
        const bool dcp = f.cameraContext->dcpProfile != nullptr;
        const bool halWanted = choice == "hal" || (choice != "dng" && forwardMatricesIdentical(f.cameraContext->color));
        if (halWanted && !dcp) {
            if (const auto isp = ispColorCorrection(f)) {
                out.cameraToLinearSrgbRowMajor = *isp;
                out.source = choice == "hal" ? "ISP_COLOR_CORRECTION_LENS_CHOICE" : "ISP_COLOR_CORRECTION_ONE_CALIBRATION";
                return out;
            }
        }
    }

    bool singular = false;
    const auto solution = solveDng(f, out.baselineWbRggb, &singular);
    // No real calibration: the DNG transform collapses to identity (camera RGB
    // shown as sRGB, visibly dull) or cannot be solved. Use the ISP's own
    // per-frame colour correction instead; never stay at identity silently.
    const bool uncalibrated = !solution || !farFromIdentity(solution->cameraToLinearSrgbAfterWb, 0.05f);
    if (uncalibrated) {
        if (const auto isp = ispColorCorrection(f)) {
            out.cameraToLinearSrgbRowMajor = *isp;
            out.source = "ISP_COLOR_CORRECTION_FALLBACK";
            return out;
        }
    }
    if (solution) {
        const auto& spec = solution->spec;
        out.cameraToLinearSrgbRowMajor = solution->cameraToLinearSrgbAfterWb;
        out.source = uncalibrated                  ? "DNG_UNCALIBRATED_IDENTITY"
                     : !spec.forwardMatrixPath     ? (spec.dualIlluminant ? "DUAL_ILLUMINANT_COLOR_MATRIX_POST_WB"
                                                                          : "SINGLE_ILLUMINANT_COLOR_MATRIX_POST_WB")
                     : spec.dualIlluminant         ? "DUAL_ILLUMINANT_FORWARD_POST_WB"
                                                   : "SINGLE_ILLUMINANT_FORWARD_POST_WB";
        out.hasEstimatedWhite = true;
        out.estimatedWhiteX = spec.white.x;
        out.estimatedWhiteY = spec.white.y;
        out.estimatedCctKelvin = spec.temperatureKelvin;
        out.calibrationWeight1 = spec.weight1;
        return out;
    }

    if (singular) {
        out.cameraToLinearSrgbRowMajor = math::identity3();
        out.source = "SINGULAR_COLOR_CALIBRATION_IDENTITY";
    } else {
        out.source = "NO_COLOR_CALIBRATION_IDENTITY";
    }
    return out;
}

bool setDaylightWhite(metadata::FrameMetadataSnapshot& f, float kelvin) {
    if (!f.cameraContext || !(kelvin >= 4000.0f && kelvin <= 7000.0f)) return false;
    // CIE daylight locus, 4000 to 7000 K.
    const double t = 1000.0 / double(kelvin);
    const double x = 0.244063 + 0.09911 * t + 2.9678 * t * t - 4.6070 * t * t * t;
    const double y = -3.0 * x * x + 2.870 * x - 0.275;
    const auto neutral = math::dngCameraNeutralForWhite(dngColorSpecInput(f.cameraContext->color),
                                                        {static_cast<float>(x), static_cast<float>(y), true});
    if (!neutral) return false;
    const float r = 1.0f / (*neutral)[0], b = 1.0f / (*neutral)[2];
    if (!std::isfinite(r) || !std::isfinite(b) || r < 1.0f || b < 1.0f || r > 4.0f || b > 4.0f) return false;
    f.neutralColorPoint = {(*neutral)[0], 1.0f, (*neutral)[2]};
    f.hasNeutralColorPoint = true;
    f.colorCorrectionGainsRggb = {r, 1.0f, 1.0f, b};
    return true;
}

std::string describe(const FrameColorTransform& state, const metadata::FrameMetadataSnapshot& frameMetadata) {
    std::ostringstream s;
    s << "PREVIEW_COLOR_STATE generation="
      << (frameMetadata.cameraContext ? frameMetadata.cameraContext->cameraContextGeneration : 0)
      << " frameOrdinal=" << frameMetadata.frameOrdinal << " timestampNs=" << frameMetadata.timestampNs
      << " cameraId=" << (frameMetadata.cameraContext ? frameMetadata.cameraContext->cameraId : std::string("<null>"))
      << " source=" << state.source << " wbAppliedByRawPreview=" << state.baselineWbAppliedByRawPreview << " wbRggb=["
      << state.baselineWbRggb[0] << ',' << state.baselineWbRggb[1] << ',' << state.baselineWbRggb[2] << ','
      << state.baselineWbRggb[3] << ']';
    if (state.hasEstimatedWhite) {
        s << " estimatedWhiteXY=[" << state.estimatedWhiteX << ',' << state.estimatedWhiteY << ']'
          << " estimatedCctK=" << state.estimatedCctKelvin << " calibrationWeight1=" << state.calibrationWeight1;
    }
    s << " sensorToLinearSrgbRowMajor=[";
    for (size_t i = 0; i < state.cameraToLinearSrgbRowMajor.size(); ++i) {
        if (i) s << ',';
        s << state.cameraToLinearSrgbRowMajor[i];
    }
    s << ']';
    return s.str();
}

}  // namespace rawrcam::color
