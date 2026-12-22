// Frame-to-frame stability of the viewfinder / video Dynamic Range path (dehaze + local Laplacian, each frame
// applied with the plan of the slot's previous frame), on a sequence of consecutive frames of one scene.
//
//   local_laplacian_sequence --dir DIR --size W H [--frames N] [--slots 3] [--target 9] [--dehaze 0.15 0.2]
//       [--shot 0] [--read 0] [--ramp 0] [--osc AMP PERIOD] [--static] [--shift PX] [--smooth TAU_S] [--fps 30] [--csv]
//
// DIR holds f00.f16, f01.f16 ... (RGBA16F, white-balanced camera RGB, sensor white at 1). --static repeats
// frame 0 with new noise on every frame; --shot / --read add sensor noise (variance shot x + read^2, signal in
// sensor white units); --ramp: exposure drift in stops per frame; --osc: AE hunting, amplitude (stops) and period
// (frames). --smooth TAU: temporal smoothing time constant in seconds (0 = off, the library default of a still).
// Prints per frame the statistics the plan comes from, the plan, the dehaze airlight, and the gain the stage
// applied to a grid of patches (output minus input, mean log2 luminance), then the frame-to-frame jitter in
// stops: a visible flicker is roughly > 0.02 - 0.03 EV.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "local_tone/Dehaze.h"
#include "local_tone/LocalLaplacian.h"
#include "vk_test_common.hpp"

namespace {
using namespace rawr::local_tone;

std::uint16_t toHalf(float f) {
    std::uint32_t x;
    std::memcpy(&x, &f, 4);
    const std::uint32_t sign = (x >> 16) & 0x8000u;
    int e = int((x >> 23) & 0xffu) - 127 + 15;
    std::uint32_t m = x & 0x7fffffu;
    if (e <= 0) return std::uint16_t(sign);
    if (e >= 31) return std::uint16_t(sign | 0x7c00u);
    return std::uint16_t(sign | ((std::uint32_t(e) << 10) + ((m + 0x1000u) >> 13)));
}

struct Series {
    std::vector<double> v;
    void add(double x) { v.push_back(x); }
    // frame-to-frame |delta| statistics and the standard deviation
    void report(const char* name, int skip) const {
        if (int(v.size()) <= skip + 1) return;
        std::vector<double> d;
        double mean = 0;
        int n = 0;
        for (std::size_t i = std::size_t(skip); i < v.size(); ++i, ++n) mean += v[i];
        mean /= n;
        double var = 0;
        for (std::size_t i = std::size_t(skip); i < v.size(); ++i) var += (v[i] - mean) * (v[i] - mean);
        for (std::size_t i = std::size_t(skip) + 1; i < v.size(); ++i) d.push_back(std::abs(v[i] - v[i - 1]));
        std::sort(d.begin(), d.end());
        std::printf("  %-22s mean %9.4f  std %8.4f  |d| median %8.4f  p95 %8.4f  max %8.4f\n", name, mean,
                    std::sqrt(var / n), d[d.size() / 2], d[std::size_t(0.95 * double(d.size() - 1))], d.back());
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::string dir;
    int W = 0, H = 0, frames = 0, slots = 3;
    float target = 9.0f, dhzStrength = 0.15f, dhzDistance = 0.2f;
    float shot = 0, read = 0, shift = 0, ramp = 0, oscAmp = 0, oscPeriod = 30, smooth = 0, fps = 30;
    bool stat = false, csv = false, fixedPlan = false;
    LlfPlan frozen{};
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--dir") dir = next();
        else if (a == "--size") { W = std::atoi(next().c_str()); H = std::atoi(next().c_str()); }
        else if (a == "--frames") frames = std::atoi(next().c_str());
        else if (a == "--slots") slots = std::atoi(next().c_str());
        else if (a == "--target") target = std::stof(next());
        else if (a == "--dehaze") { dhzStrength = std::stof(next()); dhzDistance = std::stof(next()); }
        else if (a == "--shot") shot = std::stof(next());
        else if (a == "--read") read = std::stof(next());
        else if (a == "--ramp") ramp = std::stof(next());
        else if (a == "--osc") { oscAmp = std::stof(next()); oscPeriod = std::stof(next()); }
        else if (a == "--shift") shift = std::stof(next());
        else if (a == "--static") stat = true;
        else if (a == "--smooth") smooth = std::stof(next());
        else if (a == "--fps") fps = std::stof(next());
        else if (a == "--csv") csv = true;
        else if (a == "--fixed-plan") fixedPlan = true;  // the exact path keeps frame 0's plan: content motion only
        else { std::fprintf(stderr, "unknown argument %s\n", a.c_str()); return 2; }
    }
    if (dir.empty() || W <= 0 || H <= 0) { std::fprintf(stderr, "usage: see the file header\n"); return 2; }
    std::vector<std::vector<float>> src;  // RGB floats
    for (int i = 0;; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "/f%02d.f16", i);
        std::ifstream f(dir + name, std::ios::binary);
        if (!f) break;
        std::vector<std::uint16_t> h(std::size_t(W) * H * 4);
        f.read(reinterpret_cast<char*>(h.data()), std::streamsize(h.size() * 2));
        if (!f) break;
        std::vector<float> rgb(std::size_t(W) * H * 3);
        for (std::size_t p = 0; p < std::size_t(W) * H; ++p)
            for (int c = 0; c < 3; ++c) rgb[p * 3 + std::size_t(c)] = vktest::halfToFloat(h[p * 4 + std::size_t(c)]);
        src.push_back(std::move(rgb));
        if (stat) break;
    }
    if (src.empty()) { std::fprintf(stderr, "no frames in %s\n", dir.c_str()); return 1; }
    if (frames <= 0) frames = int(src.size());

    auto c = vktest::ctx();
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = c.qf;
    VkCommandPool pool{};
    vktest::ck(vkCreateCommandPool(c.dev, &pi, nullptr, &pool), "pool");
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = pool;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd{};
    vktest::ck(vkAllocateCommandBuffers(c.dev, &ai, &cmd), "cmd");

    const VkDeviceSize bytes = VkDeviceSize(W) * H * 8;
    const VkMemoryPropertyFlags hostVisible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    struct SlotRes {
        vktest::Img image;
        vktest::Buf staging;
        void* mapped = nullptr;
        bool used = false;
    };
    const std::size_t nrt = std::size_t(std::max(1, slots));  // realtime slots; res[nrt] runs the exact path
    std::vector<SlotRes> res(nrt + 1);
    for (auto& r : res) {
        r.image = vktest::mkImg(c.pd, c.dev, std::uint32_t(W), std::uint32_t(H), VK_FORMAT_R16G16B16A16_SFLOAT,
                                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        r.staging = vktest::mkBuf(c.pd, c.dev, bytes,
                                  VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, hostVisible);
        vktest::ck(vkMapMemory(c.dev, r.staging.m, 0, bytes, 0, &r.mapped), "map");
    }
    LlfConfig cfg{};
    cfg.baseLevel = 2;  // the app's Dynamic Range config
    const rawr::vk::GpuContext gpu{c.pd, c.dev, c.qf};
    auto llfOwner = std::make_unique<LocalLaplacianProcessor>(gpu, cfg, std::uint32_t(res.size()));
    auto dhzOwner = std::make_unique<DehazeProcessor>(gpu, std::uint32_t(res.size()));
    auto& llf = *llfOwner;
    auto& dhz = *dhzOwner;
    LlfParams params{};
    params.target = target;
    LlfSmoothing smoothing{};
    smoothing.timeConstant = smooth;
    LlfStatsFilter filter(smoothing);
    DehazeParams dp{};
    dp.strength = dhzStrength;
    dp.distance = dhzDistance;
    const DehazeParams exact = dp;  // the airlight / t_min wobble is < 0.002 EV: no smoothing
    const auto luma = kAp1Luma;

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {std::uint32_t(W), std::uint32_t(H), 1};
    const auto begin = [&] {
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cmd, &bi);
    };
    const auto submit = [&] {
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vktest::ck(vkQueueSubmit(c.q, 1, &si, VK_NULL_HANDLE), "submit");
        vktest::ck(vkQueueWaitIdle(c.q), "wait");
    };
    const auto uploadCmd = [&](SlotRes& r) {  // staging -> image, visible to compute
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = r.used ? VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT : 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = r.used ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = r.image.i;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
        vkCmdCopyBufferToImage(cmd, r.staging.b, r.image.i, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0,
                             nullptr, 0, nullptr);
        r.used = true;
    };

    constexpr int kGx = 6, kGy = 4;
    // Mean log2 luminance gain (output - input) on a grid of patches.
    const auto patchGains = [&](const std::uint16_t* out, const std::vector<std::uint16_t>& inHalf) {
        const auto lum = [&](const std::uint16_t* p) {
            return std::log2(std::max(1e-4f, luma[0] * vktest::halfToFloat(p[0]) + luma[1] * vktest::halfToFloat(p[1]) +
                                                 luma[2] * vktest::halfToFloat(p[2])));
        };
        std::vector<double> gains(kGx * kGy);
        for (int gy = 0; gy < kGy; ++gy)
            for (int gx = 0; gx < kGx; ++gx) {
                double sum = 0;
                long cnt = 0;
                for (int y = gy * H / kGy; y < (gy + 1) * H / kGy; ++y)
                    for (int x = gx * W / kGx; x < (gx + 1) * W / kGx; ++x, ++cnt) {
                        const std::size_t p = (std::size_t(y) * W + std::size_t(x)) * 4;
                        sum += lum(out + p) - lum(inHalf.data() + p);
                    }
                gains[std::size_t(gy * kGx + gx)] = sum / double(cnt);
            }
        return gains;
    };

    std::vector<Series> gainSeries(kGx * kGy), errSeries(kGx * kGy), exactSeries(kGx * kGy);
    Series sLo, sHi, sRange, sBeta, sDelta, sA, sDmax, sTmin, sErrMean;
    std::mt19937 rng(12345);
    std::normal_distribution<float> gauss(0.0f, 1.0f);
    std::vector<bool> analysed(nrt, false);
    int sx = 0, sy = 0;
    const int skip = int(nrt) + 2;
    if (csv) std::printf("frame,lo,hi,range,K,beta,delta,A,dmax,tmin,meanErrEv\n");
    for (int n = 0; n < frames; ++n) {
        const std::size_t sl = std::size_t(n) % nrt;
        auto& r = res[sl];
        const auto& base = src[stat ? 0 : std::size_t(n) % src.size()];
        const float g = std::exp2(ramp * float(n) + oscAmp * std::sin(6.2831853f * float(n) / oscPeriod));
        // hand motion: the scene shifts by a random walk of whole pixels (std `shift` px per frame, clamped)
        if (shift > 0) {
            sx = std::clamp(sx + int(std::lround(gauss(rng) * shift)), -W / 20, W / 20);
            sy = std::clamp(sy + int(std::lround(gauss(rng) * shift)), -H / 20, H / 20);
        }
        std::vector<std::uint16_t> inHalf(std::size_t(W) * H * 4);
        for (std::size_t p = 0; p < std::size_t(W) * H; ++p) {
            const int px = std::clamp(int(p % std::size_t(W)) + sx, 0, W - 1),
                      py = std::clamp(int(p / std::size_t(W)) + sy, 0, H - 1);
            for (int ch = 0; ch < 3; ++ch) {
                float v = base[(std::size_t(py) * W + std::size_t(px)) * 3 + std::size_t(ch)] * g;
                if (shot > 0 || read > 0) v = std::max(0.0f, v + std::sqrt(shot * v + read * read) * gauss(rng));
                inHalf[p * 4 + std::size_t(ch)] = toHalf(v);
            }
            inHalf[p * 4 + 3] = 0x3c00;
        }
        std::memcpy(r.mapped, inHalf.data(), inHalf.size() * 2);

        // The stage's realtime order (DynamicRangeStage::recordRealtime), the slot's previous frame completed.
        begin();
        uploadCmd(r);
        LlfStats raw{};
        LlfPlan plan{};
        bool havePlan = false;
        if (analysed[sl]) {
            raw = llf.readStats(std::uint32_t(sl));
            if (raw.valid) {
                const LlfStats used = smooth > 0 ? filter.update(raw, 1.0f / fps) : raw;
                plan = llfPlan(used, params);
                havePlan = true;
            } else {
                filter.reset();
            }
        }
        DehazeStats dstat{};
        if (dhzStrength > 0) dstat = dhz.readStats(std::uint32_t(sl));
        DehazeView view{};
        const ImageRef image{r.image.i, r.image.v};
        if (dhzStrength > 0 && dhz.recordEstimate(cmd, std::uint32_t(W), std::uint32_t(H), image, dp, std::uint32_t(sl)))
            view = dhz.view(std::uint32_t(sl));
        LlfAnalyseInfo an{};
        an.commandBuffer = cmd;
        an.width = std::uint32_t(W);
        an.height = std::uint32_t(H);
        an.image = image;
        an.luma = luma;
        an.dehaze = view.coefficients ? &view : nullptr;
        an.slot = std::uint32_t(sl);
        analysed[sl] = llf.recordAnalyse(an);
        bool applied = false;
        if (analysed[sl] && havePlan) {
            LlfApplyInfo ap{};
            ap.commandBuffer = cmd;
            ap.width = an.width;
            ap.height = an.height;
            ap.target = image;
            ap.plan = plan;
            ap.dehaze = an.dehaze;
            ap.slot = an.slot;
            applied = llf.recordApply(ap);
        }
        if (view.coefficients && !applied) dhz.recordApply(cmd, image, std::uint32_t(sl));
        vkCmdCopyImageToBuffer(cmd, r.image.i, VK_IMAGE_LAYOUT_GENERAL, r.staging.b, 1, &copy);
        submit();
        const auto gains = patchGains(static_cast<const std::uint16_t*>(r.mapped), inHalf);

        // The same frame through the exact path (a still's: its own statistics, no smoothing, no lag).
        auto& e = res[nrt];
        std::memcpy(e.mapped, inHalf.data(), inHalf.size() * 2);
        begin();
        uploadCmd(e);
        const ImageRef eimage{e.image.i, e.image.v};
        DehazeView eview{};
        if (dhzStrength > 0 && dhz.recordEstimate(cmd, std::uint32_t(W), std::uint32_t(H), eimage, exact, std::uint32_t(nrt)))
            eview = dhz.view(std::uint32_t(nrt));
        LlfAnalyseInfo ea = an;
        ea.image = eimage;
        ea.dehaze = eview.coefficients ? &eview : nullptr;
        ea.slot = std::uint32_t(nrt);
        llf.recordAnalyse(ea);
        submit();
        begin();
        LlfApplyInfo eap{};
        eap.commandBuffer = cmd;
        eap.width = ea.width;
        eap.height = ea.height;
        eap.target = eimage;
        eap.plan = llfPlan(llf.readStats(std::uint32_t(nrt)), params);
        if (fixedPlan) {
            if (n == 0) frozen = eap.plan;
            eap.plan = frozen;
        }
        eap.dehaze = ea.dehaze;
        eap.slot = ea.slot;
        llf.recordApply(eap);
        vkCmdCopyImageToBuffer(cmd, e.image.i, VK_IMAGE_LAYOUT_GENERAL, e.staging.b, 1, &copy);
        submit();
        const auto exactGains = patchGains(static_cast<const std::uint16_t*>(e.mapped), inHalf);

        double errMean = 0;
        for (std::size_t k = 0; k < gains.size(); ++k) errMean += gains[k] - exactGains[k];
        errMean /= double(gains.size());
        if (csv)
            std::printf("%d,%.4f,%.4f,%.4f,%u,%.4f,%.4f,%.5f,%.4f,%.5f,%.4f%s\n", n, raw.lo, raw.hi, raw.baseRange,
                        plan.anchors, plan.beta, plan.delta, dstat.airlight[0], dstat.distanceMax, dstat.tmin, errMean,
                        applied ? "" : "  (no plan)");
        if (n >= skip && applied) {
            sLo.add(raw.lo);
            sHi.add(raw.hi);
            sRange.add(std::log2(std::max(raw.baseRange, 1e-3f)));
            sBeta.add(plan.beta);
            sDelta.add(plan.delta);
            sA.add(std::log2(std::max(dstat.airlight[0], 1e-6f)));
            sDmax.add(dstat.distanceMax);
            sTmin.add(dstat.tmin);
            sErrMean.add(errMean);
            for (std::size_t k = 0; k < gains.size(); ++k) {
                gainSeries[k].add(gains[k]);
                errSeries[k].add(gains[k] - exactGains[k]);
                exactSeries[k].add(exactGains[k]);
            }
        }
    }
    std::printf("frames %d, slots %zu (plan lag %zu), %dx%d, target %.1f, dehaze %.2f/%.2f, smoothing %.2f s at %.0f fps\n",
                frames, nrt, nrt, W, H, target, dhzStrength, dhzDistance, smooth, fps);
    std::printf("measured per frame (stops unless noted), frame-to-frame |d| = jitter:\n");
    sLo.report("lo (0.1%)", 0);
    sHi.report("hi (99.9%)", 0);
    sRange.report("log2 base range", 0);
    sBeta.report("beta applied", 0);
    sDelta.report("anchor spacing delta", 0);
    sA.report("log2 airlight A", 0);
    sDmax.report("distance_max (nats)", 0);
    sTmin.report("t_min", 0);
    const auto worst = [](const std::vector<Series>& all, const char* name) {
        double p95 = 0, mx = 0, sd = 0;
        for (const auto& s : all) {
            std::vector<double> d;
            for (std::size_t i = 1; i < s.v.size(); ++i) d.push_back(std::abs(s.v[i] - s.v[i - 1]));
            if (d.empty()) continue;
            std::sort(d.begin(), d.end());
            double mean = 0;
            for (double v : s.v) mean += v;
            mean /= double(s.v.size());
            double var = 0;
            for (double v : s.v) var += (v - mean) * (v - mean);
            p95 = std::max(p95, d[std::size_t(0.95 * double(d.size() - 1))]);
            mx = std::max(mx, d.back());
            sd = std::max(sd, std::sqrt(var / double(s.v.size())));
        }
        std::printf("  %-34s worst patch: std %.4f EV  |d| p95 %.4f  max %.4f   (visible: > 0.02 - 0.03)\n", name, sd, p95, mx);
    };
    sErrMean.report("mean (realtime - exact) gain", 0);
    worst(errSeries, "realtime minus exact gain");
    worst(gainSeries, "realtime gain (incl. content motion)");
    worst(exactSeries, "exact (still) gain, same frames");
    llfOwner.reset();
    dhzOwner.reset();
    for (auto& r : res) {
        vkUnmapMemory(c.dev, r.staging.m);
        vktest::delBuf(c.dev, r.staging);
        vktest::delImg(c.dev, r.image);
    }
    vkDestroyCommandPool(c.dev, pool, nullptr);
    vktest::delCtx(c);
    return 0;
}
