#include "color/ColorMath.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace rawrcam::color::math {
namespace {

constexpr float kMinPositive = 1.0e-8f;

Xy planckianXy(float temperatureKelvin) {
    const double t = std::clamp(static_cast<double>(temperatureKelvin), 1667.0, 25000.0);
    double x = 0.0;
    if (t < 4000.0) {
        x = -0.2661239e9 / (t * t * t) - 0.2343580e6 / (t * t) + 0.8776956e3 / t + 0.179910;
    } else {
        x = -3.0258469e9 / (t * t * t) + 2.1070379e6 / (t * t) + 0.2226347e3 / t + 0.240390;
    }

    double y = 0.0;
    if (t < 2222.0) {
        y = -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683;
    } else if (t < 4000.0) {
        y = -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867;
    } else {
        y = 3.0817580 * x * x * x - 5.87338670 * x * x + 3.75112997 * x - 0.37001483;
    }
    return Xy{static_cast<float>(x), static_cast<float>(y), true};
}

std::array<double, 2> xyToUv1960(const Xy& xy) {
    const double denominator = -2.0 * xy.x + 12.0 * xy.y + 3.0;
    if (!xy.valid || std::abs(denominator) < 1.0e-12) {
        return {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    }
    return {4.0 * xy.x / denominator, 6.0 * xy.y / denominator};
}

double uvDistanceSquared(const Xy& a, const std::array<double, 2>& uvTarget) {
    const auto uv = xyToUv1960(a);
    if (!std::isfinite(uv[0]) || !std::isfinite(uv[1])) return std::numeric_limits<double>::infinity();
    const double du = uv[0] - uvTarget[0];
    const double dv = uv[1] - uvTarget[1];
    return du * du + dv * dv;
}

}  // namespace

std::array<float, 9> toColumnMajor(const Matrix3& matrix) {
    std::array<float, 9> out{};
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 3; ++x) out[x * 3 + y] = matrix[y * 3 + x];
    }
    return out;
}

Matrix3 identity3() { return {1, 0, 0, 0, 1, 0, 0, 0, 1}; }

Matrix3 multiply(const Matrix3& a, const Matrix3& b) {
    Matrix3 o{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            for (int k = 0; k < 3; ++k) {
                o[static_cast<size_t>(r * 3 + c)] +=
                    a[static_cast<size_t>(r * 3 + k)] * b[static_cast<size_t>(k * 3 + c)];
            }
        }
    }
    return o;
}

Vec3 multiply(const Matrix3& a, const Vec3& v) {
    return {a[0] * v[0] + a[1] * v[1] + a[2] * v[2], a[3] * v[0] + a[4] * v[1] + a[5] * v[2],
            a[6] * v[0] + a[7] * v[1] + a[8] * v[2]};
}

std::optional<Matrix3> inverse(const Matrix3& m) {
    const float a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8];
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::abs(det) < 1.0e-8f) return std::nullopt;
    const float q = 1.0f / det;
    return Matrix3{(e * i - f * h) * q, (c * h - b * i) * q, (b * f - c * e) * q,
                   (f * g - d * i) * q, (a * i - c * g) * q, (c * d - a * f) * q,
                   (d * h - e * g) * q, (b * g - a * h) * q, (a * e - b * d) * q};
}

Matrix3 interpolate(const Matrix3& a, const Matrix3& b, float weightA) {
    const float w = std::clamp(weightA, 0.0f, 1.0f);
    Matrix3 out{};
    for (size_t i = 0; i < out.size(); ++i) out[i] = w * a[i] + (1.0f - w) * b[i];
    return out;
}

Matrix3 diagonal(const Vec3& v) { return {v[0], 0, 0, 0, v[1], 0, 0, 0, v[2]}; }

std::optional<Matrix3> inverseDiagonal(const Vec3& v) {
    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]) || std::abs(v[0]) < kMinPositive ||
        std::abs(v[1]) < kMinPositive || std::abs(v[2]) < kMinPositive) {
        return std::nullopt;
    }
    return Matrix3{1.0f / v[0], 0, 0, 0, 1.0f / v[1], 0, 0, 0, 1.0f / v[2]};
}

Xy xyzToXy(const Vec3& xyz) {
    const float sum = xyz[0] + xyz[1] + xyz[2];
    if (!std::isfinite(sum) || sum <= kMinPositive) return {};
    const float x = xyz[0] / sum;
    const float y = xyz[1] / sum;
    if (!std::isfinite(x) || !std::isfinite(y) || x <= 0.0f || y <= 0.0f || x + y >= 1.0f) return {};
    return {x, y, true};
}

float correlatedColorTemperatureKelvin(const Xy& xy) {
    const auto uvTarget = xyToUv1960(xy);
    if (!std::isfinite(uvTarget[0]) || !std::isfinite(uvTarget[1])) return 0.0f;

    // Find the nearest point on an analytic Planckian locus in reciprocal
    // temperature space. This preserves tint/off-locus displacement while
    // giving the temperature coordinate needed for DNG-style interpolation.
    double lo = 1.0 / 25000.0;
    double hi = 1.0 / 1667.0;
    for (int iteration = 0; iteration < 48; ++iteration) {
        const double m1 = lo + (hi - lo) / 3.0;
        const double m2 = hi - (hi - lo) / 3.0;
        const double d1 = uvDistanceSquared(planckianXy(static_cast<float>(1.0 / m1)), uvTarget);
        const double d2 = uvDistanceSquared(planckianXy(static_cast<float>(1.0 / m2)), uvTarget);
        if (d1 < d2)
            hi = m2;
        else
            lo = m1;
    }
    const double reciprocal = 0.5 * (lo + hi);
    if (!(reciprocal > 0.0) || !std::isfinite(reciprocal)) return 0.0f;
    return static_cast<float>(1.0 / reciprocal);
}

float deltaUvFromPlanckian(const Xy& xy, float cctKelvin) {
    if (!xy.valid || !(cctKelvin > 0.0f) || !std::isfinite(cctKelvin)) {
        return std::numeric_limits<float>::quiet_NaN();
    }
    const auto uv = xyToUv1960(xy);
    const auto uvPlanck = xyToUv1960(planckianXy(cctKelvin));
    if (!std::isfinite(uv[0]) || !std::isfinite(uv[1]) || !std::isfinite(uvPlanck[0]) ||
        !std::isfinite(uvPlanck[1])) {
        return std::numeric_limits<float>::quiet_NaN();
    }
    return static_cast<float>(uv[1] - uvPlanck[1]);
}

Xy xyFromCctDuv(float cctKelvin, float duv) {
    if (!(cctKelvin > 0.0f) || !std::isfinite(cctKelvin) || !std::isfinite(duv)) return Xy{0.0f, 0.0f, false};
    const auto uv = xyToUv1960(planckianXy(cctKelvin));
    const double u = uv[0], v = uv[1] + duv;
    const double d = 2.0 * u - 8.0 * v + 4.0;
    if (!std::isfinite(u) || !std::isfinite(v) || std::abs(d) < 1.0e-12) return Xy{0.0f, 0.0f, false};
    return Xy{static_cast<float>(3.0 * u / d), static_cast<float>(2.0 * v / d), true};
}

std::optional<float> referenceIlluminantCctKelvin(int32_t illuminant) {
    // DNG SDK IlluminantToTemperature (nominal values, not measured CCTs).
    switch (illuminant) {
        case 3:   // Tungsten
        case 17:  // Standard light A
            return 2850.0f;
        case 24:  // ISO studio tungsten
            return 3200.0f;
        case 23:  // D50
            return 5000.0f;
        case 1:   // Daylight
        case 4:   // Flash
        case 9:   // Fine weather
        case 18:  // Standard light B
        case 20:  // D55
            return 5500.0f;
        case 10:  // Cloudy weather
        case 19:  // Standard light C
        case 21:  // D65
            return 6500.0f;
        case 11:  // Shade
        case 22:  // D75
            return 7500.0f;
        case 12:  // Daylight fluorescent
            return (5700.0f + 7100.0f) * 0.5f;
        case 13:  // Day white fluorescent
            return (4600.0f + 5500.0f) * 0.5f;
        case 2:   // Fluorescent
        case 14:  // Cool white fluorescent
            return (3800.0f + 4500.0f) * 0.5f;
        case 15:  // White fluorescent
            return (3250.0f + 3800.0f) * 0.5f;
        case 16:  // Warm white fluorescent
            return (2600.0f + 3250.0f) * 0.5f;
        default:
            return std::nullopt;
    }
}

float reciprocalTemperatureWeight1(float temperatureKelvin, float temperature1Kelvin, float temperature2Kelvin) {
    if (!(temperatureKelvin > 0.0f) || !(temperature1Kelvin > 0.0f) || !(temperature2Kelvin > 0.0f) ||
        std::abs(temperature1Kelvin - temperature2Kelvin) < 1.0e-4f) {
        return 1.0f;
    }
    const float invT = 1.0f / temperatureKelvin;
    const float inv1 = 1.0f / temperature1Kelvin;
    const float inv2 = 1.0f / temperature2Kelvin;
    const float denominator = inv1 - inv2;
    if (std::abs(denominator) < 1.0e-12f) return 1.0f;
    return std::clamp((invT - inv2) / denominator, 0.0f, 1.0f);
}


// ---- DNG colour spec (DNG SDK dng_color_spec / dng_temperature) ----
namespace {
using M3 = std::array<double, 9>;
using V3 = std::array<double, 3>;

constexpr double kD50x = 0.3457, kD50y = 0.3585;  // DNG PCS white (D50_xy_coord)

M3 toM3(const Matrix3& m) {
    M3 o{};
    for (size_t i = 0; i < 9; ++i) o[i] = m[i];
    return o;
}
Matrix3 toMatrix3(const M3& m) {
    Matrix3 o{};
    for (size_t i = 0; i < 9; ++i) o[i] = static_cast<float>(m[i]);
    return o;
}
M3 mul(const M3& a, const M3& b) {
    M3 o{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k) o[size_t(r * 3 + c)] += a[size_t(r * 3 + k)] * b[size_t(k * 3 + c)];
    return o;
}
V3 mul(const M3& a, const V3& v) {
    return {a[0] * v[0] + a[1] * v[1] + a[2] * v[2], a[3] * v[0] + a[4] * v[1] + a[5] * v[2],
            a[6] * v[0] + a[7] * v[1] + a[8] * v[2]};
}
std::optional<M3> inv(const M3& m) {
    const double a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8];
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::abs(det) < 1.0e-12) return std::nullopt;
    const double q = 1.0 / det;
    return M3{(e * i - f * h) * q, (c * h - b * i) * q, (b * f - c * e) * q, (f * g - d * i) * q, (a * i - c * g) * q,
              (c * d - a * f) * q, (d * h - e * g) * q, (b * g - a * h) * q, (a * e - b * d) * q};
}
M3 lerp(const M3& a, const M3& b, double weightA) {
    M3 o{};
    for (size_t i = 0; i < 9; ++i) o[i] = weightA * a[i] + (1.0 - weightA) * b[i];
    return o;
}
M3 diag(const V3& v) { return {v[0], 0, 0, 0, v[1], 0, 0, 0, v[2]}; }
constexpr M3 kIdentity{1, 0, 0, 0, 1, 0, 0, 0, 1};

// DNG SDK XYtoXYZ: pins the coordinate into a valid range first.
V3 xyToXyzPinned(double x, double y) {
    x = std::clamp(x, 0.000001, 0.999999);
    y = std::clamp(y, 0.000001, 0.999999);
    if (x + y > 0.999999) {
        const double scale = 0.999999 / (x + y);
        x *= scale;
        y *= scale;
    }
    return {x / y, 1.0, (1.0 - x - y) / y};
}
// DNG SDK XYZtoXY: non-positive sums fall back to D50.
std::array<double, 2> xyzToXyOrD50(const V3& v) {
    const double total = v[0] + v[1] + v[2];
    if (total > 0.0 && std::isfinite(total)) return {v[0] / total, v[1] / total};
    return {kD50x, kD50y};
}

// Robertson (1968) isotemperature table: {reciprocal megakelvin, u, v, isotherm slope}.
struct TempEntry {
    double r, u, v, t;
};
constexpr TempEntry kTempTable[31] = {
    {0, 0.18006, 0.26352, -0.24341},    {10, 0.18066, 0.26589, -0.25479},   {20, 0.18133, 0.26846, -0.26876},
    {30, 0.18208, 0.27119, -0.28539},   {40, 0.18293, 0.27407, -0.30470},   {50, 0.18388, 0.27709, -0.32675},
    {60, 0.18494, 0.28021, -0.35156},   {70, 0.18611, 0.28342, -0.37915},   {80, 0.18740, 0.28668, -0.40955},
    {90, 0.18880, 0.28997, -0.44278},   {100, 0.19032, 0.29326, -0.47888},  {125, 0.19462, 0.30141, -0.58204},
    {150, 0.19962, 0.30921, -0.70471},  {175, 0.20525, 0.31647, -0.84901},  {200, 0.21142, 0.32312, -1.0182},
    {225, 0.21807, 0.32909, -1.2168},   {250, 0.22511, 0.33439, -1.4512},   {275, 0.23247, 0.33904, -1.7298},
    {300, 0.24010, 0.34308, -2.0637},   {325, 0.24702, 0.34655, -2.4681},   {350, 0.25591, 0.34951, -2.9641},
    {375, 0.26400, 0.35200, -3.5814},   {400, 0.27218, 0.35407, -4.3633},   {425, 0.28039, 0.35577, -5.3762},
    {450, 0.28863, 0.35714, -6.7262},   {475, 0.29685, 0.35823, -8.5955},   {500, 0.30505, 0.35907, -11.324},
    {525, 0.31320, 0.35968, -15.628},   {550, 0.32129, 0.36011, -23.325},   {575, 0.32931, 0.36038, -40.770},
    {600, 0.33724, 0.36051, -116.45}};

double dngTemperature(double x, double y) {
    const double denominator = 1.5 - x + 6.0 * y;
    if (!(std::abs(denominator) > 1.0e-12)) return 0.0;
    const double u = 2.0 * x / denominator;
    const double v = 3.0 * y / denominator;
    double lastDt = 0.0;
    for (int index = 1; index <= 30; ++index) {
        double du = 1.0;
        double dv = kTempTable[index].t;
        const double len = std::sqrt(1.0 + dv * dv);
        du /= len;
        dv /= len;
        const double uu = u - kTempTable[index].u;
        const double vv = v - kTempTable[index].v;
        double dt = -uu * dv + vv * du;
        if (dt <= 0.0 || index == 30) {
            if (dt > 0.0) dt = 0.0;
            dt = -dt;
            const double f = index == 1 ? 0.0 : dt / (lastDt + dt);
            const double r = kTempTable[index - 1].r * f + kTempTable[index].r * (1.0 - f);
            return r > 0.0 ? 1.0e6 / r : 0.0;
        }
        lastDt = dt;
    }
    return 0.0;
}

// DNG SDK MapWhiteMatrix: linearised Bradford from white1 to white2, scaling pinned to [0.1, 10].
M3 mapWhiteMatrix(const std::array<double, 2>& white1, const std::array<double, 2>& white2) {
    constexpr M3 mb{0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
    V3 w1 = mul(mb, xyToXyzPinned(white1[0], white1[1]));
    V3 w2 = mul(mb, xyToXyzPinned(white2[0], white2[1]));
    for (auto* w : {&w1, &w2})
        for (auto& c : *w) c = std::max(c, 0.0);
    V3 a{};
    for (size_t i = 0; i < 3; ++i) a[i] = std::clamp(w1[i] > 0.0 ? w2[i] / w1[i] : 10.0, 0.1, 10.0);
    return mul(*inv(mb), mul(diag(a), mb));
}

bool usable(const std::optional<Matrix3>& m) {
    if (!m) return false;
    for (float v : *m)
        if (!std::isfinite(v)) return false;
    return true;
}
}  // namespace

float dngTemperatureKelvin(const Xy& xy) {
    if (!xy.valid) return 0.0f;
    return static_cast<float>(dngTemperature(xy.x, xy.y));
}

Matrix3 normalizeForwardMatrix(const Matrix3& forward) {
    const V3 pcs = xyToXyzPinned(kD50x, kD50y);
    const M3 m = toM3(forward);
    M3 out = m;
    for (size_t r = 0; r < 3; ++r) {
        const double rowSum = m[r * 3] + m[r * 3 + 1] + m[r * 3 + 2];
        if (!(std::abs(rowSum) > 1.0e-12) || !std::isfinite(rowSum)) return forward;
        for (size_t c = 0; c < 3; ++c) out[r * 3 + c] = m[r * 3 + c] * pcs[r] / rowSum;
    }
    return toMatrix3(out);
}

bool isSrgbPlaceholderForwardMatrix(const Matrix3& forward) {
    // sRGB -> XYZ(D50), the DNG-spec / Bradford-adapted primaries. HALs quantise
    // the placeholder to 1/64 steps (max error ~0.004).
    constexpr std::array<double, 9> kSrgbD50{0.4360747, 0.3850649, 0.1430804, 0.2225045, 0.7168786,
                                             0.0606169, 0.0139322, 0.0971045, 0.7141733};
    for (size_t i = 0; i < 9; ++i)
        if (!(std::abs(double(forward[i]) - kSrgbD50[i]) <= 0.01)) return false;
    return true;
}

namespace {

// dng_color_spec constructor + FindXYZtoCamera. Each endpoint's colour matrix
// is AnalogBalance * CameraCalibration * ColorMatrix before interpolation.
struct PreparedSpec {
    bool dual = false;
    double lowT = 5000.0, highT = 5000.0;  // endpoint "low" holds the lower temperature
    M3 xyzToCameraLow{}, xyzToCameraHigh{};
    M3 calibrationLow{}, calibrationHigh{};
    std::optional<M3> forwardLow, forwardHigh;
    M3 analog{};
    bool endpoint1IsLow = true;

    struct AtWhite {
        M3 xyzToCamera, calibration;
        std::optional<M3> forward;
        double temperature, weight1;
    };
    AtWhite at(double x, double y) const {
        const double temperature = dngTemperature(x, y);
        double g = 1.0;  // weight of the low-temperature endpoint
        if (dual) {
            if (temperature <= lowT) g = 1.0;
            else if (temperature >= highT) g = 0.0;
            else g = (1.0 / temperature - 1.0 / highT) / (1.0 / lowT - 1.0 / highT);
        }
        std::optional<M3> forward;
        if (forwardLow && forwardHigh) forward = lerp(*forwardLow, *forwardHigh, g);
        else if (forwardLow) forward = forwardLow;
        else if (forwardHigh) forward = forwardHigh;
        return {lerp(xyzToCameraLow, xyzToCameraHigh, g), lerp(calibrationLow, calibrationHigh, g), forward,
                temperature, endpoint1IsLow ? g : 1.0 - g};
    }
};

std::optional<PreparedSpec> prepare(const DngColorSpecInput& in) {
    if (!usable(in.colorMatrix1)) return std::nullopt;
    for (float v : in.analogBalance)
        if (!std::isfinite(v) || !(v > 0.0f)) return std::nullopt;
    PreparedSpec p;
    p.analog = diag({in.analogBalance[0], in.analogBalance[1], in.analogBalance[2]});
    const auto t1 = referenceIlluminantCctKelvin(in.illuminant1);
    const auto t2 = referenceIlluminantCctKelvin(in.illuminant2);
    p.dual = usable(in.colorMatrix2) && t1 && t2 && *t1 != *t2;
    const M3 cc1 = usable(in.cameraCalibration1) ? toM3(*in.cameraCalibration1) : kIdentity;
    const auto forward = [](const std::optional<Matrix3>& m) -> std::optional<M3> {
        if (!usable(m)) return std::nullopt;
        return toM3(normalizeForwardMatrix(*m));
    };
    const M3 xyz1 = mul(p.analog, mul(cc1, toM3(*in.colorMatrix1)));
    if (!p.dual) {
        p.xyzToCameraLow = p.xyzToCameraHigh = xyz1;
        p.calibrationLow = p.calibrationHigh = cc1;
        p.forwardLow = p.forwardHigh = forward(in.forwardMatrix1);
        return p;
    }
    const M3 cc2 = usable(in.cameraCalibration2) ? toM3(*in.cameraCalibration2) : kIdentity;
    const M3 xyz2 = mul(p.analog, mul(cc2, toM3(*in.colorMatrix2)));
    p.endpoint1IsLow = *t1 < *t2;
    p.lowT = std::min<double>(*t1, *t2);
    p.highT = std::max<double>(*t1, *t2);
    p.xyzToCameraLow = p.endpoint1IsLow ? xyz1 : xyz2;
    p.xyzToCameraHigh = p.endpoint1IsLow ? xyz2 : xyz1;
    p.calibrationLow = p.endpoint1IsLow ? cc1 : cc2;
    p.calibrationHigh = p.endpoint1IsLow ? cc2 : cc1;
    p.forwardLow = forward(p.endpoint1IsLow ? in.forwardMatrix1 : in.forwardMatrix2);
    p.forwardHigh = forward(p.endpoint1IsLow ? in.forwardMatrix2 : in.forwardMatrix1);
    return p;
}

// dng_color_spec::NeutralToXY.
std::optional<std::array<double, 2>> neutralToXy(const PreparedSpec& p, const V3& neutral) {
    std::array<double, 2> white{kD50x, kD50y};
    for (int pass = 0; pass < 30; ++pass) {
        const auto toCamera = inv(p.at(white[0], white[1]).xyzToCamera);
        if (!toCamera) return std::nullopt;
        auto next = xyzToXyOrD50(mul(*toCamera, neutral));
        if (std::abs(next[0] - white[0]) + std::abs(next[1] - white[1]) < 0.0000001) return next;
        if (pass == 29) {
            next[0] = (white[0] + next[0]) * 0.5;
            next[1] = (white[1] + next[1]) * 0.5;
        }
        white = next;
    }
    return white;
}

// dng_color_spec::SetWhiteXY camera white: max entry 1, pinned to [0.001, 1].
std::optional<V3> cameraWhiteAt(const PreparedSpec::AtWhite& w, const std::array<double, 2>& white) {
    V3 cameraWhite = mul(w.xyzToCamera, xyToXyzPinned(white[0], white[1]));
    const double maxWhite = std::max({cameraWhite[0], cameraWhite[1], cameraWhite[2]});
    if (!(maxWhite > 0.0) || !std::isfinite(maxWhite)) return std::nullopt;
    for (auto& c : cameraWhite) c = std::clamp(c / maxWhite, 0.001, 1.0);
    return cameraWhite;
}

constexpr double kTintScale = -3000.0;  // dng_temperature: uv distance -> tint units

}  // namespace

std::optional<DngColorSpecResult> solveDngColorSpec(const DngColorSpecInput& in, const Vec3& cameraNeutral,
                                                     bool* singular) {
    for (float v : cameraNeutral)
        if (!std::isfinite(v) || !(v > 0.0f)) return std::nullopt;
    const auto p = prepare(in);
    if (!p) return std::nullopt;
    const V3 neutral{cameraNeutral[0], cameraNeutral[1], cameraNeutral[2]};
    const auto found = neutralToXy(*p, neutral);
    if (!found) {
        // neutralToXy only fails when the white-dependent xyzToCamera matrix
        // is not invertible (ColorMatrix1/2 or its interpolated calibration).
        if (singular) *singular = true;
        return std::nullopt;
    }
    const auto white = *found;

    // SetWhiteXY.
    const auto w = p->at(white[0], white[1]);
    const auto cameraWhite = cameraWhiteAt(w, white);
    if (!cameraWhite) return std::nullopt;

    M3 cameraToPcs{};
    if (w.forward) {
        const auto individualToReference = inv(mul(p->analog, w.calibration));
        if (!individualToReference) return std::nullopt;
        const V3 referenceWhite = mul(*individualToReference, *cameraWhite);
        for (double c : referenceWhite)
            if (!(std::abs(c) > 1.0e-12)) return std::nullopt;
        const M3 invReferenceWhite = diag({1.0 / referenceWhite[0], 1.0 / referenceWhite[1], 1.0 / referenceWhite[2]});
        cameraToPcs = mul(*w.forward, mul(invReferenceWhite, *individualToReference));
    } else {
        M3 pcsToCamera = mul(w.xyzToCamera, mapWhiteMatrix({kD50x, kD50y}, white));
        const V3 atPcs = mul(pcsToCamera, xyToXyzPinned(kD50x, kD50y));
        const double scale = std::max({atPcs[0], atPcs[1], atPcs[2]});
        if (!(scale > 0.0) || !std::isfinite(scale)) return std::nullopt;
        for (auto& v : pcsToCamera) v /= scale;
        const auto inverted = inv(pcsToCamera);
        if (!inverted) {
            if (singular) *singular = true;
            return std::nullopt;
        }
        cameraToPcs = *inverted;
    }
    const auto cameraToPcsInverse = inv(cameraToPcs);
    if (!cameraToPcsInverse || !std::all_of(cameraToPcsInverse->begin(), cameraToPcsInverse->end(),
                                             [](double v) { return std::isfinite(v); })) {
        if (singular) *singular = true;
        return std::nullopt;
    }

    // Exposure convention of this app: the camera neutral lands at Y = 1.
    const double neutralY = mul(cameraToPcs, neutral)[1];
    if (!(neutralY > 0.0) || !std::isfinite(neutralY)) return std::nullopt;
    for (auto& v : cameraToPcs) v /= neutralY;
    for (double v : cameraToPcs)
        if (!std::isfinite(v)) return std::nullopt;

    DngColorSpecResult out;
    out.white = Xy{static_cast<float>(white[0]), static_cast<float>(white[1]), true};
    out.temperatureKelvin = static_cast<float>(w.temperature);
    out.weight1 = static_cast<float>(w.weight1);
    out.dualIlluminant = p->dual;
    out.forwardMatrixPath = w.forward.has_value();
    out.cameraToXyzD50 = toMatrix3(cameraToPcs);
    return out;
}

std::optional<Vec3> dngCameraNeutralForWhite(const DngColorSpecInput& in, const Xy& white) {
    if (!white.valid || !(white.y > 1.0e-6f)) return std::nullopt;
    const auto p = prepare(in);
    if (!p) return std::nullopt;
    const std::array<double, 2> xy{white.x, white.y};
    const auto cameraWhite = cameraWhiteAt(p->at(xy[0], xy[1]), xy);
    if (!cameraWhite || !((*cameraWhite)[1] > 0.0)) return std::nullopt;
    return Vec3{static_cast<float>((*cameraWhite)[0] / (*cameraWhite)[1]), 1.0f,
                static_cast<float>((*cameraWhite)[2] / (*cameraWhite)[1])};
}

std::optional<DngTemperatureTint> dngTemperatureTint(const Xy& xy) {
    // dng_temperature::Set_xy_coord.
    if (!xy.valid) return std::nullopt;
    const double denominator = 1.5 - xy.x + 6.0 * xy.y;
    if (!(std::abs(denominator) > 1.0e-12)) return std::nullopt;
    const double u = 2.0 * xy.x / denominator;
    const double v = 3.0 * xy.y / denominator;
    double lastDt = 0.0, lastDu = 0.0, lastDv = 0.0;
    for (int index = 1; index <= 30; ++index) {
        double du = 1.0;
        double dv = kTempTable[index].t;
        double len = std::sqrt(1.0 + dv * dv);
        du /= len;
        dv /= len;
        double uu = u - kTempTable[index].u;
        double vv = v - kTempTable[index].v;
        double dt = -uu * dv + vv * du;
        if (dt <= 0.0 || index == 30) {
            if (dt > 0.0) dt = 0.0;
            dt = -dt;
            const double f = index == 1 ? 0.0 : dt / (lastDt + dt);
            const double r = kTempTable[index - 1].r * f + kTempTable[index].r * (1.0 - f);
            if (!(r > 0.0)) return std::nullopt;
            uu = u - (kTempTable[index - 1].u * f + kTempTable[index].u * (1.0 - f));
            vv = v - (kTempTable[index - 1].v * f + kTempTable[index].v * (1.0 - f));
            du = du * (1.0 - f) + lastDu * f;
            dv = dv * (1.0 - f) + lastDv * f;
            len = std::sqrt(du * du + dv * dv);
            du /= len;
            dv /= len;
            return DngTemperatureTint{static_cast<float>(1.0e6 / r),
                                      static_cast<float>((uu * du + vv * dv) * kTintScale)};
        }
        lastDt = dt;
        lastDu = du;
        lastDv = dv;
    }
    return std::nullopt;
}

Xy xyFromDngTemperatureTint(float temperatureKelvin, float tint) {
    // dng_temperature::Get_xy_coord.
    if (!(temperatureKelvin > 0.0f) || !std::isfinite(tint)) return {};
    const double r = 1.0e6 / temperatureKelvin;
    const double offset = tint * (1.0 / kTintScale);
    for (int index = 0; index <= 29; ++index) {
        if (r < kTempTable[index + 1].r || index == 29) {
            const double f = (kTempTable[index + 1].r - r) / (kTempTable[index + 1].r - kTempTable[index].r);
            double u = kTempTable[index].u * f + kTempTable[index + 1].u * (1.0 - f);
            double v = kTempTable[index].v * f + kTempTable[index + 1].v * (1.0 - f);
            double uu1 = 1.0, vv1 = kTempTable[index].t;
            double uu2 = 1.0, vv2 = kTempTable[index + 1].t;
            const double len1 = std::sqrt(1.0 + vv1 * vv1);
            const double len2 = std::sqrt(1.0 + vv2 * vv2);
            uu1 /= len1;
            vv1 /= len1;
            uu2 /= len2;
            vv2 /= len2;
            double uu3 = uu1 * f + uu2 * (1.0 - f);
            double vv3 = vv1 * f + vv2 * (1.0 - f);
            const double len3 = std::sqrt(uu3 * uu3 + vv3 * vv3);
            uu3 /= len3;
            vv3 /= len3;
            u += uu3 * offset;
            v += vv3 * offset;
            const double d = u - 4.0 * v + 2.0;
            if (!(std::abs(d) > 1.0e-12)) return {};
            return Xy{static_cast<float>(1.5 * u / d), static_cast<float>(v / d), true};
        }
    }
    return {};
}

}  // namespace rawrcam::color::math
