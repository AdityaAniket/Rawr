#include <rawr/zsl_ring/RawImageRing.h>

#include <algorithm>
#include <stdexcept>
#include <string>
namespace rawr::zsl_ring {
namespace {
void check(VkResult r, const char* w) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(w) + " VkResult=" + std::to_string(r));
}
}  // namespace
RawImageRing::RawImageRing(VkPhysicalDevice p, VkDevice d, std::uint32_t w, std::uint32_t h, std::size_t n,
                           StoreShader store)
    : physical_(p), device_(d), width_(w), height_(h) {
    if (!p || !d || !w || !h || !n) throw std::invalid_argument("raw image ring: invalid configuration");
    entries_.resize(n);
    if (store.code && store.bytes && linearSupported()) {
        try {
            cpuReadable_ = true;
            createStore(store);
            createEntries();
            return;
        } catch (const std::exception&) {
            // No suitable memory, or not enough of it: the device-only slots below.
            destroyAll();
            cpuReadable_ = false;
        }
    }
    try {
        createEntries();
    } catch (...) {
        clear();
        throw;
    }
}
void RawImageRing::createEntries() {
    for (auto& e : entries_) createEntry(e);
}
bool RawImageRing::linearSupported() const {
    // The shader writes two pixels per word.
    if (width_ % 2u != 0u) return false;
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(physical_, VK_FORMAT_R16_UINT, &format);
    if (!(format.linearTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) return false;
    VkImageFormatProperties image{};
    return vkGetPhysicalDeviceImageFormatProperties(
               physical_, VK_FORMAT_R16_UINT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR,
               VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT, 0,
               &image) == VK_SUCCESS &&
           image.maxExtent.width >= width_ && image.maxExtent.height >= height_;
}
void RawImageRing::createStore(const StoreShader& store) {
    const VkDescriptorSetLayoutBinding bindings[2]{
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, bindings};
    check(vkCreateDescriptorSetLayout(device_, &set, nullptr, &storeSetLayout_), "raw image ring set layout");
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, 2 * sizeof(std::uint32_t)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &storeSetLayout_,
                                      1, &push};
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &storeLayout_), "raw image ring pipeline layout");
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, store.bytes,
                                        store.code};
    VkShaderModule module = VK_NULL_HANDLE;
    check(vkCreateShaderModule(device_, &moduleInfo, nullptr, &module), "raw image ring shader");
    VkComputePipelineCreateInfo pipeline{};
    pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                      module, "main", nullptr};
    pipeline.layout = storeLayout_;
    const VkResult made = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &storePipeline_);
    vkDestroyShaderModule(device_, module, nullptr);
    check(made, "raw image ring pipeline");
    const auto slots = std::uint32_t(entries_.size());
    const VkDescriptorPoolSize sizes[2]{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, slots},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, slots}};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                    slots, 2, sizes};
    check(vkCreateDescriptorPool(device_, &pool, nullptr, &storePool_), "raw image ring descriptor pool");
}
void RawImageRing::destroyStore() noexcept {
    if (storePool_) vkDestroyDescriptorPool(device_, storePool_, nullptr);
    if (storePipeline_) vkDestroyPipeline(device_, storePipeline_, nullptr);
    if (storeLayout_) vkDestroyPipelineLayout(device_, storeLayout_, nullptr);
    if (storeSetLayout_) vkDestroyDescriptorSetLayout(device_, storeSetLayout_, nullptr);
    storePool_ = VK_NULL_HANDLE;
    storePipeline_ = VK_NULL_HANDLE;
    storeLayout_ = VK_NULL_HANDLE;
    storeSetLayout_ = VK_NULL_HANDLE;
}
void RawImageRing::destroyAll() noexcept {
    for (auto& e : entries_) destroyEntry(e);
    destroyStore();
    usedBytes_ = 0;
}
RawImageRing::~RawImageRing() { clear(); }
std::uint32_t RawImageRing::memoryType(std::uint32_t bits, VkMemoryPropertyFlags flags) const {
    VkPhysicalDeviceMemoryProperties p{};
    vkGetPhysicalDeviceMemoryProperties(physical_, &p);
    for (std::uint32_t i = 0; i < p.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (p.memoryTypes[i].propertyFlags & flags) == flags) return i;
    throw std::runtime_error("raw image ring: no memory type");
}
void RawImageRing::createEntry(Entry& e) {
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R16_UINT;
    ci.extent = {width_, height_, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = cpuReadable_ ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
    // TRANSFER_SRC: the burst journal and hot pixel removal copy out of these.
    ci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    check(vkCreateImage(device_, &ci, nullptr, &e.image), "raw image ring create image");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, e.image, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    const VkMemoryPropertyFlags cpuRead = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    ai.memoryTypeIndex = memoryType(req.memoryTypeBits,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | (cpuReadable_ ? cpuRead : 0u));
    check(vkAllocateMemory(device_, &ai, nullptr, &e.memory), "raw image ring allocate");
    check(vkBindImageMemory(device_, e.image, e.memory, 0), "raw image ring bind");
    e.bytes = req.size;
    usedBytes_ += req.size;
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = e.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R16_UINT;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    check(vkCreateImageView(device_, &vi, nullptr, &e.view), "raw image ring view");
    if (!cpuReadable_) return;
    const VkImageSubresource first{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout rows{};
    vkGetImageSubresourceLayout(device_, e.image, &first, &rows);
    e.rowPitch = rows.rowPitch;
    void* mapped = nullptr;
    check(vkMapMemory(device_, e.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "raw image ring map");
    e.mapped = static_cast<const std::uint8_t*>(mapped) + rows.offset;
    VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, storePool_, 1,
                                    &storeSetLayout_};
    check(vkAllocateDescriptorSets(device_, &set, &e.set), "raw image ring descriptor set");
    const VkDescriptorImageInfo slot{VK_NULL_HANDLE, e.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, e.set, 1, 0, 1,
                               VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &slot, nullptr, nullptr};
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
}
void RawImageRing::destroyEntry(Entry& e) noexcept {
    if (e.view) vkDestroyImageView(device_, e.view, nullptr);
    if (e.image) vkDestroyImage(device_, e.image, nullptr);
    if (e.memory) vkFreeMemory(device_, e.memory, nullptr);
    e = {};
}
std::optional<RawImageRef> RawImageRing::recordPush(VkCommandBuffer c, RawFrameId id, std::uint64_t ts, VkImage src,
                                                    VkImageLayout srcLayout) {
    if (!src) return std::nullopt;
    {
        // Frames that arrive as images cost twice as much to copy into linear slots as into device-only ones. Nothing
        // uses the slots before the first push, so a ring fed that way changes over then.
        std::lock_guard<std::mutex> l(mutex_);
        if (cpuReadable_ && !pushed_) {
            destroyAll();
            cpuReadable_ = false;
            try {
                createEntries();
            } catch (const std::exception&) {
                destroyAll();
                entries_.clear();  // every push is dropped: shots are single frames
            }
        }
    }
    return recordPushWith(c, id, ts, [&](Entry& entry) {
        VkImageCopy cp{};
        cp.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        cp.srcSubresource.layerCount = 1;
        cp.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        cp.dstSubresource.layerCount = 1;
        cp.extent = {width_, height_, 1};
        vkCmdCopyImage(c, src, srcLayout, entry.image,
                       cpuReadable_ ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    });
}
std::optional<RawImageRef> RawImageRing::recordPushFromBuffer(VkCommandBuffer c, RawFrameId id, std::uint64_t ts,
                                                              VkBuffer src, std::uint32_t rowLengthPixels) {
    if (!src) return std::nullopt;
    return recordPushWith(c, id, ts, [&](Entry& entry) {
        // The shader moves whole words, so an odd stride goes through the transfer copy.
        if (cpuReadable_ && rowLengthPixels % 2u == 0u) {
            recordStore(c, entry, src, rowLengthPixels);
            return;
        }
        VkBufferImageCopy region{};
        region.bufferRowLength = rowLengthPixels;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {width_, height_, 1};
        vkCmdCopyBufferToImage(c, src, entry.image,
                               cpuReadable_ ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                               &region);
    });
}
std::optional<RawImageRef> RawImageRing::recordPushWith(VkCommandBuffer c, RawFrameId id, std::uint64_t ts,
                                                        const std::function<void(Entry&)>& recordCopy) {
    std::lock_guard<std::mutex> l(mutex_);
    if (!c) return std::nullopt;
    // An empty slot, else the oldest frame nobody holds: what stays is then the newest unbroken run of frames.
    std::size_t chosen = entries_.size();
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const Entry& entry = entries_[i];
        if (!entry.occupied) {
            chosen = i;
            break;
        }
        if (entry.pins == 0 && entry.ready &&
            (chosen == entries_.size() || entry.ref.frameId < entries_[chosen].ref.frameId))
            chosen = i;
    }
    if (chosen == entries_.size()) {
        // All images are pinned by accepted captures or are still in flight.
        // Drop only this optional ZSL update; never allocate or wait on preview.
        return std::nullopt;
    }
    auto& e = entries_[chosen];
    pushed_ = true;
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = e.occupied ? VK_ACCESS_SHADER_READ_BIT : 0;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = e.image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    const VkPipelineStageFlags before =
        e.occupied ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    if (cpuReadable_) {
        // GENERAL throughout: a linear slot has no better layout. The whole frame is rewritten, so nothing is kept.
        const VkPipelineStageFlags writers = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(c, before, writers, 0, 0, nullptr, 0, nullptr, 1, &b);
        recordCopy(e);
        const VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                      VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(c, writers, writers | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &written, 0, nullptr, 0, nullptr);
    } else {
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = e.occupied ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        vkCmdPipelineBarrier(c, before, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        recordCopy(e);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
    }
    e.ref = {id, ts, width_, height_};
    e.occupied = true;
    e.ready = false;
    return e.ref;
}
void RawImageRing::discardUnsubmitted(RawFrameId id) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& entry : entries_) {
        if (entry.occupied && !entry.ready && entry.pins == 0 && entry.ref.frameId == id) {
            entry.occupied = false;
            entry.ref = {};
            return;
        }
    }
}
void RawImageRing::markReady(RawFrameId id) noexcept {
    std::lock_guard<std::mutex> l(mutex_);
    for (auto& e : entries_)
        if (e.occupied && e.ref.frameId == id) {
            e.ready = true;
            break;
        }
}
std::size_t RawImageRing::frameCount() const {
    std::lock_guard<std::mutex> l(mutex_);
    return std::count_if(entries_.begin(), entries_.end(), [](const Entry& e) { return e.occupied && e.ready; });
}
bool RawImageRing::holds(RawFrameId id) const {
    std::lock_guard<std::mutex> l(mutex_);
    return std::any_of(entries_.begin(), entries_.end(),
                       [id](const Entry& e) { return e.occupied && e.ref.frameId == id; });
}
void RawImageRing::recordStore(VkCommandBuffer c, Entry& e, VkBuffer source, std::uint32_t rowLengthPixels) {
    // The slot is not in use by the GPU (it was chosen for this push), so its set can be rewritten.
    const VkDescriptorBufferInfo from{source, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, e.set, 0, 0, 1,
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &from, nullptr};
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    const std::uint32_t push[2] = {width_ / 2u, rowLengthPixels / 2u};
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, storePipeline_);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, storeLayout_, 0, 1, &e.set, 0, nullptr);
    vkCmdPushConstants(c, storeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
    vkCmdDispatch(c, (push[0] + 255u) / 256u, height_, 1);
}
bool RawImageRing::cpuReadable() const {
    std::lock_guard<std::mutex> l(mutex_);
    return cpuReadable_;
}
struct RawImageRing::Snapshot::Impl {
    std::shared_ptr<RawImageRing> owner;
    RawImageRing* ring = nullptr;
    std::vector<RawFrameId> ids;
};
RawImageRing::Snapshot::Snapshot(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
RawImageRing::Snapshot::~Snapshot() {
    if (!impl_ || !impl_->ring) return;
    std::lock_guard<std::mutex> l(impl_->ring->mutex_);
    for (auto id : impl_->ids)
        for (auto& e : impl_->ring->entries_)
            if (e.occupied && e.pins > 0 && e.ref.frameId == id) {
                --e.pins;
                break;
            }
}
std::vector<RawImageRef> RawImageRing::Snapshot::refs() const {
    std::vector<RawImageRef> r;
    if (!impl_ || !impl_->ring) return r;
    std::lock_guard<std::mutex> l(impl_->ring->mutex_);
    for (auto id : impl_->ids)
        for (const auto& e : impl_->ring->entries_)
            if (e.occupied && e.pins > 0 && e.ref.frameId == id) {
                r.push_back(e.ref);
                break;
            }
    return r;
}
std::optional<GpuRawImageView> RawImageRing::Snapshot::gpuImage(RawFrameId id) const {
    if (!impl_ || !impl_->ring) return std::nullopt;
    std::lock_guard<std::mutex> l(impl_->ring->mutex_);
    if (std::find(impl_->ids.begin(), impl_->ids.end(), id) == impl_->ids.end()) return std::nullopt;
    for (const auto& e : impl_->ring->entries_)
        if (e.occupied && e.ready && e.pins > 0 && e.ref.frameId == id)
            return GpuRawImageView{e.ref,   e.image,  e.view,
                                   VK_FORMAT_R16_UINT, e.bytes, e.mapped, std::size_t(e.rowPitch)};
    return std::nullopt;
}
void RawImageRing::Snapshot::release(RawFrameId id) noexcept {
    if (!impl_ || !impl_->ring || std::find(impl_->ids.begin(), impl_->ids.end(), id) == impl_->ids.end()) return;
    std::lock_guard<std::mutex> l(impl_->ring->mutex_);
    for (auto& e : impl_->ring->entries_)
        if (e.occupied && e.pins > 0 && e.ref.frameId == id) {
            --e.pins;
            break;
        }
    impl_->ids.erase(std::remove(impl_->ids.begin(), impl_->ids.end(), id), impl_->ids.end());
}
std::unique_ptr<RawImageRing::Snapshot> RawImageRing::snapshot(std::size_t maxFrames) {
    std::lock_guard<std::mutex> l(mutex_);
    auto p = std::make_unique<Snapshot::Impl>();
    p->owner = weak_from_this().lock();
    p->ring = this;
    std::vector<Entry*> ready;
    for (auto& e : entries_)
        if (e.occupied && e.ready) ready.push_back(&e);
    std::sort(ready.begin(), ready.end(),
              [](const Entry* a, const Entry* b) { return a->ref.frameId < b->ref.frameId; });
    if (maxFrames && ready.size() > maxFrames) ready.erase(ready.begin(), ready.end() - maxFrames);
    p->ids.reserve(ready.size());
    for (auto* e : ready) {
        ++e->pins;
        p->ids.push_back(e->ref.frameId);
    }
    return std::unique_ptr<Snapshot>(new Snapshot(std::move(p)));
}
std::size_t RawImageRing::unheld() const {
    std::lock_guard<std::mutex> l(mutex_);
    return std::size_t(std::count_if(entries_.begin(), entries_.end(), [](const Entry& e) { return e.pins == 0u; }));
}
bool RawImageRing::shared(RawFrameId id) const {
    std::lock_guard<std::mutex> l(mutex_);
    return std::any_of(entries_.begin(), entries_.end(),
                       [id](const Entry& e) { return e.occupied && e.ref.frameId == id && e.pins > 1u; });
}
void RawImageRing::clear() noexcept {
    std::lock_guard<std::mutex> l(mutex_);
    destroyAll();
    entries_.clear();
}
}  // namespace rawr::zsl_ring
