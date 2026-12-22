// Host Vulkan validation for the local Laplacian Dynamic Range stage.
//
// No arguments: built-in checks (identity at a neutral curve, compression of a
// textured step, invalid plans rejected).
// With an image: compares the GPU gain with a reference implementation's
// output: PREFIX.gain.f32 (W x H float32 gain) and PREFIX.plan.json (lo, delta,
// K, beta, bright, dark, detail, range):
//   local_laplacian_vulkan_test --in img.f16 W H --ref PREFIX [--luma 2020|ap1]
//     [--auto 1 --target 8 --shadows 0 --highlights 0 --detail 0 --sigma 1.3219]
//     [--base 0|1|2] [--fp32] [--eps 0.01] [--dump out.f32]
//     [--dehaze STRENGTH DISTANCE --dref PREFIX]   (dehaze reference: PREFIX.t.f32 transmission, W x H;
//                                                  PREFIX.rgb.f32 dehazed RGB, W x H x 3; PREFIX.dhz.json
//                                                  with A, distanceMax, tmin, w1, w2; with --ref the gain
//                                                  reference must include the same dehaze)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "local_tone/Dehaze.h"
#include "local_tone/LocalLaplacian.h"
#include "vk_test_common.hpp"

namespace {
using namespace rawr::local_tone;

// Always on (the test builds as Release).
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

std::uint16_t toHalf(float f) {
    std::uint32_t x;
    std::memcpy(&x, &f, 4);
    const std::uint32_t sign = (x >> 16) & 0x8000u;
    int e = int((x >> 23) & 0xffu) - 127 + 15;
    std::uint32_t m = x & 0x7fffffu;
    if (e <= 0) return std::uint16_t(sign);
    if (e >= 31) return std::uint16_t(sign | 0x7c00u);
    return std::uint16_t(sign | ((std::uint32_t(e) << 10) + ((m + 0x1000u) >> 13)));  // carry may bump the exponent
}

struct Gpu {
    vktest::Ctx c;
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    Gpu() : c(vktest::ctx()) {
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = c.qf;
        vktest::ck(vkCreateCommandPool(c.dev, &pi, nullptr, &pool), "pool");
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool;
        ai.commandBufferCount = 1;
        vktest::ck(vkAllocateCommandBuffers(c.dev, &ai, &cmd), "cmd");
    }
    ~Gpu() {
        vkDestroyCommandPool(c.dev, pool, nullptr);
        vktest::delCtx(c);
    }
    VkCommandBuffer begin() {
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cmd, &bi);
        return cmd;
    }
    void submit() {
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vktest::ck(vkQueueSubmit(c.q, 1, &si, VK_NULL_HANDLE), "submit");
        vktest::ck(vkQueueWaitIdle(c.q), "wait");
    }
};

struct Result {
    LlfStats stats;
    LlfPlan plan;
    std::vector<float> gain;
};

// staging -> images (GENERAL, compute read/write visible); `fromCompute`: the images were used before.
void upload(VkCommandBuffer cmd, VkBuffer staging, std::initializer_list<VkImage> images, int w, int h,
            bool fromCompute) {
    for (VkImage image : images) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = fromCompute ? VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT : 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = fromCompute ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd,
                             fromCompute ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT
                                         : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {std::uint32_t(w), std::uint32_t(h), 1};
        vkCmdCopyBufferToImage(cmd, staging, image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
    }
}
// image -> buffer, after a recordApply (its closing barrier covers transfer reads).
void download(VkCommandBuffer cmd, VkImage image, VkBuffer buffer, int w, int h) {
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {std::uint32_t(w), std::uint32_t(h), 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
}
std::size_t differing(vktest::Ctx& c, const vktest::Buf& a, const vktest::Buf& b, VkDeviceSize bytes) {
    void* pa = nullptr;
    void* pb = nullptr;
    vktest::ck(vkMapMemory(c.dev, a.m, 0, bytes, 0, &pa), "map a");
    vktest::ck(vkMapMemory(c.dev, b.m, 0, bytes, 0, &pb), "map b");
    std::size_t n = 0;
    for (VkDeviceSize i = 0; i < bytes / 2; ++i)
        n += static_cast<const std::uint16_t*>(pa)[i] != static_cast<const std::uint16_t*>(pb)[i];
    vkUnmapMemory(c.dev, a.m);
    vkUnmapMemory(c.dev, b.m);
    return n;
}

// Upload RGBA16F, analyse, plan (or the given plan), apply; returns the gain. Also checks that a second
// target (a copy of the input) ends up identical to the first, and that the viewfinder order (dehaze estimate,
// analyse and apply with a known plan in one command buffer) gives the same gain.
Result run(Gpu& g, const std::vector<std::uint16_t>& halfs, int w, int h, const LlfParams& params,
           const LlfConfig& config, std::array<float, 3> luma, const LlfPlan* forced = nullptr,
           const DehazeParams& dehaze = {}) {
    auto& c = g.c;
    const VkDeviceSize bytes = halfs.size() * 2, gainBytes = VkDeviceSize(w) * h * 4;
    const auto hostBuf = [&](VkDeviceSize size, VkBufferUsageFlags usage) {
        return vktest::mkBuf(c.pd, c.dev, size, usage,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    };
    auto staging = hostBuf(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    auto out1 = hostBuf(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT), out2 = hostBuf(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    auto gainBuf = hostBuf(gainBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    auto gainBuf2 = hostBuf(gainBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    void* mapped = nullptr;
    vktest::ck(vkMapMemory(c.dev, staging.m, 0, bytes, 0, &mapped), "map");
    std::memcpy(mapped, halfs.data(), bytes);
    const auto mkImage = [&] {
        return vktest::mkImg(c.pd, c.dev, std::uint32_t(w), std::uint32_t(h), VK_FORMAT_R16G16B16A16_SFLOAT,
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    };
    auto image = mkImage(), image2 = mkImage();
    Result out;
    std::size_t secondDiff = 0;
    {
        LocalLaplacianProcessor proc({c.pd, c.dev, c.qf}, config, 1);
        DehazeProcessor dhz({c.pd, c.dev, c.qf}, 1);
        DehazeView view{};
        VkCommandBuffer cmd = g.begin();
        upload(cmd, staging.b, {image.i, image2.i}, w, h, false);
        LlfAnalyseInfo ai{};
        ai.commandBuffer = cmd;
        ai.width = std::uint32_t(w);
        ai.height = std::uint32_t(h);
        ai.image = {image.i, image.v};
        ai.luma = luma;
        if (dehazeActive(dehaze)) {
            if (!dhz.recordEstimate(cmd, std::uint32_t(w), std::uint32_t(h), {image.i, image.v}, dehaze))
                throw std::runtime_error("dehaze estimate");
            view = dhz.view();
            ai.dehaze = &view;
        }
        if (!proc.recordAnalyse(ai)) throw std::runtime_error("recordAnalyse");
        g.submit();
        out.stats = proc.readStats();
        out.plan = forced ? *forced : llfPlan(out.stats, params);
        cmd = g.begin();
        LlfApplyInfo pi{};
        pi.commandBuffer = cmd;
        pi.width = std::uint32_t(w);
        pi.height = std::uint32_t(h);
        pi.target = {image.i, image.v};
        pi.secondTarget = {image2.i, image2.v};
        pi.plan = out.plan;
        pi.debugGain = gainBuf.b;
        if (dehazeActive(dehaze)) pi.dehaze = &view;
        LlfApplyInfo bad = pi;
        bad.plan.anchors = 1;
        CHECK(!proc.recordApply(bad));
        bad = pi;
        bad.width += 1;  // not what was analysed
        CHECK(!proc.recordApply(bad));
        bad = pi;
        bad.secondTarget = bad.target;  // must be a distinct image
        CHECK(!proc.recordApply(bad));
        if (!proc.recordApply(pi)) throw std::runtime_error("recordApply");
        download(cmd, image.i, out1.b, w, h);
        download(cmd, image2.i, out2.b, w, h);
        g.submit();
        secondDiff = differing(c, out1, out2, bytes);

        // Viewfinder order: one command buffer, the plan known beforehand.
        cmd = g.begin();
        upload(cmd, staging.b, {image.i, image2.i}, w, h, true);
        ai.commandBuffer = cmd;
        if (dehazeActive(dehaze)) {
            if (!dhz.recordEstimate(cmd, std::uint32_t(w), std::uint32_t(h), {image.i, image.v}, dehaze))
                throw std::runtime_error("dehaze estimate");
            view = dhz.view();
        }
        if (!proc.recordAnalyse(ai)) throw std::runtime_error("recordAnalyse (one buffer)");
        pi.commandBuffer = cmd;
        pi.debugGain = gainBuf2.b;
        if (!proc.recordApply(pi)) throw std::runtime_error("recordApply (one buffer)");
        g.submit();
    }
    void* gm = nullptr;
    vktest::ck(vkMapMemory(c.dev, gainBuf.m, 0, gainBytes, 0, &gm), "map gain");
    out.gain.assign(static_cast<float*>(gm), static_cast<float*>(gm) + std::size_t(w) * h);
    vkUnmapMemory(c.dev, gainBuf.m);
    vktest::ck(vkMapMemory(c.dev, gainBuf2.m, 0, gainBytes, 0, &gm), "map gain 2");
    std::size_t oneBufferDiff = 0;
    for (std::size_t i = 0; i < out.gain.size(); ++i) oneBufferDiff += static_cast<float*>(gm)[i] != out.gain[i];
    vkUnmapMemory(c.dev, gainBuf2.m);
    std::printf("second target: %zu values differ; one command buffer: %zu gains differ\n", secondDiff, oneBufferDiff);
    CHECK(secondDiff == 0);
    CHECK(oneBufferDiff == 0);
    vktest::delImg(c.dev, image);
    vktest::delImg(c.dev, image2);
    vktest::delBuf(c.dev, staging);
    vktest::delBuf(c.dev, out1);
    vktest::delBuf(c.dev, out2);
    vktest::delBuf(c.dev, gainBuf);
    vktest::delBuf(c.dev, gainBuf2);
    return out;
}

struct Diff {
    double maxEv = 0, meanEv = 0, p99 = 0, p999 = 0;
    std::size_t at = 0;
};
Diff compare(const std::vector<float>& a, const std::vector<float>& b) {
    Diff d;
    std::vector<float> e(a.size());
    double sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        e[i] = float(std::abs(std::log2(double(a[i])) - std::log2(double(b[i]))));
        if (!(e[i] <= d.maxEv)) {  // NaN counts as worst
            d.maxEv = std::isfinite(e[i]) ? e[i] : 1e9;
            d.at = i;
        }
        sum += std::isfinite(e[i]) ? e[i] : 1e9;
    }
    d.meanEv = sum / double(a.size());
    std::sort(e.begin(), e.end());
    d.p99 = e[std::size_t(0.99 * double(e.size() - 1))];
    d.p999 = e[std::size_t(0.999 * double(e.size() - 1))];
    return d;
}

std::vector<std::uint16_t> toHalfs(const std::vector<float>& rgba) {
    std::vector<std::uint16_t> out(rgba.size());
    for (std::size_t k = 0; k < rgba.size(); ++k) out[k] = toHalf(rgba[k]);
    return out;
}

double jsonNumber(const std::string& s, const char* key) {
    const std::string k = std::string("\"") + key + "\":";
    const auto p = s.find(k);
    if (p == std::string::npos) throw std::runtime_error(std::string("plan json: no ") + key);
    return std::strtod(s.c_str() + p + k.size(), nullptr);
}

struct DehazeResult {
    DehazeStats stats;
    std::vector<float> t, rgb;  // transmission; dehazed RGB (3 ch, fp16-rounded by the image)
};
DehazeResult runDehaze(Gpu& g, const std::vector<std::uint16_t>& halfs, int w, int h, const DehazeParams& params) {
    auto& c = g.c;
    const VkDeviceSize bytes = halfs.size() * 2, tBytes = VkDeviceSize(w) * h * 4;
    auto staging = vktest::mkBuf(c.pd, c.dev, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto tBuf = vktest::mkBuf(c.pd, c.dev, tBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void* mapped = nullptr;
    vktest::ck(vkMapMemory(c.dev, staging.m, 0, bytes, 0, &mapped), "map");
    std::memcpy(mapped, halfs.data(), bytes);
    auto image = vktest::mkImg(c.pd, c.dev, std::uint32_t(w), std::uint32_t(h), VK_FORMAT_R16G16B16A16_SFLOAT,
                               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    auto image2 = vktest::mkImg(c.pd, c.dev, std::uint32_t(w), std::uint32_t(h), VK_FORMAT_R16G16B16A16_SFLOAT,
                                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    auto second = vktest::mkBuf(c.pd, c.dev, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    DehazeResult out;
    {
        DehazeProcessor dhz({c.pd, c.dev, c.qf}, 1);
        upload(g.begin(), staging.b, {image2.i}, w, h, false);
        g.submit();
        VkCommandBuffer cmd = g.begin();
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image.i;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {std::uint32_t(w), std::uint32_t(h), 1};
        vkCmdCopyBufferToImage(cmd, staging.b, image.i, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
        DehazeParams off = params;
        off.strength = 0.0f;
        CHECK(!dhz.recordEstimate(cmd, std::uint32_t(w), std::uint32_t(h), {image.i, image.v}, off));  // no work
        CHECK(!dhz.recordApply(cmd, {image.i, image.v}));  // nothing estimated yet
        if (!dhz.recordEstimate(cmd, std::uint32_t(w), std::uint32_t(h), {image.i, image.v}, params))
            throw std::runtime_error("dehaze estimate");
        CHECK(!dhz.recordApply(cmd, {image.i, image.v}, 0, VK_NULL_HANDLE, {image.i, image.v}));  // distinct only
        if (!dhz.recordApply(cmd, {image.i, image.v}, 0, tBuf.b, {image2.i, image2.v}))
            throw std::runtime_error("dehaze apply");
        vkCmdCopyImageToBuffer(cmd, image.i, VK_IMAGE_LAYOUT_GENERAL, staging.b, 1, &copy);
        vkCmdCopyImageToBuffer(cmd, image2.i, VK_IMAGE_LAYOUT_GENERAL, second.b, 1, &copy);
        g.submit();
        out.stats = dhz.readStats();
    }
    std::size_t secondDiff = 0;
    {
        void* p2 = nullptr;
        vktest::ck(vkMapMemory(c.dev, second.m, 0, bytes, 0, &p2), "map second");
        for (VkDeviceSize i = 0; i < bytes / 2; ++i)
            secondDiff += static_cast<const std::uint16_t*>(mapped)[i] != static_cast<const std::uint16_t*>(p2)[i];
        vkUnmapMemory(c.dev, second.m);
    }
    std::printf("dehaze second target: %zu values differ\n", secondDiff);
    CHECK(secondDiff == 0);
    vktest::delImg(c.dev, image2);
    vktest::delBuf(c.dev, second);
    const auto* hv = static_cast<const std::uint16_t*>(mapped);
    out.rgb.resize(std::size_t(w) * h * 3);
    for (std::size_t i = 0; i < std::size_t(w) * h; ++i)
        for (int ch = 0; ch < 3; ++ch) out.rgb[i * 3 + ch] = vktest::halfToFloat(hv[i * 4 + ch]);
    void* tm = nullptr;
    vktest::ck(vkMapMemory(c.dev, tBuf.m, 0, tBytes, 0, &tm), "map t");
    out.t.assign(static_cast<float*>(tm), static_cast<float*>(tm) + std::size_t(w) * h);
    vkUnmapMemory(c.dev, tBuf.m);
    vktest::delImg(c.dev, image);
    vktest::delBuf(c.dev, staging);
    vktest::delBuf(c.dev, tBuf);
    return out;
}

int builtIn(Gpu& g) {
    // Dark textured half (-6 stops), bright half (+3).
    const int w = 300, h = 200;
    std::vector<float> rgba(std::size_t(w) * h * 4);
    std::uint32_t seed = 1;
    const auto rnd = [&] { return float((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0f; };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float u = (x < 150 ? -6.0f : 3.0f) + 0.5f * std::sin(x * 0.7f) * std::cos(y * 0.5f) + 0.2f * rnd();
            float* px = &rgba[(std::size_t(y) * w + x) * 4];
            px[0] = px[1] = px[2] = std::exp2(u);
            px[3] = 1.0f;
        }
    const auto halfs = toHalfs(rgba);
    for (bool half : {true, false}) {
        LlfConfig cfg{};
        cfg.halfPyramid = half;
        LlfParams neutral{};
        neutral.autoRange = false;
        const auto id = run(g, halfs, w, h, neutral, cfg, kRec2020Luma);
        double worst = 0;
        for (float v : id.gain) worst = std::max(worst, std::abs(std::log2(double(v))));
        std::printf("identity (%s pyramid): K %u, max |log2 gain| %.2e\n", half ? "fp16" : "fp32", id.plan.anchors, worst);
        CHECK(worst < (half ? 5e-3 : 1e-4));
    }
    LlfParams p{};
    p.target = 4.0f;
    const auto r = run(g, halfs, w, h, p, {}, kRec2020Luma);
    const auto mean = [&](int x0, int x1, bool out) {
        double s = 0;
        int n = 0;
        for (int y = 50; y < 150; ++y)
            for (int x = x0; x < x1; ++x, ++n) {
                const std::size_t i = std::size_t(y) * w + x;
                s += std::log2(vktest::halfToFloat(halfs[i * 4 + 1])) + (out ? std::log2(r.gain[i]) : 0.0);
            }
        return s / n;
    };
    const double in = mean(200, 290, false) - mean(10, 100, false), out = mean(200, 290, true) - mean(10, 100, true);
    std::printf("step %.2f -> %.2f stops (range %.2f, beta %.2f)\n", in, out, r.stats.baseRange, r.plan.beta);
    CHECK(out < in - 2.0);
    std::puts("local_laplacian_vulkan_test OK");
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    std::string in, ref, dump, dref;
    DehazeParams dehaze{};
    int w = 0, h = 0;
    LlfParams params{};
    LlfConfig config{};
    auto luma = kRec2020Luma;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--in") {
            in = next();
            w = std::atoi(next().c_str());
            h = std::atoi(next().c_str());
        } else if (a == "--ref") ref = next();
        else if (a == "--dump") dump = next();
        else if (a == "--luma") luma = next() == "ap1" ? kAp1Luma : kRec2020Luma;
        else if (a == "--auto") params.autoRange = std::atoi(next().c_str()) != 0;
        else if (a == "--target") params.target = std::stof(next());
        else if (a == "--shadows") params.shadows = std::stof(next());
        else if (a == "--highlights") params.highlights = std::stof(next());
        else if (a == "--detail") params.detail = std::stof(next());
        else if (a == "--sigma") params.sigma = std::stof(next());
        else if (a == "--base") config.baseLevel = std::uint32_t(std::atoi(next().c_str()));
        else if (a == "--fp32") config.halfPyramid = false;
        else if (a == "--eps") config.guideEps = std::stof(next());
        else if (a == "--dehaze") {
            dehaze.strength = std::stof(next());
            dehaze.distance = std::stof(next());
        } else if (a == "--dref") dref = next();
        else {
            std::fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    {
        // The identity plan: within the level's range and no sliders.
        LlfStats within{-8.0f, 2.0f, 6.0f, true}, wide{-8.0f, 2.0f, 9.0f, true};
        LlfParams p;
        p.target = 7.0f;
        const bool idWithin = llfPlanIsIdentity(llfPlan(within, p)), idWide = llfPlanIsIdentity(llfPlan(wide, p));
        LlfParams sliders = p;
        sliders.highlights = 10.0f;
        LlfParams detail = p;
        detail.detail = 5.0f;
        const bool idSliders = llfPlanIsIdentity(llfPlan(within, sliders)), idDetail = llfPlanIsIdentity(llfPlan(within, detail));
        std::printf("identity plan: within %d (want 1) wide %d (want 0) highlights %d (want 0) detail %d (want 0)\n", idWithin,
                    idWide, idSliders, idDetail);
        if (!idWithin || idWide || idSliders || idDetail) return 1;
    }
    Gpu g;
    if (in.empty()) return builtIn(g);

    std::ifstream f(in, std::ios::binary);
    std::vector<std::uint16_t> halfs(std::size_t(w) * h * 4);
    f.read(reinterpret_cast<char*>(halfs.data()), std::streamsize(halfs.size() * 2));
    if (!f) throw std::runtime_error("short input");
    if (!dref.empty()) {
        const auto dz = runDehaze(g, halfs, w, h, dehaze);
        std::ifstream jf(dref + ".dhz.json");
        const std::string dj((std::istreambuf_iterator<char>(jf)), std::istreambuf_iterator<char>());
        const auto readF = [&](const std::string& path, std::size_t n) {
            std::vector<float> v(n);
            std::ifstream f2(path, std::ios::binary);
            f2.read(reinterpret_cast<char*>(v.data()), std::streamsize(n * 4));
            return v;
        };
        const auto jt = readF(dref + ".t.f32", std::size_t(w) * h), jrgb = readF(dref + ".rgb.f32", std::size_t(w) * h * 3);
        const auto A0 = dj.find("\"A\":[");
        double ja[3];
        std::sscanf(dj.c_str() + A0 + 5, "%lf,%lf,%lf", &ja[0], &ja[1], &ja[2]);
        std::printf("dehaze gpu: A %.6f %.6f %.6f  dmax %.5f tmin %.5f  w1 %u w2 %u  small %ux%u  crit %.6f critB %.6f\n",
                    dz.stats.airlight[0], dz.stats.airlight[1], dz.stats.airlight[2], dz.stats.distanceMax, dz.stats.tmin,
                    dz.stats.w1, dz.stats.w2, dz.stats.smallWidth, dz.stats.smallHeight, dz.stats.critHaze,
                    dz.stats.critBright);
        std::printf("dehaze ref: A %.6f %.6f %.6f  dmax %.5f tmin %.5f  w1 %d w2 %d\n", ja[0], ja[1], ja[2],
                    jsonNumber(dj, "distanceMax"), jsonNumber(dj, "tmin"), int(jsonNumber(dj, "w1")),
                    int(jsonNumber(dj, "w2")));
        double tMax = 0, tSum = 0, oMax = 0, oSum = 0, oEvMax = 0, oEvSum = 0;
        std::size_t tAt = 0, nEv = 0;
        for (std::size_t i = 0; i < jt.size(); ++i) {
            const double e = std::abs(double(dz.t[i]) - jt[i]);
            if (e > tMax) { tMax = e; tAt = i; }
            tSum += e;
            for (int ch = 0; ch < 3; ++ch) {
                // the GPU output went through the fp16 image: compare against the fp16-rounded reference
                const double ref16 = vktest::halfToFloat(toHalf(jrgb[i * 3 + ch])), gpu = dz.rgb[i * 3 + ch];
                const double d = std::abs(gpu - ref16);
                oMax = std::max(oMax, d);
                oSum += d;
                if (ref16 > 1e-3 && gpu > 1e-3) {
                    const double ev = std::abs(std::log2(gpu / ref16));
                    oEvMax = std::max(oEvMax, ev);
                    oEvSum += ev;
                    ++nEv;
                }
            }
        }
        std::printf("transmission vs reference: mean %.2e max %.2e at (%zu,%zu)\n", tSum / double(jt.size()), tMax,
                    tAt % std::size_t(w), tAt / std::size_t(w));
        std::printf("dehazed RGB vs reference (fp16-rounded): mean abs %.2e max abs %.2e | mean %.5f EV max %.5f EV (values > 1e-3)\n",
                    oSum / double(jrgb.size()), oMax, oEvSum / double(std::max<std::size_t>(nEv, 1)), oEvMax);
        if (!dump.empty()) {
            std::ofstream o(dump + ".rgb.f32", std::ios::binary);
            o.write(reinterpret_cast<const char*>(dz.rgb.data()), std::streamsize(dz.rgb.size() * 4));
        }
        if (ref.empty()) return 0;
    }
    const auto own = run(g, halfs, w, h, params, config, luma, nullptr, dehaze);
    std::printf("gpu stats: lo %.4f hi %.4f range %.4f | plan K %u lo %.4f delta %.4f beta %.4f\n", own.stats.lo,
                own.stats.hi, own.stats.baseRange, own.plan.anchors, own.plan.lo, own.plan.delta, own.plan.beta);
    if (!dump.empty()) {
        std::ofstream o(dump, std::ios::binary);
        o.write(reinterpret_cast<const char*>(own.gain.data()), std::streamsize(own.gain.size() * 4));
    }
    if (ref.empty()) return 0;
    std::ifstream rf(ref + ".gain.f32", std::ios::binary);
    std::vector<float> js(std::size_t(w) * h);
    rf.read(reinterpret_cast<char*>(js.data()), std::streamsize(js.size() * 4));
    std::ifstream pf(ref + ".plan.json");
    const std::string pj((std::istreambuf_iterator<char>(pf)), std::istreambuf_iterator<char>());
    LlfPlan jsPlan = own.plan;
    jsPlan.lo = float(jsonNumber(pj, "lo"));
    jsPlan.delta = float(jsonNumber(pj, "delta"));
    jsPlan.anchors = std::uint32_t(jsonNumber(pj, "K"));
    jsPlan.beta = float(jsonNumber(pj, "beta"));
    jsPlan.bright = float(jsonNumber(pj, "bright"));
    jsPlan.dark = float(jsonNumber(pj, "dark"));
    jsPlan.detail = float(jsonNumber(pj, "detail"));
    const double jsRange = jsonNumber(pj, "range");
    std::printf("ref plan:  K %u lo %.4f delta %.4f range %.4f beta %.4f\n", jsPlan.anchors, jsPlan.lo, jsPlan.delta,
                jsRange, jsPlan.beta);
    const auto d1 = compare(own.gain, js);
    std::printf("gain vs reference, gpu plan: mean %.5f EV  p99 %.5f  p99.9 %.5f  max %.5f at (%zu,%zu)\n", d1.meanEv, d1.p99,
                d1.p999, d1.maxEv, d1.at % std::size_t(w), d1.at / std::size_t(w));
    const auto same = run(g, halfs, w, h, params, config, luma, &jsPlan, dehaze);
    const auto d2 = compare(same.gain, js);
    std::printf("gain vs reference, ref plan: mean %.5f EV  p99 %.5f  p99.9 %.5f  max %.5f at (%zu,%zu)\n", d2.meanEv, d2.p99,
                d2.p999, d2.maxEv, d2.at % std::size_t(w), d2.at / std::size_t(w));
    return 0;
}
