// Per-pass GPU timing of the local Laplacian stage (and exposure fusion as a
// yardstick) at still and viewfinder sizes. Host (MoltenVK) or Android.
//
//   local_laplacian_bench --in img.f16 W H [--sizes 4000x3000,8160x6120,1920x1080]
//       [--variants full16,full32,half,quarter,fusion,dhz,full16+dhz,quarter+dhz] [--reps 5] [--split 0|1]
//       [--target 8] [--dehaze 0.5]
//
// The input (RGBA16F) is bilinearly resized to each size. --split 1 submits
// every pass group on its own (MoltenVK merges timestamps inside one compute
// encoder); --split 0 writes timestamps between groups in one submission (the
// app's layout; valid on Adreno). Prints the median over reps after a warm-up.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "local_tone/Dehaze.h"
#include "local_tone/ExposureFusion.h"
#include "local_tone/LocalLaplacian.h"
#include "vk_test_common.hpp"

namespace {
using namespace rawr::local_tone;
using Clock = std::chrono::steady_clock;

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

double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

struct Bench {
    vktest::Ctx c;
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkQueryPool query{};
    double tsMs = 0;
    bool split = true;
    // per run
    std::vector<std::string> names;  // names[i] ends at timestamp i + 1
    std::map<std::string, double> phase;
    std::uint32_t nextQuery = 0;

    Bench() : c(vktest::ctx()) {
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = c.qf;
        vktest::ck(vkCreateCommandPool(c.dev, &pi, nullptr, &pool), "pool");
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool;
        ai.commandBufferCount = 1;
        vktest::ck(vkAllocateCommandBuffers(c.dev, &ai, &cmd), "cmd");
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        q.queryType = VK_QUERY_TYPE_TIMESTAMP;
        q.queryCount = 1024;
        vktest::ck(vkCreateQueryPool(c.dev, &q, nullptr, &query), "query pool");
        tsMs = double(c.prop.limits.timestampPeriod) * 1e-6;
    }
    ~Bench() {
        vkDestroyQueryPool(c.dev, query, nullptr);
        vkDestroyCommandPool(c.dev, pool, nullptr);
        vktest::delCtx(c);
    }
    void begin() {
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);
    }
    void submitWait() {
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vktest::ck(vkQueueSubmit(c.q, 1, &si, VK_NULL_HANDLE), "submit");
        vktest::ck(vkQueueWaitIdle(c.q), "wait");
    }
    void stamp() { vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, query, nextQuery++); }
    std::vector<std::uint64_t> readStamps(std::uint32_t first, std::uint32_t count) {
        std::vector<std::uint64_t> t(count);
        vktest::ck(vkGetQueryPoolResults(c.dev, query, first, count, count * 8, t.data(), 8,
                                         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                   "timestamps");
        return t;
    }
    // Start a timed section: cmd is begun, a first timestamp written.
    void open() {
        begin();
        vkCmdResetQueryPool(cmd, query, 0, 1024);
        nextQuery = 0;
        names.clear();
        stamp();
    }
    LlfPhaseHook hook() {
        return [this](VkCommandBuffer, const char* name) {
            stamp();
            names.emplace_back(name);
            if (split) {  // close this group's submission, start the next with a fresh base stamp
                const std::uint32_t base = nextQuery - 2;
                submitWait();
                const auto t = readStamps(base, 2);
                phase[name] += double(t[1] - t[0]) * tsMs;
                begin();
                vkCmdResetQueryPool(cmd, query, 0, 1024);
                nextQuery = 0;
                names.clear();
                stamp();
            }
            return cmd;
        };
    }
    // End a timed section; returns GPU ms of what was not split off.
    double close() {
        stamp();
        submitWait();
        const auto t = readStamps(0, nextQuery);
        if (!split)
            for (std::size_t i = 0; i < names.size(); ++i) phase[names[i]] += double(t[i + 1] - t[i]) * tsMs;
        return double(t.back() - t.front()) * tsMs;
    }
};

std::vector<float> loadRgb(const std::string& path, int w, int h) {
    std::ifstream f(path, std::ios::binary);
    std::vector<std::uint16_t> halfs(std::size_t(w) * h * 4);
    f.read(reinterpret_cast<char*>(halfs.data()), std::streamsize(halfs.size() * 2));
    if (!f) throw std::runtime_error("short input " + path);
    std::vector<float> rgb(std::size_t(w) * h * 3);
    for (std::size_t i = 0; i < std::size_t(w) * h; ++i)
        for (int ch = 0; ch < 3; ++ch) rgb[i * 3 + ch] = vktest::halfToFloat(halfs[i * 4 + ch]);
    return rgb;
}

// Bilinear resize to RGBA16F.
std::vector<std::uint16_t> resize(const std::vector<float>& rgb, int w, int h, int W, int H) {
    std::vector<std::uint16_t> out(std::size_t(W) * H * 4);
    for (int y = 0; y < H; ++y) {
        const float fy = std::clamp((y + 0.5f) * h / H - 0.5f, 0.0f, float(h - 1));
        const int y0 = std::min(int(fy), h - 2 < 0 ? 0 : h - 2), y1 = std::min(y0 + 1, h - 1);
        const float ty = fy - y0;
        for (int x = 0; x < W; ++x) {
            const float fx = std::clamp((x + 0.5f) * w / W - 0.5f, 0.0f, float(w - 1));
            const int x0 = std::min(int(fx), w - 2 < 0 ? 0 : w - 2), x1 = std::min(x0 + 1, w - 1);
            const float tx = fx - x0;
            for (int ch = 0; ch < 3; ++ch) {
                const auto at = [&](int xx, int yy) { return rgb[(std::size_t(yy) * w + xx) * 3 + ch]; };
                const float v = (at(x0, y0) * (1 - tx) + at(x1, y0) * tx) * (1 - ty) +
                                (at(x0, y1) * (1 - tx) + at(x1, y1) * tx) * ty;
                out[(std::size_t(y) * W + x) * 4 + ch] = toHalf(v);
            }
            out[(std::size_t(y) * W + x) * 4 + 3] = 0x3c00;
        }
    }
    return out;
}
}  // namespace

int main(int argc, char** argv) {
    std::string in, sizesArg = "4000x3000,8160x6120,1920x1080", variantsArg = "full16,full32,half,quarter,fusion";
    int iw = 0, ih = 0, reps = 5;
    bool split =
#ifdef __APPLE__
        true;
#else
        false;
#endif
    LlfParams params{};
    float dehazeStrength = 0.5f;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--in") {
            in = next();
            iw = std::atoi(next().c_str());
            ih = std::atoi(next().c_str());
        } else if (a == "--sizes") sizesArg = next();
        else if (a == "--variants") variantsArg = next();
        else if (a == "--reps") reps = std::atoi(next().c_str());
        else if (a == "--split") split = std::atoi(next().c_str()) != 0;
        else if (a == "--target") params.target = std::stof(next());
        else if (a == "--dehaze") dehazeStrength = std::stof(next());
        else {
            std::fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    if (in.empty()) {
        std::fprintf(stderr, "usage: %s --in img.f16 W H [...]\n", argv[0]);
        return 2;
    }
    const auto src = loadRgb(in, iw, ih);
    Bench b;
    b.split = split;
    std::printf("device %s, split %d, reps %d (median after warm-up), target %.1f\n", b.c.prop.deviceName, int(split),
                reps, params.target);
    std::vector<std::pair<int, int>> sizes;
    {
        std::stringstream ss(sizesArg);
        std::string item;
        while (std::getline(ss, item, ',')) {
            const auto x = item.find('x');
            sizes.emplace_back(std::atoi(item.substr(0, x).c_str()), std::atoi(item.substr(x + 1).c_str()));
        }
    }
    std::vector<std::string> variants;
    {
        std::stringstream ss(variantsArg);
        std::string item;
        while (std::getline(ss, item, ',')) variants.push_back(item);
    }
    for (const auto& size : sizes) {
        const int W = size.first, H = size.second;
        const auto halfs = resize(src, iw, ih, W, H);
        const VkDeviceSize bytes = halfs.size() * 2;
        auto staging = vktest::mkBuf(b.c.pd, b.c.dev, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        void* mapped = nullptr;
        vktest::ck(vkMapMemory(b.c.dev, staging.m, 0, bytes, 0, &mapped), "map");
        std::memcpy(mapped, halfs.data(), bytes);
        vkUnmapMemory(b.c.dev, staging.m);
        auto image = vktest::mkImg(b.c.pd, b.c.dev, std::uint32_t(W), std::uint32_t(H), VK_FORMAT_R16G16B16A16_SFLOAT,
                                   VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                       VK_IMAGE_USAGE_SAMPLED_BIT);
        bool fresh = true;
        const auto upload = [&] {  // untimed: restore the input
            b.begin();
            VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            ib.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            ib.oldLayout = fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
            ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib.image = image.i;
            ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(b.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                                 0, nullptr, 1, &ib);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {std::uint32_t(W), std::uint32_t(H), 1};
            vkCmdCopyBufferToImage(b.cmd, staging.b, image.i, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
            ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            ib.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            vkCmdPipelineBarrier(b.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                                 nullptr, 0, nullptr, 1, &ib);
            b.submitWait();
            fresh = false;
        };
        std::printf("\n== %dx%d (%.1f MP)\n", W, H, double(W) * H / 1e6);
        for (const auto& v : variants) {
            std::map<std::string, std::vector<double>> runs;
            std::vector<double> analyseMs, applyMs, totalWall;
            std::uint32_t anchors = 0;
            std::uint64_t scratch = 0;
            if (v == "fusion") {
                ExposureFusionProcessor fusion({b.c.pd, b.c.dev, b.c.qf}, 1);
                for (int r = 0; r <= reps; ++r) {
                    upload();
                    b.phase.clear();
                    const auto t0 = Clock::now();
                    b.open();
                    FusionRecordInfo fi{};
                    fi.commandBuffer = b.cmd;
                    fi.width = std::uint32_t(W);
                    fi.height = std::uint32_t(H);
                    fi.measure = {image.i, image.v};
                    fi.targets[0] = {image.i, image.v};
                    fi.params = fusionParams(kDefaultShadowsEv, kDefaultHighlightsEv);
                    if (!fusion.record(fi)) throw std::runtime_error("fusion record");
                    const double gpu = b.close();
                    const double wall = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                    if (r > 0) {
                        applyMs.push_back(gpu);
                        totalWall.push_back(wall);
                    }
                }
                std::printf("  %-11s total GPU %8.2f ms  (wall %.2f)\n", v.c_str(), median(applyMs), median(totalWall));
                continue;
            }
            DehazeParams dp{};
            dp.strength = dehazeStrength;
            if (v == "dhz") {  // estimate + standalone recovery (Dynamic Range off)
                DehazeProcessor dhz({b.c.pd, b.c.dev, b.c.qf}, 1);
                for (int r = 0; r <= reps; ++r) {
                    upload();
                    b.phase.clear();
                    b.open();
                    if (!dhz.recordEstimate(b.cmd, std::uint32_t(W), std::uint32_t(H), {image.i, image.v}, dp, 0, b.hook()))
                        throw std::runtime_error("dehaze estimate");
                    double e = b.close();
                    b.open();
                    if (!dhz.recordApply(b.cmd, {image.i, image.v})) throw std::runtime_error("dehaze apply");
                    double a = b.close();
                    if (split) e = b.phase["dhz_down"] + b.phase["dhz_air"] + b.phase["dhz_m"] + b.phase["dhz_ab"] + b.phase["dhz_gf"];
                    if (r > 0) {
                        analyseMs.push_back(e);
                        applyMs.push_back(a);
                        for (const auto& [k, ms] : b.phase) runs[k].push_back(ms);
                    }
                }
                const auto st = dhz.readStats();
                std::printf("  %-11s estimate %6.2f  standalone apply %6.2f ms  (small %ux%u, w1 %u w2 %u)  scratch %.0f MB\n",
                            v.c_str(), median(analyseMs), median(applyMs), st.smallWidth, st.smallHeight, st.w1, st.w2,
                            double(dhz.deviceBytes()) / 1048576.0);
                std::printf("           ");
                for (const char* k : {"dhz_down", "dhz_air", "dhz_m", "dhz_ab", "dhz_gf"})
                    if (runs.count(k)) std::printf(" %s %.2f", k, median(runs[k]));
                std::printf("\n");
                continue;
            }
            const bool withDehaze = v.find("+dhz") != std::string::npos;
            const std::string base = withDehaze ? v.substr(0, v.find('+')) : v;
            DehazeProcessor dhz({b.c.pd, b.c.dev, b.c.qf}, 1);
            DehazeView view{};
            LlfConfig cfg{};
            cfg.halfPyramid = base != "full32" && base != "quarter32";
            cfg.baseLevel = base == "half" ? 1u : (base == "quarter" || base == "quarter32") ? 2u : 0u;
            LocalLaplacianProcessor proc({b.c.pd, b.c.dev, b.c.qf}, cfg, 1);
            for (int r = 0; r <= reps; ++r) {
                upload();
                b.phase.clear();
                const auto t0 = Clock::now();
                b.open();
                LlfAnalyseInfo ai{};
                ai.commandBuffer = b.cmd;
                ai.width = std::uint32_t(W);
                ai.height = std::uint32_t(H);
                ai.image = {image.i, image.v};
                ai.hook = b.hook();
                if (withDehaze) {
                    if (!dhz.recordEstimate(b.cmd, std::uint32_t(W), std::uint32_t(H), {image.i, image.v}, dp, 0, ai.hook))
                        throw std::runtime_error("dehaze estimate");
                    view = dhz.view();
                    ai.dehaze = &view;
                    ai.commandBuffer = b.cmd;  // the hook may have switched buffers
                }
                if (!proc.recordAnalyse(ai)) throw std::runtime_error("analyse");
                double a = b.close();
                const LlfPlan plan = llfPlan(proc.readStats(), params);
                anchors = plan.anchors;
                b.open();
                LlfApplyInfo pi{};
                pi.commandBuffer = b.cmd;
                pi.width = std::uint32_t(W);
                pi.height = std::uint32_t(H);
                pi.target = {image.i, image.v};
                pi.plan = plan;
                pi.hook = b.hook();
                if (withDehaze) pi.dehaze = &view;
                if (!proc.recordApply(pi)) throw std::runtime_error("apply");
                double p = b.close();
                const double wall = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                if (split) {  // sum of the per-group submissions
                    a = b.phase["prep"] + b.phase["gauss"] + b.phase["readback"] + b.phase["dhz_down"] +
                        b.phase["dhz_air"] + b.phase["dhz_m"] + b.phase["dhz_ab"] + b.phase["dhz_gf"];
                    p = 0;
                    for (const auto& [k, ms] : b.phase)
                        if (k.rfind("dhz", 0) != 0 && k != "prep" && k != "gauss" && k != "readback") p += ms;
                }
                if (r > 0) {
                    analyseMs.push_back(a);
                    applyMs.push_back(p);
                    totalWall.push_back(wall);
                    for (const auto& [k, ms] : b.phase) runs[k].push_back(ms);
                }
            }
            scratch = proc.deviceBytes();
            std::printf("  %-11s K %2u  analyse %7.2f  apply %8.2f  total %8.2f ms  (wall %.1f)  scratch %.0f MB\n",
                        v.c_str(), anchors, median(analyseMs), median(applyMs), median(analyseMs) + median(applyMs),
                        median(totalWall), double(scratch) / 1048576.0);
            std::printf("           ");
            for (const char* k : {"dhz_down", "dhz_air", "dhz_m", "dhz_ab", "dhz_gf", "prep", "gauss", "readback", "remap0", "acc0",
                                  "pyramid", "collapse", "apply"})
                if (runs.count(k)) std::printf(" %s %.2f", k, median(runs[k]));
            std::printf("\n");
        }
        vktest::delImg(b.c.dev, image);
        vktest::delBuf(b.c.dev, staging);
    }
    return 0;
}
