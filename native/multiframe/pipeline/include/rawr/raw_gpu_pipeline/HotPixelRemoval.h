#pragma once
#include <rawr/raw_gpu_pipeline/VulkanExecutor.h>

#include <array>
#include <cstdint>
namespace rawr::raw_gpu_pipeline::hot_pixels {
// Burst hot pixel removal (merge_rexture/shaders/rx_hot_*): add the frames up, list the defects of the mean frame, then
// replace them in every frame by the median of their same-colour neighbours. Each record call ends with the barrier the
// next step (or the host) needs. Frames are R16_UINT storage images in GENERAL layout.

// Entries the list holds after its leading count word.
constexpr std::uint32_t kListCapacity = 1u << 18;
constexpr VkDeviceSize kListBytes = (VkDeviceSize(kListCapacity) + 1u) * sizeof(std::uint32_t);
constexpr VkDeviceSize kValueBytes = VkDeviceSize(kListCapacity) * sizeof(std::uint32_t);
constexpr std::uint32_t kFramesPerSum = 8;

// Adds `count` (1..kFramesPerSum) frames into sum (w * h uint32); `first` overwrites what it held.
void recordSum(VulkanExecutor& executor, VkCommandBuffer cmd, const VkImageView* frames, std::uint32_t count, VkBuffer sum,
               std::uint32_t width, std::uint32_t height, bool first);
struct Levels {
    std::array<float, 4> black{};  // per raster phase
    float white = 1.0f;
    float noiseAlpha = 0.0f, noiseBeta = 0.0f;  // one frame: variance = alpha * x + beta, x normalised black..white
    std::uint32_t greenParity = 1u;             // (x + y) & 1 of the green sites
};
// Appends the defects of rows [row0, row0 + rows) to list; its count word must be zero before the first rows.
void recordFind(VulkanExecutor& executor, VkCommandBuffer cmd, VkBuffer sum, VkBuffer list, const Levels& levels,
                std::uint32_t frames, std::uint32_t width, std::uint32_t height, std::uint32_t row0, std::uint32_t rows);
// Repairs the first `sites` listed pixels of one frame.
void recordRepair(VulkanExecutor& executor, VkCommandBuffer cmd, VkImageView frame, VkBuffer list, VkBuffer values,
                  std::uint32_t width, std::uint32_t sites);
}  // namespace rawr::raw_gpu_pipeline::hot_pixels
