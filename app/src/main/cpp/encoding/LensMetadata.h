#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rawrcam::encoding {

struct LensMetadata {
    std::string make;
    std::string model;
    std::optional<std::uint16_t> focalLength35mm;
};

struct LensIdentityOptics {
    std::optional<float> focalLengthMm;
    std::optional<float> maxAperture;
};

inline bool validLensNumber(float value) noexcept {
    return std::isfinite(value) && value > 0.0f;
}

inline std::optional<float> widestLensAperture(const std::vector<float>& apertures) {
    if (apertures.empty()) return std::nullopt;
    const float widest = *std::min_element(apertures.begin(), apertures.end());
    return validLensNumber(widest) ? std::optional<float>(widest) : std::nullopt;
}

inline LensIdentityOptics lensIdentityOptics(const std::vector<float>& focalLengthsMm,
                                            std::optional<float> widestAperture) {
    LensIdentityOptics optics;
    if (focalLengthsMm.size() != 1 || !validLensNumber(focalLengthsMm.front())) return optics;
    optics.focalLengthMm = focalLengthsMm.front();
    optics.maxAperture = widestAperture;
    return optics;
}

inline std::optional<std::array<double, 4>> lensSpecification(const std::vector<float>& focalLengthsMm,
                                                            std::optional<float> widestAperture) {
    if (focalLengthsMm.empty()) return std::nullopt;
    const auto [shortest, longest] = std::minmax_element(focalLengthsMm.begin(), focalLengthsMm.end());
    const double widest = *shortest == *longest ? widestAperture.value_or(0.0f) : 0.0;
    return std::array<double, 4>{*shortest, *longest, widest, widest};
}

inline std::optional<double> lensApertureValue(std::optional<float> aperture) {
    if (!aperture || !validLensNumber(*aperture) || *aperture < 1.0f) return std::nullopt;
    return 2.0 * std::log2(double(*aperture));
}

inline std::optional<double> equivalentFocalLength35mmExact(
    std::optional<float> focalLengthMm, const std::array<float, 2>& sensorSizeMm) noexcept {
    if (!focalLengthMm || !validLensNumber(*focalLengthMm) ||
        !validLensNumber(sensorSizeMm[0]) || !validLensNumber(sensorSizeMm[1])) return std::nullopt;
    const double diagonal = std::hypot(double(sensorSizeMm[0]), double(sensorSizeMm[1]));
    const double equivalent = double(*focalLengthMm) * std::sqrt(36.0 * 36.0 + 24.0 * 24.0) / diagonal;
    if (equivalent < 1.0 || equivalent > 65535.0) return std::nullopt;
    return equivalent;
}

inline std::optional<std::uint16_t> equivalentFocalLength35mm(
    std::optional<float> focalLengthMm, const std::array<float, 2>& sensorSizeMm) noexcept {
    const auto equivalent = equivalentFocalLength35mmExact(focalLengthMm, sensorSizeMm);
    if (!equivalent) return std::nullopt;
    return static_cast<std::uint16_t>(std::lround(*equivalent));
}

// ---- Rawr 17U fork: EXIF that follows the lens as used --------------------------------------------------------
// In-sensor zoom (ISZ) lenses read a centre crop of the sensor: the glass and the sensor size are unchanged, so the
// plain real-focal-length / sensor-size formula keeps naming the uncropped view. The 35 mm equivalent is scaled by
// the crop (about 2x on the 17 Ultra's 1x ISZ and Tele ISZ); the real focal length and DigitalZoomRatio stay as they
// are (ISZ is real sensor resolution, and a viewer that multiplies the two would count the crop twice).
inline constexpr double kInSensorZoomCrop = 2.0;

inline bool lensIsInSensorZoom(std::string_view lensId) noexcept {
    for (std::size_t i = 0; i + 3 <= lensId.size(); ++i) {
        const auto up = [](char c) { return c >= 'a' && c <= 'z' ? char(c - ('a' - 'A')) : c; };
        if (up(lensId[i]) == 'I' && up(lensId[i + 1]) == 'S' && up(lensId[i + 2]) == 'Z') return true;
    }
    return false;
}

// The 17 Ultra's tele in-sensor zoom whose optics move with the zoom; the other one ("Tele ISZ") stays at its profile's 100 mm.
inline bool lensIsMovingInSensorZoom(std::string_view lensId) noexcept { return lensId == "Tele ISZ Zoom"; }
inline bool lensKeepsOpticsPosition(std::string_view lensId) noexcept {
    return lensIsInSensorZoom(lensId) && !lensIsMovingInSensorZoom(lensId);
}

// Xiaomi 17 Ultra tele: continuous optical zoom 75-100 mm. The stock camera writes these EXIF values (75/85/90/100 mm
// read by Steve from its shots, Dec 17 2026; 80 and 95 mm by Paulo, Dec 18). Its aperture moves smoothly with the zoom
// (f/2.54 at 80 mm, f/2.88 at 95 mm, between their neighbours), so in between both the focal length and the aperture
// follow the zoom linearly from the nearest stops, written with two decimals as the stock camera does.
struct TeleZoomStop {
    float equivalentMm;
    float focalMm;
    float fNumber;
};
inline constexpr std::array<TeleZoomStop, 6> kXiaomiTeleStops{{
    {75.0f, 19.9f, 2.39f}, {80.0f, 21.47f, 2.54f}, {85.0f, 23.0f, 2.68f}, {90.0f, 24.0f, 2.78f},
    {95.0f, 25.45f, 2.88f}, {100.0f, 26.5f, 2.96f}}};

struct TeleZoomExif {
    float focalMm;
    float fNumber;
};

inline TeleZoomExif teleZoomExif(double equivalentMm) noexcept {
    const auto& stops = kXiaomiTeleStops;
    const double mm = std::clamp(equivalentMm, double(stops.front().equivalentMm), double(stops.back().equivalentMm));
    std::size_t i = 0;
    while (i + 1 < stops.size() && mm >= double(stops[i + 1].equivalentMm)) ++i;
    double focal = stops[i].focalMm;
    double fNumber = stops[i].fNumber;
    if (i + 1 < stops.size()) {
        const double t = (mm - stops[i].equivalentMm) / double(stops[i + 1].equivalentMm - stops[i].equivalentMm);
        focal += t * double(stops[i + 1].focalMm - stops[i].focalMm);
        fNumber += t * double(stops[i + 1].fNumber - stops[i].fNumber);
    }
    // Two decimals, as the stock camera writes them (a position read as 89.999 mm still names f/2.78).
    return {float(std::round(focal * 100.0) / 100.0), float(std::round(fNumber * 100.0) / 100.0)};
}

// The zoom position a stamped focal length belongs to (the inverse of teleZoomExif), or nullopt outside the range.
inline std::optional<double> teleZoomEquivalentFromFocal(float focalMm) noexcept {
    const auto& stops = kXiaomiTeleStops;
    if (!std::isfinite(focalMm) || focalMm < stops.front().focalMm - 0.05f || focalMm > stops.back().focalMm + 0.05f)
        return std::nullopt;
    for (std::size_t i = 0; i + 1 < stops.size(); ++i) {
        if (focalMm <= stops[i + 1].focalMm + 0.0005f) {
            const double t = std::clamp(double(focalMm - stops[i].focalMm) / double(stops[i + 1].focalMm - stops[i].focalMm), 0.0, 1.0);
            return stops[i].equivalentMm + t * double(stops[i + 1].equivalentMm - stops[i].equivalentMm);
        }
    }
    return double(stops.back().equivalentMm);
}

inline bool lensIsXiaomiTele(std::string_view make, std::string_view lensId) noexcept {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; };
    constexpr std::string_view kMake = "xiaomi";
    constexpr std::string_view kTele = "tele";
    if (make.size() < kMake.size() || lensId.size() < kTele.size()) return false;
    for (std::size_t i = 0; i < kMake.size(); ++i) if (lower(make[i]) != kMake[i]) return false;
    for (std::size_t i = 0; i < kTele.size(); ++i) if (lower(lensId[i]) != kTele[i]) return false;
    return true;
}

// What the lens identity needs beyond the static camera facts: the profile lens in use and the frame's aperture.
struct LensZoomContext {
    std::string_view lensId;
    std::optional<float> aperture;
};

inline std::string lensNumber(float value, bool fractional = false) {
    char buffer[64];
    // Shortest round-trip representation of the reported float, independent of locale.
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc{}) return {};
    std::string text(buffer, result.ptr);
    if (fractional && text.find_first_of(".eE") == std::string::npos) text += ".0";
    return text;
}

inline std::string lensAsciiIdentity(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    std::string text(value.substr(first, last - first + 1));
    for (char& c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte > 0x7e) c = '?';
    }
    return text;
}

inline bool lensModelIncludesMake(std::string_view model, std::string_view make) noexcept {
    if (model.size() < make.size()) return false;
    for (std::size_t i = 0; i < make.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
        if (lower(model[i]) != lower(make[i])) return false;
    }
    return model.size() == make.size() || model[make.size()] == ' ';
}

// Encoder-worker only: consumes frozen metadata; no device queries, I/O or shared state.
inline LensMetadata buildLensMetadata(std::string_view make, std::string_view model,
                                      std::optional<float> focalLengthMm, const LensIdentityOptics& optics,
                                      const std::array<float, 2>& sensorSizeMm, std::int32_t lensFacing,
                                      const LensZoomContext& zoom = {}) {
    LensMetadata result;
    result.make = lensAsciiIdentity(make);
    const auto displayModel = lensAsciiIdentity(model);
    // Rawr 17U fork: the 35 mm equivalent of the lens as used (tele zoom position, in-sensor crop).
    if (auto equivalent = equivalentFocalLength35mmExact(focalLengthMm, sensorSizeMm)) {
        std::optional<double> zoomMm;
        if (focalLengthMm && lensIsXiaomiTele(result.make, zoom.lensId)) {
            zoomMm = teleZoomEquivalentFromFocal(*focalLengthMm);
            if (zoomMm) equivalent = *zoomMm;
        }
        if (lensIsInSensorZoom(zoom.lensId)) *equivalent *= kInSensorZoomCrop;
        if (*equivalent >= 1.0 && *equivalent <= 65535.0) result.focalLength35mm = static_cast<std::uint16_t>(std::lround(*equivalent));
    }
    if (result.make.empty() || lensModelIncludesMake(displayModel, result.make)) {
        result.model = displayModel;
    } else {
        result.model = result.make;
        if (!displayModel.empty()) result.model += " " + displayModel;
    }
    if (result.model.empty()) return result;
    switch (lensFacing) {
        case 0: result.model += " front"; break;
        case 1: result.model += " back"; break;
        case 2: result.model += " external"; break;
        default: break;
    }
    result.model += " camera";
    // The tele's name follows its zoom position (focal length and aperture of the frame), not the 75 mm end.
    LensIdentityOptics shown = optics;
    if (optics.focalLengthMm && focalLengthMm && zoom.aperture && validLensNumber(*zoom.aperture) &&
        lensIsXiaomiTele(result.make, zoom.lensId) && teleZoomEquivalentFromFocal(*focalLengthMm)) {
        shown.focalLengthMm = *focalLengthMm;
        shown.maxAperture = *zoom.aperture;
    }
    if (shown.focalLengthMm) result.model += " " + lensNumber(*shown.focalLengthMm) + "mm";
    if (shown.maxAperture) result.model += " f/" + lensNumber(*shown.maxAperture, true);
    return result;
}

}  // namespace rawrcam::encoding
