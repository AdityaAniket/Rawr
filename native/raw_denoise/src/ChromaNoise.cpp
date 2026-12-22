#include "raw_denoise/ChromaNoise.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace raw_denoise {
namespace {

constexpr int kBins = 14;
constexpr float kLowestLevel = 0.0015f;
constexpr float kPercentile = 0.15f;

float quantile(std::vector<float> v, float q) {
    std::sort(v.begin(), v.end());
    const float pos = q * float(v.size() - 1);
    const size_t lo = size_t(std::floor(pos)), hi = std::min(lo + 1, v.size() - 1);
    return v[lo] + (v[hi] - v[lo]) * (pos - float(lo));
}

float interp(float x, const float* xs, const float* ys, int n, float left, float right) {
    if (x < xs[0]) return left;
    if (x > xs[n - 1]) return right;
    for (int i = 0; i + 1 < n; i++)
        if (x <= xs[i + 1]) return ys[i] + (ys[i + 1] - ys[i]) * (x - xs[i]) / (xs[i + 1] - xs[i]);
    return right;
}

// Fine-band noise left after black clipping, relative to unclipped noise, against L/sigma (measured on 10 bursts, 4 sensor families).
float clipResponse(float ratio) {
    static const float r[4] = {0.0f, 0.5f, 1.5f, 2.5f}, c[4] = {0.55f, 0.63f, 0.91f, 1.0f};
    return interp(ratio, r, c, 4, 0.0f, 1.0f);
}

// Fraction of exact zeros in a tile -> L/sigma (empirical, within ~15% across sensors).
float zeroToRatio(float z) {
    static const float zr[5] = {0.03f, 0.075f, 0.15f, 0.275f, 0.45f}, rr[5] = {1.9f, 1.4f, 0.97f, 0.62f, 0.36f};
    return interp(z, zr, rr, 5, rr[0], rr[4]);
}

struct Bin {
    float level, sigma, weight;
};
struct Anchor {
    float level, ratio, weight;
};

}  // namespace

NoiseEstimate fitNoiseModel(const NoiseTile* tiles, size_t count, float kappa, float maxCrossover) {
    NoiseEstimate out;
    if (count < 64) return out;
    std::vector<float> lev(count);
    for (size_t i = 0; i < count; i++) lev[i] = tiles[i].level;
    const float lo0 = std::max(kLowestLevel, quantile(lev, 0.02f)), hi0 = std::min(0.5f, quantile(lev, 0.98f));
    if (!(hi0 > lo0)) return out;
    std::vector<Bin> bins;
    std::vector<Anchor> anchors;
    for (int k = 0; k < kBins; k++) {
        const float lo = lo0 * std::pow(hi0 / lo0, float(k) / kBins), hi = lo0 * std::pow(hi0 / lo0, float(k + 1) / kBins);
        std::vector<float> sg, zf;
        for (size_t i = 0; i < count; i++)
            if (tiles[i].level >= lo && tiles[i].level < hi) {
                sg.push_back(tiles[i].sigma);
                zf.push_back(tiles[i].zeroFraction);
            }
        if (sg.size() < 8) continue;
        const float mid = std::sqrt(lo * hi), s = quantile(sg, kPercentile);
        if (s > 0.0f) bins.push_back({mid, s, float(sg.size())});
        const float zm = quantile(zf, 0.5f);
        if (zm >= 0.03f && zm <= 0.45f) anchors.push_back({mid, zeroToRatio(zm), float(sg.size())});
    }
    if (bins.size() < 3) return out;

    const float sqrtKappa = std::sqrt(kappa);
    auto residuals = [&](float la, float lb, std::vector<float>& r) {
        const float a = std::exp(la), b = std::exp(lb);
        r.clear();
        for (const Bin& bin : bins) {
            const float sg = std::sqrt(a * bin.level + b);
            const float m = sqrtKappa * sg * std::max(clipResponse(bin.level / sg), 1e-3f);
            r.push_back(std::sqrt(bin.weight) * (std::log(bin.sigma) - std::log(m)));
        }
        for (const Anchor& an : anchors)
            r.push_back(std::sqrt(an.weight) * 0.5f * (std::log(an.level / an.ratio) - std::log(std::sqrt(a * an.level + b))));
    };
    auto cost = [&](float la, float lb) {
        std::vector<float> r;
        residuals(la, lb, r);
        double c = 0;
        for (float v : r) c += double(v) * v;
        return c;
    };
    double bestCost = 1e300;
    float bestA = 0, bestB = 0;
    for (float b0 : {1e-5f, 1e-4f, 1e-3f}) {
        float la = std::log(0.005f), lb = std::log(b0), lambda = 1e-2f;
        double c = cost(la, lb);
        for (int it = 0; it < 80; it++) {
            std::vector<float> r0, r1, r2;
            residuals(la, lb, r0);
            const float h = 1e-3f;
            residuals(la + h, lb, r1);
            residuals(la, lb + h, r2);
            double jtj[2][2] = {{0, 0}, {0, 0}}, jtr[2] = {0, 0};
            for (size_t i = 0; i < r0.size(); i++) {
                const double j0 = (r1[i] - r0[i]) / h, j1 = (r2[i] - r0[i]) / h;
                jtj[0][0] += j0 * j0;
                jtj[0][1] += j0 * j1;
                jtj[1][1] += j1 * j1;
                jtr[0] += j0 * r0[i];
                jtr[1] += j1 * r0[i];
            }
            jtj[1][0] = jtj[0][1];
            bool improved = false;
            for (int tryk = 0; tryk < 8; tryk++) {
                const double a00 = jtj[0][0] * (1 + lambda), a11 = jtj[1][1] * (1 + lambda), det = a00 * a11 - jtj[0][1] * jtj[1][0];
                if (std::fabs(det) < 1e-18) break;
                const double d0 = -(a11 * jtr[0] - jtj[0][1] * jtr[1]) / det, d1 = -(-jtj[1][0] * jtr[0] + a00 * jtr[1]) / det;
                const float nla = std::clamp(la + float(d0), -12.0f, 0.0f), nlb = std::clamp(lb + float(d1), -20.0f, -3.0f);
                const double nc = cost(nla, nlb);
                if (nc < c) {
                    la = nla;
                    lb = nlb;
                    c = nc;
                    lambda = std::max(lambda * 0.3f, 1e-6f);
                    improved = true;
                    break;
                }
                lambda *= 4.0f;
            }
            if (!improved) break;
        }
        if (c < bestCost) {
            bestCost = c;
            bestA = la;
            bestB = lb;
        }
    }
    out.a = std::exp(bestA);
    out.b = std::exp(bestB);
    if (maxCrossover > 0.0f) out.b = std::min(out.b, maxCrossover * out.a);
    out.valid = true;
    return out;
}

struct ChromaNoiseTiles::Impl {
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory bufferMemory = VK_NULL_HANDLE;
    float* mapped = nullptr;
    uint32_t tx = 0, ty = 0, stride = 1;
};

namespace {
void chk(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(what);
}
uint32_t memType(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(pd, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want) return i;
    throw std::runtime_error("noise tiles: no memory type");
}
}  // namespace

ChromaNoiseTiles::ChromaNoiseTiles(VkPhysicalDevice physical, VkDevice device, ChromaSpirv spv) : impl_(new Impl()) {
    Impl& im = *impl_;
    im.physical = physical;
    im.device = device;
    VkShaderModuleCreateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = spv.wordCount * 4;
    mi.pCode = spv.words;
    chk(vkCreateShaderModule(device, &mi, nullptr, &im.module), "noise tiles module");
    VkDescriptorSetLayoutBinding vb[2]{};
    for (uint32_t i = 0; i < 2; i++) {
        vb[i].binding = i;
        vb[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        vb[i].descriptorCount = 1;
        vb[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 2;
    li.pBindings = vb;
    chk(vkCreateDescriptorSetLayout(device, &li, nullptr, &im.layout), "noise tiles set layout");
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &im.layout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pr;
    chk(vkCreatePipelineLayout(device, &pli, nullptr, &im.pipeLayout), "noise tiles pipe layout");
    VkComputePipelineCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pi.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, im.module, "main", nullptr};
    pi.layout = im.pipeLayout;
    chk(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &im.pipe), "noise tiles pipeline");
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo dpi{};
    dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.maxSets = 1;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = ps;
    chk(vkCreateDescriptorPool(device, &dpi, nullptr, &im.pool), "noise tiles pool");
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = im.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &im.layout;
    chk(vkAllocateDescriptorSets(device, &ai, &im.set), "noise tiles set");
}

ChromaNoiseTiles::~ChromaNoiseTiles() {
    Impl& im = *impl_;
    if (im.device) {
        if (im.mapped) vkUnmapMemory(im.device, im.bufferMemory);
        if (im.buffer) vkDestroyBuffer(im.device, im.buffer, nullptr);
        if (im.bufferMemory) vkFreeMemory(im.device, im.bufferMemory, nullptr);
        if (im.pool) vkDestroyDescriptorPool(im.device, im.pool, nullptr);
        if (im.pipe) vkDestroyPipeline(im.device, im.pipe, nullptr);
        if (im.pipeLayout) vkDestroyPipelineLayout(im.device, im.pipeLayout, nullptr);
        if (im.layout) vkDestroyDescriptorSetLayout(im.device, im.layout, nullptr);
        if (im.module) vkDestroyShaderModule(im.device, im.module, nullptr);
    }
    delete impl_;
}

void ChromaNoiseTiles::record(VkCommandBuffer cmd, VkImageView srcView, uint32_t width, uint32_t height) {
    Impl& im = *impl_;
    const uint32_t gridX = width / 32, gridY = height / 32;
    // About 3000 tiles are plenty for the fit (14 level bins, 8+ tiles each); larger frames measure every stride-th tile.
    uint32_t stride = 1;
    while (uint64_t(gridX / stride) * (gridY / stride) > 3600u && stride < 12) stride++;
    const uint32_t tx = (gridX + stride - 1) / stride, ty = (gridY + stride - 1) / stride;
    if (gridX == 0 || gridY == 0 || tx == 0 || ty == 0) throw std::runtime_error("noise tiles: image too small");
    if (tx != im.tx || ty != im.ty) {
        if (im.mapped) vkUnmapMemory(im.device, im.bufferMemory);
        if (im.buffer) vkDestroyBuffer(im.device, im.buffer, nullptr);
        if (im.bufferMemory) vkFreeMemory(im.device, im.bufferMemory, nullptr);
        im.mapped = nullptr;
        VkMemoryRequirements mr{};
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = VkDeviceSize(tx) * ty * 16;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        chk(vkCreateBuffer(im.device, &bi, nullptr, &im.buffer), "noise tile buffer");
        vkGetBufferMemoryRequirements(im.device, im.buffer, &mr);
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = memType(im.physical, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        chk(vkAllocateMemory(im.device, &ai, nullptr, &im.bufferMemory), "noise tile buffer memory");
        chk(vkBindBufferMemory(im.device, im.buffer, im.bufferMemory, 0), "noise tile buffer bind");
        void* p = nullptr;
        chk(vkMapMemory(im.device, im.bufferMemory, 0, VK_WHOLE_SIZE, 0, &p), "noise tile map");
        im.mapped = static_cast<float*>(p);
        im.tx = tx;
        im.stride = stride;
        im.ty = ty;
    }
    VkDescriptorImageInfo ii{VK_NULL_HANDLE, srcView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bufInfo{im.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[2]{};
    w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[0].dstSet = im.set;
    w[0].dstBinding = 0;
    w[0].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w[0].pImageInfo = &ii;
    w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[1].dstSet = im.set;
    w[1].dstBinding = 1;
    w[1].descriptorCount = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[1].pBufferInfo = &bufInfo;
    vkUpdateDescriptorSets(im.device, 2, w, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, im.pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, im.pipeLayout, 0, 1, &im.set, 0, nullptr);
    const uint32_t dim[4] = {width, height, stride, 0};
    vkCmdPushConstants(cmd, im.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, dim);
    vkCmdDispatch(cmd, tx, ty, 1);
    VkMemoryBarrier hostRead{};
    hostRead.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostRead.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT;  // read back, or by the GPU fit
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                         &hostRead, 0, nullptr, 0, nullptr);
}

VkBuffer ChromaNoiseTiles::buffer() const noexcept { return impl_->buffer; }
uint32_t ChromaNoiseTiles::tilesPerRow() const noexcept { return impl_->tx; }
uint32_t ChromaNoiseTiles::tileRows() const noexcept { return impl_->ty; }
uint32_t ChromaNoiseTiles::stride() const noexcept { return impl_->stride; }

std::vector<NoiseTile> ChromaNoiseTiles::read() const {
    const Impl& im = *impl_;
    std::vector<NoiseTile> out(size_t(im.tx) * im.ty);
    for (size_t i = 0; i < out.size(); i++) {
        const float cx = (float((i % im.tx) * im.stride) + 0.5f) * 32.0f, cy = (float((i / im.tx) * im.stride) + 0.5f) * 32.0f;
        out[i] = {im.mapped[i * 4], im.mapped[i * 4 + 1], im.mapped[i * 4 + 2], cx, cy};
    }
    return out;
}

float ChromaShading::greenGainAt(float x, float y, uint32_t imageWidth, uint32_t imageHeight) const noexcept {
    if (!valid()) return 1.0f;
    const float sw = float(sensorWidth ? sensorWidth : imageWidth), sh = float(sensorHeight ? sensorHeight : imageHeight);
    const float sx = float(cropX) + x * float(sensorScale), sy = float(cropY) + y * float(sensorScale);
    const float gx = std::clamp(sx / std::max(sw - 1.0f, 1.0f), 0.0f, 1.0f) * float(width - 1);
    const float gy = std::clamp(sy / std::max(sh - 1.0f, 1.0f), 0.0f, 1.0f) * float(height - 1);
    const uint32_t x0 = uint32_t(gx), y0 = uint32_t(gy), x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
    const float fx = gx - float(x0), fy = gy - float(y0);
    auto g = [&](uint32_t cx, uint32_t cy) { const float* v = gains + (size_t(cy) * width + cx) * 4; return 0.5f * (v[1] + v[2]); };
    const float top = g(x0, y0) + (g(x1, y0) - g(x0, y0)) * fx, bottom = g(x0, y1) + (g(x1, y1) - g(x0, y1)) * fx;
    return std::max(top + (bottom - top) * fy, 1e-3f);
}

void unshadeTiles(NoiseTile* tiles, size_t count, const ChromaShading& shading, uint32_t imageWidth, uint32_t imageHeight) {
    if (!shading.valid()) return;
    for (size_t i = 0; i < count; i++) {
        const float g = shading.greenGainAt(tiles[i].x, tiles[i].y, imageWidth, imageHeight);
        tiles[i].level /= g;
        tiles[i].sigma /= g;
    }
}

}  // namespace raw_denoise
