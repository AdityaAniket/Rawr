#include "develop/render/DynamicRangeStage.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <exception>

namespace rawrcam::develop::rendered {
namespace lt = rawr::local_tone;
namespace {
// An older estimate is not reused: at a slow shutter one frame is long enough for the haze map to trail visibly.
constexpr std::chrono::milliseconds kMaxHazeAge{50};
}  // namespace

lt::LlfConfig dynamicRangeConfig(bool halfPyramid) noexcept {
    lt::LlfConfig config{};
    config.baseLevel = 2;
    config.halfPyramid = halfPyramid;
    return config;
}

bool stillHalfPyramid(std::uint32_t vendorId, const char* deviceName) noexcept {
    if (vendorId != 0x5143u || !deviceName) return true;  // not Qualcomm
    const char* p = deviceName;
    while (*p && (*p < '0' || *p > '9')) ++p;  // "Adreno (TM) 750"
    return std::atoi(p) >= 800;
}

lt::LlfParams llfParams(const tonemap_integration::LookDynamicRange& dr) noexcept {
    lt::LlfParams p{};
    p.autoRange = dr.target > 0.0f;
    p.target = dr.target > 0.0f ? dr.target : p.target;
    p.shadows = dr.shadows;
    p.highlights = dr.highlights;
    p.detail = dr.detail;
    p.toe = dr.blacks;
    return p;
}

lt::DehazeParams dehazeParams(const tonemap_integration::LookDynamicRange& dr) noexcept {
    lt::DehazeParams p{};
    p.strength = dr.dehazeStrength;
    p.distance = dr.dehazeDistance;
    p.exposure = 1.0f;  // stored = white-balanced camera RGB, sensor white 1: the scale darktable's estimate sees
    return p;
}

std::array<float, 3> dynamicRangeLuma(const std::array<float, 9>& m, float renderGain) noexcept {
    const float gain = std::isfinite(renderGain) && renderGain > 0.0f ? renderGain : 1.0f;
    std::array<float, 3> out{};
    for (int c = 0; c < 3; ++c) {  // column c of the column-major matrix: camera channel c in AP1
        float y = 0.0f;
        for (int k = 0; k < 3; ++k) y += lt::kAp1Luma[std::size_t(k)] * m[std::size_t(c * 3 + k)];
        out[std::size_t(c)] = y * gain;
    }
    return out;
}

DynamicRangeStage::DynamicRangeStage(const rawr::vk::GpuContext& gpu, std::uint32_t slots, Diagnostic diagnostic, bool halfPyramid,
                                     bool reuseDehaze)
    : gpu_(gpu),
      halfPyramid_(halfPyramid),
      reuseDehaze_(reuseDehaze),
      slotCount_(std::clamp<std::uint32_t>(slots, 1u, lt::LocalLaplacianProcessor::kMaxSlots)),
      diagnostic_(std::move(diagnostic)),
      slots_(slotCount_) {}

DynamicRangeStage::~DynamicRangeStage() = default;

bool DynamicRangeStage::ensure() {
    if (llf_ && dehaze_) return true;
    if (unavailable_) return false;
    try {
        llf_ = std::make_unique<lt::LocalLaplacianProcessor>(gpu_, dynamicRangeConfig(halfPyramid_), slotCount_);
        dehaze_ = std::make_unique<lt::DehazeProcessor>(gpu_, slotCount_);
        return true;
    } catch (const std::exception& e) {
        llf_.reset();
        dehaze_.reset();
        unavailable_ = true;  // the render goes on without the stage
        if (diagnostic_) diagnostic_(std::string("DYNAMIC_RANGE_UNAVAILABLE error=") + e.what());
        return false;
    }
}

void DynamicRangeStage::barrier(VkCommandBuffer cmd) {
    // Earlier passes (RAW develop, post-demosaic, DCP) wrote the images.
    VkMemoryBarrier written{};
    written.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    written.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &written, 0, nullptr, 0, nullptr);
}

void DynamicRangeStage::skip(std::uint32_t slot) noexcept {
    if (slot < slots_.size()) slots_[slot].analysed = false;
    haze_.valid = false;
    filter_.reset();  // a frame without the stage: the next statistics start a new history
}

DynamicRangeRecord DynamicRangeStage::recordRealtime(VkCommandBuffer cmd, std::uint32_t slot,
                                                     const DynamicRangeTargets& targets,
                                                     const std::array<float, 3>& luma,
                                                     const tonemap_integration::LookDynamicRange& dr) {
    DynamicRangeRecord out{};
    if (slot >= slots_.size()) return out;
    auto& state = slots_[slot];
    if (!cmd || !targets.first.view || !dr.active() || !ensure()) {
        state.analysed = false;
        haze_.valid = false;
        filter_.reset();
        return out;
    }
    const bool filter = dr.localLaplacian();
    const auto params = llfParams(dr);
    // The slot's previous frame completed (its fence was waited before this record): its statistics are readable.
    bool havePlan = false;
    if (filter && state.analysed && state.width == targets.width && state.height == targets.height) {
        const auto raw = llf_->readStats(slot);
        if (raw.valid) {
            const auto now = std::chrono::steady_clock::now();
            const float dt = std::chrono::duration<float>(now - lastPlan_).count();
            lastPlan_ = now;
            // The first statistics after a reset start the filter (it ignores dt then).
            out.stats = filter_.update(raw, std::clamp(dt, 1.0f / 240.0f, 0.25f));
            out.plan = lt::llfPlan(out.stats, params);
            havePlan = true;
        } else {
            filter_.reset();
            out.stats = raw;
        }
    }
    if (filter && !havePlan && targets.seed.valid) {
        lastPlan_ = std::chrono::steady_clock::now();
        out.stats = filter_.update(targets.seed, 1.0f / 240.0f);
        out.plan = lt::llfPlan(out.stats, params);
        havePlan = true;
    }
    barrier(cmd);
    lt::DehazeView view{};
    std::uint32_t hazeSlot = slot;
    const auto now = std::chrono::steady_clock::now();
    if (dr.dehaze() && reuseDehaze_ && haze_.valid && haze_.width == targets.width && haze_.height == targets.height &&
        haze_.strength == dr.dehazeStrength && haze_.distance == dr.dehazeDistance && now - haze_.at <= kMaxHazeAge) {
        hazeSlot = haze_.slot;
        out.dehaze = out.dehazeReused = true;
        haze_.valid = false;  // once
    } else {
        haze_.valid = false;
        if (dr.dehaze() &&
            dehaze_->recordEstimate(cmd, targets.width, targets.height, targets.first, dehazeParams(dr), slot)) {
            out.dehaze = true;
            haze_ = {true, slot, targets.width, targets.height, dr.dehazeStrength, dr.dehazeDistance, now};
        }
    }
    if (out.dehaze) view = dehaze_->view(hazeSlot);
    if (state.width != targets.width || state.height != targets.height) filter_.reset();
    state = {targets.width, targets.height, false};
    if (filter) {
        lt::LlfAnalyseInfo analyse{};
        analyse.commandBuffer = cmd;
        analyse.width = targets.width;
        analyse.height = targets.height;
        analyse.image = targets.first;
        analyse.luma = luma;
        analyse.keep = targets.keep;
        analyse.dehaze = out.dehaze ? &view : nullptr;
        analyse.slot = slot;
        out.analysed = state.analysed = llf_->recordAnalyse(analyse);
        out.identity = out.analysed && havePlan && lt::llfPlanIsIdentity(out.plan);
        if (out.analysed && havePlan && !out.identity) {
            lt::LlfApplyInfo apply{};
            apply.commandBuffer = cmd;
            apply.width = targets.width;
            apply.height = targets.height;
            apply.target = targets.first;
            apply.secondTarget = targets.second;
            apply.plan = out.plan;
            apply.dehaze = analyse.dehaze;
            apply.slot = slot;
            out.applied = llf_->recordApply(apply);
        }
    }
    // Dynamic Range off (or no plan yet): the recovery on its own.
    if (out.dehaze && !out.applied)
        out.dehaze = dehaze_->recordApply(cmd, targets.first, slot, VK_NULL_HANDLE, targets.second, hazeSlot);
    return out;
}

DynamicRangeRecord DynamicRangeStage::recordStill(VkCommandBuffer cmd,
                                                  const std::function<VkCommandBuffer()>& submitAndRestart,
                                                  const DynamicRangeTargets& targets, const std::array<float, 3>& luma,
                                                  const tonemap_integration::LookDynamicRange& dr) {
    DynamicRangeRecord out{};
    if (!cmd || !targets.first.view || !dr.active() || !ensure()) return out;
    barrier(cmd);
    lt::DehazeView view{};
    if (dr.dehaze() && dehaze_->recordEstimate(cmd, targets.width, targets.height, targets.first, dehazeParams(dr))) {
        view = dehaze_->view();
        out.dehaze = true;
    }
    if (dr.localLaplacian()) {
        lt::LlfAnalyseInfo analyse{};
        analyse.commandBuffer = cmd;
        analyse.width = targets.width;
        analyse.height = targets.height;
        analyse.image = targets.first;
        analyse.luma = luma;
        analyse.keep = targets.keep;
        analyse.dehaze = out.dehaze ? &view : nullptr;
        out.analysed = llf_->recordAnalyse(analyse);
        if (out.analysed) {
            cmd = submitAndRestart();  // the statistics are read on the host
            out.stats = llf_->readStats();
            if (out.stats.valid) {
                out.plan = lt::llfPlan(out.stats, llfParams(dr));
                out.identity = lt::llfPlanIsIdentity(out.plan);
            }
            if (out.stats.valid && !out.identity) {
                lt::LlfApplyInfo apply{};
                apply.commandBuffer = cmd;
                apply.width = targets.width;
                apply.height = targets.height;
                apply.target = targets.first;
                apply.secondTarget = targets.second;
                apply.plan = out.plan;
                apply.dehaze = analyse.dehaze;
                out.applied = llf_->recordApply(apply);
            }
        }
    }
    if (out.dehaze && !out.applied) out.dehaze = dehaze_->recordApply(cmd, targets.first, 0, VK_NULL_HANDLE, targets.second);
    return out;
}

std::uint64_t DynamicRangeStage::deviceBytes() const {
    std::uint64_t bytes = 0;
    for (std::uint32_t s = 0; s < slotCount_; ++s) {
        if (llf_) bytes += llf_->deviceBytes(s);
        if (dehaze_) bytes += dehaze_->deviceBytes(s);
    }
    return bytes;
}

void DynamicRangeStage::releaseScratch() noexcept {
    if (llf_) llf_->releaseScratch();
    if (dehaze_) dehaze_->releaseScratch();
    for (auto& s : slots_) s = {};
    haze_ = {};
}

}  // namespace rawrcam::develop::rendered
