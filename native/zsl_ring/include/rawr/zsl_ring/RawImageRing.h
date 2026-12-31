#pragma once
#include <functional>
#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace rawr::zsl_ring {
using RawFrameId = std::uint64_t;
struct RawImageRef {
    RawFrameId frameId = 0;
    std::uint64_t timestampNs = 0;
    std::uint32_t width = 0, height = 0;
};
struct GpuRawImageView {
    RawImageRef ref{};
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkDeviceSize allocationBytes = 0;
    // Set when the CPU can read the frame where it lies: rows cpuRowBytes apart, valid while the frame is pinned.
    const std::uint8_t* cpu = nullptr;
    std::size_t cpuRowBytes = 0;
};

// SPIR-V of shaders/zsl_ring_store.comp.
struct StoreShader {
    const std::uint32_t* code = nullptr;
    std::size_t bytes = 0;
};

// Rolling uncompressed device-local RAW16 image store for live multiframe capture. Given a StoreShader, and on a device
// that can, the slots are linear images in CPU-cached memory, filled from the camera's buffer by that shader; otherwise
// (or when frames arrive as images) they are optimal-tiled images only the GPU reads.
// The caller records copies into its existing preview command buffer; this class
// owns image allocation/lifetime only and never submits to a VkQueue.
class RawImageRing final : public std::enable_shared_from_this<RawImageRing> {
   public:
    RawImageRing(VkPhysicalDevice physical, VkDevice device, std::uint32_t width, std::uint32_t height,
                 std::size_t maxFrames, StoreShader store = {});
    ~RawImageRing();
    RawImageRing(const RawImageRing&) = delete;
    RawImageRing& operator=(const RawImageRing&) = delete;
    std::optional<RawImageRef> recordPush(VkCommandBuffer command, RawFrameId frameId, std::uint64_t timestampNs,
                                          VkImage source, VkImageLayout sourceLayout);
    // Same, filling the ring image straight from a RAW16 buffer (rows rowLengthPixels apart) with no intermediate
    // image. The caller makes the buffer's contents visible to the transfer stage first.
    std::optional<RawImageRef> recordPushFromBuffer(VkCommandBuffer command, RawFrameId frameId,
                                                    std::uint64_t timestampNs, VkBuffer source,
                                                    std::uint32_t rowLengthPixels);
    void discardUnsubmitted(RawFrameId frameId) noexcept;
    void markReady(RawFrameId frameId) noexcept;
    std::size_t frameCount() const;
    // Whether the frame still occupies a slot (in flight, ready or pinned).
    bool holds(RawFrameId frameId) const;
    bool cpuReadable() const;
    std::uint64_t usedBytes() const noexcept { return usedBytes_; }
    class Snapshot final {
       public:
        ~Snapshot();
        Snapshot(const Snapshot&) = delete;
        Snapshot& operator=(const Snapshot&) = delete;
        Snapshot(Snapshot&&) = delete;
        Snapshot& operator=(Snapshot&&) = delete;
        std::vector<RawImageRef> refs() const;
        std::optional<GpuRawImageView> gpuImage(RawFrameId frameId) const;
        // Releases this snapshot's pin; other snapshots may still own the image. Call only
        // after the GPU fence for that frame's last consumer has signaled.
        void release(RawFrameId frameId) noexcept;

       private:
        friend class RawImageRing;
        struct Impl;
        explicit Snapshot(std::unique_ptr<Impl> p);
        std::unique_ptr<Impl> impl_;
    };
    // Snapshots share immutable pinned images; capacity never grows on recordPush.
    std::unique_ptr<Snapshot> snapshot(std::size_t maxFrames = 0);
    void clear() noexcept;
    // Rawr 17U fork, for quick photos in a row: places no capture holds, and whether more than one holds this frame.
    std::size_t unheld() const;
    bool shared(RawFrameId frameId) const;

   private:
    struct Entry;
    std::optional<RawImageRef> recordPushWith(VkCommandBuffer command, RawFrameId frameId, std::uint64_t timestampNs,
                                              const std::function<void(Entry&)>& recordCopy);
    struct Entry {
        RawImageRef ref{};
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceSize bytes = 0;
        // CPU-readable slots: the set that stores into the image, its mapping and row pitch.
        VkDescriptorSet set = VK_NULL_HANDLE;
        const std::uint8_t* mapped = nullptr;
        VkDeviceSize rowPitch = 0;
        std::uint32_t pins = 0;
        bool occupied = false;
        bool ready = false;
    };
    std::uint32_t memoryType(std::uint32_t bits, VkMemoryPropertyFlags flags) const;
    void createEntries();
    void createEntry(Entry&);
    bool linearSupported() const;
    void createStore(const StoreShader&);
    void destroyStore() noexcept;
    void destroyAll() noexcept;
    void recordStore(VkCommandBuffer command, Entry&, VkBuffer source, std::uint32_t rowLengthPixels);
    void destroyEntry(Entry&) noexcept;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    std::uint32_t width_ = 0, height_ = 0;
    std::uint64_t usedBytes_ = 0;
    bool cpuReadable_ = false;
    bool pushed_ = false;  // a command buffer has referred to a slot
    VkDescriptorSetLayout storeSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout storeLayout_ = VK_NULL_HANDLE;
    VkPipeline storePipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool storePool_ = VK_NULL_HANDLE;
    mutable std::mutex mutex_;
    std::vector<Entry> entries_;
};
}  // namespace rawr::zsl_ring
