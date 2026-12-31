#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>

namespace rawrcam::camera {

// Settings > Display & Control > Refocus a blurred picture.
inline std::atomic<bool>& focusRescueOn() {
    static std::atomic<bool> value{true};
    return value;
}

// Rawr 17U fork (Paulo, Dec 31): a safety net under the 1x's autofocus. The camera focuses there, and as a rule well; of 13 photos in
// a row, against a low sun, two were taken with the lens at 35 and 50 cm and everything metres away: once it called that focused,
// once it was still searching. So the app watches how sharp the picture as a whole is (imaging/BlurCheck.h) and steps in only when
// all of it stays blurred: then it looks for the focus itself, as on the 2x (IszFocusSearch.h). This is the when. A look that finds
// nothing better leaves the lens to the camera, and the net rests: until the picture has been sharp again, or the camera has taken the
// lens somewhere else.
class FocusRescue {
   public:
    static constexpr int kSure = 2;                // readings in a row: one alone may be the lens or the phone on its way
    static constexpr int64_t kBlurredMs = 500;     // blurred for this long, the camera's own search over
    static constexpr int64_t kSearchingMs = 1200;  // or not over
    static constexpr int64_t kPressedMs = 200, kPressedSearchingMs = 700;  // the same, with a photo waiting
    static constexpr int64_t kGapMs = 900;         // nothing to judge meanwhile (a wall, the dark): the streak is over
    // After a look that found nothing better; [kRestAnywayMs] when it found nothing at all.
    static constexpr int64_t kRestMs = 4000, kRestAnywayMs = 20'000;

    // One reading. True when a blur that was sure is over: a photo leaves out the frames from before.
    bool read(bool judged, bool blurred, int64_t nowMs) {
        if (judged && !blurred) sharpSinceRest_ = true;
        if (resting(nowMs)) {
            (void)end();
            return false;
        }
        if (!judged) return sinceMs_ >= 0 && nowMs - lastMs_ > kGapMs ? end() : false;
        if (!blurred) return end();
        if (sinceMs_ < 0) sinceMs_ = nowMs;
        lastMs_ = nowMs;
        ++count_;
        return false;
    }
    // Everything has been blurred for this long; 0: it is not, or not surely.
    [[nodiscard]] int64_t blurredMs(int64_t nowMs) const { return count_ >= kSure ? nowMs - sinceMs_ : 0; }
    [[nodiscard]] bool resting(int64_t nowMs) const {
        if (restedAtMs_ < 0) return false;
        const auto rested = nowMs - restedAtMs_;
        if (rested < kRestMs) return true;
        if (sharpSinceRest_) return false;
        return restWithin_ > 0.0f ? std::abs(lens_ - restAt_) <= restWithin_ : rested < kRestAnywayMs;
    }
    // The app looks now (IszFocusHold still waits for the phone to stand still).
    [[nodiscard]] bool due(int64_t nowMs, bool searching, bool pressed) const {
        const auto blurred = blurredMs(nowMs);
        return blurred > 0 && !resting(nowMs) && blurred >= (searching ? (pressed ? kPressedSearchingMs : kSearchingMs) : (pressed ? kPressedMs : kBlurredMs));
    }
    // A photo waits for the look, or for the camera's own search to end. From the first blurred reading on: the next one, 0.13 s
    // later, settles it (Dec 31: a photo pressed between the two was taken blurred).
    [[nodiscard]] bool pending(int64_t nowMs) const { return sinceMs_ >= 0 && !resting(nowMs); }
    void lens(float diopters) { lens_ = diopters; }  // where it stands, each frame
    // [within]: the camera had it right at [at]; as long as the lens stays that close there is nothing to look for.
    void rest(int64_t nowMs, float at = 0.0f, float within = 0.0f) {
        end();
        restedAtMs_ = nowMs;
        restAt_ = at;
        restWithin_ = within;
        sharpSinceRest_ = false;
    }
    // Another lens, a look begun: the readings from before say nothing any more.
    void forget() { end(); }

   private:
    bool end() {
        const bool sure = count_ >= kSure;
        sinceMs_ = lastMs_ = -1;
        count_ = 0;
        return sure;
    }
    int64_t sinceMs_ = -1, lastMs_ = -1, restedAtMs_ = -1;
    int count_ = 0;
    bool sharpSinceRest_ = false;
    float lens_ = 0.0f, restAt_ = 0.0f, restWithin_ = 0.0f;
};

}  // namespace rawrcam::camera
