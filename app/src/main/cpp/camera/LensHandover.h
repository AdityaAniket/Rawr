#pragma once
// Rawr 17U fork (Minh, Dec 27): what one lens hands the next when the zoom goes from one to the other on the 17 Ultra, so
// that the picture goes on instead of jumping: brightness, colour, where the lens looks, and focus. Measured on his clips
// of Dec 27 (12:17, 12:34:04, 12:34:44), their log, and six two-lens pairs of Dec 24-25. Plain C++, tested in
// tests/native/lens_handover_test.cpp.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rawrcam::camera {

// ---- Zoom against the 1x, as the app counts it (TeleOpticalZoom.kt): the tele's optics at 75-100 mm are code 3.2-4.3.
[[nodiscard]] inline double lensBaseZoom(std::string_view camera, double opticalCode) {
    if (camera == "3") return 0.6;
    if (camera == "2") return 1.0;
    if (camera == "4") return (75.0 + (std::clamp(opticalCode, 3.2, 4.3) - 3.2) / 0.044) / 23.4;
    return 0.0;
}
// Both lenses show nearly the same part of the scene: a zoom passing over, not a button to another view.
[[nodiscard]] inline bool sameView(double fromZoom, double toZoom) {
    return fromZoom > 0.0 && toZoom > 0.0 && std::fabs(std::log2(fromZoom / toZoom)) < 0.2;
}

// ---- Brightness. How much brighter a lens's RAW is than its f-number, shutter and ISO say, in EV: the same view on both
// sides of a switch, metered (log 12:34: 1x to tele -1.58, tele to 1x +1.70, 1x to 0.6x -1.55; dual gain 1x to tele -1.1).
[[nodiscard]] inline std::optional<double> lensSensitivityEv(std::string_view camera, std::string_view lensId) {
    const auto ends = [&](std::string_view s) { return lensId.size() >= s.size() && lensId.substr(lensId.size() - s.size()) == s; };
    if (ends(" Normal")) {
        if (camera == "2") return 1.6;
        if (camera == "3" || camera == "4") return 0.0;
    } else if (ends(" DCG")) {
        if (camera == "2") return 1.1;
        if (camera == "4") return 0.0;
    }
    return std::nullopt;
}
// EV the next lens needs on top of the f-numbers for the same RAW. Only between lenses of one kind.
[[nodiscard]] inline std::optional<double> sensitivityStepEv(std::string_view fromCamera, std::string_view fromLens,
                                                             std::string_view toCamera, std::string_view toLens) {
    const auto kind = [](std::string_view l) { return l.substr(l.find_last_of(' ') == l.npos ? 0 : l.find_last_of(' ')); };
    if (kind(fromLens) != kind(toLens)) return std::nullopt;
    const auto a = lensSensitivityEv(fromCamera, fromLens), b = lensSensitivityEv(toCamera, toLens);
    if (!a || !b) return std::nullopt;
    return *a - *b;
}
// The mean of a metered histogram (linear light, clipped samples at the clip), as log2. The mean, not the key: a first
// frame out of focus keeps its mean, while its median moves by half an EV and more.
template <typename Bins>
[[nodiscard]] std::optional<double> histogramMeanEv(const Bins& bins, float clipLuma, double minEv = -20.0, double maxEv = 4.0) {
    const std::size_t n = std::size(bins);
    if (n < 2 || !(clipLuma > 0.0f)) return std::nullopt;
    double sum = 0.0, weight = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double w = double(bins[i]);
        if (w <= 0.0) continue;
        weight += w;
        sum += w * (i + 1 == n ? double(clipLuma) : i == 0 ? 0.0 : std::exp2(minEv + (double(i) + 0.5) * (maxEv - minEv) / double(n)));
    }
    if (!(weight > 0.0) || !(sum > 0.0)) return std::nullopt;
    return std::log2(sum / weight);
}
// A switch under way or just done, for the frame lane: from which lens to which, and whether the view goes on.
struct LensHandover {
    uint64_t from = 0, to = 0;  // CameraContextMetadata::cameraContextGeneration
    // Set: another mode of the same sensor showing another part of the scene (modeStepEv). The exposure itself goes on; the
    // two means say nothing about each other.
    std::optional<double> stepEv{};
};
// Rawr 17U fork (Dec 28): the in-sensor zoom by its button, to and from the plain lens of its sensor. EV the next one needs for the
// same brightness: the same view on both, by the zoom resting (log 12:47-12:48: 1x to its ISZ -0.2, back +0.2; the tele none).
// It metered its own at once and showed the last one's exposure darker: a sky clipped by it was a flat grey for half a second.
[[nodiscard]] inline std::optional<double> modeStepEv(std::string_view camera, bool fromIsz, bool toIsz, std::string_view plainLens) {
    if (fromIsz == toIsz || plainLens.size() < 7 || plainLens.substr(plainLens.size() - 7) != " Normal") return std::nullopt;
    if (camera == "2") return toIsz ? -0.2 : 0.2;
    if (camera == "4") return 0.0;
    return std::nullopt;
}
class LensHandoverNote {
   public:
    static LensHandoverNote& instance() {
        static LensHandoverNote note;
        return note;
    }
    void set(LensHandover h) {
        std::lock_guard<std::mutex> guard(mutex_);
        now_ = h;
    }
    [[nodiscard]] LensHandover get() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return now_;
    }

   private:
    mutable std::mutex mutex_;
    LensHandover now_;
};
// What the lens in use last showed: scene = its mean less its exposure (log2 of shutter x ISO), target = the exposure shown.
struct ShownExposure {
    uint64_t generation = 0, timestampNs = 0;
    double scene = 0.0, target = 0.0;
};
// The exposure at which the new lens shows the scene as bright as the last one did.
[[nodiscard]] inline std::optional<double> matchedTarget(const ShownExposure& last, const LensHandover& h, uint64_t generation,
                                                         uint64_t timestampNs, double scene) {
    if (h.to == 0 || generation != h.to || last.generation != h.from || last.timestampNs == 0) return std::nullopt;
    const uint64_t apart = timestampNs > last.timestampNs ? timestampNs - last.timestampNs : last.timestampNs - timestampNs;
    if (apart > 1'500'000'000ULL) return std::nullopt;
    const double step = h.stepEv.value_or(last.scene - scene);
    if (!std::isfinite(step) || std::fabs(step) > 4.5) return std::nullopt;
    return last.target + step;
}

// ---- Where the lens looks. The tele's middle lies 44 px left and 66 px below the 1x's middle on its 4096 x 3072 RAW in
// video (three clips' cuts; the photos' six pairs say -44 +- 17, +52 +- 2), and it is 3.13x, not the 3.2x the zoom counts. From 2x to the
// tele the 1x's window moves and widens to that, so that the tele takes over where it stands.
struct LensAim {
    float zoom = 1.0f;          // the zoom to crop by, of this frame
    float x = 0.0f, y = 0.0f;   // the window's middle from the frame's, in shares of the RAW frame
};
[[nodiscard]] inline LensAim lensAim(std::string_view camera, float zoom, float sensorZoom = 1.0f) {
    LensAim aim{zoom};
    const float sensor = std::max(sensorZoom, 1.0f), total = zoom * sensor;
    if (camera != "2" || !(total > 2.0f) || !std::isfinite(total)) return aim;
    constexpr float kTele = 75.0f / 23.4f, kTrueTele = 3.13f, kX = -44.0f / 4096.0f, kY = 66.0f / 3072.0f;
    const float u = std::min(1.0f, std::log2(total / 2.0f) / std::log2(kTele / 2.0f));
    const float t = u * u * (3.0f - 2.0f * u);
    aim.zoom = std::max(1.0f, zoom * (1.0f + (kTrueTele / kTele - 1.0f) * t));
    const float room = std::max(0.0f, 0.5f - 0.5f / aim.zoom);  // the window stays in the frame
    aim.x = std::clamp(kX * t * sensor, -room, room);
    aim.y = std::clamp(kY * t * sensor, -room, room);
    return aim;
}

// ---- Colour. The new lens starts at the white the last one showed and eases to its own over a second. Its first two
// frames carry an old white (log 12:34:50: 2.43/1.44, then 2.16/1.61): an orange flash. From one lens to the other by the
// gains the camera's own Auto settles at on both, not by their DNG calibrations: those disagree (the 1x's 2.44/1.57 came out
// as 2.54/1.55 on the tele, as orange as the flash). A first guess from a few switches, corrected by each one.
class WhiteCarry {
   public:
    // [gains]: R, Gr, Gb, B of an Auto white balance frame of the viewfinder. [viewGoesOn]: the zoom passed over to this lens
    // (sameView), so both saw the same light. True: changed.
    // [lens]: the lens's generation. Another sensor mode of the same camera (in-sensor zoom, dual gain): its Auto may start over some
    // frames later (the tele ISZ, Dec 28: one step, sand R/G -0.3 EV, 8 frames after the switch); a step soon after eases too.
    bool apply(std::string_view camera, uint64_t timestampNs, std::array<float, 4>& gains, bool viewGoesOn, uint64_t lens = 0) {
        const float green = 0.5f * (gains[1] + gains[2]);
        if (camera.empty() || timestampNs == 0 || !(green > 0.0f) || !(gains[0] > 0.0f) || !(gains[3] > 0.0f)) return false;
        const std::array<float, 2> own{gains[0] / green, gains[3] / green};
        const bool recent = lastNs_ != 0 && timestampNs > lastNs_ && timestampNs - lastNs_ < 1'500'000'000ULL;
        if (camera != camera_) {
            startNs_ = learnNs_ = 0;
            const auto *from = scale(camera_), *to = scale(camera);
            if (recent && from && to) {
                for (size_t i = 0; i < 2; ++i) start_[i] = shown_[i] * (*to)[i] / (*from)[i];
                if (near(start_[0], own[0]) && near(start_[1], own[1])) startNs_ = timestampNs;
                if (viewGoesOn && settled_) {
                    before_ = own_;
                    beforeCamera_ = camera_;
                    learnNs_ = timestampNs;
                }
            }
            camera_ = std::string(camera);
            sinceNs_ = timestampNs;
            modeNs_ = 0;
            lens_ = lens;
        } else if (stepped(timestampNs, own, recent, lens)) {
            start_ = shown_;
            startNs_ = timestampNs;
            learnNs_ = 0;
        } else if (learnNs_ != 0 && timestampNs - learnNs_ > kLearnNs) {
            learn(own);
            learnNs_ = 0;
        }
        settled_ = timestampNs - sinceNs_ > kLearnNs;
        const bool changed = blend(timestampNs, gains);
        own_ = own;
        shown_ = {gains[0] / green, gains[3] / green};
        lastNs_ = timestampNs;
        return changed;
    }
    // A photo of the lens in use: as the viewfinder has it at that moment.
    bool blend(uint64_t timestampNs, std::array<float, 4>& gains) const {
        if (startNs_ == 0 || timestampNs < startNs_) return false;
        const float t = std::clamp((float(double(timestampNs - startNs_) * 1.0e-9) - kHoldSec) / kEaseSec, 0.0f, 1.0f);
        const float w = 1.0f - t * t * (3.0f - 2.0f * t);
        const float green = 0.5f * (gains[1] + gains[2]);
        if (!(w > 0.0f) || !(green > 0.0f)) return false;
        gains[0] = green * std::exp2(std::log2(gains[0] / green) * (1.0f - w) + std::log2(start_[0]) * w);
        gains[3] = green * std::exp2(std::log2(gains[3] / green) * (1.0f - w) + std::log2(start_[1]) * w);
        return true;
    }
    [[nodiscard]] const std::string& camera() const { return camera_; }
    [[nodiscard]] bool startedAt(uint64_t timestampNs) const { return startNs_ != 0 && startNs_ == timestampNs; }
    // What was learned stays.
    void reset() {
        camera_.clear();
        lastNs_ = startNs_ = learnNs_ = modeNs_ = lens_ = 0;
        settled_ = false;
    }
    [[nodiscard]] const std::array<float, 2>* scale(std::string_view camera) const {
        return camera == "2" ? &main_ : camera == "4" ? &tele_ : camera == "3" ? &wide_ : nullptr;
    }
    static constexpr float kHoldSec = 0.1f, kEaseSec = 1.0f;
    static constexpr uint64_t kModeNs = 1'500'000'000;  // after a change of sensor mode
    static constexpr float kStepEv = 0.04f;             // between two frames; Auto itself moves by less
    static constexpr uint64_t kLearnNs = 700'000'000;  // Auto has answered the new lens's frames by then

   private:
    bool stepped(uint64_t timestampNs, const std::array<float, 2>& own, bool recent, uint64_t lens) {
        if (lens != lens_) {
            lens_ = lens;
            modeNs_ = timestampNs;
        }
        if (!recent || modeNs_ == 0 || timestampNs - modeNs_ > kModeNs) return false;
        float step = 0.0f;
        for (size_t i = 0; i < 2; ++i) {
            if (!near(own[i], own_[i]) || !near(own[i], shown_[i])) return false;
            step = std::max(step, std::fabs(std::log2(own[i] / own_[i])));
        }
        return step > kStepEv;
    }
    static bool near(float a, float b) { return a > 0.0f && b > 0.0f && std::fabs(std::log2(a / b)) < 0.8f; }
    // One end is the 1x: the zoom goes through it.
    void learn(const std::array<float, 2>& own) {
        const bool toMain = camera_ == "2";
        const std::string& other = toMain ? beforeCamera_ : camera_;
        if (toMain == (beforeCamera_ == "2")) return;
        auto& s = other == "4" ? tele_ : wide_;
        const auto& first = other == "4" ? kTele : kWide;
        for (size_t i = 0; i < 2; ++i) {
            const float seen = toMain ? before_[i] / own[i] : own[i] / before_[i];
            if (!(seen > 0.0f) || std::fabs(std::log2(seen / first[i])) > 0.5f) return;  // the light changed
            const float next = std::log2(s[i]) + 0.3f * std::log2(seen / s[i]);
            s[i] = std::exp2(std::clamp(next, std::log2(first[i]) - 0.3f, std::log2(first[i]) + 0.3f));
        }
    }
    // Red and blue gain against the 1x's in the same light.
    static constexpr std::array<float, 2> kTele{0.87f, 1.08f}, kWide{0.85f, 1.06f};
    std::array<float, 2> main_{1.0f, 1.0f}, tele_ = kTele, wide_ = kWide;
    std::string camera_, beforeCamera_;
    std::array<float, 2> start_{1.0f, 1.0f}, own_{1.0f, 1.0f}, shown_{1.0f, 1.0f}, before_{1.0f, 1.0f};  // R/G, B/G
    uint64_t lastNs_ = 0, startNs_ = 0, learnNs_ = 0, sinceNs_ = 0, modeNs_ = 0, lens_ = 0;
    bool settled_ = false;
};

// ---- Focus. Where the next lens focused after earlier switches from about the same distance. Only the tele's focus scale
// is calibrated, so there is no formula from one to the other: learned while the app runs, and used only close to a
// distance seen. Dioptres as each camera reports them.
class FocusHandover {
   public:
    void learn(const std::string& from, const std::string& to, float fromFocus, float toFocus) {
        if (!valid(fromFocus) || !valid(toFocus)) return;
        for (auto& e : seen_)
            if (e.from == from && e.to == to && std::fabs(e.a - fromFocus) < 0.5f * reach(fromFocus)) {
                e.a += 0.5f * (fromFocus - e.a);
                e.b += 0.5f * (toFocus - e.b);
                return;
            }
        if (seen_.size() >= 48) seen_.erase(seen_.begin());
        seen_.push_back({from, to, fromFocus, toFocus});
    }
    [[nodiscard]] std::optional<float> expect(const std::string& from, const std::string& to, float focus) const {
        if (!valid(focus)) return std::nullopt;
        const Entry *below = nullptr, *above = nullptr;
        for (const auto& e : seen_) {
            if (e.from != from || e.to != to || std::fabs(e.a - focus) > reach(focus)) continue;
            if (e.a <= focus && (!below || e.a > below->a)) below = &e;
            if (e.a >= focus && (!above || e.a < above->a)) above = &e;
        }
        if (below && above && above->a > below->a)
            return below->b + (above->b - below->b) * (focus - below->a) / (above->a - below->a);
        if (below || above) return (below ? below : above)->b;
        return std::nullopt;
    }

   private:
    struct Entry {
        std::string from, to;
        float a = 0.0f, b = 0.0f;
    };
    static bool valid(float d) { return std::isfinite(d) && d >= 0.0f && d < 40.0f; }
    static float reach(float d) { return std::max(0.12f, 0.12f * d); }
    std::vector<Entry> seen_;
};

}  // namespace rawrcam::camera
