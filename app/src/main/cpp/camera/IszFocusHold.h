#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace rawrcam::camera {

// How bright the picture's dark, middle and bright parts are (log2, whatever the exposure), the centre counted three times.
struct SceneTones {
    std::array<float, 3> ev{};
};

// Rawr 17U fork (Paulo, Dec 29): on the 17 Ultra's 2x in-sensor zoom the camera's autofocus never rests (24 s of scans on a still
// scene, each breath of the lens a jump of the zoom), and it ends far behind the subject, after a tap too. So once the picture stands still, or a tap's own scan has ended, the app looks for the focus itself
// (IszFocusSearch.h) and holds the lens there until the phone turns (FramingChangeWatcher), the picture or the face in it changes, a
// tap, or a lens change. This is the when; NativeCameraController moves the lens. While a video records only a tap makes it look again
// (Paulo's choice: a look is seen in the picture), and a lens taken then starts where the one before it was focused.
class IszFocusHold {
   public:
    static constexpr int64_t kSettleMs = 400;    // after a start: the first pictures
    static constexpr int64_t kWindowMs = 500;    // the picture has stood still for this long
    static constexpr float kStillEv = 0.25f;     // more is a phone still on its way
    static constexpr int64_t kTapScanMs = 900;   // a tap: the camera's own scan, this long at most
    static constexpr int64_t kReferenceMs = 500; // after the look: what the meter then sees is the reference
    static constexpr int64_t kChangedMs = 600;   // a change this long is one, not a passer-by
    static constexpr float kToneShapeEv = 0.4f;  // parts of the picture against each other: something else is there
    static constexpr float kToneAllEv = 1.0f;    // all of it, as a cloud: only when large
    static constexpr float kFaceShare = 0.25f;

    struct Frame {
        int64_t nowMs = 0;
        bool wanted = false;       // the 2x in-sensor zoom, continuous autofocus
        bool recording = false;
        std::optional<float> carried;  // recording: the last lens's focus, when it holds for this one (the same optics)
        bool due = true;           // false: nothing to look for (the 1x's safety net, FocusRescue.h, while the picture is sharp)
        bool tapped = false;       // a tap is being focused
        bool scanned = false;      // and the camera's own scan for it has ended
        uint64_t epoch = 0;        // the focus controls' own: a tap, a clear or a mode change starts over
        std::optional<float> diopters;
        std::optional<SceneTones> tones;
        float faceHeight = 0.0f;   // the face autofocus follows; 0 without one
    };
    enum class Change { None, Look, Held, Released };

    [[nodiscard]] std::optional<float> held() const { return held_; }
    [[nodiscard]] const char* reason() const { return reason_; }
    // The look has ended: the lens stands at [diopters].
    void settle(float diopters, int64_t nowMs) {
        held_ = diopters;
        tones_.reset();
        changedMs_ = -1;
        referenceFromMs_ = nowMs + kReferenceMs;
    }
    // The look found nothing better: the lens goes back to the camera.
    void letGo(int64_t nowMs) {
        held_.reset();
        tones_.reset();
        seen_.clear();
        changedMs_ = -1;
        startedMs_ = nowMs;
        reason_ = "nothing_better";
    }
    // The same hold under the focus controls' new epoch (a tap's time is over; its focus stays).
    void adopt(uint64_t epoch) { epoch_ = epoch; }
    [[nodiscard]] uint64_t epoch() const { return epoch_; }

    Change update(const Frame& f) {
        if (!f.wanted) {
            const bool was = held_.has_value();
            restart(f, "lens_or_mode");
            startedMs_ = -1;
            return was ? Change::Released : Change::None;
        }
        const bool over = recording_ && !f.recording && startedMs_ >= 0;  // what the phone turned to meanwhile comes now
        recording_ = f.recording;
        if (startedMs_ < 0 || f.epoch != epoch_ || over) {
            const bool was = held_.has_value();
            // The phone turned (its clear): not while recording.
            if (was && f.recording && !f.tapped) {
                epoch_ = f.epoch;
                return Change::Held;
            }
            restart(f, over ? "recorded" : "asked");
            return was ? Change::Released : Change::None;
        }
        if (held_) {
            if (f.recording) {
                tones_.reset();
                return Change::None;
            }
            if (f.nowMs < referenceFromMs_) return Change::None;
            if (!tones_) {
                tones_ = f.tones;
                face_ = f.faceHeight;
            }
            const char* why = changed(f);
            if (!why) {
                changedMs_ = -1;
                return Change::None;
            }
            if (changedMs_ < 0) changedMs_ = f.nowMs;
            if (f.nowMs - changedMs_ < kChangedMs) return Change::None;
            restart(f, why);
            return Change::Released;
        }
        if (f.recording && !f.tapped && f.carried && std::isfinite(*f.carried)) {
            settle(*f.carried, f.nowMs);
            return Change::Held;
        }
        if (!f.diopters || !std::isfinite(*f.diopters) || *f.diopters < 0.0f) return Change::None;
        if (f.tapped) {
            // Recording: at once, or the camera's own scan would be seen before the look.
            if (!f.recording && !f.scanned && f.nowMs - startedMs_ < kTapScanMs) return Change::None;
        } else {
            if (f.nowMs - startedMs_ < kSettleMs) return Change::None;
            seen_.push_back({f.nowMs, f.tones});
            while (seen_.size() > 1 && f.nowMs - seen_[1].ms >= kWindowMs) seen_.erase(seen_.begin());
            if (f.nowMs - seen_.front().ms < kWindowMs) return Change::None;
            for (size_t i = 0; i < 3; ++i) {
                float low = INFINITY, high = -INFINITY;
                for (const auto& s : seen_)
                    if (s.tones) {
                        low = std::min(low, s.tones->ev[i]);
                        high = std::max(high, s.tones->ev[i]);
                    }
                if (high - low > kStillEv) return Change::None;
            }
        }
        if (!f.due) return Change::None;
        settle(*f.diopters, f.nowMs);
        return Change::Look;
    }

   private:
    struct Seen {
        int64_t ms;
        std::optional<SceneTones> tones;
    };
    void restart(const Frame& f, const char* why) {
        held_.reset();
        tones_.reset();
        seen_.clear();
        changedMs_ = -1;
        startedMs_ = f.nowMs;
        epoch_ = f.epoch;
        reason_ = why;
    }
    [[nodiscard]] const char* changed(const Frame& f) const {
        if ((f.faceHeight > 0.0f) != (face_ > 0.0f)) return "face";
        if (face_ > 0.0f && std::abs(f.faceHeight / face_ - 1.0f) > kFaceShare) return "face";
        if (!tones_ || !f.tones) return nullptr;
        std::array<float, 3> d{};
        for (size_t i = 0; i < 3; ++i) d[i] = f.tones->ev[i] - tones_->ev[i];
        const float all = (d[0] + d[1] + d[2]) / 3.0f;
        if (std::abs(all) > kToneAllEv) return "light";
        for (const float x : d)
            if (std::abs(x - all) > kToneShapeEv) return "picture";
        return nullptr;
    }
    std::optional<float> held_;
    std::optional<SceneTones> tones_;
    float face_ = 0.0f;
    std::vector<Seen> seen_;
    int64_t startedMs_ = -1, changedMs_ = -1, referenceFromMs_ = 0;
    uint64_t epoch_ = 0;
    const char* reason_ = "";
    bool recording_ = false;
};

}  // namespace rawrcam::camera
