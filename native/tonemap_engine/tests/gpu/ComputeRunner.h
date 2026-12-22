#pragma once
// Shared Vulkan compute scaffolding for the engine's GPU kernel tests (taken from test_look_stage_gpu.cpp).
#include <vulkan/vulkan.h>

#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "tonemap/color/ColorSpace.h"

namespace tonemap::gputest {

inline void ck(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(what) + " failed: " + std::to_string(r));
}

// Minimal Vulkan compute runner for kernel tests: binding 0 = input vec4[], 1 = output vec4[], 2 = parameter
// buffer (SSBO, caller layout); push constants = {uint count, uint mode}.
struct ComputeRunner {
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

    ComputeRunner(const std::vector<uint32_t>& spv, size_t maxPx, size_t paramBytes) {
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
        stage = buf(paramBytes);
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
    std::vector<color::Vec3> run(const std::vector<color::Vec3>& px, const void* params, size_t paramBytes, uint32_t mode) {
        if (px.size() * 16 > in.n || paramBytes > stage.n) throw std::runtime_error("ComputeRunner: buffer too small");
        auto* src = static_cast<float*>(in.p);
        for (size_t i = 0; i < px.size(); ++i) {
            src[i * 4] = px[i][0];
            src[i * 4 + 1] = px[i][1];
            src[i * 4 + 2] = px[i][2];
            src[i * 4 + 3] = 1.f;
        }
        std::memcpy(stage.p, params, paramBytes);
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
        const uint32_t pcv[2] = {uint32_t(px.size()), mode};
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
    ComputeRunner(const ComputeRunner&) = delete;
    ComputeRunner& operator=(const ComputeRunner&) = delete;
    ~ComputeRunner() {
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

inline std::vector<uint32_t> readSpv(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error(std::string("cannot open ") + path);
    std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> w(bytes.size() / 4);
    std::memcpy(w.data(), bytes.data(), w.size() * 4);
    return w;
}


}  // namespace tonemap::gputest
