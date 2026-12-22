// GPU look stage (shaders/look/look_stage.glsl via tests/look/look_stage_test.comp) vs the C++ modules
// (gamutlimit::apply -> colorequal::apply, and pixelStageDi). Errors reported relative (linear) and in 8-bit codes
// after RAWR NTRL (what the user sees).
// Usage: tonemap_look_stage_gpu_test look_stage_test.spv rawr_ntrl.cube
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "tonemap/look/LookPixelStage.h"
#include "tonemap/lut/Lut3D.h"

using namespace tonemap;
using namespace tonemap::look;

namespace {

void ck(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(what) + " failed: " + std::to_string(r));
}

struct Gpu {
    VkInstance inst{};
    VkPhysicalDevice pd{};
    VkDevice dev{};
    VkQueue q{};
    uint32_t qf = 0;
    VkCommandPool pool{};
    VkDescriptorSetLayout dsl{};
    VkPipelineLayout pl{};
    VkPipeline pipe{};
    VkDescriptorPool dp{};
    VkDescriptorSet ds{};
    struct Buf { VkBuffer b{}; VkDeviceMemory m{}; void* p{}; VkDeviceSize n = 0; } in, out, stage;

    explicit Gpu(const std::vector<uint32_t>& spv, size_t maxPx) {
        uint32_t ec = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &ec, nullptr);
        std::vector<VkExtensionProperties> ex(ec);
        vkEnumerateInstanceExtensionProperties(nullptr, &ec, ex.data());
        std::vector<const char*> en;
        VkInstanceCreateFlags flags = 0;
        for (auto& e : ex)
            if (!std::strcmp(e.extensionName, "VK_KHR_portability_enumeration")) {
                en.push_back("VK_KHR_portability_enumeration");
                flags |= 0x00000001;  // VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR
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
        ck(vkCreateInstance(&ici, nullptr, &inst), "instance");
        uint32_t pc = 1;
        ck(vkEnumeratePhysicalDevices(inst, &pc, &pd), "devices");
        uint32_t qc = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, nullptr);
        std::vector<VkQueueFamilyProperties> qp(qc);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, qp.data());
        for (uint32_t i = 0; i < qc; ++i)
            if (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qf = i; break; }
        uint32_t dc = 0;
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &dc, nullptr);
        std::vector<VkExtensionProperties> de(dc);
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &dc, de.data());
        std::vector<const char*> den;
        for (auto& e : de)
            if (!std::strcmp(e.extensionName, "VK_KHR_portability_subset")) den.push_back("VK_KHR_portability_subset");
        float pri = 1;
        VkDeviceQueueCreateInfo qi{};
        qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qi.queueFamilyIndex = qf;
        qi.queueCount = 1;
        qi.pQueuePriorities = &pri;
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qi;
        dci.enabledExtensionCount = uint32_t(den.size());
        dci.ppEnabledExtensionNames = den.data();
        ck(vkCreateDevice(pd, &dci, nullptr, &dev), "device");
        vkGetDeviceQueue(dev, qf, 0, &q);
        VkCommandPoolCreateInfo cpi{};
        cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpi.queueFamilyIndex = qf;
        cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        ck(vkCreateCommandPool(dev, &cpi, nullptr, &pool), "pool");
        in = buf(maxPx * 16);
        out = buf(maxPx * 16);
        stage = buf(sizeof(LookPixelStageGpu));
        VkDescriptorSetLayoutBinding b[3]{};
        for (uint32_t i = 0; i < 3; ++i) {
            b[i].binding = i;
            b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            b[i].descriptorCount = 1;
            b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo dli{};
        dli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dli.bindingCount = 3;
        dli.pBindings = b;
        ck(vkCreateDescriptorSetLayout(dev, &dli, nullptr, &dsl), "dsl");
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
        VkPipelineLayoutCreateInfo pli{};
        pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &dsl;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pcr;
        ck(vkCreatePipelineLayout(dev, &pli, nullptr, &pl), "pl");
        VkShaderModuleCreateInfo smi{};
        smi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smi.codeSize = spv.size() * 4;
        smi.pCode = spv.data();
        VkShaderModule sm{};
        ck(vkCreateShaderModule(dev, &smi, nullptr, &sm), "module");
        VkComputePipelineCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = sm;
        cpci.stage.pName = "main";
        cpci.layout = pl;
        ck(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipe), "pipeline");
        vkDestroyShaderModule(dev, sm, nullptr);
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
        VkDescriptorPoolCreateInfo dpi{};
        dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpi.maxSets = 1;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &ps;
        ck(vkCreateDescriptorPool(dev, &dpi, nullptr, &dp), "dpool");
        VkDescriptorSetAllocateInfo dai{};
        dai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dai.descriptorPool = dp;
        dai.descriptorSetCount = 1;
        dai.pSetLayouts = &dsl;
        ck(vkAllocateDescriptorSets(dev, &dai, &ds), "dset");
        VkDescriptorBufferInfo bi[3] = {{in.b, 0, VK_WHOLE_SIZE}, {out.b, 0, VK_WHOLE_SIZE}, {stage.b, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet w[3]{};
        for (uint32_t i = 0; i < 3; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = ds;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[i].pBufferInfo = &bi[i];
        }
        vkUpdateDescriptorSets(dev, 3, w, 0, nullptr);
    }
    Buf buf(VkDeviceSize n) {
        Buf x;
        x.n = n;
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = n;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        ck(vkCreateBuffer(dev, &bci, nullptr, &x.b), "buffer");
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(dev, x.b, &mr);
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(pd, &mp);
        uint32_t type = 0;
        const auto want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
            if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) { type = i; break; }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = type;
        ck(vkAllocateMemory(dev, &mai, nullptr, &x.m), "memory");
        ck(vkBindBufferMemory(dev, x.b, x.m, 0), "bind");
        ck(vkMapMemory(dev, x.m, 0, VK_WHOLE_SIZE, 0, &x.p), "map");
        return x;
    }
    std::vector<color::Vec3> run(const std::vector<color::Vec3>& px, const LookPixelStageGpu& st, uint32_t diMode) {
        auto* src = static_cast<float*>(in.p);
        for (size_t i = 0; i < px.size(); ++i) {
            src[i * 4] = px[i][0];
            src[i * 4 + 1] = px[i][1];
            src[i * 4 + 2] = px[i][2];
            src[i * 4 + 3] = 1.f;
        }
        std::memcpy(stage.p, &st, sizeof st);
        VkCommandBufferAllocateInfo cai{};
        cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool = pool;
        cai.commandBufferCount = 1;
        VkCommandBuffer cb{};
        ck(vkAllocateCommandBuffers(dev, &cai, &cb), "cb");
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        vkBeginCommandBuffer(cb, &bi);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
        const uint32_t pcv[2] = {uint32_t(px.size()), diMode};
        vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pcv);
        vkCmdDispatch(cb, (uint32_t(px.size()) + 63) / 64, 1, 1);
        vkEndCommandBuffer(cb);
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        ck(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE), "submit");
        ck(vkQueueWaitIdle(q), "wait");
        vkFreeCommandBuffers(dev, pool, 1, &cb);
        std::vector<color::Vec3> o(px.size());
        const auto* dst = static_cast<const float*>(out.p);
        for (size_t i = 0; i < px.size(); ++i) o[i] = {dst[i * 4], dst[i * 4 + 1], dst[i * 4 + 2]};
        return o;
    }
    ~Gpu() {
        for (Buf* b : {&in, &out, &stage}) {
            if (b->b) vkDestroyBuffer(dev, b->b, nullptr);
            if (b->m) vkFreeMemory(dev, b->m, nullptr);
        }
        if (dp) vkDestroyDescriptorPool(dev, dp, nullptr);
        if (pipe) vkDestroyPipeline(dev, pipe, nullptr);
        if (pl) vkDestroyPipelineLayout(dev, pl, nullptr);
        if (dsl) vkDestroyDescriptorSetLayout(dev, dsl, nullptr);
        if (pool) vkDestroyCommandPool(dev, pool, nullptr);
        if (dev) vkDestroyDevice(dev, nullptr);
        if (inst) vkDestroyInstance(inst, nullptr);
    }
};

std::vector<uint32_t> readSpv(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error(std::string("cannot open ") + path);
    std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> w(bytes.size() / 4);
    std::memcpy(w.data(), bytes.data(), w.size() * 4);
    return w;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("usage: %s look_stage_test.spv rawr_ntrl.cube\n", argv[0]);
        return 2;
    }
    const lut::Lut3D ntrl = lut::parseCubeFile(argv[2], 65);
    Gpu gpu(readSpv(argv[1]), 1 << 16);

    // Inputs: real colours (inside sRGB, 1/64..16 x grey), saturated Rec.2020 colours, greys, near black.
    std::mt19937 rng(9);
    std::uniform_real_distribution<float> u(0.f, 1.f);
    const auto s2w = color::linearGamutMatrix(color::Gamut::SRgbRec709, color::Gamut::Rec2020);
    std::vector<color::Vec3> lin;
    for (int i = 0; i < 20000; ++i) {
        const float lum = 0.18f * std::exp2(-6.f + 10.f * u(rng));
        lin.push_back(color::applyMatrix(s2w, {lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng)), lum * (0.2f + 0.8f * u(rng))}));
    }
    for (int i = 0; i < 8000; ++i) {
        const float lum = 0.18f * std::exp2(-6.f + 10.f * u(rng));
        color::Vec3 c{u(rng), u(rng), u(rng)};
        c[i % 3] = 0.f;  // on the Rec.2020 gamut boundary
        lin.push_back({c[0] * lum, c[1] * lum, c[2] * lum});
    }
    for (int i = 0; i <= 200; ++i) {
        const float g = 0.18f * std::exp2(-10.f + 16.f * i / 200.f);
        lin.push_back({g, g, g});
    }
    lin.push_back({0, 0, 0});
    lin.push_back({1e-6f, 2e-6f, 0});

    // Looks: equalizer edits (with and without the colour limit), random node sets.
    std::vector<std::pair<std::string, LookParams>> looks;
    { LookParams l; l.colorEqualizer.sat[colorequal::Blue] = 1.3f; looks.push_back({"blue sat 1.3", l}); }
    { LookParams l; l.colorEqualizer.hue[colorequal::Green] = -20.f; looks.push_back({"green hue -20", l}); }
    { LookParams l; l.colorEqualizer.bright[colorequal::Orange] = 1.15f; looks.push_back({"orange bright 1.15", l}); }
    { LookParams l; l.colorEqualizer.sat[colorequal::Red] = 0.f; l.limit.on = false; looks.push_back({"red sat 0, limit off", l}); }
    { LookParams l; l.colorEqualizer.sat[colorequal::Cyan] = 2.f; l.limit.clip = false; l.limit.gamut = 2.5;
      looks.push_back({"cyan sat 2, limit no-clip 2.5", l}); }
    for (int k = 0; k < 6; ++k) {
        LookParams l;
        for (int n = 0; n < colorequal::kNodes; ++n) {
            l.colorEqualizer.hue[n] = -40.f + 80.f * u(rng);
            l.colorEqualizer.sat[n] = 0.4f + 1.2f * u(rng);
            l.colorEqualizer.bright[n] = 0.6f + 0.8f * u(rng);
        }
        l.colorEqualizer.hueShift = -10.f + 20.f * u(rng);
        l.colorEqualizer.smoothingHue = 0.3f + 1.5f * u(rng);
        looks.push_back({"random " + std::to_string(k), l});
    }

    for (auto& entry : looks) entry.second.equalizerPerPixel = true;  // the stage runs only for a per-pixel equalizer

    const auto toDwg = color::linearGamutMatrix(color::Gamut::Rec2020, color::Gamut::DaVinciWideGamut);
    auto codes = [&](color::Vec3 l) {  // what the user sees: NTRL of the colour
        l = color::applyMatrix(toDwg, l);
        for (float& v : l) v = std::max(v, 0.f);
        auto e = color::encodeTransfer(l, color::TransferFunction::DaVinciIntermediate);
        for (float& v : e) v = std::clamp(v, 0.f, 1.f);
        auto s = ntrl.sampleTetrahedral(e);
        for (float& v : s) v = std::clamp(v, 0.f, 1.f) * 255.f;
        return s;
    };
    int failures = 0;
    for (const auto& [name, look] : looks) {
        const auto st = packPixelStage(look);
        const auto gl = gamutlimit::prepare(look.limit);
        const auto ce = colorequal::prepare(look.colorEqualizer);
        const auto gpuOut = gpu.run(lin, st, 0);
        double maxCode = 0, maxRel = 0;
        int nonFinite = 0;
        for (size_t i = 0; i < lin.size(); ++i) {
            color::Vec3 ref = lin[i];
            if (!gamutlimit::isNeutral(look.limit)) ref = gamutlimit::apply(ref, gl);
            ref = colorequal::apply(ref, ce);
            const auto& g = gpuOut[i];
            if (!std::isfinite(g[0]) || !std::isfinite(g[1]) || !std::isfinite(g[2])) {
                if (std::isfinite(ref[0]) && std::isfinite(ref[1]) && std::isfinite(ref[2])) ++nonFinite;
                continue;
            }
            for (int c = 0; c < 3; ++c)
                maxRel = std::max(maxRel, std::fabs(double(g[c]) - ref[c]) / std::max(0.01, std::fabs(double(ref[c]))));
            const auto a = codes(ref), b = codes(g);
            for (int c = 0; c < 3; ++c) maxCode = std::max(maxCode, std::fabs(double(a[c]) - b[c]));
        }
        // DI mode (the path the tone shader uses) vs pixelStageDi
        std::vector<color::Vec3> di(lin.size());
        for (size_t i = 0; i < lin.size(); ++i) {
            auto l = color::applyMatrix(toDwg, lin[i]);
            for (float& v : l) v = std::max(v, 0.f);
            di[i] = color::encodeTransfer(l, color::TransferFunction::DaVinciIntermediate);
            for (float& v : di[i]) v = std::clamp(v, 0.f, 1.f);
        }
        const auto gpuDi = gpu.run(di, st, 1);
        double maxDi = 0;
        for (size_t i = 0; i < di.size(); ++i) {
            const auto r = pixelStageDi(look, di[i]);
            for (int c = 0; c < 3; ++c) maxDi = std::max(maxDi, std::fabs(double(gpuDi[i][c]) - r[c]));
        }
        const bool ok = maxCode < 0.5 && maxDi < 1e-3 && nonFinite == 0;
        failures += ok ? 0 : 1;
        std::printf("%-30s max rel %.2e  max %.3f codes after NTRL  DI max %.2e  non-finite %d  %s\n", name.c_str(),
                    maxRel, maxCode, maxDi, nonFinite, ok ? "ok" : "FAIL");
    }
    // Bypass: a look without the equalizer packs flags = 0 and the stage returns its input unchanged.
    {
        LookParams l;
        const auto st = packPixelStage(l);
        const auto o = gpu.run(lin, st, 0);
        double d = 0;
        for (size_t i = 0; i < lin.size(); ++i)
            for (int c = 0; c < 3; ++c) d = std::max(d, std::fabs(double(o[i][c]) - lin[i][c]));
        std::printf("bypass (no equalizer): max change %.3g\n", d);
        if (st.flags[0] != 0 || d != 0) ++failures;
    }
    std::printf(failures ? "LOOK_STAGE_GPU_FAIL %d\n" : "LOOK_STAGE_GPU_PASS\n", failures);
    return failures ? 1 : 0;
}
