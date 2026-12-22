#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rawrcam::imaging::lofic_ae {

// Rawr 17U fork: LOFIC auto-exposure & shutter-priority ETTR solver (Xiaomi 17 Ultra OV50X mode 5 + root module).
//
// Physics summary (measured 29 Nov & 9 Dec 2026 on Xiaomi 17 Ultra OV50X mode 5):
//  - Long (DCG, RAW14): black 1024, clip 15359 above black, analog gain g = reportedIso/50 in [1.0, 15.94] (ISO 50..797).
//    Conversion gain = 0.43 * g DN/e-, read noise SD = 0.45 + 0.45 * g DN -> (0.45 + 0.45*g)/(0.43*g) e-
//    (2.05 e- at ISO 50 -> 1.36 e- at ISO 200 -> 1.22 e- at ISO 400 -> 1.10 e- at ISO 797).
//  - Short (LOFIC overflow capacitor, RAW10): black 64, clip 959 above black, same integration time t as Long, fixed
//    analog gain 1.0. Long/Short ratio k(g) = 207 * g -> 1 Short DN = 207 / 0.43 = 481.4 real photoelectrons
//    (FWC ~ 461k e-, matching LoficMergeCore::kShortElecPerDn = 480 e-/DN and measured PTC ~370..450 e-/DN).
//    Short photon shot variance equals Long (1.0 * Ne); its excess noise comes from Short read + RAW10 quant variance
//    = 0.52 + 1/12 = 0.6033 DN^2 -> (373.9 e-)^2 input-referred (negligible at ISO 50 clip, large at ISO 200..797).
//
// Optimal control strategy:
//  1. Shutter speed t (in Auto / IsoPriority): Short-ETTR — push t up to shutterMaxNs so the brightest CFA channel's
//     99.9th percentile sits kShortMarginEv below Short clip (959 DN), collecting maximum real photons even in low-DR
//     scenes while keeping Short highlights unclipped (and backing off closed-loop if Short is already clipped).
//  2. Analog ISO (50..797) at fixed shutter t (in both Auto and ShutterPriority): minimize scene-wide perceptual
//     excess noise (dB vs ideal sensor) over the merged (Long, Short) electron histogram. Pixels already above ISO 50
//     Long clip cancel out across ISO (fixing the old ISO-50 collapse in high-DR scenes), while deep shadows pull ISO
//     up as far as the read-noise recovery outweighs pushing additional midtones past Long clip into Short (accounting
//     for Zone 1/2 cross-channel guided merge protection and N-frame stacking).
//
// Portable C++17 (no Android dependencies) so host tests exercise the exact device code.

inline constexpr int kLongBlackDefault = 1024;
inline constexpr int kShortBlackDefault = 64;
inline constexpr float kLongClip = 15359.0f;
inline constexpr float kShortClip = 959.0f;
inline constexpr float kLongValidMax = 14500.0f;

inline constexpr int32_t kIsoBase = 50;
inline constexpr int32_t kIsoAnalogMax = 797;
inline constexpr float kMaxAnalogGain = 15.94f;

// OV50X repeating requests on the 17 Ultra: a request of 127 can return 50,
// while 128 returns 127. Do not assume every HAL has this gap. Arm only
// after consecutive floor results on the 1:1 ISO scale, never on a still.
class PreviewIso {
   public:
    static constexpr int32_t kFirstUpperIso = 128;

    int32_t resolve(int32_t wanted, int32_t requested, int32_t reported, double reportedPerRequest) noexcept {
        if (!(reportedPerRequest > 0.95 && reportedPerRequest < 1.05)) {
            reset();
            return wanted;
        }
        const bool inside = requested > kIsoBase + 2 && requested < kFirstUpperIso;
        if (inside && reported == kIsoBase) {
            if (floorCount_ < kConfirmFrames) ++floorCount_;
        } else if (inside && std::abs(reported - requested) <= 2) {
            reset();
        } else if (floorCount_ < kConfirmFrames) {
            floorCount_ = 0;
        }
        if (floorCount_ < kConfirmFrames) return wanted;
        // Nearest reachable ISO in EV, with hysteresis around the geometric
        // midpoint (ISO 80). The normal per-frame residual supplies the rest.
        constexpr double mid = 80.0;
        constexpr double hysteresisEv = 0.15;
        upper_ = wanted >= mid * std::exp2(upper_ ? -hysteresisEv : hysteresisEv);
        return upper_ ? std::max(wanted, kFirstUpperIso) : kIsoBase;
    }
    void reset() noexcept { *this = {}; }

   private:
    static constexpr int kConfirmFrames = 3;  // allow two frames of sensor latency
    int floorCount_ = 0;
    bool upper_ = false;
};

inline constexpr float kModelKBase = 207.0f;
inline constexpr float kLongDnPerElecBase = 0.43f;
inline constexpr float kLongElecPerShortDn = kModelKBase / kLongDnPerElecBase;  // 481.3953 e- (FWC ~461k e-)
inline constexpr float kShortReadQuantVarDn = 0.52f + 1.0f / 12.0f;
inline constexpr float kShortReadQuantVarE =
    kShortReadQuantVarDn * kLongElecPerShortDn * kLongElecPerShortDn;  // ~373.9^2 e-^2
inline constexpr float kIdealReadSdE = 1.10f;                          // ISO 797 read noise floor in e-
inline constexpr float kPerceptualSnrCeil = 80.0f;                     // ~38 dB: visually clean highlight ceiling

inline constexpr float kShortMarginEv = 0.65f;
inline constexpr float kShortClippedThresh = 940.0f;
inline constexpr float kShortClippedBackoffEv = 1.0f;  // Fully clipped still target; preview eases toward it.
inline constexpr float kDefaultMaxShutterDropEv = 2.0f;
inline constexpr float kHighlightMaxShutterDropEv = 5.0f;

// Highlight metering intentionally allows darkening up to 5 EV for stage/backlit highlights;
// Matrix, Centre-Weighted and Average cap highlight shutter reduction at 2 EV to protect midtones.
inline constexpr float maxShutterDropEvForMetering(int metering) noexcept {
    return metering == 3 ? kHighlightMaxShutterDropEv : kDefaultMaxShutterDropEv;
}

inline double sensorAnalogGain(double requestIso, double reportedPerRequest = 1.0) noexcept {
    const double ratio = (std::isfinite(reportedPerRequest) && reportedPerRequest > 0.0) ? reportedPerRequest : 1.0;
    return std::clamp((requestIso * ratio) / double(kIsoBase), 1.0, double(kMaxAnalogGain));
}

inline std::pair<int32_t, int32_t> clampRequestIsoRange(int32_t isoMin, int32_t isoMax,
                                                        double reportedPerRequest = 1.0) noexcept {
    const double ratio = (std::isfinite(reportedPerRequest) && reportedPerRequest > 0.0) ? reportedPerRequest : 1.0;
    const int32_t minReq = std::max<int32_t>(1, int32_t(std::lround(double(kIsoBase) / ratio)));
    const int32_t maxReq = std::max(minReq, int32_t(std::lround(double(kIsoAnalogMax) / ratio)));
    const int32_t lo = std::clamp(isoMin, minReq, maxReq);
    const int32_t hi = std::clamp(isoMax, lo, maxReq);
    return {lo, hi};
}

inline constexpr size_t kHistBins = 64u;
inline constexpr float kLongLogMin = -2.0f;   // 0.25 DN
inline constexpr float kLongLogMax = 14.0f;   // 16384 DN (0.25 EV/bin)
inline constexpr float kShortLogMin = -2.0f;  // 0.25 DN
inline constexpr float kShortLogMax = 10.0f;  // 1024 DN (0.1875 EV/bin)

enum class Mode : int { Auto = 0, ShutterPriority = 1, IsoPriority = 2 };

// Only the shutter can override the ordinary preview. Rawr AE also owns S/I.
enum class ExposureRoute { Viewfinder, Capture };
inline constexpr ExposureRoute exposureRoute(bool automatic, bool rawrAe, bool spot,
                                             bool flashOrVideo) noexcept {
    if (flashOrVideo || spot) return ExposureRoute::Viewfinder;
    return automatic || rawrAe ? ExposureRoute::Capture : ExposureRoute::Viewfinder;
}

// A repeating preview command may already be back while the sensor still reports
// the preceding still exposure. Do not feed these results to AE or ISO calibration.
class PreviewRecovery {
   public:
    bool transient(bool capture, int64_t requestedNs, int32_t requestedIso, int64_t actualNs,
                   int32_t actualIso, double reportedPerRequest) {
        if (capture) {
            remaining_ = 2;
            return true;
        }
        if (!remaining_) return false;
        const double expected = requestedIso * reportedPerRequest;
        if (requestedNs > 0 && expected > 0 &&
            std::abs(actualNs - requestedNs) <= std::max<int64_t>(5'000, requestedNs / 25) &&
            std::abs(actualIso - expected) <= std::max(2.0, expected * 0.05)) {
            remaining_ = 0;
            return false;
        }
        --remaining_;
        return true;
    }

   private:
    int remaining_ = 0;
};

struct MeterSample {
    std::array<uint32_t, kHistBins> longBins{};   // unclipped Long pixels (L < kLongValidMax), log2(L)
    std::array<uint32_t, kHistBins> shortBins{};  // Long-clipped pixels (L >= kLongValidMax), log2(S)
    std::array<float, 4> shortChTop{};            // 99.9th percentile Short DN per BGGR site (0..959)
    float shortHighlight = 0.0f;                 // brightest per-site 99.5th percentile for preview
    std::array<float, 4> longChTop{};             // 99.9th percentile Long DN per BGGR site (0..15359)
    uint32_t totalSamples = 0u;
    uint32_t longClippedSamples = 0u;
    int64_t timestampNs = 0;
    int64_t exposureNs = 0;
    int32_t iso = 0;
    uint32_t rows = 0u;

    [[nodiscard]] bool valid() const noexcept { return totalSamples > 0u && exposureNs > 0 && iso > 0; }
    [[nodiscard]] float maxShortTop() const noexcept {
        return std::max({shortChTop[0], shortChTop[1], shortChTop[2], shortChTop[3]});
    }
    [[nodiscard]] float maxLongTop() const noexcept {
        return std::max({longChTop[0], longChTop[1], longChTop[2], longChTop[3]});
    }
};

// Fallback when GPU viewfinder merge is disabled and the preview histogram clips at Long white.
// Estimate the excess from Short at the preview frame's time and ISO.
inline float highlightExcessEv(const MeterSample& sample, double shutterNs, double iso,
                               float channelClip, float fallbackEv, double reportedPerRequest = 1.0) noexcept {
    if (!sample.valid() || sample.shortHighlight < 6.0f || shutterNs <= 0 || iso <= 0 || channelClip <= 0)
        return fallbackEv;
    const double gain = sensorAnalogGain(iso, reportedPerRequest);
    const double longDn = sample.shortHighlight * kModelKBase * gain * shutterNs / double(sample.exposureNs);
    return std::max(fallbackEv, float(std::log2(longDn / (kLongClip * channelClip))));
}

struct SolveConfig {
    Mode mode = Mode::Auto;
    int64_t shutterMinNs = 62'500;
    int64_t shutterMaxNs = 33'333'333;
    int64_t lockedShutterNs = 0;  // ShutterPriority
    int32_t lockedIso = 0;        // IsoPriority
    int32_t isoMin = kIsoBase;
    int32_t isoMax = kIsoAnalogMax;
    int64_t flickerPeriodNs = 0;
    int frames = 4;               // multi-frame stack count (1..8)
    bool guidedMerge = true;      // cross-channel guided merge protects Zone 1/2
    float shortMarginEv = kShortMarginEv;
    int64_t normalShutterNs = 0;  // Scene-key shutter before highlight protection, frozen across a still retry.
    float maxShutterDropEv = kDefaultMaxShutterDropEv;  // 2 EV (Matrix/Centre/Average), 5 EV (Highlight).
    double reportedPerRequest = 1.0;  // Reported-to-request ISO scale so sensor physics use real analog gain.
};

// Protect integration time, not shutter x ISO. A user or hardware ceiling
// wins if the two constraints conflict. S never inherits the automatic floor.
inline int64_t shutterFloorNs(const SolveConfig& cfg) noexcept {
    const int64_t lo = std::max<int64_t>(1, cfg.shutterMinNs);
    if (cfg.mode == Mode::ShutterPriority || cfg.normalShutterNs <= 0 || !std::isfinite(cfg.maxShutterDropEv) ||
        cfg.maxShutterDropEv < 0.0f)
        return lo;
    const int64_t hi = std::max(lo, cfg.shutterMaxNs);
    const double drop = std::clamp(double(cfg.maxShutterDropEv), 0.0, 12.0);
    const int64_t scaled = (drop == 2.0) ? (1 + (cfg.normalShutterNs - 1) / 4)
                                         : int64_t(std::ceil(double(cfg.normalShutterNs) * std::exp2(-drop)));
    int64_t floor = std::clamp(scaled, lo, hi);
    // When rounding down would cross the floor, use the first whole period
    // inside the allowed interval. Below one period the existing rule is free.
    if (cfg.flickerPeriodNs > 0 && floor >= cfg.flickerPeriodNs) {
        const auto rem = floor % cfg.flickerPeriodNs;
        if (rem && cfg.flickerPeriodNs - rem <= hi - floor) floor += cfg.flickerPeriodNs - rem;
    }
    return floor;
}

struct Solution {
    int64_t shutterNs = 0;
    int32_t iso = kIsoBase;
    int64_t wantedShutterNs = 0;  // before clamping to shutterMaxNs
    float shortHeadroomEv = 0.0f;
    float bestCostDb = 0.0f;
    float baseIsoCostDb = 0.0f;
    bool shutterCapped = false;
    bool shortWasClipped = false;

    [[nodiscard]] double logExposure() const noexcept {
        return std::log2(std::max(1.0, double(shutterNs) * double(iso)));
    }
};

inline size_t logBin(float value, float logMin, float logMax) noexcept {
    if (!(value > 0.0f)) return 0u;
    const float lv = std::log2(value);
    const float norm = (lv - logMin) / (logMax - logMin);
    const int idx = int(std::floor(norm * float(kHistBins)));
    return size_t(std::clamp(idx, 0, int(kHistBins - 1u)));
}

inline float binCenter(size_t bin, float logMin, float logMax) noexcept {
    const float width = (logMax - logMin) / float(kHistBins);
    return std::exp2(logMin + (float(bin) + 0.5f) * width);
}

namespace detail {
// The same integer DN always maps to the same log histogram bin. Build
// the two tables once instead of calling log2 for every sparse sample.
struct MeterBins {
    std::array<uint8_t, size_t(kLongClip) + 1> longDn{};
    std::array<uint8_t, size_t(kShortClip) + 1> shortDn{};
    MeterBins() noexcept {
        for (size_t i = 0; i < longDn.size(); ++i) longDn[i] = uint8_t(logBin(float(i), kLongLogMin, kLongLogMax));
        for (size_t i = 0; i < shortDn.size(); ++i) shortDn[i] = uint8_t(logBin(float(i), kShortLogMin, kShortLogMax));
    }
};

inline const MeterBins& meterBins() noexcept {
    static const MeterBins bins;
    return bins;
}

inline uint16_t raw14At(const uint8_t* row, uint32_t x) noexcept {
    const uint8_t* group = row + size_t(x >> 2u) * 7u;
    const uint32_t i = x & 3u;
    const uint32_t lsb = uint32_t(group[4]) | (uint32_t(group[5]) << 8u) | (uint32_t(group[6]) << 16u);
    return uint16_t((uint32_t(group[i]) << 6u) | ((lsb >> (6u * i)) & 63u));
}

inline uint16_t raw10At(const uint8_t* row, uint32_t x) noexcept {
    const uint8_t* group = row + size_t(x >> 2u) * 5u;
    const uint32_t i = x & 3u;
    return uint16_t((uint32_t(group[i]) << 2u) | ((uint32_t(group[4]) >> (2u * i)) & 3u));
}

template <typename LongAt, typename ShortAt>
MeterSample sampleMeterGrid(uint32_t width, uint32_t rows, uint32_t rowStep, uint32_t colStep,
                            const std::array<int, 4>& longBlack, const std::array<int, 4>& shortBlack,
                            LongAt longAt, ShortAt shortAt) noexcept {
    MeterSample out{};
    const auto& bins = meterBins();

    std::array<std::array<uint32_t, 1024u>, 4u> shortChHist{};
    std::array<std::array<uint32_t, 256u>, 4u> longChHist{};
    std::array<uint32_t, 4u> chCount{};

    for (uint32_t y = 0u; y < rows; y += rowStep) {
        const uint32_t cy = (y & 1u) << 1u;
        for (uint32_t x = 0u; x < width; x += colStep) {
            const uint32_t c = cy | (x & 1u);
            const int lv = std::clamp(int(longAt(x, y)) - longBlack[c], 0, int(kLongClip));
            const int sv = std::clamp(int(shortAt(x, y)) - shortBlack[c], 0, int(kShortClip));

            ++shortChHist[c][size_t(sv)];
            ++longChHist[c][size_t(std::min(255, lv >> 6))];
            ++chCount[c];
            ++out.totalSamples;

            if (float(lv) < kLongValidMax) {
                ++out.longBins[bins.longDn[size_t(lv)]];
            } else {
                ++out.longClippedSamples;
                ++out.shortBins[bins.shortDn[size_t(sv)]];
            }
        }
    }

    for (size_t c = 0u; c < 4u; ++c) {
        if (chCount[c] == 0u) continue;
        const uint32_t above = std::max<uint32_t>(1u, chCount[c] / 1000u);  // 99.9th percentile per channel
        const uint32_t previewAbove = std::max<uint32_t>(1u, chCount[c] / 200u);
        uint32_t seen = 0u;
        for (int v = 1023; v >= 0; --v) {
            const uint32_t previous = seen;
            seen += shortChHist[c][size_t(v)];
            if (previous < above && seen >= above) out.shortChTop[c] = float(v);
            if (seen >= previewAbove) {
                out.shortHighlight = std::max(out.shortHighlight, float(v));
                break;
            }
        }
        seen = 0u;
        for (int v = 255; v >= 0; --v) {
            seen += longChHist[c][size_t(v)];
            if (seen >= above) {
                out.longChTop[c] = std::min(kLongClip, float(v * 64 + 32));
                break;
            }
        }
    }
    out.rows = rows;
    return out;
}
}  // namespace detail

inline constexpr std::array<int, 4> kLongBlackSites{
    kLongBlackDefault, kLongBlackDefault, kLongBlackDefault, kLongBlackDefault};
inline constexpr std::array<int, 4> kShortBlackSites{
    kShortBlackDefault, kShortBlackDefault, kShortBlackDefault, kShortBlackDefault};

// Both samplers use odd strides so all four BGGR sites are visited.
inline MeterSample samplePackedPair(const uint8_t* longPacked, size_t longRowBytes, const uint8_t* shortPacked,
                                    size_t shortRowBytes, uint32_t width, uint32_t rows,
                                    const std::array<int, 4>& longBlack = kLongBlackSites,
                                    const std::array<int, 4>& shortBlack = kShortBlackSites,
                                    uint32_t rowStep = 0u, uint32_t colStep = 0u) noexcept {
    if (!longPacked || !shortPacked || width < 4u || width % 4u != 0u || rows < 2u ||
        longRowBytes < size_t(width / 4u) * 7u || shortRowBytes < size_t(width / 4u) * 5u)
        return {};
    if (rowStep == 0u) rowStep = rows >= 1024u ? 13u : (rows >= 256u ? 5u : 1u);
    if (colStep == 0u) colStep = width >= 1024u ? 15u : (width >= 256u ? 5u : 1u);
    return detail::sampleMeterGrid(width, rows, rowStep | 1u, colStep | 1u, longBlack, shortBlack,
                                  [&](uint32_t x, uint32_t y) {
                                      return detail::raw14At(longPacked + size_t(y) * longRowBytes, x);
                                  },
                                  [&](uint32_t x, uint32_t y) {
                                      return detail::raw10At(shortPacked + size_t(y) * shortRowBytes, x);
                                  });
}

// Keep only the live meter's samples after the camera returns its buffers. A 4096 x 3072 plane uses about
// 130 KiB here (~16,200 samples per BGGR site -> 16 pixels above p99.9 per channel). The fixed grid lets
// either reader sample independently even when the filled row counts differ.
inline constexpr uint32_t kLiveMeterRowStep = 13u;
inline constexpr uint32_t kLiveMeterColStep = 15u;

struct SparseMeterPlane {
    int64_t timestampNs = 0;
    uint32_t width = 0;
    uint32_t rows = 0;
    std::vector<uint16_t> values;
};

inline SparseMeterPlane sampleLivePlane(int64_t timestampNs, const uint8_t* packed, size_t rowBytes,
                                       uint32_t width, uint32_t rows, bool isLong) {
    if (timestampNs <= 0 || !packed || width < 4u || width % 4u != 0u || rows < 16u ||
        rowBytes < size_t(width / 4u) * (isLong ? 7u : 5u))
        return {};
    SparseMeterPlane plane{timestampNs, width, rows, {}};
    const size_t cols = (width - 1u) / kLiveMeterColStep + 1u;
    const size_t sampledRows = (rows - 1u) / kLiveMeterRowStep + 1u;
    plane.values.reserve(cols * sampledRows);
    const auto rawAt = isLong ? detail::raw14At : detail::raw10At;
    for (uint32_t y = 0; y < rows; y += kLiveMeterRowStep) {
        const auto* row = packed + size_t(y) * rowBytes;
        for (uint32_t x = 0; x < width; x += kLiveMeterColStep) plane.values.push_back(rawAt(row, x));
    }
    return plane;
}

inline MeterSample sampleLivePair(const SparseMeterPlane& longPlane, const SparseMeterPlane& shortPlane) noexcept {
    if (longPlane.timestampNs != shortPlane.timestampNs || longPlane.width != shortPlane.width ||
        longPlane.values.empty() || shortPlane.values.empty())
        return {};
    const uint32_t width = longPlane.width;
    const uint32_t rows = std::min(longPlane.rows, shortPlane.rows);
    const size_t cols = (width - 1u) / kLiveMeterColStep + 1u;
    auto sample = detail::sampleMeterGrid(width, rows, kLiveMeterRowStep, kLiveMeterColStep, kLongBlackSites,
                                         kShortBlackSites,
                                         [&](uint32_t x, uint32_t y) {
                                             return longPlane.values[size_t(y / kLiveMeterRowStep) * cols +
                                                                     x / kLiveMeterColStep];
                                         },
                                         [&](uint32_t x, uint32_t y) {
                                             return shortPlane.values[size_t(y / kLiveMeterRowStep) * cols +
                                                                      x / kLiveMeterColStep];
                                         });
    sample.timestampNs = longPlane.timestampNs;
    return sample;
}

inline int64_t snapShutterFlickerDown(double shutterNs, int64_t periodNs, int64_t minNs, int64_t maxNs) noexcept {
    if (periodNs <= 0 || shutterNs < double(periodNs))
        return std::clamp<int64_t>(std::llround(shutterNs), minNs, maxNs);
    const int64_t periods = std::max<int64_t>(1, int64_t(shutterNs / double(periodNs)));
    int64_t snapped = periods * periodNs;
    while (snapped > maxNs && snapped > periodNs) snapped -= periodNs;
    return std::clamp(snapped, minNs, maxNs);
}

// Perceptual excess noise (natural log of effective SD ratio vs an ideal zero-read-noise Long sensor)
// at Long-equivalent electron level `Ne`, analog gain `g = ISO/50`, `frames`-frame stack, and guided merge.
inline double perceptualExcessNoiseLog(double Ne, double g, double invFrames, bool guided) noexcept {
    const double nClamped = std::max(Ne, 0.5);
    const double clipG = double(kLongClip) / (double(kLongDnPerElecBase) * g);
    const double readSdE = (0.45 + 0.45 * g) / (double(kLongDnPerElecBase) * g);
    const double longVar = (nClamped + readSdE * readSdE) * invFrames;
    const double idealVar = (nClamped + double(kIdealReadSdE) * double(kIdealReadSdE)) * invFrames;

    double var = longVar;
    if (nClamped > clipG) {
        // LOFIC overflow capacitor integrates over the full shutter time t (FWC ~461k e-), so photon shot
        // variance is 1.0 * Ne; excess noise above Long clip is Short read + RAW10 quantization (~373.9 e-).
        const double shortVar = (nClamped + double(kShortReadQuantVarE)) * invFrames;
        if (!guided) {
            var = shortVar;
        } else {
            // Guided merge reconstructs Green (and Blue in Zone 2) from unclipped Long sibling(s) up to ~1 EV above
            // Green clip (~2x clipG on daylight/neutral scenes) at ~1.4x Long SD (~1.96x variance).
            const double zone3 = clipG * 2.0;
            if (nClamped >= zone3) {
                var = shortVar;
            } else {
                const double t = (nClamped - clipG) / (zone3 - clipG);
                const double w = t * t * (3.0 - 2.0 * t);
                const double guidedVar = longVar * 1.96;
                var = guidedVar * (1.0 - w) + shortVar * w;
            }
        }
    }
    const double floorTerm = nClamped / double(kPerceptualSnrCeil);
    const double floorVar = floorTerm * floorTerm;
    return 0.5 * std::log((var + floorVar) / (idealVar + floorVar));
}

// Evaluates mean perceptual excess noise (in dB) of the scene at target shutter `targetShutterNs` and analog `iso`.
inline double evaluateIsoCostDb(const MeterSample& sample, int64_t targetShutterNs, int32_t iso, int frames,
                                bool guided, double reportedPerRequest = 1.0) noexcept {
    if (!sample.valid() || targetShutterNs <= 0 || iso <= 0) return 0.0;
    const double timeScale = double(targetShutterNs) / double(sample.exposureNs);
    const double g0 = sensorAnalogGain(double(sample.iso), reportedPerRequest);
    const double g = sensorAnalogGain(double(iso), reportedPerRequest);
    const double invFrames = 1.0 / double(std::max(1, frames));
    const double longScaleToE = timeScale / (double(kLongDnPerElecBase) * g0);
    const double shortScaleToE = timeScale * double(kLongElecPerShortDn);

    double sum = 0.0;
    for (size_t b = 0u; b < kHistBins; ++b) {
        const uint32_t c = sample.longBins[b];
        if (c == 0u) continue;
        const double Ne = double(binCenter(b, kLongLogMin, kLongLogMax)) * longScaleToE;
        sum += double(c) * perceptualExcessNoiseLog(Ne, g, invFrames, guided);
    }
    for (size_t b = 0u; b < kHistBins; ++b) {
        const uint32_t c = sample.shortBins[b];
        if (c == 0u) continue;
        const double Ne = double(binCenter(b, kShortLogMin, kShortLogMax)) * shortScaleToE;
        sum += double(c) * perceptualExcessNoiseLog(Ne, g, invFrames, guided);
    }
    // Convert nepers to dB (20 / ln(10) = 8.6858896).
    return (sum / double(sample.totalSamples)) * 8.685889638065037;
}

// Solves optimal LOFIC (shutterNs, iso) from a MeterSample for Auto, ShutterPriority (S), or IsoPriority (I).
inline Solution solve(const MeterSample& sample, const SolveConfig& cfg) noexcept {
    Solution sol{};
    const int64_t tMin = shutterFloorNs(cfg);
    const int64_t tMax = std::max(tMin, cfg.shutterMaxNs);
    const auto [isoMin, isoMax] = clampRequestIsoRange(cfg.isoMin, cfg.isoMax, cfg.reportedPerRequest);

    if (!sample.valid()) {
        sol.shutterNs = std::clamp(cfg.lockedShutterNs > 0 ? cfg.lockedShutterNs : tMax, tMin, tMax);
        sol.iso = std::clamp(cfg.lockedIso > 0 ? cfg.lockedIso : isoMin, isoMin, isoMax);
        sol.wantedShutterNs = sol.shutterNs;
        return sol;
    }

    // 1. Short-ETTR target shutter (uses all 4 BGGR channels; falls back to Long/k0 when Short is near read noise).
    const double shortMax = double(sample.maxShortTop());
    const double longMax = double(sample.maxLongTop());
    const double g0 = sensorAnalogGain(double(sample.iso), cfg.reportedPerRequest);
    const double k0 = double(kModelKBase) * g0;
    double shortEquiv = shortMax;
    if (shortMax < 6.0 && longMax < double(kLongValidMax)) {
        shortEquiv = std::max(0.05, longMax / k0);
    }
    sol.shortWasClipped = shortMax >= double(kShortClippedThresh);
    sol.shortHeadroomEv = float(std::log2(double(kShortClip) / std::max(shortEquiv, 0.05)));

    // Ease into the clipped estimate rather than changing targets abruptly at 940 DN.
    const double blend = std::clamp((shortMax - kShortClippedThresh) / (kShortClip - kShortClippedThresh), 0.0, 1.0);
    const double measuredEv = double(sol.shortHeadroomEv) - cfg.shortMarginEv;
    const double deltaEv = measuredEv - blend * std::max(0.0, measuredEv + kShortClippedBackoffEv);
    const double wantedShutter = double(sample.exposureNs) * std::exp2(deltaEv);
    sol.wantedShutterNs = int64_t(std::clamp(wantedShutter, 1.0, 1e12));

    // 2. Shutter selection by mode.
    if (cfg.mode == Mode::ShutterPriority) {
        const int64_t req = cfg.lockedShutterNs > 0 ? cfg.lockedShutterNs : sample.exposureNs;
        sol.shutterNs = std::clamp(req, tMin, tMax);
        sol.shutterCapped = req > tMax;
    } else {
        sol.shutterCapped = wantedShutter > double(tMax) || wantedShutter < double(tMin);
        const double clamped = std::clamp(wantedShutter, double(tMin), double(tMax));
        sol.shutterNs = snapShutterFlickerDown(clamped, cfg.flickerPeriodNs, tMin, tMax);
    }

    // 3. Analog ISO selection:
    //    - IsoPriority: locked user ISO.
    //    - Auto & ShutterPriority: perceptual + guided histogram noise minimizer across [isoMin, isoMax].
    if (cfg.mode == Mode::IsoPriority) {
        sol.iso = std::clamp(cfg.lockedIso > 0 ? cfg.lockedIso : isoMin, isoMin, isoMax);
        sol.bestCostDb =
            float(evaluateIsoCostDb(sample, sol.shutterNs, sol.iso, cfg.frames, cfg.guidedMerge, cfg.reportedPerRequest));
        sol.baseIsoCostDb =
            float(evaluateIsoCostDb(sample, sol.shutterNs, isoMin, cfg.frames, cfg.guidedMerge, cfg.reportedPerRequest));
        return sol;
    }

    // 1/6-EV grid from isoMin to isoMax (~25 candidates, always including endpoints).
    // Tiny step-size-independent tie-break (0.002 dB/stop) keeps flat daylight plateaus cleanly at base ISO
    // without blocking real deep-shadow gains near analog max.
    constexpr int kSteps = 24;
    constexpr double kTieBreakDbPerStop = 0.002;
    const double loLog = std::log2(double(isoMin));
    const double hiLog = std::log2(double(isoMax));
    const double baseCost =
        evaluateIsoCostDb(sample, sol.shutterNs, isoMin, cfg.frames, cfg.guidedMerge, cfg.reportedPerRequest);
    int32_t bestIso = isoMin;
    double bestCost = baseCost;
    double bestScore = baseCost;

    int32_t prevIso = isoMin;
    for (int s = 1; s <= kSteps; ++s) {
        const double frac = double(s) / double(kSteps);
        const int32_t cand = (s == kSteps) ? isoMax : int32_t(std::lround(std::exp2(loLog + (hiLog - loLog) * frac)));
        if (cand <= prevIso || cand > isoMax) continue;
        prevIso = cand;
        const double cost =
            evaluateIsoCostDb(sample, sol.shutterNs, cand, cfg.frames, cfg.guidedMerge, cfg.reportedPerRequest);
        const double score = cost + kTieBreakDbPerStop * (std::log2(double(cand)) - loLog);
        if (score < bestScore) {
            bestScore = score;
            bestCost = cost;
            bestIso = cand;
        }
    }
    sol.iso = bestIso;
    sol.bestCostDb = float(bestCost);
    sol.baseIsoCostDb = float(baseCost);
    return sol;
}

// Smooth live-viewfinder state for LOFIC AE: holds hysteresis/damping on shutter and ISO separately so
// short-lived clipping cannot cause a one-frame exposure jump.
class LiveController {
   public:
    Solution update(const MeterSample& sample, const SolveConfig& cfg, uint64_t nowNs) noexcept {
        const Solution raw = solve(sample, cfg);
        if (!sample.valid()) return raw;
        if (primed_ && nowNs <= lastNs_) return lastOut_;
        const double dt = primed_ ? std::min(double(nowNs - lastNs_) * 1e-9, 0.05) : 1.0 / 30.0;
        if (!primed_) {
            primed_ = true;
            // Start at the realized sensor exposure, including on a metering switch.
            logShutter_ = std::log2(double(sample.exposureNs));
            logIso_ = std::log2(double(sample.iso));
        }
        lastNs_ = nowNs;

        const double wantLogT = std::log2(double(raw.shutterNs));
        const double wantLogI = std::log2(double(raw.iso));

        if (cfg.mode == Mode::ShutterPriority) {
            // User owns shutter immediately with zero lag.
            logShutter_ = wantLogT;
        } else {
            // Darken quickly to protect Short highlights; brighten smoothly to avoid flicker.
            const double diffT = wantLogT - logShutter_;
            const bool urgent = raw.shortWasClipped || std::abs(diffT) > 1.25;
            if (urgent || std::abs(diffT) > kShutterHysteresisEv) {
                const double tau = urgent ? 0.08 : (diffT < 0.0 ? 0.14 : 0.30);
                logShutter_ += std::clamp(diffT * (1.0 - std::exp(-dt / tau)), -4.0 * dt, 3.0 * dt);
            }
        }

        if (cfg.mode == Mode::IsoPriority) {
            logIso_ = wantLogI;
        } else {
            const double diffI = wantLogI - logIso_;
            if (std::abs(diffI) > kIsoHysteresisEv) {
                const double tau = std::abs(diffI) > 1.0 ? 0.12 : 0.30;
                logIso_ += std::clamp(diffI * (1.0 - std::exp(-dt / tau)), -4.0 * dt, 4.0 * dt);
            }
        }

        const int64_t tMin = shutterFloorNs(cfg);
        const int64_t tMax = std::max(tMin, cfg.shutterMaxNs);
        const auto [isoMin, isoMax] = clampRequestIsoRange(cfg.isoMin, cfg.isoMax, cfg.reportedPerRequest);

        logShutter_ = std::clamp(logShutter_, std::log2(double(tMin)), std::log2(double(tMax)));
        logIso_ = std::clamp(logIso_, std::log2(double(isoMin)), std::log2(double(isoMax)));
        Solution out = raw;
        // The raw shutter is already a whole light period. Once settled, use it directly
        // so rounding down the smoothed value cannot leave it stuck a period short.
        const bool settledFlicker = cfg.flickerPeriodNs > 0 && raw.shutterNs >= cfg.flickerPeriodNs &&
                                    std::abs(logShutter_ - wantLogT) <= kShutterHysteresisEv;
        if (cfg.mode != Mode::ShutterPriority && !settledFlicker) {
            const double tSmooth = std::clamp(std::exp2(logShutter_), double(tMin), double(tMax));
            out.shutterNs = snapShutterFlickerDown(tSmooth, cfg.flickerPeriodNs, tMin, tMax);
        }
        out.iso = std::clamp(int32_t(std::lround(std::exp2(logIso_))), isoMin, isoMax);
        lastOut_ = out;
        return out;
    }

    void reset() noexcept { *this = LiveController{}; }
    [[nodiscard]] bool primed() const noexcept { return primed_; }
    [[nodiscard]] const Solution& last() const noexcept { return lastOut_; }

    static constexpr double kShutterHysteresisEv = 0.12;
    static constexpr double kIsoHysteresisEv = 0.18;

   private:
    bool primed_ = false;
    double logShutter_ = 0.0;
    double logIso_ = 0.0;
    uint64_t lastNs_ = 0;
    Solution lastOut_{};
};

}  // namespace rawrcam::imaging::lofic_ae
