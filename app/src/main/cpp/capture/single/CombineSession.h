#pragma once
// Rawr 17U fork: DRIVE on DOUBLE (double exposure) or DIPTYCH (two half frames side by side). Built like NIGHT STAR
// TRAILS' session (TrailsSession, from apos-fandango's Rawr X14U): while armed, each still's RAW is offered; the first
// two are kept (each still is also saved as an ordinary photo); then the app asks for the result and the next still
// request adopts it and goes through the normal DNG / JPEG outputs. The combine itself: CombineMath.
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "capture/single/SingleFrameCaptureTypes.h"

namespace rawrcam::capture {

class CombineSession {
public:
    enum class Kind { Double = 1, Diptych = 2 };
    static CombineSession& instance();

    void arm(Kind kind, uint32_t previewWidth);
    void disarm();
    bool armed() const;

    // A still's RAW is ready: the first two are kept. True when kept.
    bool offer(const SingleFrameSnapshot& snapshot);

    // The first frame's picture for the viewfinder (DOUBLE's ghost); false when none or no newer than sinceVersion.
    struct Preview {
        uint32_t width = 0, height = 0, version = 0;
        std::vector<uint8_t> rgba;
    };
    bool preview(uint32_t sinceVersion, Preview& out) const;

    struct Status {
        uint32_t frames = 0, refused = 0;
        int kind = 0;
        bool resultPending = false;
    };
    Status status() const;

    // Both frames are in: the next still request takes the result.
    bool requestResult();
    std::optional<SingleFrameSnapshot> takeResult();

private:
    CombineSession() = default;
    struct Kept {
        std::shared_ptr<imaging::RawSnapshot> frame;  // its own copy of the pixels
        float black[4] = {0, 0, 0, 0};
        float gain[4] = {1, 1, 1, 1};
    };
    mutable std::mutex mutex_;
    bool armed_ = false;
    bool resultRequested_ = false;
    Kind kind_ = Kind::Double;
    uint32_t previewWidth_ = 960;
    std::vector<Kept> kept_;
    SingleFrameSnapshot template_{};  // the second frame without its pixels (metadata, colour, tone)
    Status status_{};
    Preview preview_{};
};

}  // namespace rawrcam::capture
