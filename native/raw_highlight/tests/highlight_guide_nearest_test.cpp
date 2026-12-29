// Colour propagation through the production shaders and GuideChain (preview scale): a blown light takes the colour of what
// surrounds it far more than that of other bright things, such as a warm lamp with a blue TV in the room.
//   highlight_guide_nearest_test SPIRV_DIRECTORY
//   highlight_guide_nearest_test SPIRV_DIRECTORY W H IN OUT CR CG CB   (raw float RGB in and out, clipped at the ceilings)
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "raw_highlight/GuideChain.hpp"
#include "vk_test_common.hpp"
#include "vulkan_test_context.hpp"

using image_scopes::tests::VulkanTestContext;
using vktest::ck;

namespace {
struct Picture {
    unsigned w = 0, h = 0;
    std::vector<float> rgb;  // the light itself, never clipped
};

std::vector<uint32_t> spirv(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("missing " + path);
    std::vector<uint32_t> code(size_t(file.tellg()) / 4);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(code.data()), std::streamsize(code.size() * 4));
    return code;
}

// The picture clipped at the ceilings, then rebuilt by seed, fill, smoothing and the preview's apply pass.
std::vector<float> rebuild(VulkanTestContext& vk, const std::string& dir, const Picture& in, const std::array<float, 3>& ceilings) {
    const unsigned W = in.w, H = in.h;
    auto image = vk.createRgbaImage(W, H, VK_FORMAT_R16G16B16A16_SFLOAT);
    auto mask = vk.createRgbaImage(W, H, VK_FORMAT_R16_UINT);
    std::vector<uint8_t> pixels(size_t(W) * H * 8);
    std::vector<uint16_t> states(size_t(W) * H);
    constexpr unsigned kBits[3] = {1, 6, 8};
    for (size_t i = 0; i < states.size(); ++i) {
        unsigned state = 0;
        for (unsigned k = 0; k < 4; ++k) {
            float v = 1.0f;
            if (k < 3) {
                v = std::min(in.rgb[i * 3 + k], ceilings[k]);
                if (in.rgb[i * 3 + k] >= ceilings[k]) state |= kBits[k];
            }
            const _Float16 half = static_cast<_Float16>(v);
            std::memcpy(pixels.data() + (i * 4 + k) * 2, &half, 2);
        }
        states[i] = uint16_t(state);
    }
    vk.uploadRgba(image, pixels);
    vk.uploadRgba(mask, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(states.data()), states.size() * 2));

    const auto seed = spirv(dir + "/highlight_seed_1.spv"), fill = spirv(dir + "/highlight_guide_propagate.spv"),
               smooth = spirv(dir + "/highlight_guide_smooth.spv"), apply = spirv(dir + "/highlight_apply_inplace.spv");
    rawr::highlight::GuideChainShaders shaders;
    shaders.seed = {seed.data(), seed.size()};
    shaders.propagate = {fill.data(), fill.size()};
    shaders.smooth = {smooth.data(), smooth.size()};
    const rawr::highlight::GuideChainPipelines pipelines(vk.device(), shaders);
    rawr::highlight::GuideChain chain(vk.physicalDevice(), pipelines, (W + 3) / 4, (H + 3) / 4);
    vk.beginCommands();
    const VkImageView guide = chain.record(vk.commandBuffer(), image.view, mask.view, W, H, ceilings.data());

    struct Push {
        unsigned w, h, enabled, pad;
        float ceilings[4];
    } push{W, H, 1, 0, {ceilings[0], ceilings[1], ceilings[2], 0}};
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, apply.size() * 4, apply.data()};
    VkShaderModule module;
    ck(vkCreateShaderModule(vk.device(), &sm, nullptr, &module), "shader");
    std::array<VkDescriptorSetLayoutBinding, 3> bindings{};
    for (unsigned i = 0; i < 3; ++i)
        bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 3, bindings.data()};
    VkDescriptorSetLayout layout;
    ck(vkCreateDescriptorSetLayout(vk.device(), &si, nullptr, &layout), "set layout");
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &layout, 1, &range};
    VkPipelineLayout pipelineLayout;
    ck(vkCreatePipelineLayout(vk.device(), &li, nullptr, &pipelineLayout), "pipeline layout");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
    ci.layout = pipelineLayout;
    VkPipeline pipeline;
    ck(vkCreateComputePipelines(vk.device(), VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline), "pipeline");
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &size};
    VkDescriptorPool pool;
    ck(vkCreateDescriptorPool(vk.device(), &pi, nullptr, &pool), "pool");
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1, &layout};
    VkDescriptorSet set;
    ck(vkAllocateDescriptorSets(vk.device(), &ai, &set), "set");
    const std::array<VkImageView, 3> views{image.view, mask.view, guide};
    std::array<VkDescriptorImageInfo, 3> infos{};
    std::array<VkWriteDescriptorSet, 3> writes{};
    for (unsigned i = 0; i < 3; ++i) {
        infos[i] = {VK_NULL_HANDLE, views[i], VK_IMAGE_LAYOUT_GENERAL};
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,   set,     i,      0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,       &infos[i], nullptr, nullptr};
    }
    vkUpdateDescriptorSets(vk.device(), 3, writes.data(), 0, nullptr);
    vkCmdBindPipeline(vk.commandBuffer(), VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(vk.commandBuffer(), VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(vk.commandBuffer(), pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(vk.commandBuffer(), (W + 15) / 16, (H + 15) / 16, 1);
    vk.submitAndWait();
    const auto bytes = vk.downloadRgba(image);
    std::vector<float> out(in.rgb.size());
    for (size_t i = 0; i < states.size(); ++i)
        for (unsigned k = 0; k < 3; ++k) {
            uint16_t half;
            std::memcpy(&half, bytes.data() + (i * 4 + k) * 2, 2);
            out[i * 3 + k] = vktest::halfToFloat(half);
        }
    vkDestroyDescriptorPool(vk.device(), pool, nullptr);
    vkDestroyPipeline(vk.device(), pipeline, nullptr);
    vkDestroyPipelineLayout(vk.device(), pipelineLayout, nullptr);
    vkDestroyDescriptorSetLayout(vk.device(), layout, nullptr);
    vkDestroyShaderModule(vk.device(), module, nullptr);
    vk.destroyRgbaImage(image);
    vk.destroyRgbaImage(mask);
    return out;
}

// The worst error of R/G and B/G where something clipped but not everything.
float worstColour(const Picture& in, const std::vector<float>& out, const std::array<float, 3>& ceilings, const char* name) {
    float worst = 0;
    size_t count = 0;
    for (size_t i = 0; i < in.rgb.size(); i += 3) {
        const float *a = &in.rgb[i], *b = &out[i];
        const int clipped = (a[0] >= ceilings[0]) + (a[1] >= ceilings[1]) + (a[2] >= ceilings[2]);
        if (clipped == 0 || clipped == 3) continue;
        ++count;
        worst = std::max({worst, std::abs(b[0] / b[1] - a[0] / a[1]), std::abs(b[2] / b[1] - a[2] / a[1])});
    }
    std::cout << name << ": " << count << " pixels, worst colour error " << worst << '\n';
    if (!count) throw std::runtime_error("nothing clipped");
    return worst;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2 && argc != 9) throw std::runtime_error("usage: see the top of the file");
        VulkanTestContext vk;
        std::cout << "GPU: " << vk.deviceName() << '\n';
        if (argc == 9) {
            Picture p{unsigned(std::stoul(argv[2])), unsigned(std::stoul(argv[3])), {}};
            p.rgb.resize(size_t(p.w) * p.h * 3);
            std::ifstream(argv[4], std::ios::binary).read(reinterpret_cast<char*>(p.rgb.data()), std::streamsize(p.rgb.size() * 4));
            const auto out = rebuild(vk, argv[1], p, {std::stof(argv[6]), std::stof(argv[7]), std::stof(argv[8])});
            std::ofstream(argv[5], std::ios::binary).write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size() * 4));
            return 0;
        }
        const std::array<float, 3> ceilings{1.63f, 1.0f, 2.78f};
        for (const bool tv : {false, true}) {
            Picture room{768, 1024, std::vector<float>(768u * 1024u * 3u)};
            for (unsigned y = 0; y < room.h; ++y)
                for (unsigned x = 0; x < room.w; ++x) {
                    const float dx = (float(x) - 340.0f) / 90.0f, dy = (float(y) - 345.0f) / 110.0f;
                    const float level = 0.1f + 4.0f * std::exp(-(dx * dx + dy * dy));
                    float* p = &room.rgb[(size_t(y) * room.w + x) * 3];
                    p[0] = 1.25f * level, p[1] = level, p[2] = 0.4f * level;
                    if (tv && x > 550 && y > 75 && y < 320) p[0] = 0.10f, p[1] = 0.47f, p[2] = 1.90f;
                }
            // The TV keeps a little say in the lamp's colour; with every distance counting the same it is off by 1.2.
            const float limit = tv ? 0.45f : 0.05f;
            if (worstColour(room, rebuild(vk, argv[1], room, ceilings), ceilings, tv ? "lamp and blue TV" : "lamp") > limit)
                throw std::runtime_error("the lamp took another light's colour");
        }
        // One corner keeps its colour, green is blown everywhere else: the fill has to reach the far corner.
        Picture wide{1024, 768, std::vector<float>(1024u * 768u * 3u)};
        for (unsigned y = 0; y < wide.h; ++y)
            for (unsigned x = 0; x < wide.w; ++x) {
                const float level = x < 40 && y < 40 ? 0.9f : 1.2f;
                float* p = &wide.rgb[(size_t(y) * wide.w + x) * 3];
                p[0] = 1.1f * level, p[1] = level, p[2] = 0.7f * level;
            }
        if (worstColour(wide, rebuild(vk, argv[1], wide, ceilings), ceilings, "one good corner") > 0.05f)
            throw std::runtime_error("the fill didn't reach every cell");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
