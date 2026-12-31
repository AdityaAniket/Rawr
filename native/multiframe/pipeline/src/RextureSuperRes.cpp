#include <rawr/raw_gpu_pipeline/RextureSuperRes.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <future>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>

#include "mf_rx_superres_0.h"
#include "mf_rx_superres_1.h"
#include "mf_rx_superres_10.h"
#include "mf_rx_superres_11.h"
#include "mf_rx_superres_12.h"
#include "mf_rx_superres_13.h"
#include "mf_rx_superres_14.h"
#include "mf_rx_superres_15.h"
#include "mf_rx_superres_16.h"
#include "mf_rx_superres_17.h"
#include "mf_rx_superres_18.h"
#include "mf_rx_superres_2.h"
#include "mf_rx_superres_3.h"
#include "mf_rx_superres_4.h"
#include "mf_rx_superres_5.h"
#include "mf_rx_superres_6.h"
#include "mf_rx_superres_7.h"
#include "mf_rx_superres_8.h"
#include "mf_rx_superres_9.h"

namespace rawr::raw_gpu_pipeline {
// In the shader's order.
enum RextureSuperRes::Stage : std::uint32_t {
    kEnlargeRows, kEnlargeCols, kCompare, kSpread, kDetail, kBox, kStrength, kResidual, kColourSolve, kTotals, kDirection,
    kPredict, kWriteBack, kApply, kMove, kSettle, kKeepFlow, kKeepTrust, kBrightness
};
struct RextureSuperRes::Push {
    std::int32_t org[2], win[2], osz[2], full[2], phase[2];
    std::int32_t batch, first;
    float wb[4];
    std::int32_t group[2];
    float noiseA, noiseB, unit;
    std::int32_t mode, row0, row1;
    float sub[2];
    std::int32_t outOrg[2];
    float scale;
};

namespace {
constexpr std::uint32_t kGroup = 16;
constexpr std::uint32_t kMargin = 26;        // raw pixels around a strip: the reach of the steps and the leftover shifts
constexpr std::uint32_t kStripRows = 390;    // raw rows per strip, a multiple of 26 (at 18/13 the strips then start on whole output pixels)
constexpr int kIterations = 3;     // 2 left coarser grain and more ripple along hard edges; 4 costs a sixth more for little
// Share of a step a dispatch over one full strip of 4 frames costs, in ms on Adreno 840; a step closes at kStepCost, so the
// preview waits no longer than about a frame.
constexpr double kStepCost = 16.0;
constexpr VkFormat kHalf4 = VK_FORMAT_R16G16B16A16_SFLOAT;

struct GpuFrame {   // rx_superres.comp: Frame
    float median[2];
    std::int32_t shift[2];
    float black[4];
    float scale, clip;
    std::int32_t valid, isRef;
};
static_assert(sizeof(GpuFrame) == 48);

void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string("rexture super-res: ") + what + " (" + std::to_string(int(r)) + ")");
}
std::uint32_t groups(std::uint32_t n) { return (n + kGroup - 1u) / kGroup; }
std::uint32_t scaled(std::uint32_t raw, double scale) { return std::uint32_t(std::floor(raw * scale + 1e-6)); }
std::uint32_t paddedTo26(std::uint32_t n) { return (n + 25u) / 26u * 26u; }

// Finite values within the half range only (flows).
std::uint16_t toHalf(float v) {
    std::uint32_t u;
    std::memcpy(&u, &v, sizeof(u));
    const std::uint32_t sign = (u >> 16) & 0x8000u, mantissa = u & 0x7fffffu;
    const int exponent = int((u >> 23) & 0xffu) - 112;
    if (exponent >= 31) return std::uint16_t(sign | 0x7bffu);
    if (exponent <= 0) {
        if (exponent < -10) return std::uint16_t(sign);
        const std::uint32_t m = mantissa | 0x800000u;
        const int shift = 14 - exponent;
        return std::uint16_t(sign | ((m + (1u << (shift - 1))) >> shift));
    }
    return std::uint16_t(sign | ((std::uint32_t(exponent) << 10) + ((mantissa + 0x1000u) >> 13)));
}
float median(std::vector<float>& v) {
    const auto mid = v.begin() + std::ptrdiff_t(v.size() / 2u);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}
void memoryBarrier(VkCommandBuffer cmd) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    constexpr VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    vkCmdPipelineBarrier(cmd, stages, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}
void discardToGeneral(VkCommandBuffer cmd, VkImage image) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}
}  // namespace

std::uint64_t RextureSuperRes::estimateBytes(std::uint32_t width, std::uint32_t height, std::uint32_t frames,
                                             const Grid& grid) noexcept {
    const auto out = grid.extent();
    const std::uint64_t strip = std::uint64_t(scaled(paddedTo26(grid.width) + 2u * kMargin, grid.scale)) *
                                scaled(kStripRows + 2u * kMargin, grid.scale);
    const std::uint64_t window = std::uint64_t(grid.width + 2u * kMargin) * (kStripRows + 2u * kMargin);
    // Five half-float and three 4-byte images at the output size meet in one phase; the weights take a byte per frame and raw
    // pixel.
    return std::uint64_t(out.width) * out.height * 8u + strip * 8u * 7u + window * (8u * 2u + frames + 3u) +
           std::uint64_t(width / 4u) * (height / 4u) * frames * 2u + (32u << 20);
}
std::uint32_t RextureSuperRes::memoryType(std::uint32_t bits, VkMemoryPropertyFlags flags) const {
    VkPhysicalDeviceMemoryProperties p{};
    vkGetPhysicalDeviceMemoryProperties(physical_, &p);
    for (std::uint32_t i = 0; i < p.memoryTypeCount; ++i)
        if ((bits >> i & 1u) && (p.memoryTypes[i].propertyFlags & flags) == flags) return i;
    throw std::runtime_error("rexture super-res: no memory type");
}
RextureSuperRes::Buffer RextureSuperRes::makeBuffer(VkDeviceSize bytes, bool device) const {
    Buffer b{};
    try {
        VkBufferCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        ci.size = bytes;
        ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        check(vkCreateBuffer(device_, &ci, nullptr, &b.buffer), "buffer");
        VkMemoryRequirements r{};
        vkGetBufferMemoryRequirements(device_, b.buffer, &r);
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = r.size;
        constexpr VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if (device) {
            ai.memoryTypeIndex = memoryType(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        } else {
            try {   // read on the CPU
                ai.memoryTypeIndex = memoryType(r.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            } catch (const std::runtime_error&) {
                ai.memoryTypeIndex = memoryType(r.memoryTypeBits, host);
            }
        }
        check(vkAllocateMemory(device_, &ai, nullptr, &b.memory), "buffer memory");
        check(vkBindBufferMemory(device_, b.buffer, b.memory, 0), "buffer bind");
        if (!device) check(vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "buffer map");
    } catch (...) {
        destroy(b);
        throw;
    }
    return b;
}
RextureSuperRes::Image RextureSuperRes::makeImage(std::uint32_t w, std::uint32_t h, VkFormat format, VkImageUsageFlags usage,
                                                  std::uint32_t layers) const {
    Image i{};
    try {
        VkImageCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = {w, h, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = layers;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = usage;
        check(vkCreateImage(device_, &ci, nullptr, &i.image), "image");
        VkMemoryRequirements r{};
        vkGetImageMemoryRequirements(device_, i.image, &r);
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = r.size;
        ai.memoryTypeIndex = memoryType(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(device_, &ai, nullptr, &i.memory), "image memory");
        check(vkBindImageMemory(device_, i.image, i.memory, 0), "image bind");
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = i.image;
        vi.viewType = layers > 1u ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
        check(vkCreateImageView(device_, &vi, nullptr, &i.view), "image view");
    } catch (...) {
        destroy(i);
        throw;
    }
    return i;
}
void RextureSuperRes::destroy(Buffer& b) const noexcept {
    if (b.buffer) vkDestroyBuffer(device_, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(device_, b.memory, nullptr);
    b = {};
}
void RextureSuperRes::destroy(Image& i) const noexcept {
    if (i.view) vkDestroyImageView(device_, i.view, nullptr);
    if (i.image) vkDestroyImage(device_, i.image, nullptr);
    if (i.memory) vkFreeMemory(device_, i.memory, nullptr);
    i = {};
}

void RextureSuperRes::createPipelines(VkDevice device) {
    if (device_ && device_ != device) reset();
    device_ = device;
    if (pipelines_[kStages - 1u]) return;
    if (!setLayout_) {
        std::vector<VkDescriptorSetLayoutBinding> b;
        const auto add = [&](std::uint32_t first, std::uint32_t last, VkDescriptorType type, std::uint32_t count = 1u) {
            for (std::uint32_t i = first; i <= last; ++i) b.push_back({i, type, count, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        };
        add(0, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kCollected);
        add(1, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        add(2, 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kCollected);
        add(5, 7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        add(8, 8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4u);
        add(16, 18, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        add(24, 27, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        VkDescriptorSetLayoutCreateInfo li{};
        li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        li.bindingCount = std::uint32_t(b.size());
        li.pBindings = b.data();
        check(vkCreateDescriptorSetLayout(device, &li, nullptr, &setLayout_), "set layout");
    }
    if (!pipelineLayout_) {
        static_assert(sizeof(Push) <= 128, "push constants");
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pi{};
        pi.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pi.setLayoutCount = 1;
        pi.pSetLayouts = &setLayout_;
        pi.pushConstantRangeCount = 1;
        pi.pPushConstantRanges = &range;
        check(vkCreatePipelineLayout(device, &pi, nullptr, &pipelineLayout_), "pipeline layout");
    }
    const auto sampler = [&](VkSampler& s, VkFilter filter, VkSamplerAddressMode mode) {
        if (s) return;
        VkSamplerCreateInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        si.magFilter = si.minFilter = filter;
        si.addressModeU = si.addressModeV = si.addressModeW = mode;
        si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        check(vkCreateSampler(device, &si, nullptr, &s), "sampler");
    };
    sampler(linear_, VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    sampler(nearest_, VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    sampler(border_, VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
#define RX_SR(n) {mf_rx_superres_##n##_spv, mf_rx_superres_##n##_spv_size}
    const struct { const unsigned char* code; std::size_t size; } code[kStages] = {
        RX_SR(0), RX_SR(1), RX_SR(2), RX_SR(3), RX_SR(4), RX_SR(5), RX_SR(6), RX_SR(7), RX_SR(8), RX_SR(9), RX_SR(10),
        RX_SR(11), RX_SR(12), RX_SR(13), RX_SR(14), RX_SR(15), RX_SR(16), RX_SR(17), RX_SR(18)};
#undef RX_SR
    for (std::uint32_t s = 0; s < kStages; ++s) {
        if (pipelines_[s]) continue;
        VkShaderModuleCreateInfo mi{};
        mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        mi.codeSize = code[s].size;
        mi.pCode = reinterpret_cast<const std::uint32_t*>(code[s].code);
        VkShaderModule module = VK_NULL_HANDLE;
        check(vkCreateShaderModule(device, &mi, nullptr, &module), "shader module");
        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = "main";
        ci.layout = pipelineLayout_;
        const VkResult made = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipelines_[s]);
        vkDestroyShaderModule(device, module, nullptr);
        check(made, "pipeline");
    }
}

void RextureSuperRes::prepare(VkPhysicalDevice physical, VkDevice device, std::uint32_t width, std::uint32_t height,
                              const Grid& grid, std::uint32_t frames, std::uint32_t flowWidth, std::uint32_t flowHeight) {
    if (!supports(width, height) || !grid.fits(width, height) || frames < 2u || !flowWidth || !flowHeight)
        throw std::invalid_argument("rexture super-res: unsupported burst");
    releaseWorkspace();
    releaseOutput();
    createPipelines(device);
    physical_ = physical;
    grid_ = grid;
    width_ = width;
    height_ = height;
    frames_ = frames;
    batches_ = (frames + 3u) / 4u;
    flowWidth_ = flowWidth;
    flowHeight_ = flowHeight;
    trustWidth_ = width / 4u;
    trustHeight_ = height / 4u;
    blocksX_ = width / 32u;
    blocksY_ = height / 32u;
    windowWidth_ = paddedTo26(grid.width) + 2u * kMargin;
    windowHeight_ = kStripRows + 2u * kMargin;
    outWidth_ = scaled(windowWidth_, grid.scale);
    outHeight_ = scaled(windowHeight_, grid.scale);
    try {
        // The layout is shared by every stage, so the frame table, sums and kept data are bound to all sets.
        const VkDeviceSize flowWords = VkDeviceSize(flowWidth) * flowHeight * 2u;
        const VkDeviceSize trustWords = VkDeviceSize((trustWidth_ + 3u) / 4u) * trustHeight_;
        const VkDeviceSize blockWords = VkDeviceSize(blocksX_) * blocksY_ * 2u;
        frameTable_ = makeBuffer(sizeof(GpuFrame) * batches_ * 4u, false);
        parts_ = makeBuffer(VkDeviceSize(groups(outWidth_)) * groups(outHeight_) * sizeof(float), true);
        scalars_ = makeBuffer(8u * sizeof(float), true);
        const VkDeviceSize maskWords = (VkDeviceSize(width) * height + 31u) / 32u;
        kept_ = makeBuffer(((flowWords + trustWords + blockWords) * frames + maskWords) * sizeof(std::uint32_t), false);
        upload_ = makeBuffer(flowWords * 2u * frames * sizeof(std::uint16_t), false);
        constexpr VkImageUsageFlags in = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        flow_ = makeImage(flowWidth, flowHeight, VK_FORMAT_R16G16_SFLOAT, in, frames);
        inverse_ = makeImage(flowWidth, flowHeight, VK_FORMAT_R16G16_SFLOAT, in, frames);
        trust_ = makeImage(trustWidth_, trustHeight_, VK_FORMAT_R8_UNORM, in, frames);
        const auto out = outputSize();
        output_ = makeImage(out.width, out.height, kHalf4,
                            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 1);
        makeWorkImages();
        // Sets: two or three per kept frame, two per batch and iteration, a handful for the single passes.
        const std::uint32_t sets = 3u * frames + batches_ * (2u + 2u * std::uint32_t(kIterations)) + 32u;
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets * (2u * kCollected + 4u)},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sets * 7u},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, sets * 4u}};
        VkDescriptorPoolCreateInfo pi{};
        pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pi.maxSets = sets;
        pi.poolSizeCount = 3;
        pi.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(device, &pi, nullptr, &pool_), "descriptor pool");
    } catch (...) {
        releaseWorkspace();
        releaseOutput();
        throw;
    }
}

void RextureSuperRes::makeWorkImages() {
    weights_.assign(batches_, {});
    const auto add = [&](Image& i, std::uint32_t w, std::uint32_t h, VkFormat f, int from, int to) {
        work_.push_back({&i, w, h, f, from, to, 0, 0});
    };
    const std::uint32_t W = windowWidth_, H = windowHeight_, ow = outWidth_, oh = outHeight_, hw = (ow + 1u) / 2u, hh = (oh + 1u) / 2u;
    add(rows_, ow, H + 8u, kHalf4, Enlarge, Enlarge);
    add(z_, ow, oh, kHalf4, Enlarge, Finish);
    add(cover_, ow, oh, kHalf4, Collect, Prepare);
    add(data_, ow, oh, kHalf4, Collect, Prepare);
    for (Image& i : residual4_) add(i, W, H, kHalf4, Collect, Collect);
    for (auto& i : weights_) add(i, W, H, VK_FORMAT_R8G8B8A8_UNORM, Collect, Iterate);
    add(energy_[0], hw, hh, kHalf4, Smooth, Prepare);
    add(noise_[0], hw, hh, kHalf4, Smooth, Prepare);
    add(energy_[1], hw, hh, kHalf4, Smooth, Smooth);
    add(noise_[1], hw, hh, kHalf4, Smooth, Smooth);
    add(residual_, ow, oh, kHalf4, Prepare, Iterate);
    add(smooth_, ow, oh, VK_FORMAT_R16G16_SFLOAT, Prepare, Iterate);
    for (Image* i : {&diagonal_, &pull_}) add(*i, ow, oh, VK_FORMAT_B10G11R11_UFLOAT_PACK32, Prepare, Iterate);
    for (Image& i : model_) add(i, W, H, kHalf4, Iterate, Iterate);
    for (Image* i : {&direction_, &solved_, &applied_}) add(*i, ow, oh, kHalf4, Iterate, Iterate);
    std::uint32_t types = ~0u;
    for (auto& w : work_) {
        VkImageCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ci.flags = VK_IMAGE_CREATE_ALIAS_BIT;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = w.format;
        ci.extent = {w.width, w.height, 1};
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        check(vkCreateImage(device_, &ci, nullptr, &w.image->image), "work image");
        VkMemoryRequirements r{};
        vkGetImageMemoryRequirements(device_, w.image->image, &r);
        types &= r.memoryTypeBits;
        const VkDeviceSize align = std::max<VkDeviceSize>(r.alignment, 65536u);
        w.bytes = (r.size + align - 1u) / align * align;
    }
    // Largest first, each at the lowest offset free during its phases.
    std::vector<Work*> order;
    for (auto& w : work_) order.push_back(&w);
    std::stable_sort(order.begin(), order.end(), [](const Work* a, const Work* b) { return a->bytes > b->bytes; });
    VkDeviceSize peak = 0;
    for (std::size_t k = 0; k < order.size(); ++k) {
        std::vector<const Work*> meets;
        for (std::size_t j = 0; j < k; ++j)
            if (order[j]->from <= order[k]->to && order[k]->from <= order[j]->to) meets.push_back(order[j]);
        std::sort(meets.begin(), meets.end(), [](const Work* a, const Work* b) { return a->offset < b->offset; });
        VkDeviceSize at = 0;
        for (const Work* m : meets) {
            if (at + order[k]->bytes <= m->offset) break;
            at = std::max(at, m->offset + m->bytes);
        }
        order[k]->offset = at;
        peak = std::max(peak, at + order[k]->bytes);
    }
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = peak;
    ai.memoryTypeIndex = memoryType(types, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(device_, &ai, nullptr, &workMemory_), "work memory");
    for (auto& w : work_) {
        check(vkBindImageMemory(device_, w.image->image, workMemory_, w.offset), "work bind");
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = w.image->image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = w.format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &vi, nullptr, &w.image->view), "work view");
    }
}
void RextureSuperRes::beginPhase(VkCommandBuffer cmd, int phase) const {
    memoryBarrier(cmd);
    for (const auto& w : work_)
        if (w.from == phase) discardToGeneral(cmd, w.image->image);
}

VkDescriptorSet RextureSuperRes::makeSet(const std::vector<Sampled>& sampled, const std::vector<Stored>& stored) {
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &setLayout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check(vkAllocateDescriptorSets(device_, &ai, &set), "descriptor set");
    std::vector<VkDescriptorImageInfo> images;
    images.reserve(sampled.size() + stored.size());
    std::vector<VkWriteDescriptorSet> writes;
    const auto add = [&](std::uint32_t binding, std::uint32_t element, VkDescriptorType type) {
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = set;
        w.dstBinding = binding;
        w.dstArrayElement = element;
        w.descriptorCount = 1;
        w.descriptorType = type;
        writes.push_back(w);
        return &writes.back();
    };
    for (const auto& s : sampled) {
        images.push_back({s.sampler, s.view, VK_IMAGE_LAYOUT_GENERAL});
        add(s.binding, s.element, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)->pImageInfo = &images.back();
    }
    for (const auto& s : stored) {
        images.push_back({VK_NULL_HANDLE, s.view, VK_IMAGE_LAYOUT_GENERAL});
        add(s.binding, s.element, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)->pImageInfo = &images.back();
    }
    const VkDescriptorBufferInfo buffers[] = {{frameTable_.buffer, 0, VK_WHOLE_SIZE},
                                              {parts_.buffer, 0, VK_WHOLE_SIZE},
                                              {scalars_.buffer, 0, VK_WHOLE_SIZE},
                                              {kept_.buffer, 0, VK_WHOLE_SIZE}};
    for (std::uint32_t i = 0; i < 4u; ++i) add(24u + i, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)->pBufferInfo = &buffers[i];
    vkUpdateDescriptorSets(device_, std::uint32_t(writes.size()), writes.data(), 0, nullptr);
    return set;
}
void RextureSuperRes::dispatch(VkCommandBuffer cmd, Stage stage, VkDescriptorSet set, const Push& push, std::uint32_t w,
                               std::uint32_t h, bool wait) const {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[stage]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, groups(w), groups(h), 1);
    if (wait) memoryBarrier(cmd);
}

void RextureSuperRes::recordKeep(VkCommandBuffer cmd, std::uint32_t frame, VkImageView raw, VkImageView flow, VkImageView trust) {
    if (!pool_ || frame >= frames_ || !raw || !flow != !trust) throw std::invalid_argument("rexture super-res: keep");
    const std::uint32_t flowWords = flowWidth_ * flowHeight_ * 2u, trustWords = (trustWidth_ + 3u) / 4u * trustHeight_;
    const std::uint32_t blockWords = blocksX_ * blocksY_ * 2u;
    Push p{};
    p.win[0] = std::int32_t(trustWidth_);
    p.win[1] = std::int32_t(trustHeight_);
    if (flow) {
        p.first = std::int32_t(frame * flowWords);
        dispatch(cmd, kKeepFlow, makeSet({}, {{8, 0, flow}}), p, flowWidth_, flowHeight_);
        p.first = std::int32_t(frames_ * flowWords + frame * trustWords);
        dispatch(cmd, kKeepTrust, makeSet({}, {{8, 0, trust}}), p, (trustWidth_ + 3u) / 4u, trustHeight_);
    }
    p.first = std::int32_t(frames_ * (flowWords + trustWords) + frame * blockWords);
    dispatch(cmd, kBrightness, makeSet({}, {{8, 0, raw}}), p, blocksX_ * kGroup, blocksY_ * kGroup);
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}

void RextureSuperRes::solveFrames(const Input& in) {
    if (!pool_ || in.raw.size() != frames_ || in.levels.size() != frames_ || in.reference >= frames_ || !in.merged)
        throw std::invalid_argument("rexture super-res: input");
    const std::size_t cells = std::size_t(flowWidth_) * flowHeight_, blocks = std::size_t(blocksX_) * blocksY_;
    const auto* words = static_cast<const std::uint32_t*>(kept_.mapped);
    const auto* flows = reinterpret_cast<const float*>(words);
    const auto* stats = reinterpret_cast<const float*>(words + frames_ * (cells * 2u + std::size_t((trustWidth_ + 3u) / 4u) * trustHeight_));
    auto* table = static_cast<GpuFrame*>(frameTable_.mapped);
    std::memset(table, 0, sizeof(GpuFrame) * batches_ * 4u);
    const auto blackOf = [&](std::uint32_t f) {
        const auto& b = in.levels[f].blackByPhase;
        return 0.25f * (b[0] + b[1] + b[2] + b[3]);
    };
    const auto rangeOf = [&](std::uint32_t f) { return std::max(in.levels[f].whiteLevel - blackOf(f), 1.0f); };
    // Exposure and light drift by up to 20 % within a burst (AE, lamps). Uneven frames put a pattern of the sampling
    // positions into the result, so each is scaled to the reference by the median ratio of their block means, dark and
    // clipped blocks aside.
    std::vector<std::uint32_t> usable;
    {
        const float* s = stats + std::size_t(in.reference) * blocks * 2u;
        std::vector<float> sorted(blocks);
        for (std::size_t k = 0; k < blocks; ++k) sorted[k] = s[2u * k];
        const auto dark = sorted.begin() + std::ptrdiff_t(blocks * 2u / 5u);
        std::nth_element(sorted.begin(), dark, sorted.end());
        for (std::size_t k = 0; k < blocks; ++k)
            if (s[2u * k] > *dark && s[2u * k] > blackOf(in.reference) &&
                s[2u * k + 1u] - blackOf(in.reference) < 0.95f * rangeOf(in.reference))
                usable.push_back(std::uint32_t(k));
    }
    const auto oneFrame = [&](std::uint32_t f) {
        auto& t = table[f];
        t.valid = 1;
        t.isRef = f == in.reference ? 1 : 0;
        for (int c = 0; c < 4; ++c) t.black[c] = in.levels[f].blackByPhase[std::size_t(c)];
        float gain = 1.0f;
        if (f != in.reference && usable.size() >= 16u) {
            const float *a = stats + std::size_t(f) * blocks * 2u, *b = stats + std::size_t(in.reference) * blocks * 2u;
            std::vector<float> ratio;
            ratio.reserve(usable.size());
            for (const std::uint32_t k : usable)
                ratio.push_back((a[2u * k] - blackOf(f)) / rangeOf(f) * rangeOf(in.reference) / (b[2u * k] - blackOf(in.reference)));
            gain = std::clamp(median(ratio), 0.25f, 4.0f);
        }
        t.scale = 1.0f / rangeOf(f) / gain;
        t.clip = 1.0f / gain;
        std::vector<float> fl(cells * 2u, 0.0f);
        if (!t.isRef) std::memcpy(fl.data(), flows + std::size_t(f) * cells * 2u, cells * 2u * sizeof(float));
        for (auto& v : fl)
            if (!std::isfinite(v)) v = 0.0f;
        for (std::size_t c = 0; c < 2u; ++c) {
            std::vector<float> v(cells);
            for (std::size_t k = 0; k < cells; ++k) v[k] = fl[2u * k + c];
            t.median[c] = median(v);
            t.shift[c] = std::int32_t(std::lround(t.median[c]));
        }
        // The flow leads from the reference to the frame; the way back is its fixed point.
        const int gw = int(flowWidth_), gh = int(flowHeight_);
        const auto at = [&](float x, float y, float* out) {
            const float gx = std::clamp((x + 0.5f) / 16.0f - 0.5f, 0.0f, float(gw) - 1.001f);
            const float gy = std::clamp((y + 0.5f) / 16.0f - 0.5f, 0.0f, float(gh) - 1.001f);
            const int a = int(gx), b = int(gy);
            const float u = gx - float(a), v = gy - float(b);
            const float* q = fl.data() + 2 * (b * gw + a);
            for (int c = 0; c < 2; ++c)
                out[c] = (1.0f - v) * ((1.0f - u) * q[c] + u * q[c + 2]) + v * ((1.0f - u) * q[2 * gw + c] + u * q[2 * gw + c + 2]);
        };
        auto* up = static_cast<std::uint16_t*>(upload_.mapped) + std::size_t(f) * cells * 2u;
        auto* back = static_cast<std::uint16_t*>(upload_.mapped) + (std::size_t(frames_) + f) * cells * 2u;
        for (int y = 0; y < gh; ++y)
            for (int x = 0; x < gw; ++x) {
                const float X = 16.0f * (float(x) + 0.5f) - 0.5f, Y = 16.0f * (float(y) + 0.5f) - 0.5f;
                float px = X - t.median[0], py = Y - t.median[1], v[2];
                for (int k = 0; k < 4; ++k) {
                    at(px, py, v);
                    px = X - v[0];
                    py = Y - v[1];
                }
                const std::size_t k = 2u * std::size_t(y * gw + x);
                back[k] = toHalf(X - px - t.median[0]);
                back[k + 1u] = toHalf(Y - py - t.median[1]);
                up[k] = toHalf(fl[k] - t.median[0]);
                up[k + 1u] = toHalf(fl[k + 1u] - t.median[1]);
            }
    };
    if (!in.defects.empty()) {
        const std::size_t pixels = std::size_t(width_) * height_;
        auto* mask = static_cast<std::uint32_t*>(kept_.mapped) + maskOffset();
        std::vector<std::uint32_t> bits((pixels + 31u) / 32u, 0u);
        for (const std::uint32_t at : in.defects)
            if (at < pixels) bits[at >> 5] |= 1u << (at & 31u);
        std::memcpy(mask, bits.data(), bits.size() * sizeof(std::uint32_t));
    }
    std::atomic<std::uint32_t> next{0};
    std::vector<std::future<void>> workers;
    const std::uint32_t count = std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
    for (std::uint32_t w = 0; w < count; ++w)
        workers.push_back(std::async(std::launch::async, [&] {
            for (std::uint32_t f; (f = next.fetch_add(1u)) < frames_;) oneFrame(f);
        }));
    for (auto& w : workers) w.wait();   // all of them, before one rethrows
    for (auto& w : workers) w.get();
    planSteps(in);
}

std::size_t RextureSuperRes::maskOffset() const noexcept {
    return std::size_t(frames_) * (std::size_t(flowWidth_) * flowHeight_ * 2u + std::size_t((trustWidth_ + 3u) / 4u) * trustHeight_ +
                                   std::size_t(blocksX_) * blocksY_ * 2u);
}
void RextureSuperRes::planSteps(const Input& in) {
    steps_.clear();
    Push base{};
    base.win[0] = std::int32_t(windowWidth_);
    base.win[1] = std::int32_t(windowHeight_);
    base.osz[0] = std::int32_t(outWidth_);
    base.osz[1] = std::int32_t(outHeight_);
    base.scale = float(grid_.scale);
    base.full[0] = std::int32_t(width_);
    base.full[1] = std::int32_t(height_);
    base.phase[0] = in.cfa == 1u || in.cfa == 3u ? 1 : 0;
    base.phase[1] = in.cfa == 2u || in.cfa == 3u ? 1 : 0;
    const float green = std::max(in.whiteBalance[1], 1e-3f);
    float least = 1e9f;
    for (std::size_t c = 0; c < 3u; ++c) {
        base.wb[c] = std::clamp(in.whiteBalance[c] / green, 0.05f, 20.0f);
        least = std::min(least, base.wb[c]);
    }
    base.wb[3] = in.detail ? 1.0f / green : 0.0f;
    base.noiseA = std::max(in.noiseAlpha, 1e-7f);
    base.noiseB = std::max(in.noiseBeta, 1e-9f);
    base.unit = 16.0f * base.noiseB * least * least;

    const std::uint32_t W = windowWidth_, H = windowHeight_, ow = outWidth_, oh = outHeight_, hw = (ow + 1u) / 2u, hh = (oh + 1u) / 2u;
    const auto lin = [&](std::uint32_t b, const Image& i) { return Sampled{b, i.view, linear_}; };
    const auto near = [&](std::uint32_t b, const Image& i) { return Sampled{b, i.view, nearest_}; };
    const auto edge = [&](std::uint32_t b, const Image& i) { return Sampled{b, i.view, border_}; };
    const auto out = [&](std::uint32_t b, const Image& i) { return Stored{16u + b, 0u, i.view}; };
    // The strips use the same images, so one collection of sets serves them all.
    std::vector<VkDescriptorSet> compare, predict;
    for (std::uint32_t b = 0; b < batches_; ++b) {
        std::vector<Stored> stored{out(0, weights_[b]), out(1, residual4_[b % kCollected])};
        for (std::uint32_t k = 0; k < 4u; ++k) stored.push_back({8u, k, in.raw[std::min(b * 4u + k, frames_ - 1u)]});
        compare.push_back(makeSet({lin(0, z_), lin(5, inverse_), lin(6, flow_), lin(7, trust_)}, stored));
    }
    // One pass collects up to kCollected groups of four frames: each further pass reloads and rewrites the whole sum.
    struct Collector { std::vector<std::uint32_t> group; VkDescriptorSet set; };
    std::vector<Collector> spreads, writeBacks;
    const auto collector = [&](std::vector<Collector>& to, const std::vector<std::uint32_t>& list, bool spread) {
        for (std::size_t at = 0; at < list.size(); at += kCollected) {
            Collector c{};
            std::vector<Sampled> from{lin(6, flow_)};
            for (std::uint32_t k = 0; k < kCollected; ++k) {
                const bool there = at + k < list.size();
                if (there) c.group.push_back(list[at + k]);
                const std::uint32_t slot = there ? k : 0u;   // every element needs an image
                for (const std::uint32_t binding : {0u, 2u}) {
                    if (binding == 2u && !spread) continue;
                    from.push_back(edge(binding, !spread ? model_[slot] : binding == 0u ? weights_[c.group[slot]] : residual4_[slot]));
                    from.back().element = k;
                }
            }
            c.set = makeSet(from, spread ? std::vector<Stored>{out(0, cover_), out(1, data_)} : std::vector<Stored>{out(0, applied_)});
            to.push_back(std::move(c));
        }
    };
    std::vector<std::uint32_t> all(batches_);
    std::iota(all.begin(), all.end(), 0u);
    collector(spreads, all, true);
    collector(writeBacks, all, false);
    for (std::uint32_t b = 0; b < batches_; ++b)
        predict.push_back(makeSet({lin(0, direction_), near(2, weights_[b]), lin(5, inverse_)}, {out(0, model_[b % kCollected])}));
    const VkDescriptorSet rows = makeSet({{0, in.merged, nearest_}, {1, in.detail ? in.detail : in.merged, nearest_}}, {out(0, rows_)});
    const VkDescriptorSet cols = makeSet({near(0, rows_)}, {out(0, z_)});
    const VkDescriptorSet detail = makeSet({near(0, z_), near(1, cover_)}, {out(0, energy_[0]), out(1, noise_[0])});
    const VkDescriptorSet boxX = makeSet({near(0, energy_[0]), near(1, noise_[0])}, {out(0, energy_[1]), out(1, noise_[1])});
    const VkDescriptorSet boxY = makeSet({near(0, energy_[1]), near(1, noise_[1])}, {out(0, energy_[0]), out(1, noise_[0])});
    const VkDescriptorSet strength = makeSet({lin(0, energy_[0]), lin(1, noise_[0]), near(2, cover_)}, {out(0, smooth_), out(1, diagonal_), out(2, pull_)});
    const VkDescriptorSet residual = makeSet({near(0, z_), near(1, smooth_), near(2, data_)}, {out(0, residual_)});
    const VkDescriptorSet solve = makeSet({near(0, residual_), near(1, diagonal_), near(2, smooth_)}, {out(0, solved_)});
    const VkDescriptorSet totals = makeSet({}, {});
    const VkDescriptorSet direction = makeSet({near(0, solved_)}, {out(0, direction_)});
    const VkDescriptorSet apply = makeSet({near(0, direction_), near(1, smooth_), near(2, pull_)}, {out(0, applied_)});
    const VkDescriptorSet move = makeSet({near(0, direction_), near(1, applied_), near(2, smooth_), near(5, diagonal_)},
                                         {out(0, z_), out(1, residual_), out(2, solved_)});
    const VkDescriptorSet settle = makeSet({near(0, z_), {1, in.merged, linear_}}, {out(0, output_)});

    steps_.push_back({[this](VkCommandBuffer cmd) {   // the frames' maps, from the host-visible buffers into images
        const std::size_t cells = std::size_t(flowWidth_) * flowHeight_;
        const VkDeviceSize trustAt = VkDeviceSize(frames_) * cells * 2u * sizeof(float);
        const std::uint32_t trustRow = (trustWidth_ + 3u) / 4u * 4u;
        for (const Image* i : {&flow_, &inverse_, &trust_, &output_}) discardToGeneral(cmd, i->image);
        const auto copy = [&](VkBuffer from, VkDeviceSize at, std::uint32_t rowLength, const Image& to, std::uint32_t w, std::uint32_t h) {
            VkBufferImageCopy c{};
            c.bufferOffset = at;
            c.bufferRowLength = rowLength;
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, frames_};
            c.imageExtent = {w, h, 1};
            vkCmdCopyBufferToImage(cmd, from, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        };
        copy(upload_.buffer, 0, 0, flow_, flowWidth_, flowHeight_);
        copy(upload_.buffer, VkDeviceSize(frames_) * cells * 2u * sizeof(std::uint16_t), 0, inverse_, flowWidth_, flowHeight_);
        copy(kept_.buffer, trustAt, trustRow, trust_, trustWidth_, trustHeight_);
        memoryBarrier(cmd);
    }});
    double cost = kStepCost;   // the maps go alone
    const auto add = [&](double ms, std::function<void(VkCommandBuffer)> f) {
        if (cost + ms > kStepCost) {
            steps_.emplace_back();
            cost = 0.0;
        }
        cost += ms;
        steps_.back().push_back(std::move(f));
    };
    const std::uint32_t outRows = outputSize().height;
    const double size = double(W) * H / (4108.0 * 442.0);   // against the strip the costs below were measured on
    for (std::uint32_t y = 0; y < grid_.height; y += kStripRows) {
        Push p = base;
        // The window starts on a whole raw pixel; its first output pixel, also whole, lies up to one of them before that.
        const std::int32_t corner[2] = {-std::int32_t(kMargin), std::int32_t(y) - std::int32_t(kMargin)};
        for (int c = 0; c < 2; ++c) {
            const double at = std::floor(corner[c] * grid_.scale + 1e-6), before = at / grid_.scale - corner[c];
            p.org[c] = corner[c] + std::int32_t(c == 0 ? grid_.x : grid_.y);
            p.outOrg[c] = std::int32_t(at);
            p.sub[c] = std::fabs(before) < 1e-5 ? 0.0f : float(before);
        }
        p.row0 = std::int32_t(scaled(y, grid_.scale));
        p.row1 = std::int32_t(y + kStripRows >= grid_.height ? outRows : std::min(scaled(y + kStripRows, grid_.scale), outRows));
        const Push strip = p;
        const auto pass = [&](double ms, Stage stage, VkDescriptorSet set, std::uint32_t w, std::uint32_t h, std::uint32_t b = 0,
                                 bool first = false, int mode = 0, bool wait = true) {
            Push p = strip;
            p.batch = std::int32_t(b);
            p.first = first ? 1 : 0;
            p.mode = mode;
            if (stage == kCompare) p.row0 = in.defects.empty() ? -1 : std::int32_t(maskOffset());
            add(ms * size, [this, stage, set, p, w, h, wait](VkCommandBuffer cmd) { dispatch(cmd, stage, set, p, w, h, wait); });
        };
        // The groups' own passes side by side, then the one that collects them.
        const auto collect = [&](double eachMs, Stage each, const std::vector<VkDescriptorSet>& sets, double ms, Stage stage,
                                 const std::vector<Collector>& list) {
            for (const auto& c : list) {
                for (const std::uint32_t b : c.group) pass(eachMs, each, sets[b], W, H, b, false, 0, b == c.group.back());
                Push p = strip;
                p.first = &c == &list.front() ? 1 : 0;
                for (std::size_t k = 0; k < kCollected; ++k)
                    p.group[k] = k < c.group.size() ? std::int32_t(c.group[k]) : -1;
                add(ms * double(c.group.size()) * size,
                    [this, stage, set = c.set, p, ow, oh](VkCommandBuffer cmd) { dispatch(cmd, stage, set, p, ow, oh); });
            }
        };
        const auto phase = [&](int k) { add(0.0, [this, k](VkCommandBuffer cmd) { beginPhase(cmd, k); }); };
        phase(Enlarge);
        pass(1.0, kEnlargeRows, rows, ow, H + 8u);
        pass(1.0, kEnlargeCols, cols, ow, oh);
        phase(Collect);
        collect(2.0, kCompare, compare, 1.5, kSpread, spreads);
        phase(Smooth);
        pass(1.5, kDetail, detail, hw, hh);
        pass(0.7, kBox, boxX, hw, hh, 0, false, 0);
        pass(0.7, kBox, boxY, hw, hh, 0, false, 1);
        phase(Prepare);
        pass(1.5, kStrength, strength, ow, oh);
        pass(1.2, kResidual, residual, ow, oh);
        phase(Iterate);
        pass(1.0, kColourSolve, solve, ow, oh);
        pass(0.1, kTotals, totals, kGroup, kGroup, 0, false, 0);
        pass(0.6, kDirection, direction, ow, oh, 0, true);
        for (int k = 0; k < kIterations; ++k) {
            collect(1.3, kPredict, predict, 1.0, kWriteBack, writeBacks);
            pass(1.5, kApply, apply, ow, oh);
            pass(0.1, kTotals, totals, kGroup, kGroup, 0, false, 1);
            const bool last = k + 1 == kIterations;
            pass(last ? 0.8 : 1.8, kMove, move, ow, oh, 0, false, last ? 1 : 0);
            if (last) break;
            pass(0.1, kTotals, totals, kGroup, kGroup, 0, false, 2);
            pass(0.6, kDirection, direction, ow, oh);
        }
        phase(Finish);
        pass(0.9, kSettle, settle, ow, oh);
    }
}
void RextureSuperRes::recordStep(VkCommandBuffer cmd, std::uint32_t step) {
    for (const auto& f : steps_.at(step)) f(cmd);
}

void RextureSuperRes::releaseWorkspace() noexcept {
    steps_.clear();
    if (!device_) return;
    for (auto& w : work_) destroy(*w.image);
    work_.clear();
    weights_.clear();
    if (workMemory_) vkFreeMemory(device_, workMemory_, nullptr);
    workMemory_ = VK_NULL_HANDLE;
    for (Buffer* b : {&frameTable_, &parts_, &scalars_, &kept_, &upload_}) destroy(*b);
    for (Image* i : {&flow_, &inverse_, &trust_}) destroy(*i);
    if (pool_) vkDestroyDescriptorPool(device_, pool_, nullptr);
    pool_ = VK_NULL_HANDLE;
}
void RextureSuperRes::releaseOutput() noexcept {
    if (device_) destroy(output_);
}
void RextureSuperRes::reset() noexcept {
    if (!device_) return;
    releaseWorkspace();
    releaseOutput();
    for (auto& p : pipelines_) {
        if (p) vkDestroyPipeline(device_, p, nullptr);
        p = VK_NULL_HANDLE;
    }
    for (VkSampler* s : {&linear_, &nearest_, &border_}) {
        if (*s) vkDestroySampler(device_, *s, nullptr);
        *s = VK_NULL_HANDLE;
    }
    if (pipelineLayout_) vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
    pipelineLayout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    physical_ = VK_NULL_HANDLE;
}
}  // namespace rawr::raw_gpu_pipeline
