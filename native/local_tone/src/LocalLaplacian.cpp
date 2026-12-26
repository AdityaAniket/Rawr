#include "local_tone/LocalLaplacian.h"

#include "local_tone/Dehaze.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "llf_acc.h"
#include "llf_acc0.h"
#include "llf_acc0_h.h"
#include "llf_acc_h.h"
#include "llf_apply.h"
#include "llf_apply_h.h"
#include "llf_apply_guided.h"
#include "llf_coef.h"
#include "llf_collapse.h"
#include "llf_gdown.h"
#include "llf_prep.h"
#include "llf_remap0.h"
#include "llf_remap0_h.h"
#include "llf_rdown.h"
#include "llf_rdown_h.h"
#include "rawr/vk/DeviceObjects.h"

namespace rawr::local_tone {
namespace {

// Mirrors LlfPush in llf_common.glsl.
struct Push {
    std::uint32_t level, top, width, height;
    std::uint32_t anchor0, anchors, first, flags;
    float lo, delta, sigma, bright;
    float dark, detail, eps, histLo;
    float histScale;
    std::uint32_t histBins, base, r1, r1Prev, dhzW, dhzH;
    float dhzStrength;
    float luma[4];
    float toe;  // Rawr 17U fork
};
static_assert(sizeof(Push) == 116, "local laplacian push layout");

// Mirrors LlfLevel.
struct Level {
    std::uint32_t w, h, g, a, r, mx, my, pad;
};
static_assert(sizeof(Level) == 32, "local laplacian level layout");

constexpr std::uint32_t kBindings = 12;  // 0-6 buffers, 7 image, 8 coefficients, 9-10 dehaze, 11 second target
constexpr bool isImageBinding(std::uint32_t b) { return b == 7 || b == 11; }
constexpr std::uint32_t kAnchorsPerBatch = 4;
constexpr std::uint32_t kRemapStrip = 8;  // llf_remap0.comp STRIP
constexpr std::uint32_t kHistBins = 4096;  // 1/128 stop over [-16, 16) stops
constexpr float kHistLo = -16.0f, kHistScale = 128.0f;
constexpr std::uint32_t kFlagDebug = 1u, kFlagCoarseIsG = 2u, kFlagPrev = 4u, kFlagBaseStore = 8u, kFlagTarget2 = 16u;

void check(VkResult result, const char* what) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string("local_laplacian: ") + what + " (" + std::to_string(result) + ")");
}

// Pyramid depth: down to a 1-pixel residual (the residual then holds no range).
std::uint32_t levelCount(std::uint32_t w, std::uint32_t h) {
    std::uint32_t n = 1;
    while (std::max(w, h) > (1u << (n - 1)) && n < 16) ++n;
    return n;
}

// Durand & Dorsey 2002 base layer (blur at 2% of the image size): the Gaussian level closest to that.
std::uint32_t baseRangeLevel(std::uint32_t w, std::uint32_t h, std::uint32_t levels) {
    const double target = 0.02 * double(std::max(w, h));
    const double l = std::floor(std::log2(target / 0.9) + 0.5);
    return static_cast<std::uint32_t>(std::clamp(l, 0.0, double(levels - 1)));
}

}  // namespace

struct LocalLaplacianProcessor::Impl {
    rawr::vk::GpuContext gpu;
    LlfConfig config;
    rawr::vk::DeviceObjects objects;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline prep = VK_NULL_HANDLE, gdown = VK_NULL_HANDLE, remap0 = VK_NULL_HANDLE, rdown = VK_NULL_HANDLE,
               acc = VK_NULL_HANDLE, acc0 = VK_NULL_HANDLE, collapse = VK_NULL_HANDLE, apply = VK_NULL_HANDLE,
               coef = VK_NULL_HANDLE, applyGuided = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory{};

    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        void* mapped = nullptr;
    };
    struct Slot {
        rawr::vk::DeviceObjects owned;
        std::uint32_t w = 0, h = 0, top = 0, rangeLevel = 0;
        std::uint32_t r1[2] = {0, 0};  // the two copies of R level base + 1
        std::vector<Level> levels;
        Buffer g, a, r, c, m, table, hist, readback, dummy;
        // Analyse and apply each record with their own set, so both can go into one command buffer (a set
        // must not be updated once a recorded command uses it).
        VkDescriptorSet set = VK_NULL_HANDLE, applySet = VK_NULL_HANDLE;
        bool analysed = false;
        std::uint64_t bytes = 0;
    };
    std::vector<Slot> slots;

    Impl(const rawr::vk::GpuContext& context, const LlfConfig& cfg, std::uint32_t slotCount)
        : gpu(context), config(cfg), objects(context.device) {
        if (!gpu.device || !gpu.physicalDevice) throw std::invalid_argument("local_laplacian: missing device");
        if (config.baseLevel > 3) throw std::invalid_argument("local_laplacian: base level 0..3");
        vkGetPhysicalDeviceMemoryProperties(gpu.physicalDevice, &memory);
        slotCount = std::clamp<std::uint32_t>(slotCount, 1u, kMaxSlots);
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (std::uint32_t b = 0; b < kBindings; ++b) {
            VkDescriptorSetLayoutBinding binding{};
            binding.binding = b;
            binding.descriptorType = isImageBinding(b) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            binding.descriptorCount = 1;
            binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            bindings.push_back(binding);
        }
        VkDescriptorSetLayoutCreateInfo lci{};
        lci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        lci.bindingCount = kBindings;
        lci.pBindings = bindings.data();
        check(vkCreateDescriptorSetLayout(gpu.device, &lci, nullptr, &setLayout), "set layout");
        objects.adoptDescriptorSetLayout(setLayout);
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pci.setLayoutCount = 1;
        pci.pSetLayouts = &setLayout;
        pci.pushConstantRangeCount = 1;
        pci.pPushConstantRanges = &range;
        check(vkCreatePipelineLayout(gpu.device, &pci, nullptr, &layout), "pipeline layout");
        objects.adoptPipelineLayout(layout);
        const bool h = config.halfPyramid;
        prep = pipeline(llf_prep_spv, llf_prep_spv_size);
        gdown = pipeline(llf_gdown_spv, llf_gdown_spv_size);
        remap0 = h ? pipeline(llf_remap0_h_spv, llf_remap0_h_spv_size) : pipeline(llf_remap0_spv, llf_remap0_spv_size);
        rdown = h ? pipeline(llf_rdown_h_spv, llf_rdown_h_spv_size) : pipeline(llf_rdown_spv, llf_rdown_spv_size);
        acc = h ? pipeline(llf_acc_h_spv, llf_acc_h_spv_size) : pipeline(llf_acc_spv, llf_acc_spv_size);
        acc0 = h ? pipeline(llf_acc0_h_spv, llf_acc0_h_spv_size) : pipeline(llf_acc0_spv, llf_acc0_spv_size);
        collapse = pipeline(llf_collapse_spv, llf_collapse_spv_size);
        if (config.baseLevel == 0) {
            apply = h ? pipeline(llf_apply_h_spv, llf_apply_h_spv_size) : pipeline(llf_apply_spv, llf_apply_spv_size);
        } else {
            coef = pipeline(llf_coef_spv, llf_coef_spv_size);
            applyGuided = pipeline(llf_apply_guided_spv, llf_apply_guided_spv_size);
        }

        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * slotCount * (kBindings - 2)},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * slotCount * 2}};
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 2 * slotCount;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(gpu.device, &poolInfo, nullptr, &pool), "descriptor pool");
        objects.adoptDescriptorPool(pool);
        slots.resize(slotCount);
        for (auto& slot : slots) {
            const VkDescriptorSetLayout layouts[2] = {setLayout, setLayout};
            VkDescriptorSet sets[2] = {};
            VkDescriptorSetAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            ai.descriptorPool = pool;
            ai.descriptorSetCount = 2;
            ai.pSetLayouts = layouts;
            check(vkAllocateDescriptorSets(gpu.device, &ai, sets), "descriptor set");
            slot.set = sets[0];
            slot.applySet = sets[1];
        }
    }

    VkPipeline pipeline(const unsigned char* code, std::size_t size) {
        VkShaderModuleCreateInfo mi{};
        mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        mi.codeSize = size;
        mi.pCode = reinterpret_cast<const std::uint32_t*>(code);
        VkShaderModule module = VK_NULL_HANDLE;
        check(vkCreateShaderModule(gpu.device, &mi, nullptr, &module), "shader module");
        objects.adoptShaderModule(module);
        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = "main";
        ci.layout = layout;
        VkPipeline out = VK_NULL_HANDLE;
        check(vkCreateComputePipelines(gpu.device, VK_NULL_HANDLE, 1, &ci, nullptr, &out), "pipeline");
        return objects.adoptPipeline(out);
    }

    std::uint32_t memoryType(std::uint32_t bits, VkMemoryPropertyFlags wanted) const {
        for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
        throw std::runtime_error("local_laplacian: no memory type");
    }

    Buffer buffer(rawr::vk::DeviceObjects& owner, VkDeviceSize size, bool host, std::uint64_t& bytes) {
        Buffer out{};
        out.size = std::max<VkDeviceSize>(size, 16);
        VkBufferCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        ci.size = out.size;
        ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                   VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(gpu.device, &ci, nullptr, &out.buffer), "buffer");
        owner.adoptBuffer(out.buffer);
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(gpu.device, out.buffer, &mr);
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex =
            memoryType(mr.memoryTypeBits, host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                               : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(gpu.device, &ai, nullptr, &out.memory), "buffer memory");
        owner.adoptMemory(out.memory);
        check(vkBindBufferMemory(gpu.device, out.buffer, out.memory, 0), "bind buffer");
        if (host) check(vkMapMemory(gpu.device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.mapped), "map");
        bytes += mr.size;
        return out;
    }

    void ensure(Slot& slot, std::uint32_t w, std::uint32_t h) {
        if (slot.w == w && slot.h == h) return;
        const std::uint32_t n = levelCount(w, h), top = n - 1, s = config.baseLevel;
        if (top <= s) throw std::invalid_argument("local_laplacian: image too small for the base level");
        rawr::vk::DeviceObjects fresh(gpu.device);
        std::uint64_t bytes = 0;
        std::vector<Level> levels(n);
        std::vector<float> masses;
        std::vector<double> mx(w, 1.0), my(h, 1.0);
        std::uint64_t gSize = 0, aSize = 0, rSize = 0;
        for (std::uint32_t l = 0; l < n; ++l) {
            auto& L = levels[l];
            L = {};
            L.w = l == 0 ? w : (levels[l - 1].w + 1) >> 1;
            L.h = l == 0 ? h : (levels[l - 1].h + 1) >> 1;
            if (l > 0) {  // mass of level l = [1 3 3 1] / 8 decimation of level l - 1's, zero outside
                const auto decimate = [](const std::vector<double>& src, std::uint32_t size) {
                    static constexpr double k4[4] = {0.125, 0.375, 0.375, 0.125};
                    std::vector<double> out(size, 0.0);
                    for (std::uint32_t x = 0; x < size; ++x)
                        for (int k = 0; k < 4; ++k) {
                            const long xx = 2L * x - 1 + k;
                            if (xx >= 0 && xx < long(src.size())) out[x] += k4[k] * src[std::size_t(xx)];
                        }
                    return out;
                };
                mx = decimate(mx, L.w);
                my = decimate(my, L.h);
            }
            const std::uint64_t px = std::uint64_t(L.w) * L.h;
            L.g = static_cast<std::uint32_t>(gSize);
            gSize += px;
            if (l >= s && l < top) {
                L.a = static_cast<std::uint32_t>(aSize);
                aSize += px;
            }
            if (l > s) {
                L.r = static_cast<std::uint32_t>(rSize);
                rSize += px;
            }
            L.mx = static_cast<std::uint32_t>(masses.size());
            for (double v : mx) masses.push_back(float(v));
            L.my = static_cast<std::uint32_t>(masses.size());
            for (double v : my) masses.push_back(float(v));
        }
        // Second copy of R level s + 1: a batch's remap writes one while it adds the previous batch's
        // base-level coefficients from the other.
        const std::uint32_t r1b = static_cast<std::uint32_t>(rSize);
        rSize += std::uint64_t(levels[s + 1].w) * levels[s + 1].h;
        const std::uint32_t rl = baseRangeLevel(w, h, n);
        const std::uint64_t rangeCount = std::uint64_t(levels[rl].w) * levels[rl].h;
        const VkDeviceSize rElem = config.halfPyramid ? 8 : 16;
        slot.g = buffer(fresh, gSize * 4, false, bytes);
        slot.a = buffer(fresh, aSize * 4, false, bytes);
        slot.r = buffer(fresh, rSize * rElem, false, bytes);
        slot.c = buffer(fresh, s > 0 ? std::uint64_t(levels[s].w) * levels[s].h * 8 : 16, false, bytes);
        slot.m = buffer(fresh, masses.size() * 4, true, bytes);
        slot.table = buffer(fresh, levels.size() * sizeof(Level), true, bytes);
        slot.hist = buffer(fresh, kHistBins * 4, false, bytes);
        slot.readback = buffer(fresh, kHistBins * 4 + rangeCount * 4, true, bytes);
        slot.dummy = buffer(fresh, 16, false, bytes);
        std::memcpy(slot.m.mapped, masses.data(), masses.size() * 4);
        std::memcpy(slot.table.mapped, levels.data(), levels.size() * sizeof(Level));
        slot.owned = std::move(fresh);
        slot.levels = std::move(levels);
        slot.w = w;
        slot.h = h;
        slot.top = top;
        slot.rangeLevel = rl;
        slot.r1[0] = slot.levels[s + 1].r;
        slot.r1[1] = r1b;
        slot.analysed = false;
        slot.bytes = bytes;
    }

    // second: binding 11 (the apply passes' second target); unused passes get `image` again.
    void writeSet(Slot& slot, VkDescriptorSet set, VkImageView image, VkImageView second, VkBuffer debug,
                  const DehazeView* dehaze) {
        const bool dz = dehaze && dehaze->coefficients && dehaze->state;
        VkDescriptorBufferInfo infos[kBindings]{};
        const VkDescriptorImageInfo imageInfos[2] = {{VK_NULL_HANDLE, image, VK_IMAGE_LAYOUT_GENERAL},
                                                     {VK_NULL_HANDLE, second ? second : image, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet writes[kBindings]{};
        const VkBuffer buffers[kBindings] = {slot.g.buffer,     slot.a.buffer,  slot.r.buffer,
                                             slot.m.buffer,     slot.table.buffer, slot.hist.buffer,
                                             debug ? debug : slot.dummy.buffer, VK_NULL_HANDLE, slot.c.buffer,
                                             dz ? dehaze->coefficients : slot.dummy.buffer,
                                             dz ? dehaze->state : slot.dummy.buffer, VK_NULL_HANDLE};
        for (std::uint32_t b = 0; b < kBindings; ++b) {
            writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[b].dstSet = set;
            writes[b].dstBinding = b;
            writes[b].descriptorCount = 1;
            if (isImageBinding(b)) {
                writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                writes[b].pImageInfo = &imageInfos[b == 7 ? 0 : 1];
            } else {
                infos[b] = {buffers[b], 0, VK_WHOLE_SIZE};
                writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[b].pBufferInfo = &infos[b];
            }
        }
        vkUpdateDescriptorSets(gpu.device, kBindings, writes, 0, nullptr);
    }
};

namespace {
void setDehaze(Push& p, const DehazeView* v) {
    const bool on = v && v->coefficients && v->state && v->strength > 0.0f;
    p.dhzW = on ? v->smallWidth : 0u;
    p.dhzH = on ? v->smallHeight : 0u;
    p.dhzStrength = on ? v->strength : 0.0f;
    p.luma[3] = on ? v->invExposure : 1.0f;
}

struct Recorder {
    VkCommandBuffer cmd;
    VkPipelineLayout layout;
    VkDescriptorSet set;
    const LlfPhaseHook* hook;
    Push push{};

    void barrier(VkPipelineStageFlags src = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VkAccessFlags srcAccess = VK_ACCESS_SHADER_WRITE_BIT,
                 VkPipelineStageFlags dst = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VkAccessFlags dstAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT) const {
        VkMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        b.srcAccessMask = srcAccess;
        b.dstAccessMask = dstAccess;
        vkCmdPipelineBarrier(cmd, src, dst, 0, 1, &b, 0, nullptr, 0, nullptr);
    }
    void dispatch(VkPipeline pipeline, std::uint32_t w, std::uint32_t h, std::uint32_t gx, std::uint32_t gy) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (w + gx - 1) / gx, (h + gy - 1) / gy, 1);
    }
    void phase(const char* name) {
        if (hook && *hook) cmd = (*hook)(cmd, name);
    }
};
}  // namespace

LocalLaplacianProcessor::LocalLaplacianProcessor(const rawr::vk::GpuContext& gpu, const LlfConfig& config,
                                                 std::uint32_t slots)
    : impl_(std::make_unique<Impl>(gpu, config, slots)) {}
LocalLaplacianProcessor::~LocalLaplacianProcessor() = default;

std::uint64_t LocalLaplacianProcessor::deviceBytes(std::uint32_t slot) const {
    return impl_->slots[std::min<std::size_t>(slot, impl_->slots.size() - 1)].bytes;
}

void LocalLaplacianProcessor::releaseScratch() {
    for (auto& slot : impl_->slots) {
        slot.owned.reset();
        slot.g = slot.a = slot.r = slot.c = slot.m = slot.table = slot.hist = slot.readback = slot.dummy = {};
        slot.levels.clear();
        slot.w = slot.h = slot.top = slot.rangeLevel = 0;
        slot.analysed = false;
        slot.bytes = 0;
    }
}

bool LocalLaplacianProcessor::recordAnalyse(const LlfAnalyseInfo& info) {
    if (!info.commandBuffer || !info.image.view || info.width == 0 || info.height == 0) return false;
    auto& d = *impl_;
    auto& slot = d.slots[std::min<std::size_t>(info.slot, d.slots.size() - 1)];
    try {
        d.ensure(slot, info.width, info.height);
    } catch (const std::invalid_argument&) {
        return false;
    }
    d.writeSet(slot, slot.set, info.image.view, VK_NULL_HANDLE, VK_NULL_HANDLE, info.dehaze);
    Recorder rec{info.commandBuffer, d.layout, slot.set, &info.hook};
    auto& p = rec.push;
    p.width = info.width;
    p.height = info.height;
    p.top = slot.top;
    p.base = d.config.baseLevel;
    p.histLo = kHistLo;
    p.histScale = kHistScale;
    p.histBins = kHistBins;
    for (int c = 0; c < 3; ++c) p.luma[c] = info.luma[std::size_t(c)];
    setDehaze(p, info.dehaze);

    vkCmdFillBuffer(rec.cmd, slot.hist.buffer, 0, VK_WHOLE_SIZE, 0);
    rec.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    rec.dispatch(d.prep, info.width, info.height, 16, 16);
    rec.barrier();
    rec.phase("prep");
    for (std::uint32_t l = 0; l < slot.top; ++l) {
        p.level = l;
        const auto& dst = slot.levels[l + 1];
        rec.dispatch(d.gdown, dst.w, dst.h, 16, 8);
        rec.barrier();
    }
    rec.phase("gauss");
    const auto& rl = slot.levels[slot.rangeLevel];
    const VkBufferCopy copies[2] = {{0, 0, kHistBins * 4},
                                    {VkDeviceSize(rl.g) * 4, kHistBins * 4, VkDeviceSize(rl.w) * rl.h * 4}};
    rec.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
    vkCmdCopyBuffer(rec.cmd, slot.hist.buffer, slot.readback.buffer, 1, &copies[0]);
    vkCmdCopyBuffer(rec.cmd, slot.g.buffer, slot.readback.buffer, 1, &copies[1]);
    rec.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    rec.phase("readback");
    slot.analysed = true;
    return true;
}

LlfStats LocalLaplacianProcessor::readStats(std::uint32_t slotIndex) const {
    const auto& slot = impl_->slots[std::min<std::size_t>(slotIndex, impl_->slots.size() - 1)];
    LlfStats out{};
    if (!slot.analysed || !slot.readback.mapped) return out;
    const auto* hist = static_cast<const std::uint32_t*>(slot.readback.mapped);
    const std::uint64_t n = std::uint64_t(slot.w) * slot.h, samples = (n + 6) / 7;
    // Quantile rank min(L - 1, floor(f L)) of the sorted samples; here the rank's bin, linear inside it.
    const auto quantile = [&](double f) {
        const std::uint64_t rank = std::min<std::uint64_t>(samples - 1, std::uint64_t(std::floor(f * double(samples))));
        std::uint64_t below = 0;
        for (std::uint32_t b = 0; b < kHistBins; ++b) {
            if (below + hist[b] > rank)
                return kHistLo + (float(b) + float((double(rank - below) + 0.5) / double(hist[b]))) / kHistScale;
            below += hist[b];
        }
        return kHistLo + float(kHistBins) / kHistScale;
    };
    out.lo = quantile(0.001);
    out.hi = quantile(0.999);
    const auto& rl = slot.levels[slot.rangeLevel];
    const auto* g = reinterpret_cast<const float*>(hist + kHistBins);
    std::vector<float> v(g, g + std::size_t(rl.w) * rl.h);
    std::sort(v.begin(), v.end());
    const std::size_t last = v.size() - 1;
    out.baseRange = v[std::size_t(std::floor(0.995 * double(last)))] - v[std::size_t(std::floor(0.005 * double(last)))];
    out.valid = std::isfinite(out.lo) && std::isfinite(out.hi) && std::isfinite(out.baseRange);
    return out;
}

bool LocalLaplacianProcessor::recordApply(const LlfApplyInfo& info) {
    const auto& pl = info.plan;
    if (!info.commandBuffer || !info.target.view || !info.target.image || pl.anchors < 2 || pl.anchors > 64 ||
        !(pl.delta > 0.0f) || !std::isfinite(pl.lo + pl.delta + pl.sigma + pl.bright + pl.dark + pl.detail + pl.toe) ||
        !(pl.sigma > 0.0f))
        return false;
    auto& d = *impl_;
    auto& slot = d.slots[std::min<std::size_t>(info.slot, d.slots.size() - 1)];
    if (!slot.analysed || slot.w != info.width || slot.h != info.height) return false;
    const bool second = info.secondTarget.view && info.secondTarget.image;
    if (second && (info.secondTarget.image == info.target.image || info.secondTarget.view == info.target.view))
        return false;
    d.writeSet(slot, slot.applySet, info.target.view, second ? info.secondTarget.view : VK_NULL_HANDLE,
               info.debugGain, info.dehaze);
    Recorder rec{info.commandBuffer, d.layout, slot.applySet, &info.hook};
    auto& p = rec.push;
    const std::uint32_t s = d.config.baseLevel, top = slot.top;
    const auto& L = slot.levels;
    p.width = info.width;
    p.height = info.height;
    p.top = top;
    p.base = s;
    p.anchors = pl.anchors;
    p.lo = pl.lo;
    p.delta = pl.delta;
    p.sigma = pl.sigma;
    p.bright = pl.bright;
    p.dark = pl.dark;
    p.detail = pl.detail;
    p.toe = pl.toe;
    p.eps = d.config.guideEps;
    setDehaze(p, info.dehaze);
    p.flags = info.debugGain ? kFlagDebug : 0u;

    rec.barrier();
    const std::uint32_t batches = (pl.anchors + kAnchorsPerBatch - 1) / kAnchorsPerBatch;
    const std::uint32_t debug = info.debugGain ? kFlagDebug : 0u;
    for (std::uint32_t b = 0; b < batches; ++b) {
        p.anchor0 = b * kAnchorsPerBatch;
        p.first = b == 0 ? 1u : 0u;
        p.r1 = slot.r1[b & 1u];
        p.r1Prev = slot.r1[(b + 1u) & 1u];
        // The remap also adds the previous batch's base-level coefficients (stored for batch 0's).
        p.flags = debug | (b > 0 ? kFlagPrev : 0u) | (b == 1 ? kFlagBaseStore : 0u);
        p.level = s;
        rec.dispatch(d.remap0, L[s + 1].w, L[s + 1].h, 64, kRemapStrip);
        rec.barrier();
        rec.phase("remap0");
        p.flags = debug;
        // {acc(l), rdown(l + 1 -> l + 2)} share a barrier: acc(l) needs R_l+1 from the previous group.
        if (s + 1 < top) {
            p.level = s + 1;
            rec.dispatch(d.rdown, L[s + 2].w, L[s + 2].h, 16, 8);
            rec.barrier();
            for (std::uint32_t l = s + 1; l < top; ++l) {
                p.level = l;
                rec.dispatch(d.acc, L[l].w, L[l].h, 16, 8);
                if (l + 1 < top) {
                    p.level = l + 1;
                    rec.dispatch(d.rdown, L[l + 2].w, L[l + 2].h, 16, 8);
                }
                rec.barrier();
            }
            rec.phase("pyramid");
        }
    }
    // The last batch's base-level coefficients: fused into the apply pass at full resolution.
    p.anchor0 = (batches - 1) * kAnchorsPerBatch;
    p.r1 = slot.r1[(batches - 1) & 1u];
    const std::uint32_t lastBase = batches == 1 ? kFlagBaseStore : 0u;
    if (s > 0) {
        p.level = s;
        p.flags = debug | lastBase;
        rec.dispatch(d.acc0, L[s].w, L[s].h, 16, 8);
        rec.barrier();
        rec.phase("acc0");
    }
    // Collapse onto the input's residual, down to base + 1 (base 0: the apply pass does level 0).
    const std::uint32_t lowest = s == 0 ? 1u : s;
    for (std::uint32_t l = top; l-- > lowest;) {
        p.level = l;
        p.flags = debug | (l + 1 == top ? kFlagCoarseIsG : 0u);
        rec.dispatch(d.collapse, L[l].w, L[l].h, 16, 8);
        rec.barrier();
    }
    rec.phase("collapse");
    const std::uint32_t target2 = second ? kFlagTarget2 : 0u;
    if (s == 0) {
        p.level = 0;
        p.flags = debug | lastBase | target2 | (top == 1 ? kFlagCoarseIsG : 0u);
        rec.dispatch(d.apply, info.width, info.height, 16, 16);
    } else {
        p.level = s;
        p.flags = debug;
        rec.dispatch(d.coef, L[s].w, L[s].h, 16, 8);
        rec.barrier();
        p.flags = debug | target2;
        rec.dispatch(d.applyGuided, info.width, info.height, 16, 16);
    }
    VkImageMemoryBarrier done{};
    done.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    done.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    done.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    done.oldLayout = done.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    done.srcQueueFamilyIndex = done.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    done.image = info.target.image;
    done.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier doneBoth[2] = {done, done};
    doneBoth[1].image = info.secondTarget.image;
    VkMemoryBarrier debugDone{};
    debugDone.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    debugDone.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    debugDone.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(rec.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &debugDone, 0,
                         nullptr, second ? 2u : 1u, doneBoth);
    rec.phase("apply");
    return true;
}

}  // namespace rawr::local_tone
