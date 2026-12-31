// Native-RGB site chroma (MultiframeOutputAdapter::prepareRgb) must not tint a noisy neutral grey. Where the merge kept few
// frames, prepare_rgb runs the site chroma with the merged and with a re-estimated green and keeps the less coloured
// result; measured over each candidate's own green, the noisier, higher green looked less coloured, so noise chose it and
// few-frame shadows came out 2-5 % green. Input: white-balanced grey at two levels with the noise of a 4-frame merge of a
// weak sensor, effective frame count 1.5 everywhere (white noise: harsher than a real merge's). The old rule tinted grey
// 0.03 by -2.2 / -2.9 % and grey 0.08 by -0.7 %; the mean white-balanced R/G and B/G must now stay within 1.5 % (grey
// 0.03: about +1 % remains, +0.3 % of it from clipping negative noise at 0) and 0.5 % (grey 0.08) of the input's.
// Nor may it add colour blotches where the merge kept many frames: the same grey at effective frame count 10, where the
// site shift (colour from a quarter of the pixels minus colour from all of them) was pure noise and raised the 8 x 8 block
// colour noise x1.65 / x1.75; with the noise gate it must stay within 5 % of the input's (x1.01).
// Requires a Vulkan device (MoltenVK on macOS).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <stdexcept>
#include <vector>

#include "rawr/raw_multiframe_output/MultiframeOutputAdapter.h"
#include "vk_test_common.hpp"

namespace {

constexpr uint32_t kW = 512, kH = 384;
constexpr float kA = 0.0054f / 4.0f, kB = 0.000126f / 4.0f;
constexpr float kWbR = 2.0f, kWbB = 1.6666667f;
constexpr float kLevels[2] = {0.03f, 0.08f};   // white-balanced grey, top and bottom half
constexpr double kTolerance[2] = {0.015, 0.005};
constexpr double kBlotchMax = 1.05;   // allowed growth of the 8 x 8 block colour noise at neff 10

uint16_t toHalf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    const int exp = int((x >> 23) & 0xffu) - 127 + 15;
    uint32_t mant = x & 0x7fffffu;
    if (exp <= 0) return uint16_t(sign);
    if (exp >= 31) return uint16_t(sign | 0x7c00u);
    const uint32_t round = mant & 0x1fffu;
    mant >>= 13;
    uint32_t h = sign | (uint32_t(exp) << 10) | mant;
    if (round > 0x1000u || (round == 0x1000u && (mant & 1u))) ++h;
    return uint16_t(h);
}

void barrier(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

template <typename F>
void submit(const vktest::Ctx& c, F record) {
    VkCommandPool pool{};
    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.queueFamilyIndex = c.qf;
    vktest::ck(vkCreateCommandPool(c.dev, &pci, nullptr, &pool), "pool");
    VkCommandBuffer cmd{};
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    vktest::ck(vkAllocateCommandBuffers(c.dev, &cai, &cmd), "cmd");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    vktest::ck(vkBeginCommandBuffer(cmd, &bi), "begin");
    record(cmd);
    vktest::ck(vkEndCommandBuffer(cmd), "end");
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vktest::ck(vkQueueSubmit(c.q, 1, &si, VK_NULL_HANDLE), "submit");
    vktest::ck(vkQueueWaitIdle(c.q), "wait");
    vkDestroyCommandPool(c.dev, pool, nullptr);
}

// Mean white-balanced (R/G, B/G) over a half (top: grey 0.03, bottom: 0.08) and the standard deviation of the 8 x 8 block
// means of the white-balanced differences R - G, B - G (colour blotches), both from RGBA floats.
struct HalfStats { double rg, bg, blotch; };
HalfStats halfStats(const std::vector<float>& rgba, int half) {
    double s[3] = {0, 0, 0};
    std::vector<double> bu, bv;
    const uint32_t y0 = half ? kH / 2 + 8 : 8, y1 = half ? kH - 8 : kH / 2 - 8;
    for (uint32_t by = y0; by + 8 <= y1; by += 8)
        for (uint32_t bx = 8; bx + 8 <= kW - 8; bx += 8) {
            double u = 0, v = 0;
            for (uint32_t y = by; y < by + 8; ++y)
                for (uint32_t x = bx; x < bx + 8; ++x) {
                    const float* p = &rgba[(size_t(y) * kW + x) * 4];
                    for (int ch = 0; ch < 3; ++ch) s[ch] += p[ch];
                    u += p[0] * kWbR - p[1];
                    v += p[2] * kWbB - p[1];
                }
            bu.push_back(u / 64);
            bv.push_back(v / 64);
        }
    auto sd = [](const std::vector<double>& a) {
        double m = 0, q = 0;
        for (double x : a) m += x;
        m /= double(a.size());
        for (double x : a) q += (x - m) * (x - m);
        return std::sqrt(q / double(a.size()));
    };
    return {s[0] * kWbR / s[1], s[2] * kWbB / s[1], std::hypot(sd(bu), sd(bv))};
}

// A merge on an 18/13 finer grid takes the reference frame's clip state from the 3 x 3 sensor cells around, where its own
// value is nearly clipped (green here: not, so it stays out although the sensor says so).
int finerGridClip(const vktest::Ctx& c) {
    constexpr uint32_t rw = 130, rh = 104, w = 180, h = 144;
    const auto usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    vktest::Img merged = vktest::mkImg(c.pd, c.dev, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, usage);
    vktest::Img raw = vktest::mkImg(c.pd, c.dev, rw, rh, VK_FORMAT_R16_UINT, usage);
    vktest::Buf buf = vktest::mkBuf(c.pd, c.dev, VkDeviceSize(rw) * rh * 2u,
                                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void* mapped = nullptr;
    vktest::ck(vkMapMemory(c.dev, buf.m, 0, VK_WHOLE_SIZE, 0, &mapped), "map");
    auto* px = static_cast<uint16_t*>(mapped);
    const auto clipped = [](uint32_t cx, uint32_t cy) { return cx >= 20 && cx < 31 && cy >= 11 && cy < 30; };
    for (uint32_t y = 0; y < rh; ++y)   // RGGB; red and green clip
        for (uint32_t x = 0; x < rw; ++x) px[y * rw + x] = !((x & 1u) && (y & 1u)) && clipped(x / 2, y / 2) ? 1023 : 400;
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {rw, rh, 1};
    submit(c, [&](VkCommandBuffer cmd) {
        for (VkImage i : {merged.i, raw.i})
            barrier(cmd, i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkClearColorValue grey{{0.98f, 0.4f, 0.98f, 1.0f}};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, merged.i, VK_IMAGE_LAYOUT_GENERAL, &grey, 1, &all);
        vkCmdCopyBufferToImage(cmd, buf.b, raw.i, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    });
    rawr::raw_multiframe_output::MultiframeOutputAdapter adapter;
    adapter.initialize(c.pd, c.dev, c.qf,
                       [&](const VkSubmitInfo& info, VkFence fence) {
                           vktest::ck(vkQueueSubmit(c.q, 1, &info, fence), "adapter submit");
                       },
                       w, h);
    rawr::raw_multiframe_output::SensorClipParams sensor{};
    sensor.refRawView = raw.v;
    sensor.refWidth = rw;
    sensor.refHeight = rh;
    sensor.blackByPhase = {64.0f, 64.0f, 64.0f, 64.0f};
    sensor.whiteLevel = 1023.0f;
    adapter.prepareRgb(merged.v, 0, 0, {}, sensor, {});
    region.imageExtent = {w / 2, h / 2, 1};
    submit(c, [&](VkCommandBuffer cmd) {
        barrier(cmd, adapter.clipImage(), VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
        vkCmdCopyImageToBuffer(cmd, adapter.clipImage(), VK_IMAGE_LAYOUT_GENERAL, buf.b, 1, &region);
    });
    int wrong = adapter.sensorClipOrApplied() ? 0 : 1;
    for (uint32_t y = 0; y < h / 2; ++y)
        for (uint32_t x = 0; x < w / 2; ++x) {
            const auto cell = [](uint32_t v) { return uint32_t((v + 0.5) * 13.0 / 18.0); };
            bool near = false;
            for (int k = 0; k < 9; ++k) near = near || clipped(cell(x) + uint32_t(k % 3) - 1u, cell(y) + uint32_t(k / 3) - 1u);
            if (px[y * (w / 2) + x] != (near ? 1u : 0u)) ++wrong;
        }
    std::printf("finer grid clip state: %d wrong cells  %s\n", wrong, wrong ? "MISPLACED" : "ok");
    vkUnmapMemory(c.dev, buf.m);
    vktest::delBuf(c.dev, buf);
    vktest::delImg(c.dev, merged);
    vktest::delImg(c.dev, raw);
    return wrong ? 1 : 0;
}

}  // namespace

int main() {
    vktest::Ctx c = vktest::ctx();
    int failures = 0;
    try {
        // Merged RGBA (pre-WB linear); alpha (effective frame count) is set per run.
        std::vector<float> merged(size_t(kW) * kH * 4);
        std::mt19937 rng(99u);
        std::normal_distribution<float> n(0.0f, 1.0f);
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const float level = kLevels[y < kH / 2 ? 0 : 1];
                const float v[3] = {level / kWbR, level, level / kWbB};
                float* p = &merged[(size_t(y) * kW + x) * 4];
                for (int ch = 0; ch < 3; ++ch) p[ch] = v[ch] + std::sqrt(kA * v[ch] + kB) * n(rng);
            }
        const VkDeviceSize bytes = VkDeviceSize(kW) * kH * 8u;
        vktest::Img in = vktest::mkImg(c.pd, c.dev, kW, kH, VK_FORMAT_R16G16B16A16_SFLOAT,
                                       VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        vktest::Buf stage = vktest::mkBuf(c.pd, c.dev, bytes,
                                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        void* mapped = nullptr;
        vktest::ck(vkMapMemory(c.dev, stage.m, 0, bytes, 0, &mapped), "map");
        auto* h = static_cast<uint16_t*>(mapped);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {kW, kH, 1};
        // prepareRgb of the merged image with effective frame count neff; returns the input (as fp16 sees it) and the output.
        auto run = [&](float neff, std::vector<float>& input, std::vector<float>& output) {
            input.assign(merged.size(), 0.0f);
            output.assign(merged.size(), 0.0f);
            for (size_t i = 0; i < merged.size(); ++i) h[i] = toHalf((i & 3u) == 3u ? neff : merged[i]);
            for (size_t i = 0; i < merged.size(); ++i) input[i] = vktest::halfToFloat(h[i]);
            submit(c, [&](VkCommandBuffer cmd) {
                barrier(cmd, in.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                        VK_ACCESS_TRANSFER_WRITE_BIT);
                vkCmdCopyBufferToImage(cmd, stage.b, in.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                barrier(cmd, in.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_ACCESS_SHADER_READ_BIT);
            });
            rawr::raw_multiframe_output::MultiframeOutputAdapter adapter;
            adapter.initialize(c.pd, c.dev, c.qf,
                               [&](const VkSubmitInfo& info, VkFence fence) {
                                   vktest::ck(vkQueueSubmit(c.q, 1, &info, fence), "adapter submit");
                               },
                               kW, kH);
            rawr::raw_multiframe_output::SiteChromaParams site{};
            site.enabled = true;
            site.cfa = 0;
            site.whiteBalanceR = kWbR;
            site.whiteBalanceB = kWbB;
            site.noiseSlope = kA;
            site.noiseOffset = kB;
            adapter.prepareRgb(in.v, 0, 0, {}, {}, site);
            submit(c, [&](VkCommandBuffer cmd) {
                barrier(cmd, adapter.rgbImage(), VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                vkCmdCopyImageToBuffer(cmd, adapter.rgbImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stage.b, 1, &region);
                barrier(cmd, adapter.rgbImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            });
            for (size_t i = 0; i < merged.size(); ++i) output[i] = vktest::halfToFloat(h[i]);
        };
        std::vector<float> input, output;
        // 1. Few frames (neff 1.5, re-estimated green in play): no tint.
        run(1.5f, input, output);
        for (int half = 0; half < 2; ++half) {
            const HalfStats a = halfStats(input, half), b = halfStats(output, half);
            const bool ok = std::abs(b.rg / a.rg - 1.0) < kTolerance[half] && std::abs(b.bg / a.bg - 1.0) < kTolerance[half];
            std::printf("neff 1.5 grey %.2f: R/G %.4f -> %.4f  B/G %.4f -> %.4f  %s\n", kLevels[half], a.rg, b.rg, a.bg, b.bg,
                        ok ? "ok" : "TINTED");
            if (!ok) ++failures;
        }
        // 2. Many frames (neff 10: merged green only): the colour blotches (8 x 8 block colour noise) must not grow. Without
        // the noise gate the site shift (site mean - all-pixel mean, a quarter of the pixels) added its own noise.
        run(10.0f, input, output);
        for (int half = 0; half < 2; ++half) {
            const HalfStats a = halfStats(input, half), b = halfStats(output, half);
            const bool ok = b.blotch < kBlotchMax * a.blotch;
            std::printf("neff 10 grey %.2f: 8x8 colour noise %.5f -> %.5f (x%.3f)  %s\n", kLevels[half], a.blotch, b.blotch,
                        b.blotch / a.blotch, ok ? "ok" : "BLOTCHIER");
            if (!ok) ++failures;
        }
        failures += finerGridClip(c);
        vkUnmapMemory(c.dev, stage.m);
        vktest::delBuf(c.dev, stage);
        vktest::delImg(c.dev, in);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL %s\n", e.what());
        vktest::delCtx(c);
        return 1;
    }
    vktest::delCtx(c);
    std::printf(failures ? "FAIL\n" : "PASS\n");
    return failures ? 1 : 0;
}
