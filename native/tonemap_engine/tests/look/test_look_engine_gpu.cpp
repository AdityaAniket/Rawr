// Engine-level GPU test of the look engine: the real TonemapEngine (tonemap.comp, buffer LUT backend, render-path
// specialization) with the look table chain (LookBake.h) and the per-pixel stage (LookPixelStage.h, binding 8).
//   1. probe: a DWG / DI identity table gives the shader's own LUT input per pixel (f32 output).
//   2. look off (limit off, no equalizer) renders RAWR NTRL exactly; the flags-0 stage is a bypass.
//   3. default look and an equalizer look match the CPU chain (pixelStageDi + LutChain::evaluateStages).
//   4. updatable engine: updateUserLut / updateLookStage swap looks between frames on every frame slot.
// Usage: tonemap_look_engine_gpu_test tonemap_f32.spv rawr_ntrl.cube
//   (tonemap.comp with -DRAWR_TONEMAP_RENDER_PATH=1 -DRAWR_TONEMAP_OUTPUT_RGBA32F=1)
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "tonemap/Agx.h"
#include "tonemap/TonemapEngine.h"
#include "tonemap/color/ColorSpace.h"
#include "tonemap/look/LookBake.h"
#include "tonemap/look/LookPixelStage.h"
#include "tonemap/lut/Lut3D.h"
#include "tonemap/lut/LutChain.h"

namespace {
using namespace tonemap;
void ck(VkResult r, const char* s) {
    if (r != VK_SUCCESS) throw std::runtime_error(s);
}
std::vector<uint32_t> readSpv(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open SPIR-V: " + p);
    f.seekg(0, std::ios::end);
    auto n = f.tellg();
    f.seekg(0);
    if (n <= 0 || size_t(n) % 4) throw std::runtime_error("bad SPIR-V size");
    std::vector<uint32_t> v(size_t(n) / 4);
    f.read((char*)v.data(), n);
    return v;
}
bool hasExt(const std::vector<VkExtensionProperties>& e, const char* n) {
    for (auto& x : e)
        if (std::strcmp(x.extensionName, n) == 0) return true;
    return false;
}
uint32_t memType(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    throw std::runtime_error("memory type unavailable");
}
uint16_t f2h(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    uint32_t mant = x & 0x7fffffu;
    int exp = int((x >> 23) & 0xffu) - 127 + 15;
    if (exp <= 0) {
        if (exp < -10) return uint16_t(sign);
        mant = (mant | 0x800000u) >> (1 - exp);
        return uint16_t(sign + ((mant + 0x1000u) >> 13));
    }
    if (exp >= 31) return uint16_t(sign | 0x7c00u);
    uint32_t rounded = (mant + 0x1000u) >> 13;
    if (rounded == 0x400u) {
        rounded = 0;
        if (++exp >= 31) return uint16_t(sign | 0x7c00u);
    }
    return uint16_t(sign + (uint32_t(exp) << 10) + rounded);
}
struct Buf {
    VkDevice d{};
    VkBuffer b{};
    VkDeviceMemory m{};
    void* p{};
    Buf() = default;
    Buf(const Buf&) = delete;
    Buf& operator=(const Buf&) = delete;
    Buf(Buf&& o) noexcept : d(o.d), b(o.b), m(o.m), p(o.p) {
        o.d = {};
        o.b = {};
        o.m = {};
        o.p = nullptr;
    }
    ~Buf() {
        if (d) {
            if (p) vkUnmapMemory(d, m);
            if (b) vkDestroyBuffer(d, b, nullptr);
            if (m) vkFreeMemory(d, m, nullptr);
        }
    }
};
struct Img {
    VkDevice d{};
    VkImage i{};
    VkImageView v{};
    VkDeviceMemory m{};
    Img() = default;
    Img(const Img&) = delete;
    Img& operator=(const Img&) = delete;
    Img(Img&& o) noexcept : d(o.d), i(o.i), v(o.v), m(o.m) {
        o.d = {};
        o.i = {};
        o.v = {};
        o.m = {};
    }
    ~Img() {
        if (d) {
            if (v) vkDestroyImageView(d, v, nullptr);
            if (i) vkDestroyImage(d, i, nullptr);
            if (m) vkFreeMemory(d, m, nullptr);
        }
    }
};
struct Ctx {
    VkInstance inst{};
    VkPhysicalDevice pd{};
    VkDevice dev{};
    VkQueue q{};
    uint32_t qf{};
    VkCommandPool pool{};
    VkPhysicalDeviceProperties prop{};
    Ctx() = default;
    Ctx(const Ctx&) = delete;
    Ctx& operator=(const Ctx&) = delete;
    Ctx(Ctx&& o) noexcept : inst(o.inst), pd(o.pd), dev(o.dev), q(o.q), qf(o.qf), pool(o.pool), prop(o.prop) {
        o.inst = {};
        o.pd = {};
        o.dev = {};
        o.q = {};
        o.pool = {};
    }
    ~Ctx() {
        if (dev) {
            if (pool) vkDestroyCommandPool(dev, pool, nullptr);
            vkDestroyDevice(dev, nullptr);
        }
        if (inst) vkDestroyInstance(inst, nullptr);
    }
};
Ctx makeCtx() {
    Ctx c;
    uint32_t ec = 0;
    ck(vkEnumerateInstanceExtensionProperties(nullptr, &ec, nullptr), "enum instance ext");
    std::vector<VkExtensionProperties> ex(ec);
    vkEnumerateInstanceExtensionProperties(nullptr, &ec, ex.data());
    std::vector<const char*> enabled;
    VkInstanceCreateFlags flags = 0;
#ifdef VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME
    if (hasExt(ex, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        enabled.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
#endif
    VkApplicationInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "tonemap_v1_test";
    ai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.flags = flags;
    ci.pApplicationInfo = &ai;
    ci.enabledExtensionCount = uint32_t(enabled.size());
    ci.ppEnabledExtensionNames = enabled.data();
    ck(vkCreateInstance(&ci, nullptr, &c.inst), "vkCreateInstance");
    uint32_t pc = 0;
    ck(vkEnumeratePhysicalDevices(c.inst, &pc, nullptr), "enum devices");
    if (!pc) throw std::runtime_error("no Vulkan physical device");
    std::vector<VkPhysicalDevice> pds(pc);
    vkEnumeratePhysicalDevices(c.inst, &pc, pds.data());
    for (auto pd : pds) {
        uint32_t qc = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, nullptr);
        std::vector<VkQueueFamilyProperties> qp(qc);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, qp.data());
        for (uint32_t i = 0; i < qc; i++)
            if (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                c.pd = pd;
                c.qf = i;
                break;
            }
        if (c.pd) break;
    }
    if (!c.pd) throw std::runtime_error("no compute queue");
    vkGetPhysicalDeviceProperties(c.pd, &c.prop);
    uint32_t dc = 0;
    vkEnumerateDeviceExtensionProperties(c.pd, nullptr, &dc, nullptr);
    std::vector<VkExtensionProperties> de(dc);
    vkEnumerateDeviceExtensionProperties(c.pd, nullptr, &dc, de.data());
    std::vector<const char*> dex;
#ifdef VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME
    if (hasExt(de, VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME)) dex.push_back(VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME);
#endif
    float pri = 1;
    VkDeviceQueueCreateInfo qi{};
    qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qi.queueFamilyIndex = c.qf;
    qi.queueCount = 1;
    qi.pQueuePriorities = &pri;
    VkDeviceCreateInfo di{};
    di.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = uint32_t(dex.size());
    di.ppEnabledExtensionNames = dex.data();
    ck(vkCreateDevice(c.pd, &di, nullptr, &c.dev), "vkCreateDevice");
    vkGetDeviceQueue(c.dev, c.qf, 0, &c.q);
    VkCommandPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = c.qf;
    ck(vkCreateCommandPool(c.dev, &pi, nullptr, &c.pool), "command pool");
    return c;
}
Buf makeBuf(Ctx& c, VkDeviceSize n, VkBufferUsageFlags usage) {
    Buf x;
    x.d = c.dev;
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = n;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ck(vkCreateBuffer(c.dev, &bi, nullptr, &x.b), "buffer");
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(c.dev, x.b, &mr);
    VkMemoryAllocateInfo ma{};
    ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ma.allocationSize = mr.size;
    ma.memoryTypeIndex =
        memType(c.pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    ck(vkAllocateMemory(c.dev, &ma, nullptr, &x.m), "buffer memory");
    ck(vkBindBufferMemory(c.dev, x.b, x.m, 0), "bind buffer");
    ck(vkMapMemory(c.dev, x.m, 0, n, 0, &x.p), "map buffer");
    return x;
}
Img makeImg(Ctx& c, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage) {
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(c.pd, fmt, &fp);
    if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0)
        throw std::runtime_error("required storage-image format unsupported");
    Img x;
    x.d = c.dev;
    VkImageCreateInfo ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = fmt;
    ii.extent = {w, h, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ck(vkCreateImage(c.dev, &ii, nullptr, &x.i), "image");
    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(c.dev, x.i, &mr);
    VkMemoryAllocateInfo ma{};
    ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ma.allocationSize = mr.size;
    try {
        ma.memoryTypeIndex = memType(c.pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    } catch (...) {
        ma.memoryTypeIndex = memType(c.pd, mr.memoryTypeBits, 0);
    }
    ck(vkAllocateMemory(c.dev, &ma, nullptr, &x.m), "image memory");
    ck(vkBindImageMemory(c.dev, x.i, x.m, 0), "bind image");
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = x.i;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    ck(vkCreateImageView(c.dev, &vi, nullptr, &x.v), "view");
    return x;
}
VkCommandBuffer cmd(Ctx& c) {
    VkCommandBufferAllocateInfo a{};
    a.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    a.commandPool = c.pool;
    a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    a.commandBufferCount = 1;
    VkCommandBuffer x{};
    ck(vkAllocateCommandBuffers(c.dev, &a, &x), "cmd alloc");
    return x;
}
void submit(Ctx& c, VkCommandBuffer b) {
    ck(vkEndCommandBuffer(b), "cmd end");
    VkSubmitInfo s{};
    s.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    s.commandBufferCount = 1;
    s.pCommandBuffers = &b;
    VkFenceCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence f{};
    ck(vkCreateFence(c.dev, &fi, nullptr, &f), "fence");
    ck(vkQueueSubmit(c.q, 1, &s, f), "submit");
    ck(vkWaitForFences(c.dev, 1, &f, VK_TRUE, UINT64_MAX), "wait");
    vkDestroyFence(c.dev, f, nullptr);
    vkFreeCommandBuffers(c.dev, c.pool, 1, &b);
}
void begin(VkCommandBuffer b) {
    VkCommandBufferBeginInfo i{};
    i.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    i.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    ck(vkBeginCommandBuffer(b, &i), "cmd begin");
}
void imageBarrier(VkCommandBuffer b, VkImage im, VkImageLayout oldL, VkImageLayout newL, VkAccessFlags src,
                  VkAccessFlags dst, VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
    VkImageMemoryBarrier x{};
    x.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    x.srcAccessMask = src;
    x.dstAccessMask = dst;
    x.oldLayout = oldL;
    x.newLayout = newL;
    x.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    x.image = im;
    x.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    x.subresourceRange.levelCount = 1;
    x.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(b, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &x);
}

constexpr uint32_t W = 256, H = 160;
constexpr float kIdentity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// Scene-linear AP1 test colours: real colours inside sRGB (chroma up to 80 %) and saturated colours up to the
// Rec.2020 boundary, 1/64 .. 16 x mid grey.
std::vector<color::Vec3> testColours() {
    const auto srgbToAp1 = color::linearGamutMatrix(color::Gamut::SRgbRec709, color::Gamut::AcesCgAp1);
    const auto rec2020ToAp1 = color::linearGamutMatrix(color::Gamut::Rec2020, color::Gamut::AcesCgAp1);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(0.f, 1.f);
    std::vector<color::Vec3> v(size_t(W) * H);
    for (size_t i = 0; i < v.size(); ++i) {
        const float lum = 0.18f * std::exp2(-6.f + 10.f * u(rng));
        if (i % 3 == 2) {
            v[i] = color::applyMatrix(rec2020ToAp1, color::Vec3{lum * u(rng), lum * u(rng), lum * u(rng)});
        } else {
            v[i] = color::applyMatrix(srgbToAp1, color::Vec3{lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng)),
                                                             lum * (0.2f + 0.8f * u(rng))});
        }
    }
    return v;
}

struct Rig {
    static constexpr size_t n = size_t(W) * H;
    Ctx& c;
    std::vector<uint32_t> spv;
    Img input, output;
    Buf up, down;

    Rig(Ctx& ctx, std::vector<uint32_t> words, const std::vector<color::Vec3>& ap1)
        : c(ctx), spv(std::move(words)),
          input(makeImg(c, W, H, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)),
          output(makeImg(c, W, H, VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)),
          up(makeBuf(c, n * 8, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)),
          down(makeBuf(c, n * 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
        auto* hp = static_cast<uint16_t*>(up.p);
        for (size_t i = 0; i < n; ++i) {
            for (int q = 0; q < 3; ++q) hp[4 * i + q] = f2h(ap1[i][q]);
            hp[4 * i + 3] = f2h(1.f);
        }
        auto b = cmd(c);
        begin(b);
        imageBarrier(b, input.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy cp{};
        cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        cp.imageSubresource.layerCount = 1;
        cp.imageExtent = {W, H, 1};
        vkCmdCopyBufferToImage(b, up.b, input.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
        imageBarrier(b, input.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        imageBarrier(b, output.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        submit(c, b);
    }

    std::unique_ptr<TonemapEngine> engine(const lut::LutChain* chain, const look::LookPixelStageGpu* stage,
                                          bool updatable = false, uint32_t frames = 1,
                                          look::Tonemapper tm = look::Tonemapper::None,
                                          const std::vector<std::byte>* tmData = nullptr, bool lookLut = false) {
        TonemapCreateInfo ci{};
        ci.context.physicalDevice = c.pd;
        ci.context.device = c.dev;
        ci.shaderSpirv = spv.data();
        ci.shaderSpirvBytes = spv.size() * 4;
        ci.maxFramesInFlight = frames;
        ci.outputFormat = VK_FORMAT_R32G32B32A32_SFLOAT;
        ci.specializeRenderPath = true;
        ci.lutUploadQueue = c.q;
        ci.lutUploadQueueFamily = c.qf;
        ci.lutChain = chain;
        ci.updatableUserLut = updatable;
        ci.lookStage = stage;
        ci.tonemapper = tm;
        ci.tonemapperData = tmData;
        ci.lookLut = lookLut;
        return std::make_unique<TonemapEngine>(ci);
    }

    std::vector<color::Vec3> render(TonemapEngine& e, uint32_t slot = 0,
                                    const TonemapParams& params = TonemapPresets::NeutralBaseline().params,
                                    bool skipLookLut = false) {
        TonemapRecordInfo ri{};
        ri.skipLookLut = skipLookLut;
        ri.params = params;
        ri.input.view = input.v;
        ri.input.width = W;
        ri.input.height = H;
        ri.output.view = output.v;
        ri.output.width = W;
        ri.output.height = H;
        ri.output.format = VK_FORMAT_R32G32B32A32_SFLOAT;
        ri.frameSlot = slot;
        ri.cameraToWorkingColumnMajor3x3 = kIdentity;
        auto b = cmd(c);
        begin(b);
        ri.commandBuffer = b;
        e.record(ri);
        imageBarrier(b, output.i, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy cp{};
        cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        cp.imageSubresource.layerCount = 1;
        cp.imageExtent = {W, H, 1};
        vkCmdCopyImageToBuffer(b, output.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down.b, 1, &cp);
        imageBarrier(b, output.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_READ_BIT,
                     VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        submit(c, b);
        std::vector<color::Vec3> out(n);
        const auto* f = static_cast<const float*>(down.p);
        for (size_t i = 0; i < n; ++i) out[i] = {f[4 * i], f[4 * i + 1], f[4 * i + 2]};
        // TONEMAP_RENDER_HASH=1: one FNV-1a line per render, to compare the SDR output of two builds bit for bit.
        if (std::getenv("TONEMAP_RENDER_HASH") != nullptr) {
            uint64_t h = 1469598103934665603ull;
            for (size_t i = 0; i < n * 4; ++i) {
                uint32_t w;
                std::memcpy(&w, f + i, 4);
                h = (h ^ w) * 1099511628211ull;
            }
            std::printf("RENDER_HASH %016llx\n", static_cast<unsigned long long>(h));
        }
        return out;
    }
};

// Max difference in 8-bit codes; non-finite counts as a failure.
double maxCodes(const std::vector<color::Vec3>& a, const std::vector<color::Vec3>& b) {
    double m = 0;
    for (size_t i = 0; i < a.size(); ++i)
        for (int q = 0; q < 3; ++q) {
            if (!std::isfinite(a[i][q]) || !std::isfinite(b[i][q])) return 1e9;
            m = std::max(m, std::fabs(double(a[i][q]) - double(b[i][q])) * 255.0);
        }
    return m;
}

// CPU model of an engine render from the shader's LUT input `di`. Look engine (`look` given): the stage (when
// on), then the tables; the output is clamped. Ordinary engine: the tables alone, unclamped (tonemap.comp).
std::vector<color::Vec3> cpuChain(const lut::LutChain& chain, const look::LookParams* look,
                                  const std::vector<color::Vec3>& di) {
    std::vector<color::Vec3> out(di.size());
    const bool stage = look && look::needsPixelStage(*look);
    const bool clampOut = look != nullptr;
    for (size_t i = 0; i < di.size(); ++i) {
        color::Vec3 x = di[i];
        if (stage) x = look::pixelStageDi(*look, x);
        out[i] = chain.evaluateStages(x);
        if (clampOut)
            for (float& v : out[i]) v = std::clamp(v, 0.f, 1.f);
    }
    return out;
}

std::vector<color::Vec3> clamped(std::vector<color::Vec3> v) {
    for (auto& x : v)
        for (float& q : x) q = std::clamp(q, 0.f, 1.f);
    return v;
}

TonemapParams sliderParams(float contrast, float highlights, float shadows, float midtones, float sat, float vib) {
    TonemapParams p = TonemapPresets::NeutralBaseline().params;
    p.contrast = contrast;
    p.highlightBiasEV = highlights;
    p.shadowLiftEV = shadows;
    p.midtoneLiftEV = midtones;
    p.saturation = sat;
    p.vibrance = vib;
    return p;
}

lut::Lut3D identityTable(uint32_t size) {
    lut::Lut3D t;
    t.size = size;
    t.values.resize(size_t(size) * size * size);
    const float s = 1.f / float(size - 1);
    for (uint32_t b = 0; b < size; ++b)
        for (uint32_t g = 0; g < size; ++g)
            for (uint32_t r = 0; r < size; ++r) t.values[(size_t(b) * size + g) * size + r] = {r * s, g * s, b * s};
    return t;
}

look::LookParams busyEqualizerLook() {
    look::LookParams l;
    l.colorBalance.vibrance = 0.2;
    l.colorBalance.contrast = 0.15;
    l.colorBalance.saturation_global = 0.2;
    l.colorBalance.shadows_C = 0.15;
    l.colorBalance.shadows_H = 220;
    l.curves.ch[look::curves::L].n = 4;
    l.curves.ch[look::curves::L].p[0] = {-8, -8};
    l.curves.ch[look::curves::L].p[1] = {-2, -2.4};
    l.curves.ch[look::curves::L].p[2] = {1.5, 1.9};
    l.curves.ch[look::curves::L].p[3] = {6, 6};
    l.colorEqualizer.sat[look::colorequal::Blue] = 1.3f;
    l.colorEqualizer.hue[look::colorequal::Green] = -20.f;
    l.colorEqualizer.bright[look::colorequal::Orange] = 1.15f;
    l.equalizerPerPixel = true;  // the stage under test (stills); the baked form is checked beside it
    return l;
}

// A warm, contrasty screen-in / screen-out Look LUT (sRGB-encoded, 33^3), as an imported .cube would be.
lut::LutChain warmLookLut() {
    lut::LutChain c;
    c.placement = lut::LutPlacement::PostRender;
    c.inputSpace = {color::Gamut::SRgbRec709, color::TransferFunction::SRgb};
    c.outputSpace = c.inputSpace;
    c.afterAction = lut::LutAfterAction::UseDirectly;
    lut::Lut3D t = identityTable(33);
    for (auto& v : t.values) {
        const float y = 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
        const float s = y * y * (3.f - 2.f * y);  // S curve on luma
        for (int q = 0; q < 3; ++q) v[q] = std::clamp(s + 1.25f * (v[q] - y), 0.f, 1.f);
        v[0] = std::min(1.f, v[0] * 1.06f);
        v[2] *= 0.9f;
    }
    c.stages.push_back(std::move(t));
    return c;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("usage: %s tonemap_f32.spv rawr_ntrl.cube\n", argv[0]);
        return 2;
    }
    try {
        Ctx c = makeCtx();
        std::printf("GPU %s\n", c.prop.deviceName);
        Rig rig(c, readSpv(argv[1]), testColours());

        lut::LutChain ntrl;
        ntrl.placement = lut::LutPlacement::RenderTransform;
        ntrl.inputSpace = {color::Gamut::DaVinciWideGamut, color::TransferFunction::DaVinciIntermediate};
        ntrl.outputSpace = {color::Gamut::SRgbRec709, color::TransferFunction::SRgb};
        ntrl.afterAction = lut::LutAfterAction::UseDirectly;
        ntrl.stages.push_back(lut::parseCubeFile(argv[2], 65));

        // 1. The shader's own LUT input (DWG / DI) per pixel.
        lut::LutChain probe = ntrl;
        probe.stages = {identityTable(33)};
        const auto di = rig.render(*rig.engine(&probe, nullptr));
        float lo = 1e9f, hi = -1e9f;
        for (const auto& v : di)
            for (float x : v) lo = std::min(lo, x), hi = std::max(hi, x);
        std::printf("probe: DI range %.4f .. %.4f\n", lo, hi);
        check(lo >= 0.f && hi <= 1.f, "probe DI inside the table domain");

        const auto plain = rig.render(*rig.engine(&ntrl, nullptr));
        const double ntrlCpu = maxCodes(plain, cpuChain(ntrl, nullptr, di));
        std::printf("plain NTRL engine vs CPU table: %.4f codes\n", ntrlCpu);
        check(ntrlCpu < 0.05, "engine table evaluation matches the CPU");

        const TonemapParams typical = sliderParams(-10, 10, 15, 5, 10, 10);

        // 3. Look off: identity look table + flags-0 stage renders NTRL (clamped), whatever the old sliders say.
        look::LookParams off;
        off.limit.on = false;
        const auto offStage = look::packPixelStage(off);
        const auto offChain = look::bakeLookChain(off, ntrl);
        const double offErr = maxCodes(rig.render(*rig.engine(&offChain, &offStage)), clamped(plain));
        std::printf("look off vs plain NTRL: %.5f codes\n", offErr);
        check(offErr < 0.01, "look off renders RAWR NTRL");
        const double offSl = maxCodes(rig.render(*rig.engine(&offChain, &offStage), 0, typical), clamped(plain));
        std::printf("look off with old sliders set vs plain NTRL: %.5f codes\n", offSl);
        check(offSl < 0.01, "the look engine ignores the old tone sliders");

        // 3. Default look (colour limit on) and an equalizer look vs the CPU chain.
        const look::LookParams def{};
        const auto defStage = look::packPixelStage(def);
        const auto defChain = look::bakeLookChain(def, ntrl);
        const auto defGpu = rig.render(*rig.engine(&defChain, &defStage));
        const double defErr = maxCodes(defGpu, cpuChain(defChain, &def, di));
        {
            // How far darktable's colour limit (on by default) moves colours, inside sRGB vs at the Rec.2020 edge.
            std::vector<double> real, edge;
            for (size_t i = 0; i < plain.size(); ++i) {
                double d = 0;
                for (int q = 0; q < 3; ++q) d = std::max(d, std::fabs(double(defGpu[i][q]) - double(plain[i][q])) * 255.0);
                (i % 3 == 2 ? edge : real).push_back(d);
            }
            std::sort(real.begin(), real.end());
            std::sort(edge.begin(), edge.end());
            auto pct = [](const std::vector<double>& v, double p) { return v[size_t(p * double(v.size() - 1))]; };
            std::printf("default look vs CPU: %.4f codes; colour limit moves sRGB colours p50 %.2f p99 %.2f max %.2f, "
                        "Rec.2020-edge colours p50 %.2f p99 %.2f max %.2f codes\n",
                        defErr, pct(real, .5), pct(real, .99), real.back(), pct(edge, .5), pct(edge, .99), edge.back());
        }
        check(defErr < 0.05, "default look matches the CPU chain");

        const auto eq = busyEqualizerLook();
        check(look::needsPixelStage(eq), "equalizer look uses the pixel stage");
        const auto eqStage = look::packPixelStage(eq);
        {
            const auto eqChain = look::bakeLookChain(eq, ntrl, look::kLookEngineTableSize, 4);
            const double e = maxCodes(rig.render(*rig.engine(&eqChain, &eqStage)), cpuChain(eqChain, &eq, di));
            std::printf("equalizer look vs CPU: %.4f codes\n", e);
            check(e < 0.05, "equalizer look matches the CPU chain");
        }
        {  // the same look with the equalizer baked into the table (viewfinder / video): no stage, the table holds it
            auto eqBaked = eq;
            eqBaked.equalizerPerPixel = false;
            check(!look::needsPixelStage(eqBaked) && look::packPixelStage(eqBaked).flags[0] == 0, "baked equalizer has no stage");
            const auto bakedStage = look::packPixelStage(eqBaked);
            const auto bakedChain = look::bakeLookChain(eqBaked, ntrl, look::kLookEngineTableSize, 4);
            const double e = maxCodes(rig.render(*rig.engine(&bakedChain, &bakedStage)), cpuChain(bakedChain, &eqBaked, di));
            std::printf("baked equalizer look vs CPU chain: %.4f codes\n", e);
            check(e < 0.05, "baked equalizer look matches the CPU chain");
        }

        // 3d. Look engine tonemaps (tonemap/look/LookTonemap.h): the look table alone, then Sigmoid / filmic /
        //     Custom curve / Profile curve per pixel and the screen fit, against the C++ references.
        {
            const lut::LutChain noBase{};
            const auto front = look::bakeLookChain(def, noBase, look::kLookEngineTableSize, 4);
            const auto dwgToRec2020 = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::Rec2020);
            auto cpuTm = [&](const look::TonemapperSettings& st, bool p3, const lut::Lut3D* lookLut) {
                const auto comp = look::compileTonemapper(st);
                std::vector<color::Vec3> out(di.size());
                for (size_t i = 0; i < di.size(); ++i) {
                    const color::Vec3 x = front.evaluateStages(di[i]);
                    const color::Vec3 rec =
                        color::applyMatrix(dwgToRec2020, color::decodeTransfer(x, color::TransferFunction::DaVinciIntermediate));
                    color::Vec3 o = color::encodeTransfer(look::tonemapperOutput(comp, rec, p3), color::TransferFunction::SRgb);
                    for (float& v : o) v = std::clamp(v, 0.f, 1.f);
                    if (lookLut) {
                        color::Vec3 s = o;
                        if (p3) {
                            const auto toSrgb = color::linearGamutMatrix(color::Gamut::DisplayP3, color::Gamut::SRgbRec709);
                            s = color::applyMatrix(toSrgb, color::decodeTransfer(o, color::TransferFunction::SRgb));
                            for (float& v : s) v = std::clamp(v, 0.f, 1.f);
                            s = color::encodeTransfer(s, color::TransferFunction::SRgb);
                        }
                        s = lookLut->sampleTetrahedral(s);
                        if (p3) {
                            const auto toP3 = color::linearGamutMatrix(color::Gamut::SRgbRec709, color::Gamut::DisplayP3);
                            s = color::applyMatrix(toP3, color::decodeTransfer(s, color::TransferFunction::SRgb));
                            for (float& v : s) v = std::clamp(v, 0.f, 1.f);
                            s = color::encodeTransfer(s, color::TransferFunction::SRgb);
                        }
                        for (float& v : s) v = std::clamp(v, 0.f, 1.f);
                        o = s;
                    }
                    out[i] = o;
                }
                return out;
            };
            look::TonemapperSettings sig;
            sig.kind = look::Tonemapper::Sigmoid;
            look::TonemapperSettings fil;
            fil.kind = look::Tonemapper::Filmic;
            look::TonemapperSettings cur;
            cur.kind = look::Tonemapper::CustomCurve;
            {
                // a filmic-like drawn curve (darktable base curve nodes, 0..1)
                const float xs[] = {0.f, 0.02f, 0.12f, 0.35f, 0.7f, 1.f}, ys[] = {0.f, 0.045f, 0.3f, 0.66f, 0.9f, 1.f};
                cur.curve.count = 6;
                for (int i = 0; i < 6; ++i) cur.curve.nodes[i] = {xs[i], ys[i]};
            }
            look::TonemapperSettings pro;
            pro.kind = look::Tonemapper::ProfileCurve;
            struct TmCase {
                const char* name;
                const look::TonemapperSettings* st;
            };
            const TmCase cases[] = {{"Sigmoid", &sig}, {"filmic rgb", &fil}, {"Custom curve", &cur}, {"Profile curve", &pro}};
            for (const auto& k : cases) {
                const auto data = look::packTonemapper(*k.st);
                auto eng = rig.engine(&front, &defStage, false, 1, k.st->kind, &data);
                for (bool p3 : {false, true}) {
                    TonemapParams tp = TonemapPresets::NeutralBaseline().params;
                    if (p3) tp.outputSpace.gamut = color::Gamut::DisplayP3;
                    const auto gpu = rig.render(*eng, 0, tp);
                    std::vector<double> d(gpu.size());
                    const auto ref = cpuTm(*k.st, p3, nullptr);
                    for (size_t i = 0; i < d.size(); ++i)
                        for (int q = 0; q < 3; ++q) d[i] = std::max(d[i], std::fabs(double(gpu[i][q]) - ref[i][q]) * 255.0);
                    std::sort(d.begin(), d.end());
                    const double p999 = d[size_t(0.999 * double(d.size() - 1))];
                    std::printf("%-13s %-10s engine vs C++: max %.4f codes (p99.9 %.4f)\n", k.name, p3 ? "Display P3" : "sRGB",
                                d.back(), p999);
                    check(std::isfinite(d.back()) && d.back() < 0.5 && p999 < 0.05, "look tonemap matches the C++ reference");
                }
            }
            // updateTonemapper: a new Sigmoid contrast without rebuilding
            {
                const auto data = look::packTonemapper(sig);
                auto eng = rig.engine(&front, &defStage, true, 2, sig.kind, &data);
                look::TonemapperSettings sig2 = sig;
                sig2.sigmoid.contrast = 2.2f;
                sig2.sigmoid.skew = -0.3f;
                check(eng->updateTonemapper(look::packTonemapper(sig2)), "updateTonemapper accepted");
                check(maxCodes(rig.render(*eng, 1), cpuTm(sig2, false, nullptr)) < 0.5 &&
                          maxCodes(rig.render(*eng, 0), cpuTm(sig2, false, nullptr)) < 0.5,
                      "updateTonemapper: both slots show the new Sigmoid");
            }

            // 3e. Look LUT (strength folded in) last: after a look tonemap (sRGB, P3), after RAWR NTRL, after AgX.
            const auto warm = warmLookLut();
            const lut::Lut3D lookLut = look::bakeLookLut(warm, 0.7f);
            {
                const auto withLut = look::bakeLookChain(def, noBase, look::kLookEngineTableSize, 4, &lookLut);
                const auto data = look::packTonemapper(sig);
                auto eng = rig.engine(&withLut, &defStage, false, 1, sig.kind, &data, true);
                for (bool p3 : {false, true}) {
                    TonemapParams tp = TonemapPresets::NeutralBaseline().params;
                    if (p3) tp.outputSpace.gamut = color::Gamut::DisplayP3;
                    const double e = maxCodes(rig.render(*eng, 0, tp), cpuTm(sig, p3, &lookLut));
                    std::printf("Sigmoid + Look LUT %-10s vs C++: %.4f codes\n", p3 ? "Display P3" : "sRGB", e);
                    check(e < 0.5, "Look LUT after a look tonemap matches the C++ chain");
                }
                // skipLookLut: the picture before the Look LUT is exactly the engine without a Look LUT.
                {
                    const auto noLut = rig.render(*rig.engine(&front, &defStage, false, 1, sig.kind, &data));
                    const auto skipped = rig.render(*eng, 0, TonemapPresets::NeutralBaseline().params, true);
                    const auto full = rig.render(*eng);
                    check(eng->lookLutActive() && maxCodes(skipped, noLut) == 0.0, "skipLookLut renders the picture before the Look LUT");
                    check(maxCodes(full, noLut) > 0.1, "the default dispatch still applies the Look LUT");
                }
            }
            {
                const auto withLut = look::bakeLookChain(def, ntrl, look::kLookEngineTableSize, 4, &lookLut);
                const auto ntrlLook = cpuChain(defChain, &def, di);
                std::vector<color::Vec3> ref(ntrlLook.size());
                for (size_t i = 0; i < ref.size(); ++i) {
                    ref[i] = lookLut.sampleTetrahedral(ntrlLook[i]);
                    for (float& v : ref[i]) v = std::clamp(v, 0.f, 1.f);
                }
                const double e = maxCodes(rig.render(*rig.engine(&withLut, &defStage, false, 1, look::Tonemapper::None,
                                                                 nullptr, true)), ref);
                std::printf("RAWR NTRL + Look LUT vs CPU: %.4f codes\n", e);
                {
                    auto ntrlLut = rig.engine(&withLut, &defStage, false, 1, look::Tonemapper::None, nullptr, true);
                    check(maxCodes(rig.render(*ntrlLut, 0, TonemapPresets::NeutralBaseline().params, true),
                                   cpuChain(defChain, &def, di)) < 0.05,
                          "skipLookLut after RAWR NTRL renders the picture before the Look LUT");
                }
                check(e < 0.05, "Look LUT after RAWR NTRL matches the CPU chain");
                // strength 0 is the identity
                const lut::Lut3D none = look::bakeLookLut(warm, 0.f);
                const auto zero = look::bakeLookChain(def, ntrl, look::kLookEngineTableSize, 4, &none);
                const double z = maxCodes(rig.render(*rig.engine(&zero, &defStage, false, 1, look::Tonemapper::None,
                                                                 nullptr, true)), defGpu);
                std::printf("Look LUT strength 0 vs no Look LUT: %.4f codes\n", z);
                check(z < 0.01, "Look LUT at strength 0 changes nothing");
            }
        }

        // 3c. Look engine in front of AgX: the look table alone (bakeLookChain with no base stage) on DWG / DI,
        //     back to scene-linear AP1, then AgX. CPU model: the same chain, AgX's C++ reference, sRGB encode.
        {
            TonemapParams agxP = TonemapPresets::NeutralBaseline().params;
            agxP.renderTransform = RenderTransform::AgX;
            const AgxCurve agxCurve = compileAgxCurve(agxP.agx);
            const AgxMatrices agxMats = compileAgxMatrices(agxP.agx.primaries);
            const auto dwgToAp1 = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::AcesCgAp1);
            auto cpuAgx = [&](const lut::LutChain& front, const look::LookParams& lk) {
                const bool stage = look::needsPixelStage(lk);
                std::vector<color::Vec3> out(di.size());
                for (size_t i = 0; i < di.size(); ++i) {
                    color::Vec3 x = di[i];
                    if (stage) x = look::pixelStageDi(lk, x);
                    x = front.evaluateStages(x);
                    const color::Vec3 ap1 =
                        color::applyMatrix(dwgToAp1, color::decodeTransfer(x, color::TransferFunction::DaVinciIntermediate));
                    color::Vec3 lin = agxRender(ap1, agxCurve, agxMats);
                    for (float& v : lin) v = std::clamp(v, 0.f, 1.f);
                    out[i] = color::encodeTransfer(lin, color::TransferFunction::SRgb);
                }
                return out;
            };
            const lut::LutChain noBase{};
            const auto agxPlain = rig.render(*rig.engine(nullptr, nullptr), 0, agxP);
            const auto agxOffChain = look::bakeLookChain(off, noBase);
            check(agxOffChain.stages.size() == 1, "AgX front: the look table alone");
            const auto agxLookOff = rig.render(*rig.engine(&agxOffChain, &offStage), 0, agxP);
            const double agxOff = maxCodes(agxLookOff, agxPlain);
            std::vector<double> offDiff(agxPlain.size());
            for (size_t i = 0; i < offDiff.size(); ++i)
                for (int q = 0; q < 3; ++q)
                    offDiff[i] = std::max(offDiff[i], std::fabs(double(agxLookOff[i][q]) - agxPlain[i][q]) * 255.0);
            std::sort(offDiff.begin(), offDiff.end());
            const double offP999 = offDiff[size_t(0.999 * double(offDiff.size() - 1))];
            const double agxRef = maxCodes(agxPlain, cpuAgx(agxOffChain, off));
            std::printf("AgX: look off vs plain AgX max %.4f codes (p99.9 %.4f); plain AgX vs C++ reference %.4f codes\n",
                        agxOff, offP999, agxRef);
            // The DWG / DI round trip holds values to ~6e-7 relative (float DI); AgX's matrices amplify that ~150x
            // on Rec.2020-edge colours whose output channel lands near 0, where the sRGB curve is steep.
            check(offP999 < 0.1 && agxOff < 0.5, "AgX: look off renders plain AgX");
            // stage off (default look) and on (equalizer look)
            for (const look::LookParams* lk : {&def, &eq}) {
                const auto stageData = look::packPixelStage(*lk);
                const auto front = look::bakeLookChain(*lk, noBase, look::kLookEngineTableSize, 4);
                const auto gpu = rig.render(*rig.engine(&front, &stageData), 0, agxP);
                const double e = maxCodes(gpu, cpuAgx(front, *lk));
                const double moved = maxCodes(gpu, agxPlain);
                std::printf("AgX + %s look vs CPU: %.4f codes (moves AgX by up to %.1f codes)\n",
                            lk == &def ? "default" : "equalizer", e, moved);
                check(e < agxRef + 0.1, "AgX look engine matches the CPU chain");
            }
        }

        // 3f. Table-free looks (LookPixelStage.h packEngineStage): no colour balance, no curves -> the engine leaves
        //     the look table out and the colour stays in linear light (no DaVinci Intermediate round trip). CPU model:
        //     tablelessStageDwg, then the render. Also measured against the table path, whose 65^3 interpolation of
        //     the colour limit is the only difference.
        {
            const lut::LutChain noBase{};
            const auto dwgToRec2020 = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::Rec2020);
            const auto dwgToAp1 = color::linearGamutMatrix(color::Gamut::DaVinciWideGamut, color::Gamut::AcesCgAp1);
            auto stageDwg = [&](const look::LookParams& lk, size_t i) {
                return look::tablelessStageDwg(
                    lk, color::decodeTransfer(di[i], color::TransferFunction::DaVinciIntermediate));
            };
            look::TonemapperSettings sig, fil, cur, pro;
            sig.kind = look::Tonemapper::Sigmoid;
            fil.kind = look::Tonemapper::Filmic;
            cur.kind = look::Tonemapper::CustomCurve;
            {
                const float xs[] = {0.f, 0.02f, 0.12f, 0.35f, 0.7f, 1.f}, ys[] = {0.f, 0.045f, 0.3f, 0.66f, 0.9f, 1.f};
                cur.curve.count = 6;
                for (int i = 0; i < 6; ++i) cur.curve.nodes[i] = {xs[i], ys[i]};
            }
            pro.kind = look::Tonemapper::ProfileCurve;
            look::LookParams limitOnly;  // the default look: colour limit on, nothing else
            look::LookParams eqOnly;  // equalizer + colour limit, no colour balance / curves
            eqOnly.colorEqualizer = eq.colorEqualizer;
            eqOnly.equalizerPerPixel = true;
            look::LookParams limitOff;
            limitOff.limit.on = false;
            look::LookParams eqNoLimit = eqOnly;
            eqNoLimit.limit.on = false;
            const look::LookParams* looks[] = {&limitOnly, &eqOnly, &limitOff, &eqNoLimit};
            const char* names[] = {"limit only", "equalizer + limit", "limit off", "equalizer, limit off"};
            check(look::tableSkippable(limitOnly, ntrl) && look::tableSkippable(limitOnly, noBase) &&
                      look::tableSkippable(eqOnly, ntrl) && !look::tableSkippable(eq, ntrl),
                  "tableSkippable: colour balance / curves need the table");
            for (int k = 0; k < 4; ++k) {
                const look::LookParams& lk = *looks[k];
                const auto stage = look::packEngineStage(lk, ntrl);
                check((stage.flags[0] & look::kLookStageNoTable) != 0, "table-free stage carries kLookStageNoTable");
                // RAWR NTRL after the look
                {
                    const auto chain = look::bakeLookChain(lk, ntrl, look::kLookEngineTableSize, 4);
                    const auto gpu = rig.render(*rig.engine(&chain, &stage));
                    std::vector<color::Vec3> ref(di.size());
                    for (size_t i = 0; i < di.size(); ++i) {
                        ref[i] = ntrl.evaluateStages(color::encodeTransfer(stageDwg(lk, i), color::TransferFunction::DaVinciIntermediate));
                        for (float& v : ref[i]) v = std::clamp(v, 0.f, 1.f);
                    }
                    const double e = maxCodes(gpu, ref);
                    const double vsTable = maxCodes(gpu, cpuChain(chain, &lk, di));
                    std::printf("table-free NTRL, %-20s vs CPU %.4f codes; vs the table path %.3f codes\n", names[k], e, vsTable);
                    check(e < 0.05, "table-free NTRL matches the CPU reference");
                }
                // each scene-linear tonemap
                {
                    const auto front = look::bakeLookChain(lk, noBase, look::kLookEngineTableSize, 4);
                    const look::TonemapperSettings* tms[] = {&sig, &fil, &cur, &pro};
                    for (const auto* st : tms) {
                        if (k >= 2 && st != &sig) continue;  // pipeline builds dominate the run time
                        const auto data = look::packTonemapper(*st);
                        auto eng = rig.engine(&front, &stage, false, 1, st->kind, &data);
                        const auto comp = look::compileTonemapper(*st);
                        TonemapParams tp = TonemapPresets::NeutralBaseline().params;
                        const auto gpu = rig.render(*eng, 0, tp);
                        std::vector<color::Vec3> ref(di.size());
                        for (size_t i = 0; i < di.size(); ++i) {
                            const color::Vec3 rec = color::applyMatrix(dwgToRec2020, stageDwg(lk, i));
                            ref[i] = color::encodeTransfer(look::tonemapperOutput(comp, rec, false), color::TransferFunction::SRgb);
                            for (float& v : ref[i]) v = std::clamp(v, 0.f, 1.f);
                        }
                        const double e = maxCodes(gpu, ref);
                        std::printf("table-free tonemap %d, %-20s vs CPU %.4f codes\n", int(st->kind), names[k], e);
                        check(e < 0.5, "table-free scene-linear tonemap matches the CPU reference");
                    }
                }
                // AgX
                {
                    TonemapParams agxP = TonemapPresets::NeutralBaseline().params;
                    agxP.renderTransform = RenderTransform::AgX;
                    const AgxCurve agxCurve = compileAgxCurve(agxP.agx);
                    const AgxMatrices agxMats = compileAgxMatrices(agxP.agx.primaries);
                    const auto front = look::bakeLookChain(lk, noBase, look::kLookEngineTableSize, 4);
                    const auto gpu = rig.render(*rig.engine(&front, &stage), 0, agxP);
                    std::vector<color::Vec3> ref(di.size());
                    for (size_t i = 0; i < di.size(); ++i) {
                        color::Vec3 lin = agxRender(color::applyMatrix(dwgToAp1, stageDwg(lk, i)), agxCurve, agxMats);
                        for (float& v : lin) v = std::clamp(v, 0.f, 1.f);
                        ref[i] = color::encodeTransfer(lin, color::TransferFunction::SRgb);
                    }
                    const double e = maxCodes(gpu, ref);
                    std::printf("table-free AgX, %-20s vs CPU %.4f codes\n", names[k], e);
                    check(e < 0.5, "table-free AgX matches the CPU reference");
                }
            }
            // Table-free vs the table path, the same look and tonemap (the table's interpolation of colour limit is the
            // only difference), on the real-colour half of the test colours.
            {
                const auto front = look::bakeLookChain(limitOnly, noBase, look::kLookEngineTableSize, 4);
                const auto data = look::packTonemapper(sig);
                const auto tableless = look::packEngineStage(limitOnly, noBase);
                const auto viaTable = rig.render(*rig.engine(&front, &defStage, false, 1, sig.kind, &data));
                const auto freeRender = rig.render(*rig.engine(&front, &tableless, false, 1, sig.kind, &data));
                std::vector<double> d;
                for (size_t i = 0; i < freeRender.size(); ++i) {
                    if (i % 3 == 2) continue;  // Rec.2020-edge colours
                    double m = 0;
                    for (int q = 0; q < 3; ++q) m = std::max(m, std::fabs(double(freeRender[i][q]) - viaTable[i][q]) * 255.0);
                    d.push_back(m);
                }
                std::sort(d.begin(), d.end());
                std::printf("Sigmoid default look, table-free vs table path (sRGB-range colours): p99 %.3f p99.99 %.3f max %.3f codes\n",
                            d[size_t(.99 * double(d.size() - 1))], d[size_t(.9999 * double(d.size() - 1))], d.back());
                check(d.back() < 4.0, "table-free vs table path: only the table's interpolation differs");
                // colour limit off: the table is the identity, so the two paths agree to rounding
                const auto offFront = look::bakeLookChain(limitOff, noBase, look::kLookEngineTableSize, 4);
                const auto offFree = look::packEngineStage(limitOff, noBase);
                const auto offStageTable = look::packPixelStage(limitOff);
                const double e = maxCodes(rig.render(*rig.engine(&offFront, &offFree, false, 1, sig.kind, &data)),
                                          rig.render(*rig.engine(&offFront, &offStageTable, false, 1, sig.kind, &data)));
                std::printf("Sigmoid, limit off: table-free vs identity table: %.4f codes\n", e);
                check(e < 0.1, "identity table skipped: same picture to rounding");
            }
            // Updatable engine moving between table, table-free and back, on both frame slots.
            {
                const auto offChain2 = look::bakeLookChain(limitOnly, ntrl, look::kLookEngineTableSize, 4);
                const auto freeStage = look::packEngineStage(limitOnly, ntrl);
                auto liveFree = rig.engine(&offChain2, &freeStage, true, 2);
                const auto cb = busyEqualizerLook();  // colour balance on: needs the table
                const auto cbChain = look::bakeLookChain(cb, ntrl, look::kLookEngineTableSize, 4);
                const auto cbStage = look::packEngineStage(cb, ntrl);
                const auto cbCpu = cpuChain(cbChain, &cb, di);
                check((cbStage.flags[0] & look::kLookStageNoTable) == 0, "colour balance look keeps the table");
                std::vector<color::Vec3> ref(di.size());
                for (size_t i = 0; i < di.size(); ++i) {
                    ref[i] = ntrl.evaluateStages(color::encodeTransfer(stageDwg(limitOnly, i), color::TransferFunction::DaVinciIntermediate));
                    for (float& v : ref[i]) v = std::clamp(v, 0.f, 1.f);
                }
                check(maxCodes(rig.render(*liveFree, 0), ref) < 0.05 && maxCodes(rig.render(*liveFree, 1), ref) < 0.05,
                      "updatable: starts table-free on both slots");
                check(liveFree->updateUserLut(cbChain) && liveFree->updateLookStage(cbStage), "updatable: to a table look");
                check(maxCodes(rig.render(*liveFree, 1), cbCpu) < 0.05 && maxCodes(rig.render(*liveFree, 0), cbCpu) < 0.05,
                      "updatable: the table look shows on both slots");
                check(liveFree->updateUserLut(offChain2) && liveFree->updateLookStage(freeStage), "updatable: back to table-free");
                check(maxCodes(rig.render(*liveFree, 0), ref) < 0.05 && maxCodes(rig.render(*liveFree, 1), ref) < 0.05,
                      "updatable: table-free again on both slots");
            }
        }

        // 4. Updatable engine: swap looks between frames; every frame slot sees the update and picks the pipeline
        //    variant (stage or not) from its own copy.
        const auto eqChain = look::bakeLookChain(eq, ntrl, look::kLookEngineTableSize, 4);
        const auto eqCpu = cpuChain(eqChain, &eq, di);
        const auto defCpu = cpuChain(defChain, &def, di);
        auto live = rig.engine(&offChain, &offStage, true, 2);
        check(maxCodes(rig.render(*live, 0), clamped(plain)) < 0.01, "updatable: starts at look off");
        check(live->updateUserLut(eqChain) && live->updateLookStage(eqStage), "updatable: update accepted");
        check(maxCodes(rig.render(*live, 1), eqCpu) < 0.05, "updatable: slot 1 shows the equalizer look");
        check(maxCodes(rig.render(*live, 0), eqCpu) < 0.05, "updatable: slot 0 shows the equalizer look");
        check(live->updateUserLut(defChain) && live->updateLookStage(defStage), "updatable: stage off accepted");
        check(maxCodes(rig.render(*live, 0), defCpu) < 0.05 && maxCodes(rig.render(*live, 1), defCpu) < 0.05,
              "updatable: default look on both slots");
        check(live->updateUserLut(offChain) && live->updateLookStage(offStage), "updatable: update back accepted");
        check(maxCodes(rig.render(*live, 0), clamped(plain)) < 0.01 && maxCodes(rig.render(*live, 1), clamped(plain)) < 0.01,
              "updatable: back to look off on both slots");
        check(!live->updateUserLut(look::bakeLookChain(eq, ntrl, 33, 4)), "updatable: a different table size is refused");
    } catch (const std::exception& e) {
        std::printf("FAIL exception: %s\n", e.what());
        return 1;
    }
    std::printf(failures ? "LOOK_ENGINE_GPU_FAIL (%d)\n" : "LOOK_ENGINE_GPU_PASS\n", failures);
    return failures ? 1 : 0;
}
