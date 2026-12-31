// Shutter presses while earlier bursts still hold ring frames. A press must freeze the recent frames that exist,
// not fail because of an older frame another capture is holding, and not mix in frames from an earlier moment.
#include <cassert>
#include <cstdint>
#include <iostream>
#include <optional>

#include "capture/multiframe/FramePins.h"
#include "capture/multiframe/MultiframeFrameRing.h"
#include "capture/multiframe/QuickPhotos.h"
#include "fake_ring_vulkan.h"

namespace {
using rawrcam::capture::multiframe::FrozenBurst;
using rawrcam::capture::multiframe::MultiframeFrameRing;

constexpr std::uint64_t kFrameNs = 33'333'333;

struct Camera {
    MultiframeFrameRing ring;
    std::uint64_t now = 1'000'000'000;
    explicit Camera(std::size_t slots) : ring(handle<VkPhysicalDevice>(), handle<VkDevice>(), 4, 4, slots) {}
    void run(int frames) {
        for (int i = 0; i < frames; ++i) {
            now += kFrameNs;
            rawrcam::metadata::FrameMetadataSnapshot metadata{};
            metadata.timestampNs = now;
            metadata.exposureTimeNs = 10'000'000;
            if (!ring.observeSubmit(handle<VkCommandBuffer>(), handle<VkImage>(), now, metadata, {})) continue;
            ring.commitTimestamp(now);
            ring.markReadyForTimestamp(now);
        }
    }
};

std::uint64_t oldestAgeNs(const FrozenBurst& burst, std::uint64_t now) { return now - burst.refs.front().timestampNs; }
}  // namespace

int main() {
    {
        // Nothing held: the newest frames, in order.
        Camera camera(33);
        camera.run(100);
        const auto burst = camera.ring.freeze(30);
        assert(burst && burst->frames.size() == 30);
        assert(oldestAgeNs(*burst, camera.now) == 29 * kFrameNs);
    }
    {
        // A second press while a 30-frame merge holds its frames, 3 s later: only 3 slots are free.
        Camera camera(33);
        camera.run(60);
        const auto first = camera.ring.freeze(30);
        assert(first);
        camera.run(90);
        const auto second = camera.ring.freeze(30);
        assert(second && second->frames.size() == 3);
        assert(oldestAgeNs(*second, camera.now) == 2 * kFrameNs);
    }
    {
        // The merge has let 20 frames go; only the reference and a few others are still held. The next press takes the
        // recent frames, none of the earlier shot's.
        Camera camera(33);
        camera.run(60);
        const auto first = camera.ring.freeze(30);
        assert(first);
        camera.run(75);
        for (int i = 0; i < 20; ++i) first->snapshot->release(first->refs[i].frameId);
        camera.run(30);
        const auto second = camera.ring.freeze(30);
        assert(second && second->frames.size() == 23);
        assert(oldestAgeNs(*second, camera.now) == 22 * kFrameNs);
    }
    {
        // Two 15-frame presses held, then a third: the free slots, all recent.
        Camera camera(33);
        camera.run(60);
        const auto first = camera.ring.freeze(15);
        camera.run(30);
        const auto second = camera.ring.freeze(15);
        camera.run(90);
        const auto third = camera.ring.freeze(15);
        assert(first && second && third && third->frames.size() == 3);
        assert(oldestAgeNs(*third, camera.now) == 2 * kFrameNs);
    }
    {
        // A press right after another shares the frames just taken: no break in time, so still a full burst.
        Camera camera(33);
        camera.run(60);
        const auto first = camera.ring.freeze(30);
        camera.run(6);
        const auto second = camera.ring.freeze(30);
        assert(first && second && second->frames.size() == 30);
    }
    {
        // Every slot held: nothing recent, so the caller takes a fresh single frame.
        Camera camera(30);
        camera.run(60);
        const auto first = camera.ring.freeze(30);
        camera.run(30);
        assert(first && !camera.ring.freeze(30));
    }
    // Rawr 17U fork: quick photos in a row (QuickPhotos.h, FramePins.h).
    using namespace rawrcam::capture::multiframe;
    {
        // As before: the second photo takes the last free slots, so 0.3 s later there is nothing recent for the third.
        Camera camera(33);
        camera.run(60);
        const auto first = camera.ring.freeze(25);
        camera.run(9);
        const auto second = camera.ring.freeze(25);
        camera.run(9);
        assert(first && second && second->frames.size() == 25 && !camera.ring.freeze(25));
    }
    {
        // Places kept free: the first photo alone keeps all its frames, the second gives back its oldest own ones, and the
        // third finds frames of its own moment.
        Camera camera(33);
        camera.run(60);
        const auto first = camera.ring.freeze(25, 0, kQuickPhotosKeep);
        assert(first && first->frames.size() == 25 && camera.ring.unheld() == 8);
        camera.run(9);
        const auto second = camera.ring.freeze(25, 0, kQuickPhotosKeep);
        assert(second && second->frames.size() == 20 && camera.ring.unheld() == kQuickPhotosKeep);
        assert(second->refs.back().timestampNs == camera.now);
        camera.run(9);
        const auto third = camera.ring.freeze(25, 0, kQuickPhotosKeep);
        assert(third && third->frames.size() >= kQuickPhotosOwn && third->refs.back().timestampNs == camera.now);
        assert(third->refs[third->refs.size() - kQuickPhotosOwn].timestampNs == camera.now - kFrameNs);
        assert(camera.ring.unheld() == 3);
    }
    {
        // A frame goes back once merged and journaled, in either order and only once; not after the snapshot is closed.
        Camera camera(33);
        camera.run(60);
        {
            const auto burst = camera.ring.freeze(25);
            assert(burst);
            std::vector<std::uint64_t> ids;
            for (const auto& ref : burst->refs) ids.push_back(ref.frameId);
            FramePins pins(*burst->snapshot, ids);
            pins.merged(0);
            assert(camera.ring.unheld() == 8);
            pins.saved(0);
            assert(camera.ring.unheld() == 9);
            pins.saved(1);
            pins.merged(1);
            pins.merged(1);
            assert(camera.ring.unheld() == 10);
            pins.close();
            pins.merged(2);
            pins.saved(2);
            assert(camera.ring.unheld() == 10);
        }
        assert(camera.ring.unheld() == 33);
    }
    std::cout << "MULTIFRAME_FRAME_RING_TEST_PASS\n";
}
