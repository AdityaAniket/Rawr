#pragma once

#include <algorithm>
#include <cmath>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

// Gyro video stabilisation. The shake track (StabilizerTrack) and the Kotlin
// gyro integrator (video/StabilizerSensor.kt) come from apos-fandango's Rawr
// X14U fork (github.com/apos-fandango/rawr-xiaomi14u, commit 9bd6bac, GPL-3.0).
// The 17U applies it in the recording fast path as a per-frame warp (shift and
// turn, sub-pixel) of the sampling window inside the sensor margin, in the
// fast pass itself (video_fast_yuv.comp, VIDEO_FAST_WARP).
namespace rawrcam::geometry {

// Small camera rotations (radians, image axes: x right, y down, z forward) of
// the shake: the camera's turn minus its smoothed path, at timeNs.
struct StabilizerSample {
    int64_t timeNs = 0;  // CLOCK_BOOTTIME (SensorEvent.timestamp)
    float pitch = 0.0f;  // about x
    float yaw = 0.0f;    // about y
    float roll = 0.0f;   // about z (the lens axis); with horizon levelling, the tilt from level instead
    // The camera's integrated turn (before smoothing), only for the RawrStab trace.
    float rawPitch = 0.0f, rawYaw = 0.0f, rawRoll = 0.0f;
};

class StabilizerTrack {
   public:
    void push(const StabilizerSample& s) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (count_ > 0 && s.timeNs <= ring_[(head_ + kSize - 1) % kSize].timeNs) return;
        ring_[head_] = s;
        head_ = (head_ + 1) % kSize;
        if (count_ < kSize) ++count_;
    }
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        count_ = 0;
        head_ = 0;
    }
    // The shake at timeNs, interpolated; false with no sample within half a second.
    bool at(int64_t timeNs, StabilizerSample& out) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (count_ == 0) return false;
        const auto get = [&](size_t i) -> const StabilizerSample& {
            return ring_[(head_ + kSize - count_ + i) % kSize];
        };
        const auto& first = get(0);
        const auto& last = get(count_ - 1);
        constexpr int64_t kNear = 500'000'000;
        if (timeNs >= last.timeNs) {
            if (timeNs - last.timeNs > kNear) return false;
            out = last;
            return true;
        }
        if (timeNs <= first.timeNs) {
            if (first.timeNs - timeNs > kNear) return false;
            out = first;
            return true;
        }
        size_t lo = 0, hi = count_ - 1;
        while (hi - lo > 1) {
            const size_t mid = (lo + hi) / 2;
            if (get(mid).timeNs <= timeNs) lo = mid;
            else hi = mid;
        }
        const auto& a = get(lo);
        const auto& b = get(hi);
        const float t = float(double(timeNs - a.timeNs) / double(b.timeNs - a.timeNs));
        out.timeNs = timeNs;
        out.pitch = a.pitch + t * (b.pitch - a.pitch);
        out.yaw = a.yaw + t * (b.yaw - a.yaw);
        out.roll = a.roll + t * (b.roll - a.roll);
        out.rawPitch = a.rawPitch + t * (b.rawPitch - a.rawPitch);
        out.rawYaw = a.rawYaw + t * (b.rawYaw - a.rawYaw);
        out.rawRoll = a.rawRoll + t * (b.rawRoll - a.rawRoll);
        return true;
    }

   private:
    static constexpr size_t kSize = 1024;  // about 4 s at the 17U gyro's ~240 Hz
    mutable std::mutex mutex_;
    std::array<StabilizerSample, kSize> ring_{};
    size_t head_ = 0;
    size_t count_ = 0;
};

inline StabilizerTrack& stabilizerTrack() noexcept {
    static StabilizerTrack track;
    return track;
}
// On while Settings > Video Encoder > Stabilisation is on (video mode).
inline std::atomic<bool>& stabilizerEnabled() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
// Capture time (CLOCK_BOOTTIME, middle of the exposure) of the video frame being recorded now.
inline std::atomic<int64_t>& stabilizerFrameTimeNs() noexcept {
    static std::atomic<int64_t> value{0};
    return value;
}
// The lens's focal length in RAW pixels (0 = unknown, no stabilisation).
inline std::atomic<float>& stabilizerFocalPx() noexcept {
    static std::atomic<float> value{0.0f};
    return value;
}
// Rawr 17U fork (Paulo and Vladislav Fedorov, Dec 15: the picture jumped about 1.6% of its width a quarter
// second into each stabilised take, most likely the lens re-centring as OIS went off): whether the last recorded
// frame got the stabilisation, -1 = not known yet (since the stabilisation was switched on). It stays between
// takes, so OIS can be off already in the viewfinder when the next take will be stabilised, and on when it won't.
inline std::atomic<int>& stabilizerLastFrameApplied() noexcept {
    static std::atomic<int> value{-1};
    return value;
}

// Shift room the current recording leaves on each axis, as an angle (radians): the gyro integrator keeps the
// shake inside it, pulling its smoothed path along at the edge. 0 = no room (no stabilisation).
inline std::atomic<float>& stabilizerRoomX() noexcept {
    static std::atomic<float> value{0.0f};
    return value;
}
inline std::atomic<float>& stabilizerRoomY() noexcept {
    static std::atomic<float> value{0.0f};
    return value;
}
// Horizon levelling on (Settings > Video Encoder > Stabilisation > Level horizon): the warp zooms 1.1x to 1.25x (what
// a 9 degree turn needs with the recording's margins) and turns by the tilt from level first.
inline std::atomic<bool>& stabilizerLevelHorizon() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
// Rawr 17U fork: Strong stabilisation zooms 1.1x whenever the frame turns, with or without Level horizon. In 4K the
// side margin is only ~120 px; with the zoom it is ~290 px (Paulo, Dec 13, vfilm51: with Level horizon, and so the
// zoom, the sideways shake left was 68%; without it 97%).
inline std::atomic<bool>& stabilizerStrongZoom() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
// Horizon levelling's zoom, as a sampling scale (< 1 = zoomed in): the smallest of 1.1x and what a kStabLevelTurn turn
// needs with the window's margins, up to 1.25x. halfW/halfH: half the record window, marginX/Y: the room around it
// (RAW pixels). One rule for the recorder (video/VideoRecorder.cpp) and the idle viewfinder.
inline constexpr float kStabLevelTurn = 0.157f;  // 9 degrees, inside the fast pass's ~10 degree RGB tile ring
inline constexpr float kStabMinLevelZoom = 1.1f, kStabMaxLevelZoom = 1.25f;
inline float stabilizerLevelScale(float halfW, float halfH, float marginX, float marginY) noexcept {
    const float c = std::cos(kStabLevelTurn), sn = std::sin(kStabLevelTurn);
    const float fit =
        std::min((halfW + marginX) / (halfW * c + halfH * sn), (halfH + marginY) / (halfW * sn + halfH * c));
    return std::clamp(fit, 1.0f / kStabMaxLevelZoom, 1.0f / kStabMinLevelZoom);
}

// Rawr 17U fork (itzdfplayer, Dec 14: the 4K / 1080p viewfinder jumped in at REC): the zoom a recording of this
// window will get from the stabilisation (1 = none), so the idle viewfinder frames it before recording, as Open Gate's
// crop is. Level horizon: stabilizerLevelScale; Strong without it: 1.1x where the frame turns (30 fps and below);
// [highFps] = above 30 fps. The recorder decides per take; this is the same rule ahead of it.
inline float stabilizerPreviewZoom(float halfW, float halfH, float marginX, float marginY, bool highFps) noexcept {
    if (!stabilizerEnabled().load(std::memory_order_relaxed)) return 1.0f;
    if (stabilizerLevelHorizon().load(std::memory_order_relaxed))
        return 1.0f / stabilizerLevelScale(halfW, halfH, std::max(0.0f, marginX), std::max(0.0f, marginY));
    if (!highFps && stabilizerStrongZoom().load(std::memory_order_relaxed)) return kStabMinLevelZoom;
    return 1.0f;
}
// Rawr 17U fork: the frame's rolling shutter readout, first row to last (SENSOR_ROLLING_SHUTTER_SKEW; 0 = not
// reported), and the correction's switch: debug.rawr.stab.rs 1 on (default), 0 off, -1 the opposite sign (tests).
inline std::atomic<int64_t>& stabilizerReadoutNs() noexcept {
    static std::atomic<int64_t> value{0};
    return value;
}
// Turn (roll) room of the current recording in radians, with no shift: the corners' margin over half the frame.
inline std::atomic<float>& stabilizerRoomRoll() noexcept {
    static std::atomic<float> value{0.0f};
    return value;
}

}  // namespace rawrcam::geometry
