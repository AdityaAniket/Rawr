#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <string>

namespace rawrcam::diagnostics {

// One look at the first displayed frame of a session: statistics of the RAW samples, the linear image and the shown
// image, written to the diagnostic log (striping or a wrong row pitch shows up there).
class RawIntegrityProbe final {
   public:
    using Diagnostic = std::function<void(const std::string&)>;

    explicit RawIntegrityProbe(Diagnostic diagnostic);
    ~RawIntegrityProbe();

    RawIntegrityProbe(const RawIntegrityProbe&) = delete;
    RawIntegrityProbe& operator=(const RawIntegrityProbe&) = delete;

    void initialize(VkPhysicalDevice physicalDevice, VkDevice device, uint32_t rawWidth, uint32_t rawHeight,
                    uint32_t outputWidth, uint32_t outputHeight);
    void reset();

    [[nodiscard]] bool readyForCapture() const noexcept {
        return resources_.pipeline != VK_NULL_HANDLE && !done_ && pendingSlot_ < 0;
    }

    void record(VkCommandBuffer command, VkImageView rawView, VkImageView linearView, VkImageView displayView,
                VkImage linearImage, VkImage displayImage, uint32_t slotIndex, uint64_t timestampNs);

    void complete(uint32_t slotIndex);

   private:
    struct Resources {
        VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void* mapped = nullptr;
        bool coherent = false;
        VkDeviceSize allocationSize = 0;
    };

    struct Push {
        uint32_t rawWidth;
        uint32_t rawHeight;
        uint32_t outputWidth;
        uint32_t outputHeight;
    };

    uint32_t findMemoryType(uint32_t bits, VkMemoryPropertyFlags required, bool* coherent) const;
    static float wordToFloat(uint32_t word);
    void emit(const std::string& line) const;

    Diagnostic diagnostic_;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t rawWidth_ = 0;
    uint32_t rawHeight_ = 0;
    uint32_t outputWidth_ = 0;
    uint32_t outputHeight_ = 0;
    Resources resources_{};
    int pendingSlot_ = -1;
    uint64_t pendingTimestamp_ = 0;
    bool done_ = false;
};

}  // namespace rawrcam::diagnostics
