#pragma once
#include <android/hardware_buffer.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <chrono>
#include <unordered_map>

#include "vulkan/DeviceObjects.h"
namespace rawr::raw_ingress {
class Raw10Unpacker;
class RawRemosaicker;
}
namespace rawrcam::vulkan {
// Borrowed view of one imported camera AHB. The importer's cache entry owns
// every handle here until clear().
// The import cache is full of identities still in use: transient (a session
// restart, e.g. 30 -> 60 fps for a recording, brings a new buffer set while the
// old one is still warm). Callers must not latch a fallback path on it.
struct RawImportCacheFull : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct ImportedRaw {
    AHardwareBuffer* ahb = nullptr;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    // Second dedicated import of the SAME camera AHB bound to a VkBuffer. Shader-side byte math (y * stride + x)
    // bypasses sampler pitch granularity, which the texture unit cannot satisfy for odd camera strides (e.g.
    // 4080x16bpp rows are 8160B, but sampled lines walk at 64B granularity). Lazily populated by
    // ensureBufferImport(); never throws.
    VkBuffer importBuffer = VK_NULL_HANDLE;
    uint32_t importBufferStridePixels = 0;
    bool importBufferAvailable = false;
    bool importBufferAttempted = false;
    // App-owned CPU upload (pipeline/RawCpuUploadPool): image/view and
    // importBuffer are not camera memory and must not use foreign barriers.
    bool cpuUploaded = false;
    // GPU RAW10 ingress. On a camera entry (importRaw10Buffer) importBuffer
    // holds the packed RAW10 rows, rowStrideBytes apart. On the pool's slot
    // entry, image/view are the owned R16 target that acquireRawInputImage
    // fills by unpacking unpackSource with unpacker (descriptor slot unpackSlot).
    // RAW16 buffer ingress (importRaw16Buffer) uses the same entries with no
    // unpacker: unpackSource already holds R16 rows, rowStrideBytes apart, and
    // is copied into the owned image.
    bool gpuUnpack = false;
    uint32_t rowStrideBytes = 0;
    VkBuffer unpackSource = VK_NULL_HANDLE;
    rawr::raw_ingress::Raw10Unpacker* unpacker = nullptr;
    uint32_t unpackSlot = 0;
    uint32_t unpackBits = 10;  // Rawr 17U fork: 14 for the LOFIC Long (packed MIPI RAW14)
    // Rawr 17U fork, LOFIC viewfinder (phase 2): the Short merged into the Long as it is unpacked
    // (Raw10Unpacker::LoficMerge); no buffer, no merge.
    VkBuffer loficShortBuffer = VK_NULL_HANDLE;
    uint32_t loficShortRowBytes = 0;
    uint32_t loficShortRows = 0;
    float loficK = 0.0f;
    float loficHeadroom = 1.0f;  // merged range / Long range (LoficViewfinderMerge.h); 1: not merged
    float loficOutScale = 1.0f;
    // Block-CFA lens (CameraContextMetadata::cfaBlock > 1): instead of the
    // unpack/copy, remosaic the source rows (unpackSource, or importBuffer on a
    // CPU upload) into the owned image as Bayer. sourceRaw10 = MIPI RAW10 rows.
    rawr::raw_ingress::RawRemosaicker* remosaicker = nullptr;
    uint32_t cfaBlock = 1, cfaOrder = 0, cfaQuality = 1;
    float cfaBlack = 0.0f;  // raw black level, sample units (Detail remosaic)
    bool sourceRaw10 = false;
    // Debug parity probe (debug.rawr.raw10_parity): recorded once after the
    // unpack while the camera buffer and unpacked image are readable.
    std::function<void(VkCommandBuffer)> afterUnpack;
    AHardwareBuffer_Desc desc{};
};
class RawAhbImporter {
   public:
    using Diagnostic = std::function<void(const std::string&)>;
    RawAhbImporter(VkPhysicalDevice physical, VkDevice device, uint32_t queueFamily,
                   PFN_vkGetAndroidHardwareBufferPropertiesANDROID getProperties, Diagnostic diagnostic);
    ~RawAhbImporter();
    uint64_t requiredHardwareBufferUsage(VkImageUsageFlags usage) const;
    ImportedRaw& import(AHardwareBuffer* ahb, uint32_t expectedWidth, uint32_t expectedHeight, VkImageUsageFlags usage);
    // Idempotent per-AHB second import bound to a storage buffer (see
    // ImportedRaw::importBuffer). Operates on an existing image-import entry
    // only; never throws. Failures mark the entry unavailable with a
    // diagnostic line so the bridge fallback continues undisturbed.
    void ensureBufferImport(AHardwareBuffer* ahb) noexcept;
    // Buffer-only import of a RAW10 camera AHB for the GPU unpack: no image
    // import is attempted. Throws when the buffer import is unavailable so
    // the caller can fall back to the CPU upload.
    ImportedRaw& importRaw10Buffer(AHardwareBuffer* ahb, uint32_t expectedWidth, uint32_t expectedHeight,
                                   uint32_t rowStrideBytes);
    // Buffer-only import of a RAW16 camera AHB, for drivers that reject the
    // R16 image import but accept the buffer one. Throws when the buffer
    // import is unavailable so the caller can fall back to the CPU upload.
    ImportedRaw& importRaw16Buffer(AHardwareBuffer* ahb, uint32_t expectedWidth, uint32_t expectedHeight);
    void clear() noexcept;
    // clear(), telling the evict listener about every entry (its users keep running). The GPU must be idle.
    void forgetAll() noexcept;
    size_t size() const noexcept { return imported_.size(); }
    // Told about an entry before eviction drops it, so per-import GPU state
    // (descriptor sets) can go with it. Called on the importing thread.
    using EvictListener = std::function<void(const ImportedRaw&)>;
    void setEvictListener(EvictListener listener) { evictListener_ = std::move(listener); }
    // Whether the driver imports a RAW16 AHB with buffer-reader usage as a VkBuffer at all (one
    // allocation of our own, released before returning). See FrameSubmitCoordinator's GLES bridge.
    bool raw16BufferImportWorks(uint32_t width, uint32_t height) noexcept;

   private:
    // One AHardwareBuffer_acquire reference, released on destruction.
    class AhbReference final {
       public:
        explicit AhbReference(AHardwareBuffer* ahb = nullptr) noexcept;
        ~AhbReference();
        AhbReference(AhbReference&& other) noexcept;
        AhbReference& operator=(AhbReference&& other) noexcept;
        AhbReference(const AhbReference&) = delete;
        AhbReference& operator=(const AhbReference&) = delete;

       private:
        AHardwareBuffer* ahb_;
    };
    // Members release in reverse order: Vulkan objects before the AHB references.
    struct Entry {
        AhbReference reference;  // Held by every entry.
        AhbReference bufferReference;  // Held while importBuffer is bound.
        DeviceObjects objects;
        ImportedRaw raw;
    };
    // Validates a new cache entry for ahb; the caller fills and inserts it.
    Entry newEntry(AHardwareBuffer* ahb, uint32_t expectedWidth, uint32_t expectedHeight) const;
    // Cache entry for a buffer-only import (no image), created on first use.
    ImportedRaw& bufferEntry(AHardwareBuffer* ahb, uint32_t expectedWidth, uint32_t expectedHeight);
    VkPhysicalDevice physical_;
    VkDevice device_;
    uint32_t queueFamily_;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID getProperties_;
    Diagnostic diagnostic_;
    // Makes room for a new identity: drops the least recently used entry when
    // it has been idle long enough to have left every in-flight frame. Camera
    // buffer queues can rotate identities (vivo replaces the viewfinder
    // buffers around each full-size still); a cache full of live ones throws.
    void evictIdleEntry();
    void touch(uintptr_t key);
    std::unordered_map<uintptr_t, Entry> imported_;
    std::unordered_map<uintptr_t, std::chrono::steady_clock::time_point> lastUse_;
    EvictListener evictListener_;
};
}  // namespace rawrcam::vulkan
