// CPU-vs-GPU parity check for the full-resolution UltraHDR gain map fit.
//
// Runs rawrcam::encoding::jpeg::fitAndRemapMap (+ restoreHighlightColor for
// capture-colour two-plane maps) and GainMapFitStage::record on identical
// synthetic RGBA8 inputs, then compares the fitted ceiling, encoded range and
// every remapped map byte. Uses the same optimized SPIR-V module the app
// embeds. Exits non-zero on a mismatch.
//
// usage: gainmap_fit_parity
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "color/UltraHdrParams.h"
#include "develop/render/GainMapFitStage.h"
#include "encoding/jpeg/UltraHdrMapFit.h"
#include "vk_test_common.hpp"

using namespace vktest;
using rawrcam::color::UltraHdrParams;
using rawrcam::develop::rendered::GainMapFitStage;
using rawrcam::encoding::jpeg::fitAndRemapMap;
using rawrcam::encoding::jpeg::restoreHighlightColor;

namespace {
struct Rng {
    uint64_t state;
    explicit Rng(uint64_t seed) : state(seed ? seed : 1) {}
    uint32_t next() {
        uint64_t x = state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state = x;
        return static_cast<uint32_t>(x >> 16);
    }
    float unit() { return static_cast<float>(next() & 0xFFFFFFu) / 16777216.0f; }
};

struct Case {
    std::string name;
    uint32_t width = 0;
    uint32_t height = 0;
    bool captureColor = false;
    UltraHdrParams params{};
    std::vector<unsigned char> map;    // W*H RGBA8 (wide-range source map)
    std::vector<unsigned char> chroma; // W*H RGBA8 (packed chromaticity), captureColor only
    std::vector<unsigned char> base;   // W*H RGBA8 sRGB base
};

unsigned char clampByte(float v) {
    return static_cast<unsigned char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

Case makeCase(const std::string& name, uint32_t w, uint32_t h, bool captureColor, uint64_t seed) {
    Case c;
    c.name = name;
    c.width = w;
    c.height = h;
    c.captureColor = captureColor;
    c.params = UltraHdrParams{};
    c.params.enabled = true;
    c.params.gamma = 1.0f;
    c.params.gainMapMinLog2 = 0.0f;
    c.params.gainMapMaxLog2 = 4.7090998f;
    c.params.offsetSdr = 0.015625f;
    c.params.offsetHdr = 0.015625f;
    c.params.fullResMap = true;

    const size_t n = size_t(w) * h;
    c.map.resize(n * 4);
    c.base.resize(n * 4);
    if (captureColor) c.chroma.resize(n * 4);
    Rng rng(seed);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = (size_t(y) * w + x) * 4;
            // Base: gradient plus bright neutral and coloured highlights so the
            // colour-restore path runs on a meaningful share of texels.
            float br = 0.04f + 0.55f * float(x) / float(w);
            float bg = 0.05f + 0.50f * float(y) / float(h);
            float bb = 0.07f + 0.35f * float(x + y) / float(w + h);
            const bool hot = ((x / 61u) + (y / 47u)) % 3u == 0u;
            if (hot) {
                br = 0.96f;
                bg = 0.93f;
                bb = 0.88f;
            }
            const bool lamp = x > w / 3u && x < w / 3u + w / 5u && y > h / 4u && y < h / 4u + h / 5u;
            if (lamp) {
                br = 0.99f;
                bg = 0.78f;
                bb = 0.35f;
            }
            const float noise = (rng.unit() - 0.5f) * 0.03f;
            c.base[i + 0] = clampByte(br + noise);
            c.base[i + 1] = clampByte(bg + noise * 0.7f);
            c.base[i + 2] = clampByte(bb - noise * 0.5f);
            c.base[i + 3] = 255;

            // Wide-range map: smooth + noisy distribution over the full code
            // range with a dense top end (drives the p99.9 ceiling).
            const float u = float(x) / float(w);
            const float v = float(y) / float(h);
            float code = 0.10f + 0.70f * (0.6f * u + 0.4f * v) + 0.15f * rng.unit();
            if (hot) code = 0.72f + 0.25f * rng.unit();
            if (lamp) code = 0.85f + 0.15f * rng.unit();
            if ((x + y * 3u) % 997u == 0u) code = 1.0f;
            if ((x * 5u + y) % 1999u == 0u) code = 0.0f;
            const unsigned char m = clampByte(code);
            c.map[i + 0] = m;
            c.map[i + 1] = m;
            c.map[i + 2] = m;
            c.map[i + 3] = 255;
            if (captureColor) {
                // Packed chromaticity plane: r = c[0] | c[1]<<8, g = c[2] | c[3]<<8.
                unsigned r = rng.next() % 65536u;
                unsigned g = rng.next() % 65536u;
                if (r == 65535u && g == 65535u) g = 65534u;
                c.chroma[i + 0] = static_cast<unsigned char>(r & 0xFFu);
                c.chroma[i + 1] = static_cast<unsigned char>(r >> 8);
                c.chroma[i + 2] = static_cast<unsigned char>(g & 0xFFu);
                c.chroma[i + 3] = static_cast<unsigned char>(g >> 8);
            }
        }
    }
    return c;
}

void barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout, VkAccessFlags src,
             VkAccessFlags dst, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

struct Runner {
    Ctx c;
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};

    Runner() {
        c = ctx();
        std::printf("device=%s api=%u.%u\n", c.prop.deviceName, VK_VERSION_MAJOR(c.prop.apiVersion),
                    VK_VERSION_MINOR(c.prop.apiVersion));
        VkCommandPoolCreateInfo pi{};
        pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = c.qf;
        ck(vkCreateCommandPool(c.dev, &pi, nullptr, &pool), "cmd pool");
        VkCommandBufferAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ai.commandPool = pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        ck(vkAllocateCommandBuffers(c.dev, &ai, &cmd), "cmd buffer");
        VkFenceCreateInfo fi{};
        fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        ck(vkCreateFence(c.dev, &fi, nullptr, &fence), "fence");
    }
    ~Runner() {
        if (c.dev) vkDeviceWaitIdle(c.dev);
        if (fence) vkDestroyFence(c.dev, fence, nullptr);
        if (pool) vkDestroyCommandPool(c.dev, pool, nullptr);
        delCtx(c);
    }

    void run(const std::function<void(VkCommandBuffer)>& record) {
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        ck(vkResetCommandBuffer(cmd, 0), "reset cmd");
        ck(vkBeginCommandBuffer(cmd, &bi), "begin cmd");
        record(cmd);
        ck(vkEndCommandBuffer(cmd), "end cmd");
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        ck(vkQueueSubmit(c.q, 1, &si, fence), "submit");
        ck(vkWaitForFences(c.dev, 1, &fence, VK_TRUE, 60ull * 1000000000ull), "wait fence");
        ck(vkResetFences(c.dev, 1, &fence), "reset fence");
    }

    Img uploadImage(uint32_t w, uint32_t h, const std::vector<unsigned char>& data) {
        Img img = mkImg(c.pd, c.dev, w, h, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        Buf staging = mkBuf(c.pd, c.dev, data.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        void* mapped = nullptr;
        ck(vkMapMemory(c.dev, staging.m, 0, data.size(), 0, &mapped), "map staging");
        std::memcpy(mapped, data.data(), data.size());
        vkUnmapMemory(c.dev, staging.m);
        run([&](VkCommandBuffer cmd) {
            barrier(cmd, img.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {w, h, 1};
            vkCmdCopyBufferToImage(cmd, staging.b, img.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            barrier(cmd, img.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        });
        delBuf(c.dev, staging);
        return img;
    }

    std::vector<unsigned char> readback(VkImage image, uint32_t w, uint32_t h) {
        const size_t bytes = size_t(w) * h * 4;
        Buf dst = mkBuf(c.pd, c.dev, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        run([&](VkCommandBuffer cmd) {
            barrier(cmd, image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {w, h, 1};
            vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.b, 1, &region);
        });
        void* mapped = nullptr;
        ck(vkMapMemory(c.dev, dst.m, 0, bytes, 0, &mapped), "map readback");
        std::vector<unsigned char> out(bytes);
        std::memcpy(out.data(), mapped, bytes);
        vkUnmapMemory(c.dev, dst.m);
        delBuf(c.dev, dst);
        return out;
    }
};

bool compareCase(Runner& r, const Case& tc) {
    const uint32_t w = tc.width, h = tc.height;
    const size_t n = size_t(w) * h;
    std::vector<unsigned char> cpuMap;
    float cpuMax = tc.params.gainMapMaxLog2;
    const bool cpuOk = fitAndRemapMap(tc.map.data(), w, h, tc.params, cpuMap, cpuMax, tc.base.data(), w, h);
    if (!cpuOk || cpuMap.size() != n * 4) {
        std::printf("[%s] CPU fitAndRemapMap returned %d (size %zu)\n", tc.name.c_str(), cpuOk ? 1 : 0,
                    cpuMap.size());
        return false;
    }
    float cpuMin = tc.params.gainMapMinLog2;
    float cpuRangeMax = cpuMax;
    bool cpuRestored = false;
    if (tc.captureColor) {
        cpuRestored = restoreHighlightColor(cpuMap, tc.chroma.data(), w, h, tc.base.data(), w, h, tc.params, cpuMax,
                                            cpuMin, cpuRangeMax);
        if (!cpuRestored) {
            cpuMin = tc.params.gainMapMinLog2;
            cpuRangeMax = cpuMax;
        }
    }

    // Upload: map image holds one plane, or two planes (wide map + packed
    // chromaticity) for capture-colour maps.
    std::vector<unsigned char> mapUpload = tc.map;
    if (tc.captureColor) mapUpload.insert(mapUpload.end(), tc.chroma.begin(), tc.chroma.end());
    const uint32_t mapHeight = tc.captureColor ? h * 2u : h;
    Img mapImg = r.uploadImage(w, mapHeight, mapUpload);
    Img baseImg = r.uploadImage(w, h, tc.base);
    GainMapFitStage stage(r.c.pd, r.c.dev);
    r.run([&](VkCommandBuffer cmd) {
        stage.record(cmd, mapImg.v, baseImg.v, w, h, tc.captureColor, tc.params);
    });
    const auto gpuFit = stage.result(tc.captureColor);
    const auto gpuMap = r.readback(mapImg.i, w, h);
    delImg(r.c.dev, mapImg);
    delImg(r.c.dev, baseImg);

    size_t maxDiff = 0, countGt0 = 0, countGt1 = 0, countGt2 = 0;
    int worstIndex = -1;
    for (size_t i = 0; i < n; ++i) {
        for (int k = 0; k < 4; ++k) {
            const size_t idx = i * 4 + k;
            const int d = std::abs(int(gpuMap[idx]) - int(cpuMap[idx]));
            if (d > 0) {
                ++countGt0;
                if (d > 1) ++countGt1;
                if (d > 2) ++countGt2;
                if (size_t(d) > maxDiff) {
                    maxDiff = size_t(d);
                    worstIndex = static_cast<int>(idx);
                }
            }
        }
    }
    const float ceilingDiff = std::fabs(gpuFit.ceiling - cpuMax);
    bool ok = ceilingDiff <= 1e-4f && maxDiff <= 2 && (n < 4096 || double(countGt2) / double(n * 4) < 1e-5);
    std::printf("[%s] %ux%u captureColor=%d cpu(cpuFitMax=%.2f restored=%d range=%.2f..%.2f) "
                "gpu(ceiling=%.2f encoded=%.2f..%.2f) ceilingDiff=%.4f "
                "mapBytes diff(max=%zu >0=%zu >1=%zu >2=%zu worstIdx=%d)\n",
                tc.name.c_str(), w, h, tc.captureColor ? 1 : 0, cpuMax, cpuRestored ? 1 : 0, cpuMin, cpuRangeMax,
                gpuFit.ceiling, gpuFit.encodedMin, gpuFit.encodedMax, ceilingDiff, maxDiff, countGt0, countGt1,
                countGt2, worstIndex);
    if (worstIndex >= 0) {
        const size_t i = static_cast<size_t>(worstIndex) / 4;
        std::printf("  worst texel (%u,%u): cpu=(%u,%u,%u,%u) gpu=(%u,%u,%u,%u) cpuRange=%.2f..%.2f gpuRange=%.2f..%.2f\n",
                    uint32_t(i % w), uint32_t(i / w), cpuMap[i * 4 + 0], cpuMap[i * 4 + 1], cpuMap[i * 4 + 2],
                    cpuMap[i * 4 + 3], gpuMap[i * 4 + 0], gpuMap[i * 4 + 1], gpuMap[i * 4 + 2], gpuMap[i * 4 + 3],
                    cpuMin, cpuRangeMax, gpuFit.encodedMin, gpuFit.encodedMax);
    }
    if (tc.captureColor) {
        const float minDiff = std::fabs(gpuFit.encodedMin - cpuMin);
        const float maxDiffRange = std::fabs(gpuFit.encodedMax - cpuRangeMax);
        std::printf("  encoded range diff min=%.4f max=%.4f\n", minDiff, maxDiffRange);
        ok = ok && minDiff <= 0.01f && maxDiffRange <= 0.01f;
    }
    return ok;
}
}  // namespace

int main() try {
    Runner r;
    const std::vector<Case> cases = {
        makeCase("brightness_1024x768", 1024, 768, false, 0x1234u),
        makeCase("capturecolor_512x384", 512, 384, true, 0xCAFEu),
        makeCase("brightness_4000x3000", 4000, 3000, false, 0xBEEFu),
        makeCase("capturecolor_2048x1536", 2048, 1536, true, 0xF00Du),
        makeCase("capturecolor_8192x6144_50mp", 8192, 6144, true, 0x50F0u),
    };
    bool allOk = true;
    for (const auto& tc : cases) allOk = compareCase(r, tc) && allOk;
    std::printf(allOk ? "PARITY PASS\n" : "PARITY FAIL\n");
    return allOk ? 0 : 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "gainmap_fit_parity: %s\n", error.what());
    return 1;
}
