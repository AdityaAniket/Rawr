// Lab runner for the chroma denoise: raw RGBA16F in -> RGBA16F out, shaders loaded from --spv-dir at run time so a shader edit needs only
// a recompile (tools/build_chroma_shaders.sh), not a C++ rebuild.
//   chroma_lab --spv-dir D --in IN.rgba16f --out OUT.rgba16f --width W --height H --wb R G B --a A --b B
//              [--scales N --k K --kc KC --kg KG --ku KU --luma A --kl K --kf K --reps N]
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "../../vk_common/testing/vk_test_common.hpp"
#include "raw_denoise/ChromaDenoise.hpp"
#include "raw_denoise/ChromaNoise.hpp"
#include <chrono>

namespace {
using vktest::Buf;
using vktest::ck;

std::vector<char> readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
};

Image makeImage(const vktest::Ctx& c, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
    Image t{};
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    ci.extent = {w, h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ck(vkCreateImage(c.dev, &ci, nullptr, &t.image), "lab image");
    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(c.dev, t.image, &mr);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = vktest::memType(c.pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    ck(vkAllocateMemory(c.dev, &ai, nullptr, &t.memory), "lab image memory");
    ck(vkBindImageMemory(c.dev, t.image, t.memory, 0), "lab image bind");
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = t.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    ck(vkCreateImageView(c.dev, &vi, nullptr, &t.view), "lab view");
    return t;
}

void layout(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
            VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
}
}  // namespace

int main(int argc, char** argv) {
    try {
        std::string spvDir, inPath, outPath;
        uint32_t w = 0, h = 0, reps = 3;
        std::vector<float> shadingGrid;
        raw_denoise::ChromaParams prm;
        bool autoNoise = false, gpuMeasure = false;
        for (int i = 1; i < argc; i++) {
            std::string k = argv[i];
            auto need = [&]() -> std::string {
                if (i + 1 >= argc) throw std::runtime_error("missing value for " + k);
                return argv[++i];
            };
            auto f = [&]() { return std::strtof(need().c_str(), nullptr); };
            if (k == "--spv-dir") spvDir = need();
            else if (k == "--in") inPath = need();
            else if (k == "--out") outPath = need();
            else if (k == "--width") w = (uint32_t)std::stoul(need());
            else if (k == "--height") h = (uint32_t)std::stoul(need());
            else if (k == "--wb") { for (int j = 0; j < 3; j++) prm.whiteBalance[j] = f(); }
            else if (k == "--a") prm.noiseA = f();
            else if (k == "--b") prm.noiseB = f();
            else if (k == "--scales") prm.scales = std::stoi(need());
            else if (k == "--k") prm.threshold = f();
            else if (k == "--kc") prm.chromaEdge = f();
            else if (k == "--kg") prm.guideEdge = f();
            else if (k == "--ku") prm.upsampleEdge = f();
            else if (k == "--kl") prm.lumaThreshold = f();
            else if (k == "--kf") prm.lumaFine = f();
            else if (k == "--bias") prm.clipBias = f();
            else if (k == "--keep") prm.keepReal = f();
            else if (k == "--lref") prm.lumaReference = f();
            else if (k == "--merged") prm.mergedInput = f() != 0.0f;
            else if (k == "--bmax") prm.maxCrossover = f();
            else if (k == "--ceiling") prm.noiseCeiling = f();
            else if (k == "--auto") autoNoise = true;
            else if (k == "--gpu-measure") gpuMeasure = true;  // every run measures the model on the GPU in its own command buffer
            else if (k == "--reps") reps = (uint32_t)std::stoul(need());
            else if (k == "--budget-mb") prm.scratchBudgetBytes = uint64_t(std::stoul(need())) << 20;
            else if (k == "--halo") prm.stripHalo = (uint32_t)std::stoul(need());
            else if (k == "--probe-tiles") prm.probeMaxTiles = (uint32_t)std::stoul(need());
            else if (k == "--shading") {  // FILE W H: float32 grid of [R, G_even, G_odd, B] gains spanning the image
                const std::string path = need();
                prm.shading.width = (uint32_t)std::stoul(need());
                prm.shading.height = (uint32_t)std::stoul(need());
                shadingGrid.resize(size_t(prm.shading.width) * prm.shading.height * 4);
                std::ifstream sf(path, std::ios::binary);
                if (!sf.read(reinterpret_cast<char*>(shadingGrid.data()), std::streamsize(shadingGrid.size() * 4))) throw std::runtime_error("short shading file");
                prm.shading.gains = shadingGrid.data();
            }
            else throw std::runtime_error("unknown arg " + k);
        }
        if (spvDir.empty() || inPath.empty() || outPath.empty() || !w || !h) throw std::runtime_error("missing args");

        std::vector<std::vector<char>> keep;
        auto spv = [&](const char* name) {
            keep.push_back(readFile(spvDir + "/" + name + ".spv"));
            return raw_denoise::ChromaSpirv{reinterpret_cast<const uint32_t*>(keep.back().data()), keep.back().size() / 4};
        };
        raw_denoise::ChromaShaders shaders{spv("chroma_mean"), spv("chroma_bias"), spv("chroma_pre"), spv("chroma_atrous"), spv("chroma_shrink"), spv("chroma_final"), spv("chroma_bandstats"),
                                           spv("chroma_fit"), spv("chroma_level")};

        vktest::Ctx c = vktest::ctx();
        const VkDeviceSize bytes = VkDeviceSize(w) * h * 8;
        Buf stage = vktest::mkBuf(c.pd, c.dev, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        void* mapped = nullptr;
        ck(vkMapMemory(c.dev, stage.m, 0, bytes, 0, &mapped), "map");
        {
            std::ifstream f(inPath, std::ios::binary);
            if (!f || !f.read(static_cast<char*>(mapped), std::streamsize(bytes))) throw std::runtime_error("short input " + inPath);
        }
        Image src = makeImage(c, w, h, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        Image dst = makeImage(c, w, h, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

        VkCommandPoolCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.queueFamilyIndex = c.qf;
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        VkCommandPool pool{};
        ck(vkCreateCommandPool(c.dev, &pci, nullptr, &pool), "pool");
        VkCommandBufferAllocateInfo cai{};
        cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer cmd{};
        ck(vkAllocateCommandBuffers(c.dev, &cai, &cmd), "cmd");
        VkQueryPoolCreateInfo qi{};
        qi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 32;
        VkQueryPool qp{};
        ck(vkCreateQueryPool(c.dev, &qi, nullptr, &qp), "qp");

        raw_denoise::ChromaDenoise dn(c.pd, c.dev, shaders);
        raw_denoise::ChromaNoiseTiles gpuTiles(c.pd, c.dev, spv("chroma_tiles"));
        VkQueryPool mqp{};  // GPU time of the measurement (tiles, fit, merged level probe)
        {
            VkQueryPoolCreateInfo mqi{};
            mqi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            mqi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            mqi.queryCount = 4;
            ck(vkCreateQueryPool(c.dev, &mqi, nullptr, &mqp), "measure qp");
        }
        double bestMeasure = 1e9, bestFit = 1e9;
        auto submit = [&](bool upload, bool download) {
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            ck(vkBeginCommandBuffer(cmd, &bi), "begin");
            vkCmdResetQueryPool(cmd, qp, 0, 32);
            if (upload) {
                layout(cmd, src.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy cp{};
                cp.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                cp.imageExtent = {w, h, 1};
                vkCmdCopyBufferToImage(cmd, stage.b, src.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
                layout(cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
                layout(cmd, dst.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            }
            if (gpuMeasure) {
                raw_denoise::ChromaParams gp = prm;
                vkCmdResetQueryPool(cmd, mqp, 0, 4);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, mqp, 0);
                gpuTiles.record(cmd, src.view, w, h);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, mqp, 1);
                dn.recordMeasure(cmd, gpuTiles, w, h, gp, gp.mergedInput ? 0.58f : 0.42f);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, mqp, 2);
                gp.gpuNoiseModel = true;
                if (gp.mergedInput) dn.recordLevelProbe(cmd, src.view, w, h, gp);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, mqp, 3);
                dn.record(cmd, src.view, dst.view, w, h, gp, qp, 0);
            } else {
                dn.record(cmd, src.view, dst.view, w, h, prm, qp, 0);
            }
            if (download) {
                layout(cmd, dst.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy cp{};
                cp.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                cp.imageExtent = {w, h, 1};
                vkCmdCopyImageToBuffer(cmd, dst.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stage.b, 1, &cp);
            }
            ck(vkEndCommandBuffer(cmd), "end");
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            ck(vkQueueSubmit(c.q, 1, &si, VK_NULL_HANDLE), "submit");
            ck(vkQueueWaitIdle(c.q), "wait");
            if (gpuMeasure) {
                uint64_t t[4] = {};
                ck(vkGetQueryPoolResults(c.dev, mqp, 0, 4, sizeof(t), t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "measure query");
                const double ns = double(c.prop.limits.timestampPeriod) * 1e-6;
                if (!upload) {
                    bestMeasure = std::min(bestMeasure, double(t[3] - t[0]) * ns);
                    bestFit = std::min(bestFit, double(t[2] - t[1]) * ns);
                }
            }
        };
        submit(true, false);  // upload + warm-up (pipeline compile, plane allocation)
        if (autoNoise) {
            raw_denoise::ChromaNoiseTiles tiles(c.pd, c.dev, spv("chroma_tiles"));
            // Tile pass GPU time measured right behind a full denoise in the same command buffer, so the GPU clocks are up as they
            // are in the app (an isolated tiny submission runs at idle clocks and mostly measures the clock ramp).
            VkQueryPoolCreateInfo tqi{};
            tqi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            tqi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            tqi.queryCount = 2;
            VkQueryPool tqp{};
            ck(vkCreateQueryPool(c.dev, &tqi, nullptr, &tqp), "tile qp");
            double bestTiles = 1e9;
            for (uint32_t r = 0; r < std::max(reps, 1u) + 1; r++) {
                VkCommandBufferBeginInfo tbi{};
                tbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                ck(vkBeginCommandBuffer(cmd, &tbi), "begin tiles");
                vkCmdResetQueryPool(cmd, tqp, 0, 2);
                vkCmdResetQueryPool(cmd, qp, 0, 3);
                dn.record(cmd, src.view, dst.view, w, h, prm, qp, 0);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, tqp, 0);
                tiles.record(cmd, src.view, w, h);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, tqp, 1);
                ck(vkEndCommandBuffer(cmd), "end tiles");
                VkSubmitInfo tsi{};
                tsi.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                tsi.commandBufferCount = 1;
                tsi.pCommandBuffers = &cmd;
                ck(vkQueueSubmit(c.q, 1, &tsi, VK_NULL_HANDLE), "submit tiles");
                ck(vkQueueWaitIdle(c.q), "wait tiles");
                uint64_t tt[2] = {};
                ck(vkGetQueryPoolResults(c.dev, tqp, 0, 2, sizeof(tt), tt, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "tile query");
                if (r > 0) bestTiles = std::min(bestTiles, double(tt[1] - tt[0]) * double(c.prop.limits.timestampPeriod) * 1e-6);
            }
            vkDestroyQueryPool(c.dev, tqp, nullptr);
            std::printf("TILES_GPU ms=%.2f\n", bestTiles);
            const auto t0 = std::chrono::steady_clock::now();
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            ck(vkBeginCommandBuffer(cmd, &bi), "begin tiles");
            tiles.record(cmd, src.view, w, h);
            ck(vkEndCommandBuffer(cmd), "end tiles");
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            ck(vkQueueSubmit(c.q, 1, &si, VK_NULL_HANDLE), "submit tiles");
            ck(vkQueueWaitIdle(c.q), "wait tiles");
            const auto t1 = std::chrono::steady_clock::now();
            std::vector<raw_denoise::NoiseTile> tv = tiles.read();
            raw_denoise::unshadeTiles(tv.data(), tv.size(), prm.shading, w, h);
            const raw_denoise::NoiseEstimate est = raw_denoise::fitNoiseModel(tv.data(), tv.size(), prm.mergedInput ? 0.58f : 0.42f);
            const auto t2 = std::chrono::steady_clock::now();
            if (std::getenv("CHROMA_TILE_DUMP")) {
                for (size_t i = 0; i < tv.size() && i < 12; i++) std::printf("TILE %zu level=%g sigma=%g zf=%g\n", i, tv[i].level, tv[i].sigma, tv[i].zeroFraction);
                std::printf("TILES n=%zu\n", tv.size());
            }
            if (!est.valid) throw std::runtime_error("noise estimate failed");
            prm.noiseA = est.a;
            prm.noiseB = est.b;
            if (prm.mergedInput) {
                VkCommandBufferBeginInfo pbi{};
                pbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                ck(vkBeginCommandBuffer(cmd, &pbi), "begin probe");
                dn.recordLevelProbe(cmd, src.view, w, h, prm);
                ck(vkEndCommandBuffer(cmd), "end probe");
                VkSubmitInfo psi{};
                psi.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                psi.commandBufferCount = 1;
                psi.pCommandBuffers = &cmd;
                ck(vkQueueSubmit(c.q, 1, &psi, VK_NULL_HANDLE), "submit probe");
                ck(vkQueueWaitIdle(c.q), "wait probe");
                const float m = dn.levelMultiplier();
                prm.noiseA *= m * m;
                prm.noiseB *= m * m;
                std::printf("LEVEL_M m=%.3f raw=%.3f\n", m, dn.levelReading());
            }
            std::printf("AUTO_AB a=%.6g b=%.6g tiles_gpu_ms=%.2f fit_ms=%.2f\n", est.a, est.b, std::chrono::duration<double, std::milli>(t1 - t0).count(),
                        std::chrono::duration<double, std::milli>(t2 - t1).count());
        }
        double best = 1e9, bestPre = 0, bestAt = 0, bestFin = 0;
        for (uint32_t r = 0; r < reps; r++) {
            const bool last = (r + 1 == reps);
            // re-recording writes into dst; the input stays in src (read-only for the passes)
            VkCommandBufferBeginInfo bi{};
            (void)bi;
            submit(false, last);
            uint64_t t[3] = {};
            ck(vkGetQueryPoolResults(c.dev, qp, 0, 3, sizeof(t), t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "query");
            const double ns = double(c.prop.limits.timestampPeriod);
            const double total = double(t[2] - t[0]) * ns * 1e-6;
            if (total < best) { best = total; bestPre = 0; bestAt = double(t[1] - t[0]) * ns * 1e-6; bestFin = double(t[2] - t[1]) * ns * 1e-6; }
        }
        if (std::getenv("CHROMA_PROFILE")) {
            uint64_t t[32] = {};
            vkGetQueryPoolResults(c.dev, qp, 0, 32, sizeof(t), t, 8, VK_QUERY_RESULT_64_BIT);
            const double ns = double(c.prop.limits.timestampPeriod);
            uint64_t prevT = t[0];
            for (int i = 3; i < 32 && t[i]; i++) { std::printf("PASS %d %.2f\n", i - 3, double(t[i] - prevT) * ns * 1e-6); prevT = t[i]; }
        }
        if (gpuMeasure) {
            const raw_denoise::ChromaModel gm = dn.measuredModel();
            std::printf("GPU_AB a=%.6g b=%.6g m=%.4f valid=%d measure_gpu_ms=%.2f fit_gpu_ms=%.2f\n", gm.a, gm.b, gm.level, gm.valid ? 1 : 0,
                        bestMeasure, bestFit);
        }
        vkDestroyQueryPool(c.dev, mqp, nullptr);
        std::printf("CHROMA_LAB gpu_ms=%.2f (pre+bands %.2f, final %.2f) w=%u h=%u strips=%u\n", best, bestAt, bestFin, w, h, dn.lastStripCount());
        (void)bestPre;
        std::ofstream o(outPath, std::ios::binary | std::ios::trunc);
        o.write(static_cast<const char*>(mapped), std::streamsize(bytes));
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "CHROMA_LAB_FAIL %s\n", e.what());
        return 1;
    }
}
