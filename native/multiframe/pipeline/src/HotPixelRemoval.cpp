#include <rawr/raw_gpu_pipeline/HotPixelRemoval.h>

#include <stdexcept>
namespace rawr::raw_gpu_pipeline::hot_pixels {
namespace {
void barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}
std::uint32_t groups(std::uint32_t n, std::uint32_t size) { return (n + size - 1u) / size; }
}  // namespace

void recordSum(VulkanExecutor& executor, VkCommandBuffer cmd, const VkImageView* frames, std::uint32_t count, VkBuffer sum,
               std::uint32_t width, std::uint32_t height, bool first) {
    if (count == 0u || count > kFramesPerSum) throw std::invalid_argument("hot pixel sum: frame count");
    struct {
        std::int32_t w, h, count, first;
    } pc{std::int32_t(width), std::int32_t(height), std::int32_t(count), first ? 1 : 0};
    DispatchBindings bindings;
    for (std::uint32_t i = 0; i < kFramesPerSum; ++i) bindings.images.push_back({i, frames[i < count ? i : count - 1u]});
    bindings.buffers.push_back({kFramesPerSum, sum});
    executor.record(cmd, ShaderId::RxHotSum, bindings, &pc, sizeof(pc), groups(width, 16u), groups(height, 16u));
    barrier(cmd);
}

void recordFind(VulkanExecutor& executor, VkCommandBuffer cmd, VkBuffer sum, VkBuffer list, const Levels& levels,
                std::uint32_t frames, std::uint32_t width, std::uint32_t height, std::uint32_t row0, std::uint32_t rows) {
    struct {
        float black[4];
        std::int32_t w, h, frames, row0;
        float white;
        std::int32_t capacity;
        float alpha, beta;
        std::int32_t green;
    } pc{{levels.black[0], levels.black[1], levels.black[2], levels.black[3]},
         std::int32_t(width),
         std::int32_t(height),
         std::int32_t(frames),
         std::int32_t(row0),
         levels.white,
         std::int32_t(kListCapacity),
         levels.noiseAlpha,
         levels.noiseBeta,
         std::int32_t(levels.greenParity)};
    executor.record(cmd, ShaderId::RxHotFind, {{}, {{0u, sum}, {1u, list}}}, &pc, sizeof(pc), groups(width, 16u), groups(rows, 16u));
    barrier(cmd);
}

void recordRepair(VulkanExecutor& executor, VkCommandBuffer cmd, VkImageView frame, VkBuffer list, VkBuffer values,
                  std::uint32_t width, std::uint32_t sites) {
    if (sites == 0u) return;
    if (sites > kListCapacity) sites = kListCapacity;
    struct {
        std::int32_t w, sites;
    } pc{std::int32_t(width), std::int32_t(sites)};
    const DispatchBindings bindings{{{0u, frame}}, {{1u, list}, {2u, values}}};
    executor.record(cmd, ShaderId::RxHotMedian, bindings, &pc, sizeof(pc), groups(sites, 64u), 1u);
    barrier(cmd);
    executor.record(cmd, ShaderId::RxHotPut, bindings, &pc, sizeof(pc), groups(sites, 64u), 1u);
    barrier(cmd);
}
}  // namespace rawr::raw_gpu_pipeline::hot_pixels
