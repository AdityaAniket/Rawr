#pragma once
// Rawr 17U fork (Dec 31): quick photos in a row. A photo merged on the ring's own frames has two readers, the merge and the
// journal's writer. Its frames went back to the ring only if the journal was already whole when the merge let them go;
// otherwise all of them stayed until the photo's files were written, about 0.7 s more, and the ring had no place for the next
// photo's frames. Here each frame goes back once both have read it.
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

#include "rawr/zsl_ring/RawImageRing.h"

namespace rawrcam::capture::multiframe {

class FramePins final {
   public:
    using Snapshot = rawr::zsl_ring::RawImageRing::Snapshot;
    // `ids`: the ring frame behind each frame of the burst, in its order. One that `snapshot` does not hold is left alone.
    FramePins(Snapshot& snapshot, std::vector<std::uint64_t> ids)
        : snapshot_(&snapshot), ids_(std::move(ids)), read_(ids_.size(), 0u) {}
    void merged(std::size_t frame) noexcept { mark(frame, 1u); }  // the GPU is done with it
    void saved(std::size_t frame) noexcept { mark(frame, 2u); }   // its bytes are off the ring's image
    // The snapshot is about to go.
    void close() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot_ = nullptr;
    }

   private:
    void mark(std::size_t frame, std::uint8_t reader) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!snapshot_ || frame >= read_.size() || read_[frame] == 3u) return;
        read_[frame] |= reader;
        if (read_[frame] == 3u) snapshot_->release(ids_[frame]);
    }
    std::mutex mutex_;
    Snapshot* snapshot_;
    std::vector<std::uint64_t> ids_;
    std::vector<std::uint8_t> read_;
};

}  // namespace rawrcam::capture::multiframe
