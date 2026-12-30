#include <rawr/zsl_ring/RawImageRing.h>

#include <cassert>
#include <iostream>
#include <stdexcept>

#include "fake_ring_vulkan.h"

int main() {
    using rawr::zsl_ring::RawImageRing;
    auto physical = handle<VkPhysicalDevice>();
    auto device = handle<VkDevice>();
    auto command = handle<VkCommandBuffer>();
    auto source = handle<VkImage>();
    {
        RawImageRing ring(physical, device, 4, 4, 3);
        const auto bytes = ring.usedBytes();
        const auto initialAllocations = allocations;
        auto push = [&](uint64_t id) {
            return ring.recordPush(command, id, id * 1000, source, VK_IMAGE_LAYOUT_GENERAL);
        };
        for (uint64_t id = 1; id <= 3; ++id) assert(push(id));
        assert(!push(4));  // Never overwrite an unretired GPU copy.
        for (uint64_t id = 1; id <= 3; ++id) ring.markReady(id);
        std::vector<std::unique_ptr<RawImageRing::Snapshot>> shots;
        for (int i = 0; i < 8; ++i) shots.push_back(ring.snapshot(3));
        for (const auto& shot : shots) assert(shot->refs().size() == 3);
        assert(!push(4));  // Eight captures share three immutable allocations.
        shots[0]->release(1);
        shots[0]->release(1);  // Must not decrement another capture's pin.
        shots[0].reset();
        assert(shots[1]->gpuImage(1));
        assert(!push(4));
        for (size_t i = 1; i < shots.size(); ++i) shots[i]->release(1);
        assert(push(4));
        assert(!push(5));
        ring.markReady(4);
        shots.clear();
        auto latest = ring.snapshot(2);
        assert(latest->refs()[0].frameId == 3 && latest->refs()[1].frameId == 4);
        assert(push(5));  // Unselected frame remains reusable.
        assert(!push(6));
        latest.reset();
        assert(push(6));
        assert(ring.usedBytes() == bytes && allocations == initialAllocations);
    }
    assert(images == 0 && memories == 0 && views == 0);
    {
        auto ring = std::make_shared<RawImageRing>(physical, device, 4, 4, 1);
        assert(ring->recordPush(command, 1, 1000, source, VK_IMAGE_LAYOUT_GENERAL));
        ring->markReady(1);
        auto queued = ring->snapshot();
        ring.reset();  // Camera/ring reconfiguration cannot invalidate accepted captures.
        assert(queued->gpuImage(1));
        assert(images == 1);
        queued.reset();
        assert(images == 0 && memories == 0 && views == 0);
    }
    {
        RawImageRing ring(physical, device, 4, 4, 1);
        assert(ring.recordPush(command, 1, 1000, source, VK_IMAGE_LAYOUT_GENERAL));
        assert(!ring.recordPush(command, 2, 2000, source, VK_IMAGE_LAYOUT_GENERAL));
        ring.discardUnsubmitted(1);
        assert(ring.frameCount() == 0);
        assert(ring.snapshot()->refs().empty());
        assert(ring.recordPush(command, 2, 2000, source, VK_IMAGE_LAYOUT_GENERAL));
        ring.markReady(2);
        auto accepted = ring.snapshot();
        ring.discardUnsubmitted(2);  // A retired/pinned capture cannot be discarded.
        assert(accepted->gpuImage(2) && ring.frameCount() == 1);
    }
    assert(images == 0 && memories == 0 && views == 0);
    {
        // A buffer-direct frame fills the ring straight from the import buffer: one buffer copy, no image copy,
        // honouring the camera's row stride; slot choice and pin rules are the image push's.
        RawImageRing ring(physical, device, 4, 4, 1);
        auto buffer = handle<VkBuffer>();
        const int imageBefore = imageCopies;
        assert(ring.recordPushFromBuffer(command, 1, 1000, buffer, 8));
        assert(bufferCopies == 1 && imageCopies == imageBefore);
        assert(lastBufferRowLength == 8 && lastBufferExtentW == 4);
        assert(!ring.recordPushFromBuffer(command, 2, 2000, buffer, 8));  // only slot still in flight: dropped
        assert(!ring.recordPushFromBuffer(command, 3, 3000, VK_NULL_HANDLE, 8));
        ring.markReady(1);
        assert(ring.recordPushFromBuffer(command, 2, 2000, buffer, 8));  // ready, unpinned: reused
        ring.markReady(2);
        assert(ring.frameCount() == 1 && ring.snapshot()->gpuImage(2));
    }
    assert(images == 0 && memories == 0 && views == 0);
    {
        // CPU-readable slots: buffer frames go through the store shader, the CPU sees the slot's memory, and frames
        // arriving as images before anything else move the ring back to device-only slots.
        fakeLinear = true;
        const uint32_t code[1] = {};
        const rawr::zsl_ring::StoreShader store{code, sizeof(code)};
        {
            RawImageRing ring(physical, device, 8, 4, 2, store);
            assert(ring.cpuReadable());
            const int copiesBefore = bufferCopies;
            assert(ring.recordPushFromBuffer(command, 1, 1000, handle<VkBuffer>(), 10));
            assert(dispatches == 1 && bufferCopies == copiesBefore);
            assert(lastPush[0] == 4 && lastPush[1] == 5);
            ring.markReady(1);
            const auto shot = ring.snapshot();
            assert(shot->gpuImage(1)->cpu == fakeMapped && shot->gpuImage(1)->cpuRowBytes == 64);
            assert(ring.recordPushFromBuffer(command, 2, 2000, handle<VkBuffer>(), 9));  // odd stride: plain copy
            assert(dispatches == 1 && bufferCopies == copiesBefore + 1);
            assert(ring.recordPush(command, 3, 3000, source, VK_IMAGE_LAYOUT_GENERAL) == std::nullopt);  // both held
            assert(ring.cpuReadable());  // already in use: it stays as it is
        }
        assert(images == 0 && memories == 0);
        {
            RawImageRing ring(physical, device, 8, 4, 2, store);
            assert(ring.recordPush(command, 1, 1000, source, VK_IMAGE_LAYOUT_GENERAL));
            assert(!ring.cpuReadable() && images == 2);
            ring.markReady(1);
            assert(!ring.snapshot()->gpuImage(1)->cpu);
        }
        assert(images == 0 && memories == 0 && views == 0);
        fakeLinear = false;
        RawImageRing plain(physical, device, 8, 4, 2, store);  // no linear support: device-only
        assert(!plain.cpuReadable());
    }
    assert(images == 0 && memories == 0 && views == 0);
    failAllocation = allocations + 2;
    try {
        RawImageRing ring(physical, device, 4, 4, 3);
        assert(false);
    } catch (const std::runtime_error&) {
    }
    assert(images == 0 && memories == 0 && views == 0);
    std::cout << "RAW_IMAGE_RING_QUEUE_TEST_PASS\n";
}
