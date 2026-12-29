#include <algorithm>
#include <cmath>
#include <cstdio>
#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

#include "post_demosaic/PostDemosaicProcessor.h"
#include "vk_test_common.hpp"
using namespace vktest;

static VkImageMemoryBarrier bar(VkImage im, VkAccessFlags s, VkAccessFlags d, VkImageLayout o, VkImageLayout n) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = s;
    b.dstAccessMask = d;
    b.oldLayout = o;
    b.newLayout = n;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return b;
}
static VkCommandBuffer cmdAlloc(const Ctx& c, VkCommandPool p) {
    VkCommandBuffer x{};
    VkCommandBufferAllocateInfo a{};
    a.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    a.commandPool = p;
    a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    a.commandBufferCount = 1;
    ck(vkAllocateCommandBuffers(c.dev, &a, &x), "cmd alloc");
    return x;
}
static void begin(VkCommandBuffer c) {
    VkCommandBufferBeginInfo b{};
    b.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    ck(vkBeginCommandBuffer(c, &b), "cmd begin");
}
static void submit(const Ctx& c, VkCommandBuffer x) {
    ck(vkEndCommandBuffer(x), "cmd end");
    VkSubmitInfo s{};
    s.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    s.commandBufferCount = 1;
    s.pCommandBuffers = &x;
    ck(vkQueueSubmit(c.q, 1, &s, VK_NULL_HANDLE), "submit");
    ck(vkQueueWaitIdle(c.q), "wait");
}
static Img upload(const Ctx& c, VkCommandPool p, const std::vector<uint8_t>& bytes, uint32_t W, uint32_t H) {
    Buf st = mkBuf(c.pd, c.dev, bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void* m = nullptr;
    ck(vkMapMemory(c.dev, st.m, 0, bytes.size(), 0, &m), "map");
    std::memcpy(m, bytes.data(), bytes.size());
    vkUnmapMemory(c.dev, st.m);
    Img im = mkImg(c.pd, c.dev, W, H, VK_FORMAT_R16G16B16A16_SFLOAT,
                   VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    auto cb = cmdAlloc(c, p);
    begin(cb);
    auto b0 =
        bar(im.i, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b0);
    VkBufferImageCopy cp{};
    cp.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    cp.imageExtent = {W, H, 1};
    vkCmdCopyBufferToImage(cb, st.b, im.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    auto b1 = bar(im.i, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_GENERAL);
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b1);
    submit(c, cb);
    vkFreeCommandBuffers(c.dev, p, 1, &cb);
    delBuf(c.dev, st);
    return im;
}
static std::vector<uint8_t> readback(const Ctx& c, VkCommandPool p, VkImage im, uint32_t W, uint32_t H) {
    const VkDeviceSize n = VkDeviceSize(size_t(W) * H * 8);
    Buf st = mkBuf(c.pd, c.dev, n, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto cb = cmdAlloc(c, p);
    begin(cb);
    auto b = bar(im, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    VkBufferImageCopy cp{};
    cp.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    cp.imageExtent = {W, H, 1};
    vkCmdCopyImageToBuffer(cb, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, st.b, 1, &cp);
    submit(c, cb);
    void* m = nullptr;
    ck(vkMapMemory(c.dev, st.m, 0, n, 0, &m), "map out");
    std::vector<uint8_t> o;
    o.resize(static_cast<size_t>(n));
    std::memcpy(o.data(), m, size_t(n));
    vkUnmapMemory(c.dev, st.m);
    vkFreeCommandBuffers(c.dev, p, 1, &cb);
    delBuf(c.dev, st);
    return o;
}

// chroma_pd_validate --in IN.rgba16f --ref REF.rgba16f --width W --height H --wb R G B [--merged] [--ceiling A] [--shading GRID.f32 GW GH]
// Runs the processor's chroma denoise path (per-image noise measurement through the submit-and-continue boundary) and compares with the lab
// runner's output (--auto, same shaders): output = white balanced denoised image, so out ~ ref * wb away from the clip ceiling.
static float h2f(uint16_t h) {
    const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? std::ldexp(float(m), -24) : (e == 31 ? 65504.0f : std::ldexp(float(m | 1024), int(e) - 25));
    return s ? -v : v;
}
int main(int argc, char** argv) {
    try {
        std::string inPath, refPath;
        uint32_t w = 0, h = 0;
        std::array<float, 3> wb{1, 1, 1};
        bool merged = false;
        float ceiling = 0.0f;
        std::string shadingPath;
        uint32_t gw = 0, gh = 0;
        for (int i = 1; i < argc; i++) {
            std::string k = argv[i];
            if (k == "--in") inPath = argv[++i];
            else if (k == "--ref") refPath = argv[++i];
            else if (k == "--width") w = uint32_t(std::stoul(argv[++i]));
            else if (k == "--height") h = uint32_t(std::stoul(argv[++i]));
            else if (k == "--wb") for (int j = 0; j < 3; j++) wb[j] = std::strtof(argv[++i], nullptr);
            else if (k == "--merged") merged = true;
            else if (k == "--ceiling") ceiling = std::strtof(argv[++i], nullptr);
            else if (k == "--shading") { shadingPath = argv[++i]; gw = uint32_t(std::stoul(argv[++i])); gh = uint32_t(std::stoul(argv[++i])); }
        }
        auto readAll = [](const std::string& p, size_t n) {
            std::vector<uint8_t> v(n);
            std::ifstream f(p, std::ios::binary);
            if (!f.read(reinterpret_cast<char*>(v.data()), std::streamsize(n))) throw std::runtime_error("short file " + p);
            return v;
        };
        const size_t bytes = size_t(w) * h * 8;
        const auto in = readAll(inPath, bytes), ref = readAll(refPath, bytes);
        std::vector<float> grid;
        rawr::shading::LensShadingMapView shading{};
        if (!shadingPath.empty()) {
            const auto g = readAll(shadingPath, size_t(gw) * gh * 16);
            grid.resize(size_t(gw) * gh * 4);
            std::memcpy(grid.data(), g.data(), g.size());
            shading = {gw, gh, grid.data(), grid.size()};
        }
        Ctx c = ctx();
        VkCommandPool pool{};
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = c.qf;
        ck(vkCreateCommandPool(c.dev, &pi, nullptr, &pool), "pool");
        rawr::post::PostDemosaicProcessor processor(c.pd, c.dev, c.qf, w, h, 0);
        Img src = upload(c, pool, in, w, h);
        auto cmd = cmdAlloc(c, pool);
        begin(cmd);
        int boundaries = 0;
        processor.setDenoiseTileBoundary([&] {
            ck(vkEndCommandBuffer(cmd), "cmd end");
            VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            s.commandBufferCount = 1;
            s.pCommandBuffers = &cmd;
            ck(vkQueueSubmit(c.q, 1, &s, VK_NULL_HANDLE), "submit");
            ck(vkQueueWaitIdle(c.q), "wait");
            begin(cmd);
            boundaries++;
        });
        rawr::post::DenoiseRequest dn;
        dn.chroma = true;
        dn.merged = merged;
        dn.chromaNoiseCeiling = ceiling;
        processor.record(cmd, src.i, src.v, VK_NULL_HANDLE, VK_NULL_HANDLE, wb, false, rawr::post::StillDistortionCorrection{}, VK_NULL_HANDLE, false, 0, 1.0f,
                         100.0f, 1.0f, shading, 0, dn);
        submit(c, cmd);
        const auto out = readback(c, pool, processor.outputImage(), w, h);
        const auto m = processor.lastMeasuredNoise();
        double sum = 0, n = 0;
        for (size_t i = 0; i < size_t(w) * h; i++)
            for (int ch = 0; ch < 3; ch++) {
                const float a = h2f(reinterpret_cast<const uint16_t*>(out.data())[i * 4 + ch]);
                const float r = h2f(reinterpret_cast<const uint16_t*>(ref.data())[i * 4 + ch]) * wb[ch];
                if (r > 0.02f && r < 0.5f) { sum += std::fabs(a - r) / r; n += 1; }
            }
        std::printf("CHROMA_PD boundaries=%d measured a=%.6g b=%.6g m=%.3f valid=%d mean_rel_diff=%.5f (n=%.0f)\n", boundaries, m.a, m.b, m.levelScale, m.valid ? 1 : 0,
                    n > 0 ? sum / n : -1.0, n);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "CHROMA_PD_FAIL %s\n", e.what());
        return 1;
    }
}
