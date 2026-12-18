// Host / device bench for the two capture sharpening modes on the same RGBA16F image:
//   fine_detail_bench IN.rgba16f OUT.rgba16f W H wbR,wbG,wbB METHOD REPEATS [noiseA noiseB]
//   METHOD: fd:<strength> (FineDetail) or rl:<iterations> (Richardson-Lucy, as the app's levels 2/3/4/6)
// IN is the demosaiced pre-WB camera RGB (white = 1), raw half floats, 4 per pixel. The image is re-uploaded
// before every run; OUT is the result of the last run. Prints the GPU time of each run and the median.
// FD_STRIP_PIXELS=n sets the fine-detail scratch budget (forces strips on smaller images).
// FD_LSC=map.f32:gw:gh passes a lens-shading map (gw x gh x [R, Ge, Go, B] float32, spanning the image).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "capture_sharpening/CaptureSharpening.h"
#include "capture_sharpening/FineDetail.h"
#include "vk_test_common.hpp"

namespace {
void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
                  VkAccessFlags dst, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 8 && argc != 10) {
        std::cerr << "usage: " << argv[0] << " IN OUT W H wbR,wbG,wbB fd:<strength>|rl:<iterations> REPEATS [a b]\n";
        return 2;
    }
    const uint32_t W = uint32_t(std::atoi(argv[3])), H = uint32_t(std::atoi(argv[4]));
    float wb[3] = {1, 1, 1};
    if (std::sscanf(argv[5], "%f,%f,%f", &wb[0], &wb[1], &wb[2]) != 3) return 2;
    const std::string method = argv[6];
    const bool fd = method.rfind("fd:", 0) == 0;
    if (!fd && method.rfind("rl:", 0) != 0) return 2;
    const float value = std::stof(method.substr(3));
    const uint32_t repeats = std::max(1, std::atoi(argv[7]));
    const float noiseA = argc == 10 ? std::stof(argv[8]) : 0.0f, noiseB = argc == 10 ? std::stof(argv[9]) : 0.0f;
    const size_t n = size_t(W) * H;
    const VkDeviceSize bytes = VkDeviceSize(n) * 8;
    std::vector<char> input(bytes);
    {
        std::ifstream f(argv[1], std::ios::binary);
        if (!f.read(input.data(), std::streamsize(bytes))) {
            std::cerr << "short input\n";
            return 1;
        }
    }
    try {
        auto c = vktest::ctx();
        std::cerr << "device: " << c.prop.deviceName << "\n";
        auto staging = vktest::mkBuf(c.pd, c.dev, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        auto img = vktest::mkImg(c.pd, c.dev, W, H, VK_FORMAT_R16G16B16A16_SFLOAT,
                                 VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        VkCommandPoolCreateInfo cpi{};
        cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpi.queueFamilyIndex = c.qf;
        VkCommandPool cmdPool;
        vktest::ck(vkCreateCommandPool(c.dev, &cpi, nullptr, &cmdPool), "cmd pool");
        VkCommandBufferAllocateInfo cai{};
        cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool = cmdPool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer cmd;
        vktest::ck(vkAllocateCommandBuffers(c.dev, &cai, &cmd), "cmd buffer");
        VkQueryPoolCreateInfo qpi{};
        qpi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpi.queryCount = 5;
        VkQueryPool queries;
        vktest::ck(vkCreateQueryPool(c.dev, &qpi, nullptr, &queries), "query pool");
        const auto begin = [&] {
            vktest::ck(vkResetCommandBuffer(cmd, 0), "reset");
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            vktest::ck(vkBeginCommandBuffer(cmd, &bi), "begin");
        };
        const auto submit = [&] {
            vktest::ck(vkEndCommandBuffer(cmd), "end");
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            vktest::ck(vkQueueSubmit(c.q, 1, &si, VK_NULL_HANDLE), "submit");
            vktest::ck(vkQueueWaitIdle(c.q), "wait");
        };
        {
            void* p;
            vktest::ck(vkMapMemory(c.dev, staging.m, 0, bytes, 0, &p), "map");
            std::memcpy(p, input.data(), bytes);
            vkUnmapMemory(c.dev, staging.m);
        }
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {W, H, 1};

        std::vector<float> lsc;
        uint32_t lscW = 0, lscH = 0;
        if (const char* spec = std::getenv("FD_LSC")) {
            const std::string sp = spec;
            const size_t a = sp.find(':'), b = sp.find(':', a + 1);
            lscW = uint32_t(std::stoul(sp.substr(a + 1, b - a - 1)));
            lscH = uint32_t(std::stoul(sp.substr(b + 1)));
            lsc.resize(size_t(lscW) * lscH * 4);
            std::ifstream lf(sp.substr(0, a), std::ios::binary);
            if (!lf.read(reinterpret_cast<char*>(lsc.data()), std::streamsize(lsc.size() * 4))) {
                std::cerr << "short FD_LSC map\n";
                return 1;
            }
        }
        rawr::capsharp::FineDetail fine({c.pd, c.dev, c.qf});
        rawr::capsharp::CaptureSharpening rl({c.pd, c.dev, c.qf});
        std::vector<double> ms, lumaMs;
        for (uint32_t r = 0; r < repeats; ++r) {
            begin();
            imageBarrier(cmd, img.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                         VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            vkCmdCopyBufferToImage(cmd, staging.b, img.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            imageBarrier(cmd, img.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            submit();
            begin();
            vkCmdResetQueryPool(cmd, queries, 0, 5);
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, 0);
            bool ok;
            if (fd) {
                rawr::capsharp::FineDetailInfo info{};
                info.commandBuffer = cmd;
                info.width = W;
                info.height = H;
                info.image = img.i;
                info.view = img.v;
                std::memcpy(info.whiteBalance, wb, sizeof wb);
                info.strength = value;
                info.noiseA = noiseA;
                info.noiseB = noiseB;
                if (const char* s = std::getenv("FD_STRIP_PIXELS")) info.maxStripPixels = uint64_t(std::atoll(s));
                if (!lsc.empty()) {
                    info.shading.gains = lsc.data();
                    info.shading.width = lscW;
                    info.shading.height = lscH;
                }
                info.timingPool = queries;
                info.timingQuery = 2;
                ok = fine.record(info);
            } else {
                rawr::capsharp::RecordInfo info{};
                info.commandBuffer = cmd;
                info.width = W;
                info.height = H;
                info.image = img.i;
                info.view = img.v;
                std::memcpy(info.whiteBalance, wb, sizeof wb);
                info.params.iterations = uint32_t(value);
                ok = rl.record(info);
            }
            if (!ok) {
                std::cerr << "record rejected the input\n";
                return 1;
            }
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 1);
            submit();
            uint64_t ts[5];
            vktest::ck(vkGetQueryPoolResults(c.dev, queries, 0, fd ? 5 : 2, sizeof ts, ts, sizeof(uint64_t),
                                             VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                       "query results");
            ms.push_back(double(ts[1] - ts[0]) * c.prop.limits.timestampPeriod * 1e-6);
            if (fd) lumaMs.push_back(double(ts[3] - ts[2]) * c.prop.limits.timestampPeriod * 1e-6);
        }
        begin();
        imageBarrier(cmd, img.i, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        vkCmdCopyImageToBuffer(cmd, img.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.b, 1, &region);
        submit();
        {
            void* p;
            vktest::ck(vkMapMemory(c.dev, staging.m, 0, bytes, 0, &p), "map");
            std::ofstream(argv[2], std::ios::binary).write(static_cast<const char*>(p), std::streamsize(bytes));
            vkUnmapMemory(c.dev, staging.m);
        }
        std::printf("%s gpu_ms", method.c_str());
        for (double v : ms) std::printf(" %.2f", v);
        std::vector<double> sorted = ms;
        std::sort(sorted.begin(), sorted.end());
        if (!lumaMs.empty()) {
            std::sort(lumaMs.begin(), lumaMs.end());
            std::printf(" luma_ms=%.2f", lumaMs[lumaMs.size() / 2]);
        }
        std::printf("\nmedian_ms=%.2f strips=%u scratch_mb=%.1f\n", sorted[sorted.size() / 2],
                    fd ? fine.lastStripCount() : rl.lastStripCount(),
                    double(fd ? fine.scratchBytes() : rl.scratchBytes()) / 1048576.0);
        vkDestroyQueryPool(c.dev, queries, nullptr);
        vkDestroyCommandPool(c.dev, cmdPool, nullptr);
        vktest::delImg(c.dev, img);
        vktest::delBuf(c.dev, staging);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
