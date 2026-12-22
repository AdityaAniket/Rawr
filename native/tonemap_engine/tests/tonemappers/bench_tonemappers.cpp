// Phone timing of the tone mappers (tonemappers_bench.comp): GPU time per 2048 x 1536 frame for each tone
// mapper per pixel, a baked tone table (33^3 / 65^3), with and without the screen fit and a Look LUT.
// Usage: bench_tonemappers tonemappers_bench.spv [rounds]. Configurations are interleaved over the rounds so
// clock changes spread over all of them; reports the median dispatch time per configuration.
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../gpu/ComputeRunner.h"
#include "tonemap/color/ColorSpace.h"
#include "tonemap/tonemappers/BaseCurve.h"
#include "tonemap/tonemappers/FilmicRgb.h"
#include "tonemap/tonemappers/ProfileCurve.h"
#include "tonemap/tonemappers/Sigmoid.h"

using namespace tonemap;
using gputest::ck;

namespace {
constexpr uint32_t W = 2048, H = 1536;

struct Vk {
    VkInstance inst{};
    VkPhysicalDevice pd{};
    VkDevice dev{};
    VkQueue q{};
    uint32_t qf = 0;
    VkCommandPool pool{};
    float tsPeriod = 1;
};

uint16_t f2h(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t s = (x >> 16) & 0x8000u;
    int e = int((x >> 23) & 0xff) - 127 + 15;
    uint32_t m = x & 0x7fffffu;
    if (e <= 0) return uint16_t(s);
    if (e >= 31) return uint16_t(s | 0x7c00u);
    return uint16_t(s | (uint32_t(e) << 10) | ((m + 0x1000u) >> 13));
}

struct Buf {
    VkBuffer b{};
    VkDeviceMemory m{};
    void* p{};
};
Buf makeBuf(Vk& v, VkDeviceSize n) {
    Buf x;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = n;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    ck(vkCreateBuffer(v.dev, &bci, nullptr, &x.b), "buffer");
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(v.dev, x.b, &mr);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(v.pd, &mp);
    // device-local and mappable when the GPU has it (phones: unified memory), else plain host-visible
    int type = -1;
    for (VkMemoryPropertyFlags want : {VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
                                       VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)}) {
        for (uint32_t i = 0; i < mp.memoryTypeCount && type < 0; ++i)
            if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) type = int(i);
        if (type >= 0) break;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = uint32_t(type);
    ck(vkAllocateMemory(v.dev, &mai, nullptr, &x.m), "memory");
    ck(vkBindBufferMemory(v.dev, x.b, x.m, 0), "bind");
    ck(vkMapMemory(v.dev, x.m, 0, VK_WHOLE_SIZE, 0, &x.p), "map");
    return x;
}

Vk makeVk() {
    Vk v;
    uint32_t ec = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &ec, nullptr);
    std::vector<VkExtensionProperties> ex(ec);
    vkEnumerateInstanceExtensionProperties(nullptr, &ec, ex.data());
    std::vector<const char*> en;
    VkInstanceCreateFlags flags = 0;
    for (auto& e : ex)
        if (!std::strcmp(e.extensionName, "VK_KHR_portability_enumeration")) {
            en.push_back("VK_KHR_portability_enumeration");
            flags |= 0x00000001;
        }
    VkApplicationInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.flags = flags;
    ici.pApplicationInfo = &ai;
    ici.enabledExtensionCount = uint32_t(en.size());
    ici.ppEnabledExtensionNames = en.data();
    ck(vkCreateInstance(&ici, nullptr, &v.inst), "instance");
    uint32_t pc = 1;
    ck(vkEnumeratePhysicalDevices(v.inst, &pc, &v.pd), "devices");
    VkPhysicalDeviceProperties prop{};
    vkGetPhysicalDeviceProperties(v.pd, &prop);
    v.tsPeriod = prop.limits.timestampPeriod;
    std::printf("GPU %s\n", prop.deviceName);
    uint32_t qc = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(v.pd, &qc, nullptr);
    std::vector<VkQueueFamilyProperties> qp(qc);
    vkGetPhysicalDeviceQueueFamilyProperties(v.pd, &qc, qp.data());
    for (uint32_t i = 0; i < qc; ++i)
        if ((qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && qp[i].timestampValidBits) { v.qf = i; break; }
    uint32_t dc = 0;
    vkEnumerateDeviceExtensionProperties(v.pd, nullptr, &dc, nullptr);
    std::vector<VkExtensionProperties> de(dc);
    vkEnumerateDeviceExtensionProperties(v.pd, nullptr, &dc, de.data());
    std::vector<const char*> den;
    for (auto& e : de)
        if (!std::strcmp(e.extensionName, "VK_KHR_portability_subset")) den.push_back("VK_KHR_portability_subset");
    float pri = 1;
    VkDeviceQueueCreateInfo qi{};
    qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qi.queueFamilyIndex = v.qf;
    qi.queueCount = 1;
    qi.pQueuePriorities = &pri;
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qi;
    dci.enabledExtensionCount = uint32_t(den.size());
    dci.ppEnabledExtensionNames = den.data();
    ck(vkCreateDevice(v.pd, &dci, nullptr, &v.dev), "device");
    vkGetDeviceQueue(v.dev, v.qf, 0, &v.q);
    VkCommandPoolCreateInfo cpi{};
    cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpi.queueFamilyIndex = v.qf;
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ck(vkCreateCommandPool(v.dev, &cpi, nullptr, &v.pool), "pool");
    return v;
}

struct Config {
    std::string name;
    uint32_t mode, fit, look, lutSize;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: %s tonemappers_bench.spv [rounds]\n", argv[0]);
        return 2;
    }
    const int rounds = argc > 2 ? std::max(1, std::atoi(argv[2])) : 7;
    const auto spv = gputest::readSpv(argv[1]);
    Vk v = makeVk();

    // A photo-like frame: smooth gradients plus saturated patches, mid grey 0.18, highlights to ~16x.
    Buf in = makeBuf(v, VkDeviceSize(W) * H * 8), out = makeBuf(v, VkDeviceSize(W) * H * 4);
    {
        std::mt19937 rng(1);
        std::uniform_real_distribution<float> u(0.f, 1.f);
        auto* hp = static_cast<uint16_t*>(in.p);
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const float lum = 0.18f * std::exp2(-6.f + 10.f * (float(x) / W) + 0.3f * u(rng));
                const float sat = float(y) / H;
                const float r = lum * (1.f - sat * u(rng)), g = lum * (1.f - sat * u(rng)), b = lum * (1.f - sat * u(rng));
                const size_t i = size_t(y) * W + x;
                hp[4 * i] = f2h(r);
                hp[4 * i + 1] = f2h(g);
                hp[4 * i + 2] = f2h(b);
                hp[4 * i + 3] = f2h(1.f);
            }
    }
    // parameters: one buffer per tone mapper (the shader aliases binding 2)
    const size_t paramBytes = sizeof(tonemappers::profilecurve::ProfileCurveGpu);
    Buf prmSig = makeBuf(v, paramBytes), prmFm = makeBuf(v, paramBytes), prmBc = makeBuf(v, paramBytes),
        prmPc = makeBuf(v, paramBytes);
    namespace sg = tonemappers::sigmoid;
    namespace fm = tonemappers::filmic;
    namespace bc = tonemappers::basecurve;
    namespace pcv = tonemappers::profilecurve;
    {
        const auto g = sg::packGpu(sg::compile(sg::preset(sg::Preset::Default)));
        std::memcpy(prmSig.p, &g, sizeof g);
    }
    const fm::Compiled fmc = fm::compile(fm::Params{}, fm::Output::SRgb);
    const fm::FilmicGpu fmg = fm::packGpu(fmc);
    std::memcpy(prmFm.p, &fmg, sizeof fmg);
    {
        const auto g = bc::packGpu(bc::compile(bc::neutral()));
        std::memcpy(prmBc.p, &g, sizeof g);
    }
    {
        auto g = std::make_unique<pcv::ProfileCurveGpu>();
        pcv::packGpu(pcv::compile(pcv::Params{}), *g);
        std::memcpy(prmPc.p, g.get(), sizeof *g);
    }
    // fit matrices + tone table (65^3, smooth) + Look LUT (33^3)
    const uint32_t big = 65, look = 33;
    const size_t lutVec4 = size_t(big) * big * big + size_t(look) * look * look;
    Buf lut = makeBuf(v, 3 * 64 + lutVec4 * 16);
    {
        auto* f = static_cast<float*>(lut.p);
        std::memcpy(f, fmg.workToLms, 64);
        std::memcpy(f + 16, fmg.lmsToOutput, 64);
        std::memcpy(f + 32, fmg.outputToLms, 64);
        float* t = f + 48;
        auto fill = [&](uint32_t n, float* dst) {
            for (uint32_t b = 0; b < n; ++b)
                for (uint32_t g = 0; g < n; ++g)
                    for (uint32_t r = 0; r < n; ++r) {
                        float* o = dst + 4 * (r + n * (g + n * b));
                        o[0] = std::pow(r / float(n - 1), 2.2f);
                        o[1] = std::pow(g / float(n - 1), 2.2f);
                        o[2] = std::pow(b / float(n - 1), 2.2f);
                        o[3] = 1.f;
                    }
        };
        fill(big, t);
        fill(look, t + 4 * size_t(big) * big * big);
    }

    // pipeline layout: 4 storage buffers + push constants
    VkDescriptorSetLayoutBinding b[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dli{};
    dli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dli.bindingCount = 4;
    dli.pBindings = b;
    VkDescriptorSetLayout dsl{};
    ck(vkCreateDescriptorSetLayout(v.dev, &dli, nullptr, &dsl), "dsl");
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &dsl;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    VkPipelineLayout pl{};
    ck(vkCreatePipelineLayout(v.dev, &pli, nullptr, &pl), "pl");
    VkShaderModuleCreateInfo smi{};
    smi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smi.codeSize = spv.size() * 4;
    smi.pCode = spv.data();
    VkShaderModule sm{};
    ck(vkCreateShaderModule(v.dev, &smi, nullptr, &sm), "module");

    // descriptor sets, one per tone mapper parameter buffer
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16};
    VkDescriptorPoolCreateInfo dpi{};
    dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.maxSets = 4;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &ps;
    VkDescriptorPool dp{};
    ck(vkCreateDescriptorPool(v.dev, &dpi, nullptr, &dp), "dpool");
    VkDescriptorSet sets[4]{};
    const Buf* prm[4] = {&prmSig, &prmFm, &prmBc, &prmPc};
    for (int s = 0; s < 4; ++s) {
        VkDescriptorSetAllocateInfo dai{};
        dai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dai.descriptorPool = dp;
        dai.descriptorSetCount = 1;
        dai.pSetLayouts = &dsl;
        ck(vkAllocateDescriptorSets(v.dev, &dai, &sets[s]), "dset");
        VkDescriptorBufferInfo bi[4] = {{in.b, 0, VK_WHOLE_SIZE}, {out.b, 0, VK_WHOLE_SIZE}, {prm[s]->b, 0, VK_WHOLE_SIZE},
                                        {lut.b, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet w[4]{};
        for (uint32_t i = 0; i < 4; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = sets[s];
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[i].pBufferInfo = &bi[i];
        }
        vkUpdateDescriptorSets(v.dev, 4, w, 0, nullptr);
    }

    std::vector<Config> configs;
    const char* tm[] = {"no tonemap (copy+encode)", "sigmoid", "filmic rgb", "custom curve", "profile curve"};
    for (uint32_t m = 0; m <= 4; ++m)
        for (uint32_t fit = 0; fit <= 1; ++fit)
            for (uint32_t lk = 0; lk <= 1; ++lk) configs.push_back({tm[m], m, fit, lk, big});
    for (uint32_t n : {33u, 65u})
        for (uint32_t fit = 0; fit <= 1; ++fit)
            for (uint32_t lk = 0; lk <= 1; ++lk)
                configs.push_back({std::string("baked table ") + std::to_string(n) + "^3", 5u, fit, lk, n});

    std::vector<VkPipeline> pipes;
    for (const auto& c : configs) {
        const uint32_t spec[3] = {c.mode, c.fit, c.look};
        const VkSpecializationMapEntry me[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
        VkSpecializationInfo si{3, me, 12, spec};
        VkComputePipelineCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = sm;
        cpci.stage.pName = "main";
        cpci.stage.pSpecializationInfo = &si;
        cpci.layout = pl;
        VkPipeline p{};
        ck(vkCreateComputePipelines(v.dev, VK_NULL_HANDLE, 1, &cpci, nullptr, &p), "pipeline");
        pipes.push_back(p);
    }

    constexpr uint32_t kReps = 10;  // timed dispatches per configuration per round
    VkQueryPoolCreateInfo qpi{};
    qpi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpi.queryCount = 2 * kReps;
    VkQueryPool qp{};
    ck(vkCreateQueryPool(v.dev, &qpi, nullptr, &qp), "query pool");
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = v.pool;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb{};
    ck(vkAllocateCommandBuffers(v.dev, &cai, &cb), "cb");

    std::vector<std::vector<double>> times(configs.size());
    for (int round = 0; round < rounds + 1; ++round) {  // round 0 warms up
        for (size_t ci = 0; ci < configs.size(); ++ci) {
            const auto& c = configs[ci];
            const uint32_t pcv[4] = {W, H, c.lutSize, uint32_t(size_t(big) * big * big)};
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            ck(vkBeginCommandBuffer(cb, &bi), "begin");
            vkCmdResetQueryPool(cb, qp, 0, 2 * kReps);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[ci]);
            const int s = c.mode >= 1 && c.mode <= 4 ? int(c.mode) - 1 : 0;
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &sets[s], 0, nullptr);
            vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pcv);
            for (uint32_t r = 0; r < kReps; ++r) {
                VkMemoryBarrier mb{};
                mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb,
                                     0, nullptr, 0, nullptr);
                vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 2 * r);
                vkCmdDispatch(cb, (W + 7) / 8, (H + 15) / 16, 1);
                vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 2 * r + 1);
            }
            ck(vkEndCommandBuffer(cb), "end");
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cb;
            ck(vkQueueSubmit(v.q, 1, &si, VK_NULL_HANDLE), "submit");
            ck(vkQueueWaitIdle(v.q), "wait");
            uint64_t ts[2 * kReps];
            ck(vkGetQueryPoolResults(v.dev, qp, 0, 2 * kReps, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
               "query");
            if (round == 0) continue;
            for (uint32_t r = 0; r < kReps; ++r) times[ci].push_back(double(ts[2 * r + 1] - ts[2 * r]) * v.tsPeriod * 1e-6);
        }
    }
    std::printf("%-26s %8s %8s %8s %8s   (ms per %ux%u frame, median)\n", "tone mapper", "plain", "+look", "+fit",
                "+fit+look", W, H);
    for (size_t ci = 0; ci < configs.size(); ci += 4) {
        std::printf("%-26s", configs[ci].name.c_str());
        for (size_t k = 0; k < 4; ++k) {
            auto t = times[ci + k];
            std::sort(t.begin(), t.end());
            std::printf(" %8.3f", t[t.size() / 2]);
        }
        std::printf("\n");
    }
    std::printf("BENCH_TONEMAPPERS_DONE\n");
    return 0;
}
