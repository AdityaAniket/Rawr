#include <cstdlib>
#include "raw_denoise/ChromaDenoise.hpp"
#include "raw_denoise/ChromaNoise.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace raw_denoise {
namespace {

void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(what);
}

uint32_t findMemory(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags) return i;
    throw std::runtime_error("chroma denoise: no memory type");
}

struct Plane {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
};

Plane makePlane(VkPhysicalDevice physical, VkDevice device, uint32_t w, uint32_t h, VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT) {
    Plane t{};
    t.w = w;
    t.h = h;
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {w, h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_STORAGE_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    check(vkCreateImage(device, &ci, nullptr, &t.image), "chroma plane image");
    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(device, t.image, &mr);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = findMemory(physical, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(device, &ai, nullptr, &t.memory), "chroma plane memory");
    check(vkBindImageMemory(device, t.image, t.memory, 0), "chroma plane bind");
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = t.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vkCreateImageView(device, &vi, nullptr, &t.view), "chroma plane view");
    return t;
}

void freePlane(VkDevice device, Plane& t) noexcept {
    if (t.view) vkDestroyImageView(device, t.view, nullptr);
    if (t.image) vkDestroyImage(device, t.image, nullptr);
    if (t.memory) vkFreeMemory(device, t.memory, nullptr);
    t = Plane{};
}

struct Pass {
    VkShaderModule module = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    uint32_t bindings = 0;
    uint32_t bufferMask = 0;  // bindings that are storage buffers instead of images
};

Pass makePass(VkDevice device, ChromaSpirv spv, uint32_t bindings, uint32_t pushSize, const char* name, uint32_t bufferMask = 0) {
    if (!spv.words || !spv.wordCount) throw std::runtime_error(name);
    Pass p{};
    p.bindings = bindings;
    p.bufferMask = bufferMask;
    VkShaderModuleCreateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = spv.wordCount * 4;
    mi.pCode = spv.words;
    check(vkCreateShaderModule(device, &mi, nullptr, &p.module), name);
    std::vector<VkDescriptorSetLayoutBinding> vb(bindings);
    for (uint32_t i = 0; i < bindings; i++) {
        vb[i] = {};
        vb[i].binding = i;
        vb[i].descriptorType = (bufferMask >> i) & 1u ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        vb[i].descriptorCount = 1;
        vb[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = bindings;
    li.pBindings = vb.data();
    check(vkCreateDescriptorSetLayout(device, &li, nullptr, &p.layout), "chroma set layout");
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, pushSize};
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &p.layout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pr;
    check(vkCreatePipelineLayout(device, &pli, nullptr, &p.pipeLayout), "chroma pipe layout");
    VkComputePipelineCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pi.stage.module = p.module;
    pi.stage.pName = "main";
    pi.layout = p.pipeLayout;
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &p.pipe), name);
    return p;
}

void freePass(VkDevice device, Pass& p) noexcept {
    if (p.pipe) vkDestroyPipeline(device, p.pipe, nullptr);
    if (p.pipeLayout) vkDestroyPipelineLayout(device, p.pipeLayout, nullptr);
    if (p.layout) vkDestroyDescriptorSetLayout(device, p.layout, nullptr);
    if (p.module) vkDestroyShaderModule(device, p.module, nullptr);
    p = Pass{};
}

struct Push {
    float wb[4];
    uint32_t dim[4];
    uint32_t ctl[4];
    float prm[4];
    float mrg[4];
    float lum[4];
};
static_assert(sizeof(Push) == 96, "push constants mirror chroma_common.glsl");

void barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0,
                         nullptr);
}

void transitionToGeneral(VkCommandBuffer cmd, VkImage image) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}


// Tile statistics of the chroma detail bands (multiframe level probe)
struct TileOut {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory bufferMemory = VK_NULL_HANDLE;
    float* mapped = nullptr;
    uint32_t tx = 0, ty = 0;  // tiles per band; image is 2 * tx wide
};

void freeTileOut(VkDevice device, TileOut& t) noexcept {
    if (t.mapped) vkUnmapMemory(device, t.bufferMemory);
    if (t.buffer) vkDestroyBuffer(device, t.buffer, nullptr);
    if (t.bufferMemory) vkFreeMemory(device, t.bufferMemory, nullptr);
    t = TileOut{};
}

TileOut makeTileOut(VkPhysicalDevice physical, VkDevice device, uint32_t tx, uint32_t ty) {
    TileOut t{};
    t.tx = tx;
    t.ty = ty;
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = VkDeviceSize(2) * tx * ty * 16;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    check(vkCreateBuffer(device, &bi, nullptr, &t.buffer), "probe buffer");
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(device, t.buffer, &mr);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = findMemory(physical, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    check(vkAllocateMemory(device, &ai, nullptr, &t.bufferMemory), "probe buffer memory");
    check(vkBindBufferMemory(device, t.buffer, t.bufferMemory, 0), "probe buffer bind");
    void* p = nullptr;
    check(vkMapMemory(device, t.bufferMemory, 0, VK_WHOLE_SIZE, 0, &p), "probe map");
    t.mapped = static_cast<float*>(p);
    return t;
}

constexpr VkDeviceSize kHeaderBytes = 48;  // LensShading: lscGrid, lscCrop, noiseModel

// Fixed band table shape (VST units) and merge multipliers for bands 1-2: see chroma_common.glsl
constexpr float kProbeSigU[2] = {0.294f, 0.149f}, kProbeSigV[2] = {0.247f, 0.120f};
constexpr float kProbeMrgU[2] = {0.97f, 0.94f}, kProbeMrgV[2] = {1.00f, 0.97f};

}  // namespace

struct ChromaDenoise::Impl {
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    Pass mean, bias, pre, atrous, shrink, finish, bandStats, fit, level;
    TileOut probe;
    // unshaded tile statistics for the GPU fit (device local, grows with the tile count)
    VkBuffer work = VK_NULL_HANDLE;
    VkDeviceMemory workMemory = VK_NULL_HANDLE;
    VkDeviceSize workSize = 0;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    static constexpr uint32_t kMaxSets = 20;
    // Half resolution, one strip tall: a/b ping-pong (U', V', Y'; b first holds the channel means for the clip-bias solve, the plane the last
    // a-trous scale read receives the result), accum (kept chroma detail + the noisy Y' mean as the fine band reference), detail (U', V' detail
    // layer, RG16F) and deltaP (clip-bias correction; single frames only, allocated on first use). 28 bytes per half pixel (36 with deltaP).
    Plane a, b, accum, detail, deltaP;
    uint32_t stripCount = 0;
    // LensShading header (grid, crop, noise model) + gain grid (chroma_common.glsl), written in the command buffer; the GPU fit and level passes
    // update the noise model in place. Host visible, so the measured model can be read once the submission has finished.
    VkBuffer lsc = VK_NULL_HANDLE;
    VkDeviceMemory lscMemory = VK_NULL_HANDLE;
    VkDeviceSize lscSize = 0;
    const float* lscMapped = nullptr;
    void ensurePlanes(VkCommandBuffer cmd, uint32_t w, uint32_t rows, bool needDelta);
    void uploadHeader(VkCommandBuffer cmd, const ChromaParams& params, uint32_t width, uint32_t height);
};

namespace {
struct Strip {
    uint32_t planeStart, rows;   // half-resolution rows held by the planes
    uint32_t coreLo, coreHi;     // plane-local rows this strip is responsible for
};
// Horizontal strips over hh half-resolution rows: cores are multiples of 16 rows (tile rows of the level probe never straddle two strips) and every
// plane holds at most maxRows rows (core plus halo on each side, cut at the image borders).
std::vector<Strip> planStrips(uint32_t hh, uint32_t maxRows, uint32_t halo) {
    if (maxRows >= hh) return {{0u, hh, 0u, hh}};
    uint32_t core = maxRows > 2 * halo + 16 ? ((maxRows - 2 * halo) / 16) * 16 : 16;
    std::vector<Strip> out;
    for (uint32_t c0 = 0; c0 < hh; c0 += core) {
        const uint32_t c1 = std::min(hh, c0 + core);
        const uint32_t p0 = c0 > halo ? c0 - halo : 0u, p1 = std::min(hh, c1 + halo);
        out.push_back({p0, p1 - p0, c0 - p0, c1 - p0});
    }
    return out;
}
uint32_t budgetRows(uint64_t budget, uint32_t hw, bool needDelta) {
    if (budget == 0) budget = (needDelta ? 128ull : 84ull) << 20;
    const uint64_t bytesPerPixel = 3 * 8 + 4 + (needDelta ? 8 : 0);
    return uint32_t(std::max<uint64_t>(budget / (bytesPerPixel * hw), 1u));
}
}  // namespace

void ChromaDenoise::Impl::uploadHeader(VkCommandBuffer cmd, const ChromaParams& params, uint32_t width, uint32_t height) {
    const ChromaShading& shading = params.shading;
    const bool on = shading.valid();
    const VkDeviceSize bytes = kHeaderBytes + (on ? VkDeviceSize(shading.width) * shading.height * 16 : 16);
    if (lscSize < bytes) {
        if (lscMapped) vkUnmapMemory(device, lscMemory);
        if (lsc) vkDestroyBuffer(device, lsc, nullptr);
        if (lscMemory) vkFreeMemory(device, lscMemory, nullptr);
        lscMapped = nullptr;
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = bytes;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        check(vkCreateBuffer(device, &bi, nullptr, &lsc), "chroma shading buffer");
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device, lsc, &mr);
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = findMemory(physical, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        check(vkAllocateMemory(device, &ai, nullptr, &lscMemory), "chroma shading memory");
        check(vkBindBufferMemory(device, lsc, lscMemory, 0), "chroma shading bind");
        void* mapped = nullptr;
        check(vkMapMemory(device, lscMemory, 0, VK_WHOLE_SIZE, 0, &mapped), "chroma shading map");
        lscMapped = static_cast<const float*>(mapped);
        lscSize = bytes;
    }
    // grid, crop, then the noise model: the supplied one (measured = 0); a GPU measurement replaces it later in the same command buffer
    uint32_t header[12] = {on ? shading.width : 0u, on ? shading.height : 0u,
                           shading.sensorWidth ? shading.sensorWidth : width, shading.sensorHeight ? shading.sensorHeight : height,
                           shading.cropX, shading.cropY, std::max(shading.sensorScale, 1u), 0u};
    const float model[4] = {params.noiseA, params.noiseB, 1.0f, 0.0f};
    std::memcpy(header + 8, model, sizeof(model));
    VkMemoryBarrier before{};  // earlier passes (a previous record in this command buffer) have finished with it
    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    vkCmdUpdateBuffer(cmd, lsc, 0, sizeof(header), header);
    if (on) {
        const auto* src = reinterpret_cast<const uint8_t*>(shading.gains);
        const VkDeviceSize gainBytes = VkDeviceSize(shading.width) * shading.height * 16;
        for (VkDeviceSize off = 0; off < gainBytes; off += 65536)  // vkCmdUpdateBuffer's limit per call
            vkCmdUpdateBuffer(cmd, lsc, kHeaderBytes + off, std::min<VkDeviceSize>(65536, gainBytes - off), src + off);
    }
    VkMemoryBarrier after{};
    after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
}

// Planes only grow: a probe and the denoise recorded into one command buffer must not free planes the earlier passes still use (taller planes than
// a strip needs are fine, the passes are bounded by the strip's rows).
void ChromaDenoise::Impl::ensurePlanes(VkCommandBuffer cmd, uint32_t w, uint32_t rows, bool needDelta) {
    if (a.w != w || a.h < rows) {
        for (Plane* pl : {&a, &b, &accum, &detail, &deltaP}) freePlane(device, *pl);
        for (Plane* pl : {&a, &b, &accum}) {
            *pl = makePlane(physical, device, w, rows);
            transitionToGeneral(cmd, pl->image);
        }
        detail = makePlane(physical, device, w, rows, VK_FORMAT_R16G16_SFLOAT);
        transitionToGeneral(cmd, detail.image);
    }
    if (needDelta && !deltaP.image) {
        deltaP = makePlane(physical, device, w, a.h);
        transitionToGeneral(cmd, deltaP.image);
    }
}

ChromaDenoise::ChromaDenoise(VkPhysicalDevice physical, VkDevice device, ChromaShaders shaders) : impl_(new Impl()) {
    Impl& im = *impl_;
    im.physical = physical;
    im.device = device;
    im.mean = makePass(device, shaders.mean, 2, sizeof(Push), "chroma mean");
    im.bias = makePass(device, shaders.bias, 3, sizeof(Push), "chroma bias", 1u << 2);
    im.pre = makePass(device, shaders.pre, 5, sizeof(Push), "chroma pre", 1u << 4);
    im.atrous = makePass(device, shaders.atrous, 3, sizeof(Push), "chroma atrous");
    im.shrink = makePass(device, shaders.shrink, 4, sizeof(Push), "chroma shrink");
    im.finish = makePass(device, shaders.finish, 6, sizeof(Push), "chroma final", 1u << 5);
    if (shaders.bandStats.words) im.bandStats = makePass(device, shaders.bandStats, 2, 32, "chroma band stats", 1u << 1);
    if (shaders.fit.words) im.fit = makePass(device, shaders.fit, 3, 48, "chroma fit", 0b111u);
    if (shaders.level.words) im.level = makePass(device, shaders.level, 2, 16, "chroma level", 0b11u);
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, Impl::kMaxSets * 5}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 24}};
    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets = Impl::kMaxSets;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    check(vkCreateDescriptorPool(device, &pi, nullptr, &im.pool), "chroma pool");
}

ChromaDenoise::~ChromaDenoise() {
    Impl& im = *impl_;
    if (im.device) {
        freePass(im.device, im.mean);
        freePass(im.device, im.bias);
        freePass(im.device, im.pre);
        freePass(im.device, im.atrous);
        freePass(im.device, im.shrink);
        freePass(im.device, im.finish);
        freePass(im.device, im.bandStats);
        freePass(im.device, im.fit);
        freePass(im.device, im.level);
        freeTileOut(im.device, im.probe);
        if (im.pool) vkDestroyDescriptorPool(im.device, im.pool, nullptr);
        if (im.work) vkDestroyBuffer(im.device, im.work, nullptr);
        if (im.workMemory) vkFreeMemory(im.device, im.workMemory, nullptr);
        if (im.lscMapped) vkUnmapMemory(im.device, im.lscMemory);
        if (im.lsc) vkDestroyBuffer(im.device, im.lsc, nullptr);
        if (im.lscMemory) vkFreeMemory(im.device, im.lscMemory, nullptr);
        freePlane(im.device, im.a);
        freePlane(im.device, im.b);
        freePlane(im.device, im.accum);
        freePlane(im.device, im.detail);
        freePlane(im.device, im.deltaP);
    }
    delete impl_;
}

namespace {
// Images and storage buffers in binding order (a pass's bufferMask says which bindings take a buffer).
VkDescriptorSet allocSet(VkDevice device, VkDescriptorPool pool, const Pass& p, std::initializer_list<VkImageView> views,
                         std::initializer_list<VkBuffer> buffers = {}) {
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &p.layout;
    VkDescriptorSet set{};
    check(vkAllocateDescriptorSets(device, &ai, &set), "chroma alloc set");
    std::vector<VkDescriptorImageInfo> imageInfos(p.bindings);
    std::vector<VkDescriptorBufferInfo> bufferInfos(p.bindings);
    std::vector<VkWriteDescriptorSet> writes(p.bindings);
    auto view = views.begin();
    auto buffer = buffers.begin();
    for (uint32_t b = 0; b < p.bindings; b++) {
        VkWriteDescriptorSet& w = writes[b];
        w = {};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = set;
        w.dstBinding = b;
        w.descriptorCount = 1;
        if ((p.bufferMask >> b) & 1u) {
            if (buffer == buffers.end()) throw std::runtime_error("chroma alloc set: missing buffer");
            bufferInfos[b] = {*buffer++, 0, VK_WHOLE_SIZE};
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo = &bufferInfos[b];
        } else {
            if (view == views.end()) throw std::runtime_error("chroma alloc set: missing image");
            imageInfos[b] = {VK_NULL_HANDLE, *view++, VK_IMAGE_LAYOUT_GENERAL};
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            w.pImageInfo = &imageInfos[b];
        }
    }
    vkUpdateDescriptorSets(device, (uint32_t)writes.size(), writes.data(), 0, nullptr);
    return set;
}

void dispatch(VkCommandBuffer cmd, const Pass& p, VkDescriptorSet set, uint32_t x, uint32_t y, const void* push, uint32_t pushSize) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeLayout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, p.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pushSize, push);
    vkCmdDispatch(cmd, x, y, 1);
    barrier(cmd);
}

Push makePush(const ChromaParams& params, uint32_t width, uint32_t height, uint32_t hw) {
    Push pc{};
    for (int c = 0; c < 3; c++) {
        pc.wb[c] = params.whiteBalance[c];
    }
    pc.dim[0] = width;
    pc.dim[1] = height;
    pc.dim[2] = hw;
    pc.prm[0] = params.threshold;
    pc.prm[1] = params.chromaEdge;
    pc.prm[2] = params.guideEdge;
    pc.prm[3] = params.upsampleEdge;
    pc.mrg[0] = params.mergedInput ? 1.0f : 0.0f;
    pc.mrg[1] = params.lumaReference;
    pc.mrg[3] = params.keepReal;
    pc.lum[1] = params.lumaThreshold;
    pc.lum[2] = params.lumaFine;
    pc.lum[3] = params.clipBias;
    return pc;
}
}  // namespace

void ChromaDenoise::record(VkCommandBuffer cmd, VkImageView srcView, VkImageView dstView, uint32_t width, uint32_t height,
                           const ChromaParams& params, VkQueryPool timingPool, uint32_t firstQuery) {
    Impl& im = *impl_;
    VkDevice device = im.device;
    const uint32_t hw = (width + 1) / 2, hh = (height + 1) / 2;
    const uint32_t halo = params.stripHalo;
    const bool clip = params.clipBias > 0.5f && !params.mergedInput;
    const std::vector<Strip> strips = planStrips(hh, budgetRows(params.scratchBudgetBytes, hw, clip), halo);
    uint32_t maxRows = 0;
    for (const Strip& st : strips) maxRows = std::max(maxRows, st.rows);
    im.ensurePlanes(cmd, hw, maxRows, clip);
    const VkImageView deltaView = clip ? im.deltaP.view : im.accum.view;  // not read when the clip-bias correction is off
    const int scales = std::clamp(params.scales, 1, 6);
    const Plane& result = ((scales - 1) % 2 == 0) ? im.a : im.b;  // the last scale's fine plane
    im.stripCount = (uint32_t)strips.size();
    if (!params.gpuNoiseModel) {  // otherwise recordMeasure() wrote the header and started this command buffer's descriptor sets
        ChromaParams capped = params;  // a supplied model: the ceiling applies here (a measured one gets it in chroma_level.comp)
        if (params.noiseCeiling > 0.0f && params.noiseA > params.noiseCeiling) {
            capped.noiseA = params.noiseCeiling;
            capped.noiseB = params.noiseB * (params.noiseCeiling / params.noiseA);
        }
        im.uploadHeader(cmd, capped, width, height);
        check(vkResetDescriptorPool(device, im.pool, 0), "chroma pool reset");
    }
    // the planes are the same for every strip: one set per pass (and per ping-pong direction)
    const VkDescriptorSet setMean = clip ? allocSet(device, im.pool, im.mean, {srcView, im.b.view}) : VK_NULL_HANDLE;
    const VkDescriptorSet setBias = clip ? allocSet(device, im.pool, im.bias, {im.b.view, im.deltaP.view}, {im.lsc}) : VK_NULL_HANDLE;
    const VkDescriptorSet setPre = allocSet(device, im.pool, im.pre, {srcView, im.a.view, deltaView, im.accum.view}, {im.lsc});
    const VkDescriptorSet setAtrous[2] = {allocSet(device, im.pool, im.atrous, {im.a.view, im.b.view, im.detail.view}),
                                          allocSet(device, im.pool, im.atrous, {im.b.view, im.a.view, im.detail.view})};
    const VkDescriptorSet setShrink[2] = {allocSet(device, im.pool, im.shrink, {im.detail.view, im.accum.view, im.b.view, im.a.view}),
                                          allocSet(device, im.pool, im.shrink, {im.detail.view, im.accum.view, im.a.view, im.b.view})};
    const VkDescriptorSet setFinal = allocSet(device, im.pool, im.finish, {srcView, result.view, dstView, deltaView, im.accum.view}, {im.lsc});

    Push pc = makePush(params, width, height, hw);
    auto stamp = [&](uint32_t q) {
        if (timingPool != VK_NULL_HANDLE) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, timingPool, firstQuery + q);
    };
    auto run = [&](const Pass& p, VkDescriptorSet set, uint32_t x, uint32_t y) { dispatch(cmd, p, set, x, y, &pc, sizeof(Push)); };

    stamp(0);
    for (size_t k = 0; k < strips.size(); k++) {
        const Strip& st = strips[k];
        pc.dim[3] = st.rows;
        pc.ctl[2] = st.planeStart;
        pc.ctl[3] = st.coreLo | (st.coreHi << 16);
        const uint32_t gx = (hw + 15) / 16, gy = (st.rows + 15) / 16;
        if (clip) {  // black-clip bias correction (single frames): channel means, then the correction per half pixel
            run(im.mean, setMean, gx, gy);
            run(im.bias, setBias, gx, gy);
        }
        run(im.pre, setPre, gx, gy);
        int dir = 0;  // 0: fine = a, coarse = b
        for (int s = 0; s < scales; s++) {
            pc.ctl[0] = (uint32_t)s;
            pc.ctl[1] = (s == scales - 1) ? 1u : 0u;
            run(im.atrous, setAtrous[dir], gx, gy);
            // Discarded coarse bands (chroma only, threshold >= 100 noise units, see chroma_shrink.comp) add nothing: only the last scale's pass runs,
            // writing the result (kept detail + coarse) into the fine plane, which this scale's a-trous pass has finished reading.
            const bool discarded = s >= 2 && params.lumaThreshold >= 100.0f;
            if (!discarded || s == scales - 1) run(im.shrink, setShrink[dir], gx, gy);
            dir ^= 1;
        }
        pc.ctl[0] = pc.ctl[1] = 0;
        if (k + 1 == strips.size()) stamp(1);
        run(im.finish, setFinal, (width + 15) / 16, (2 * (st.coreHi - st.coreLo) + 15) / 16);
    }
    stamp(2);
    VkMemoryBarrier hostRead{};  // the noise model in the header, for measuredModel()
    hostRead.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostRead.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hostRead, 0, nullptr, 0, nullptr);
}

void ChromaDenoise::recordMeasure(VkCommandBuffer cmd, const ChromaNoiseTiles& tiles, uint32_t width, uint32_t height, const ChromaParams& params,
                                  float kappa) {
    Impl& im = *impl_;
    if (!im.fit.pipe) throw std::runtime_error("chroma measure: fit shader missing");
    VkDevice device = im.device;
    const uint32_t count = tiles.tilesPerRow() * tiles.tileRows();
    im.uploadHeader(cmd, params, width, height);  // the fallback model stays when the image cannot be measured
    const VkDeviceSize need = std::max<VkDeviceSize>(VkDeviceSize(count) * 16, 16);
    if (im.workSize < need) {
        if (im.work) vkDestroyBuffer(device, im.work, nullptr);
        if (im.workMemory) vkFreeMemory(device, im.workMemory, nullptr);
        im.work = VK_NULL_HANDLE;
        im.workMemory = VK_NULL_HANDLE;
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = need;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        check(vkCreateBuffer(device, &bi, nullptr, &im.work), "chroma fit buffer");
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device, im.work, &mr);
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = findMemory(im.physical, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(device, &ai, nullptr, &im.workMemory), "chroma fit memory");
        check(vkBindBufferMemory(device, im.work, im.workMemory, 0), "chroma fit bind");
        im.workSize = need;
    }
    // this starts the command buffer's descriptor sets: recordLevelProbe() and record() with gpuNoiseModel add theirs
    check(vkResetDescriptorPool(device, im.pool, 0), "chroma pool reset");
    const VkDescriptorSet set = allocSet(device, im.pool, im.fit, {}, {tiles.buffer(), im.lsc, im.work});
    struct {
        uint32_t t[4];
        uint32_t img[4];
        float f[4];
    } pc{{count, tiles.tilesPerRow(), tiles.stride(), 0u}, {width, height, 0u, 0u}, {kappa, std::max(params.maxCrossover, 0.0f), 0.0f, 0.0f}};
    static_assert(sizeof(pc) == 48, "fit push constants");
    dispatch(cmd, im.fit, set, 1, 1, &pc, sizeof(pc));
}

ChromaModel ChromaDenoise::measuredModel() const {
    const Impl& im = *impl_;
    ChromaModel out;
    if (!im.lscMapped) return out;
    out.a = im.lscMapped[8];
    out.b = im.lscMapped[9];
    out.level = im.lscMapped[10];
    out.valid = im.lscMapped[11] > 0.5f;
    return out;
}

uint32_t ChromaDenoise::lastStripCount() const noexcept { return impl_->stripCount; }

void ChromaDenoise::recordLevelProbe(VkCommandBuffer cmd, VkImageView srcView, uint32_t width, uint32_t height, const ChromaParams& params) {
    Impl& im = *impl_;
    if (!im.bandStats.pipe) throw std::runtime_error("chroma level probe: bandStats shader missing");
    VkDevice device = im.device;
    const uint32_t hw = (width + 1) / 2, hh = (height + 1) / 2;
    const uint32_t tx = hw / 16, ty = hh / 16;
    if (tx == 0 || ty == 0) throw std::runtime_error("chroma level probe: image too small");
    // every stride-th 16x16 tile in x and y: at most probeMaxTiles per band (the low quantile needs a few thousand, the MAD sorts are the cost)
    uint32_t stride = 1;
    while (params.probeMaxTiles && uint64_t((tx + stride - 1) / stride) * ((ty + stride - 1) / stride) > params.probeMaxTiles) stride++;
    const uint32_t txs = (tx + stride - 1) / stride, tys = (ty + stride - 1) / stride;
    // the probe reaches 6 half-resolution rows (two a-trous scales): a 16-row halo is exact. Same plane size as record() uses.
    const uint32_t rowsCap = budgetRows(params.scratchBudgetBytes, hw, false);
    const std::vector<Strip> strips = planStrips(hh, rowsCap, 16u);
    uint32_t maxRows = 0;
    for (const Strip& st : strips) maxRows = std::max(maxRows, st.rows);
    const std::vector<Strip> denoiseStrips = planStrips(hh, rowsCap, params.stripHalo);
    for (const Strip& st : denoiseStrips) maxRows = std::max(maxRows, st.rows);  // keep the planes record() will need
    im.ensurePlanes(cmd, hw, maxRows, false);
    if (im.probe.tx != txs || im.probe.ty != tys) {
        freeTileOut(device, im.probe);
        im.probe = makeTileOut(im.physical, device, txs, tys);
    }
    if (!params.gpuNoiseModel) {
        im.uploadHeader(cmd, params, width, height);
        check(vkResetDescriptorPool(device, im.pool, 0), "chroma pool reset");
    }
    // clip bias off: no correction image is read
    const VkDescriptorSet setPre = allocSet(device, im.pool, im.pre, {srcView, im.a.view, im.accum.view, im.accum.view}, {im.lsc});
    const VkDescriptorSet setAtrous[2] = {allocSet(device, im.pool, im.atrous, {im.a.view, im.b.view, im.detail.view}),
                                          allocSet(device, im.pool, im.atrous, {im.b.view, im.a.view, im.detail.view})};
    const VkDescriptorSet setStats = allocSet(device, im.pool, im.bandStats, {im.detail.view}, {im.probe.buffer});
    Push pc = makePush(params, width, height, hw);
    pc.prm[1] = 0.0f;  // plain a-trous bands for the probe: no edge stop
    pc.prm[2] = 0.0f;
    pc.mrg[0] = 1.0f;
    pc.lum[3] = 0.0f;  // no clip bias: the bias pass writes no correction without reading the means
    for (const Strip& st : strips) {
        pc.dim[3] = st.rows;
        pc.ctl[2] = st.planeStart;
        const uint32_t gx = (hw + 15) / 16, gy = (st.rows + 15) / 16;
        dispatch(cmd, im.pre, setPre, gx, gy, &pc, sizeof(Push));
        // tile rows whose 16 half rows lie in this strip's core (core starts are multiples of 16)
        const uint32_t t0 = (st.planeStart + st.coreLo) / 16, t1 = std::min(ty, (st.planeStart + st.coreHi) / 16);
        const uint32_t r0 = (t0 + stride - 1) / stride * stride;  // first measured tile row in the core
        for (uint32_t s = 0; s < 2; s++) {
            pc.ctl[0] = s;
            dispatch(cmd, im.atrous, setAtrous[s], gx, gy, &pc, sizeof(Push));
            if (t1 > r0) {
                const uint32_t sp[8] = {hw, st.rows, s * txs, r0 * 16 - st.planeStart, r0 / stride, txs, stride, 0};
                dispatch(cmd, im.bandStats, setStats, txs, (t1 - r0 + stride - 1) / stride, sp, sizeof(sp));
            }
        }
    }
    if (params.gpuNoiseModel) {  // the multiplier goes straight into the measured model
        if (!im.level.pipe) throw std::runtime_error("chroma level probe: level shader missing");
        const VkDescriptorSet setLevel = allocSet(device, im.pool, im.level, {}, {im.probe.buffer, im.lsc});
        uint32_t lp[4] = {txs, tys, 0u, 0u};
        const float ceiling = std::max(params.noiseCeiling, 0.0f);
        std::memcpy(&lp[2], &ceiling, sizeof(ceiling));
        dispatch(cmd, im.level, setLevel, 1, 1, lp, sizeof(lp));
    }
    VkMemoryBarrier hostRead{};
    hostRead.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostRead.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hostRead, 0, nullptr, 0, nullptr);
}

float ChromaDenoise::levelReading() const {
    const Impl& im = *impl_;
    if (!im.probe.mapped) return 1.0f;
    const size_t n = size_t(im.probe.tx) * im.probe.ty;
    auto lowQuantile = [&](int channel, uint32_t band) {  // 15th percentile of the tile sigmas of one band
        std::vector<float> v(n);
        for (uint32_t y = 0; y < im.probe.ty; y++)
            for (uint32_t x = 0; x < im.probe.tx; x++) v[size_t(y) * im.probe.tx + x] = im.probe.mapped[(size_t(y) * 2 * im.probe.tx + band * im.probe.tx + x) * 4 + channel];
        std::sort(v.begin(), v.end());
        const float pos = 0.15f * float(n - 1);
        const size_t lo = size_t(pos), hi = std::min(lo + 1, n - 1);
        return v[lo] + (v[hi] - v[lo]) * (pos - float(lo));
    };
    float sum = 0.0f;
    for (uint32_t band = 0; band < 2; band++) {
        sum += lowQuantile(0, band) / (kProbeSigU[band] * kProbeMrgU[band]);
        sum += lowQuantile(1, band) / (kProbeSigV[band] * kProbeMrgV[band]);
    }
    return sum / 4.0f;
}
float ChromaDenoise::levelMultiplier() const {
    // A reading below 1 (a merge with correlated noise: the fine bands are smoothed, the noise sits in coarse bands and specks) is mirrored,
    // not used: see chroma_level.comp.
    const float raw = levelReading();
    const float mirror = std::clamp((0.8f - raw) / 0.13f, 0.0f, 1.0f);  // full at 0.67 and below, none from 0.8 up
    return raw < 1.0f ? 1.0f + mirror * (std::min(1.0f / std::max(raw, 0.01f), 1.5f) - 1.0f) : std::min(raw, 1.6f);
}

}  // namespace raw_denoise
