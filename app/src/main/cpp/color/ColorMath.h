#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace rawrcam::color::math {

using Matrix3 = std::array<float, 9>;
using Vec3 = std::array<float, 3>;

struct Xy {
    float x = 0.0f;
    float y = 0.0f;
    bool valid = false;
};

Matrix3 identity3();
Matrix3 multiply(const Matrix3& a, const Matrix3& b);
Vec3 multiply(const Matrix3& a, const Vec3& v);
std::optional<Matrix3> inverse(const Matrix3& m);
Matrix3 interpolate(const Matrix3& a, const Matrix3& b, float weightA);
Matrix3 diagonal(const Vec3& v);
std::optional<Matrix3> inverseDiagonal(const Vec3& v);

Xy xyzToXy(const Vec3& xyz);
float correlatedColorTemperatureKelvin(const Xy& xy);

// Signed green-magenta displacement of [xy] from the Planckian locus at
// [cctKelvin], measured as (v - vPlanck) in CIE 1960 uv space. Positive is
// above the locus (greenish), mirroring the in-app tint convention where
// positive tint pushes green. Returns NaN when either input is degenerate.
float deltaUvFromPlanckian(const Xy& xy, float cctKelvin);
// Rawr 17U fork: the inverse of the two above, the xy at [cctKelvin] on the Planckian locus moved by [duv] in v.
Xy xyFromCctDuv(float cctKelvin, float duv);

// Android/DNG reference-illuminant values follow TIFF/EXIF LightSource IDs.
// Temperatures are those of Adobe's public DNG SDK (dng_camera_profile), so
// dual-illuminant weighting matches DNG readers. Unknown illuminants return nullopt.
std::optional<float> referenceIlluminantCctKelvin(int32_t illuminant);

// DNG-style reciprocal-temperature interpolation. Returns the weight for
// endpoint 1 and is valid regardless of endpoint ordering.
float reciprocalTemperatureWeight1(float temperatureKelvin, float temperature1Kelvin, float temperature2Kelvin);

// ---- DNG colour spec: DNG 1.6 spec chapter 6, as in Adobe's public DNG SDK ----

// Colour temperature of [xy] by Robertson's method (A. R. Robertson, JOSA 58,
// 1968; table in Wyszecki & Stiles, Color Science), as the DNG SDK computes it.
// 0 when degenerate.
float dngTemperatureKelvin(const Xy& xy);

// DNG SDK NormalizeForwardMatrix: rows rescaled so camera (1, 1, 1) maps to
// exactly D50. Returns the input unchanged when a row sum is unusable.
Matrix3 normalizeForwardMatrix(const Matrix3& forward);

// True for the sRGB-primaries placeholder some HALs publish as ForwardMatrix
// (sRGB -> XYZ D50, quantised to 1/64): no real calibration.
bool isSrgbPlaceholderForwardMatrix(const Matrix3& forward);

// One camera's DNG colour data. Absent tags stay std::nullopt; the solve
// applies the DNG defaults (identity calibration, single illuminant, colour
// matrix path when forward matrices are missing).
struct DngColorSpecInput {
    std::optional<Matrix3> colorMatrix1, colorMatrix2;              // XYZ -> reference camera
    std::optional<Matrix3> cameraCalibration1, cameraCalibration2;  // reference -> individual camera
    std::optional<Matrix3> forwardMatrix1, forwardMatrix2;          // balanced reference camera -> XYZ D50
    Vec3 analogBalance{1, 1, 1};
    int32_t illuminant1 = -1, illuminant2 = -1;  // EXIF LightSource codes
};

struct DngColorSpecResult {
    Xy white{};
    float temperatureKelvin = 0.0f;
    float weight1 = 1.0f;  // 1 => calibration set 1
    bool dualIlluminant = false;
    bool forwardMatrixPath = false;
    // Unbalanced individual-camera RGB -> XYZ(D50). Scaled so the given
    // camera neutral lands at Y = 1 (exposure is not this solve's job).
    Matrix3 cameraToXyzD50{};
};

// The DNG SDK's dng_color_spec: neutral -> white xy (iterated from D50),
// temperature-weighted calibration, then the forward-matrix or colour-matrix
// camera -> PCS transform. Sets [singular] when a required camera/color matrix
// is not finitely invertible.
std::optional<DngColorSpecResult> solveDngColorSpec(const DngColorSpecInput& input, const Vec3& cameraNeutral,
                                                     bool* singular = nullptr);

// The camera neutral (G = 1) under [white], from the colour matrices the same
// way SetWhiteXY finds the camera white. nullopt when the data cannot say.
std::optional<Vec3> dngCameraNeutralForWhite(const DngColorSpecInput& in, const Xy& white);

// dng_temperature: xy <-> (temperature, tint). Tint is in the DNG unit
// (uv distance along the isotherm x -3000); positive means the white lies
// above the Planckian locus (a greenish light, corrected towards magenta).
struct DngTemperatureTint {
    float temperatureKelvin = 0.0f;
    float tint = 0.0f;
};
std::optional<DngTemperatureTint> dngTemperatureTint(const Xy& xy);
Xy xyFromDngTemperatureTint(float temperatureKelvin, float tint);

constexpr Matrix3 kLinearSrgbToAcesAp1 = {0.613097f, 0.339523f, 0.047380f, 0.070194f, 0.916354f,
                                          0.013452f, 0.020616f, 0.109570f, 0.869815f};

std::array<float, 9> toColumnMajor(const Matrix3& matrix);

// Camera-to-working (ACEScg) transform in column-major order. Pure
// composition of the calibrated camera-to-linear-sRGB matrix with the fixed
// linear-sRGB to ACEScg matrix. Shared by the single-frame and MFSR still
// stages, which previously duplicated this expression.
inline std::array<float, 9> cameraToWorkingColumnMajor(const Matrix3& cameraToLinearSrgbRowMajor) {
    return toColumnMajor(multiply(kLinearSrgbToAcesAp1, cameraToLinearSrgbRowMajor));
}

constexpr Matrix3 kD50ToD65Bradford = {0.9555766f, -0.0230393f, 0.0631636f,  -0.0282895f, 1.0099416f,
                                       0.0210077f, 0.0122982f,  -0.0204830f, 1.3299098f};

constexpr Matrix3 kXyzD65ToLinearSrgb = {3.2404542f, -1.5371385f, -0.4985314f, -0.9692660f, 1.8760108f,
                                         0.0415560f, 0.0556434f,  -0.2040259f, 1.0572252f};

}  // namespace rawrcam::color::math
