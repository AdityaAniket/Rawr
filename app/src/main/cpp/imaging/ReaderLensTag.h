#pragma once
#include <cstdint>
#include <mutex>

namespace rawrcam::imaging {
// Rawr 17U fork, in-sensor zoom inside camera 0: one reader (one physical camera's RAW) carries two lenses in turn, the
// plain one and its in-sensor zoom, told apart by time. Frames from the first of the new sensor mode on belong to that
// lens; those still in flight belong to the one before. Each side (the reader's frames, the camera's results) keeps one.
class ReaderLensTag {
   public:
    // Frames from [fromNs] on are [lens]'s.
    void follow(uint64_t lens, int64_t fromNs) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (lens == 0) return;
        if (now_ != lens) {
            before_ = now_;
            now_ = lens;
        }
        fromNs_ = fromNs;
    }
    // [reader]: the generation the reader was made with, its lens until the first follow().
    uint64_t of(uint64_t reader, int64_t timestampNs) const {
        std::lock_guard<std::mutex> guard(mutex_);
        if (now_ == 0) return reader;
        return timestampNs >= fromNs_ ? now_ : before_ != 0 ? before_ : reader;
    }
    uint64_t latest(uint64_t reader) const {
        std::lock_guard<std::mutex> guard(mutex_);
        return now_ != 0 ? now_ : reader;
    }
    void reset() {
        std::lock_guard<std::mutex> guard(mutex_);
        now_ = before_ = 0;
        fromNs_ = 0;
    }

   private:
    mutable std::mutex mutex_;
    uint64_t now_ = 0, before_ = 0;
    int64_t fromNs_ = 0;
};
}  // namespace rawrcam::imaging
