#pragma once
#include <rawr/raw_gpu_pipeline/AndroidBurstCoordinator.h>
#include <rawr/zsl_ring/RawImageRing.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "capture/multiframe/FramePins.h"
#include "capture/multiframe/LadderPlan.h"
#include "color/FrameColorTransform.h"
#include "metadata/FrameMetadataSnapshot.h"
namespace rawrcam::capture::persistence {
class AcquiredRawJournal;
}
namespace rawrcam::capture::multiframe {
class BracketCollector;
class CpuFlowAligner;
// A bracketed capture's off-exposure frames (LadderPlan.h): in the raw dump when one is asked for, and merged after the
// normal frames (LadderMerge.h). The journal does not hold them: a recovered capture merges the normal frames only.
struct LadderFrames {
    std::vector<std::unique_ptr<rawr::zsl_ring::RawImageRing::Snapshot>> pins;
    std::vector<rawr::raw_gpu_pipeline::BurstFrame> frames;
    std::vector<rawrcam::metadata::FrameMetadataSnapshot> metadata;
    std::vector<LadderFrame> plan;  // what was requested
    double captureMs = 0.0;         // shutter press to the bracket collected
    enum class Use : std::uint8_t { Unused, Long, Short };
    std::vector<Use> used;          // per frame, set by the merge
};
struct FrozenBurst {
    std::shared_ptr<LadderFrames> ladder;
    // Set by the merge: its output holds values up to this multiple of the normal white (1: an ordinary merge).
    float ladderHeadroom = 1.0f;
    // Live Rexture bursts (TRIAL): alignment on the CPU from the journal's frame copies; unset = all on the GPU.
    std::shared_ptr<CpuFlowAligner> cpuFlow;
    int cpuAlignedFrames = -1, gpuAlignedFrames = 0;  // set by the merge when cpuFlow was used
    std::shared_ptr<persistence::AcquiredRawJournal> acquiredJournal;
    std::shared_ptr<void> recoveryImages;  // Owns uploaded disk-backed inputs through the final GPU fence.
    std::unique_ptr<rawr::zsl_ring::RawImageRing::Snapshot> snapshot;
    // Pins of frames appended after the freeze (HDR+ bracket dark frames).
    std::vector<std::unique_ptr<rawr::zsl_ring::RawImageRing::Snapshot>> extraSnapshots;
    // Set while post-shutter bracket frames are still arriving; the spool
    // worker appends them before the burst becomes durable.
    std::shared_ptr<BracketCollector> pendingBracket;
    // Frames held outside the GPU (full-size bursts): fills the packed RAW16 of
    // frame i (buffer sized by the caller), once, when the burst is journaled;
    // frames[i].raw then carries only its ref. The source owns the camera
    // images until the burst is released.
    std::function<void(std::size_t, std::vector<std::uint8_t>&)> cpuFrame;
    // Journal-backed bursts (lazy load): makes frames[i].raw usable / drops it.
    // Unset: frames are resident.
    std::function<void(std::size_t)> loadFrame;
    std::function<void(std::size_t)> releaseFrame;
    // Reads frame i's packed RAW16 (width * height * 2 bytes) from the burst's durable journal file, for outputs that
    // need the bytes on the CPU anyway (the base DNG): no GPU upload + readback. Live bursts: valid once the journal
    // is durable (after awaitDurable). Unset: no journal to read.
    std::function<void(std::size_t, std::vector<std::uint8_t>&)> readJournalFrame;
    // Journal-backed bursts: writes the per-pixel sum of the first `frames` frames' codes (the current row window) into
    // `sum`, without uploading them. false: a frame could not be read.
    std::function<bool(std::uint32_t* sum, std::uint32_t frames)> sumFrames;
    // Journal-backed bursts: one TIMINGS line about reloading frames from the journal onto the GPU (empty: none).
    std::function<std::string()> loadSummary;
    // Journal-backed: later loads read only rows [y0, y0 + rows) of each
    // frame (strip merge); drops every loaded frame. rows 0 = whole frames.
    std::function<void(std::uint32_t y0, std::uint32_t rows)> setRowWindow;
    // Journal-backed: copies frame i's whole packed RAW16 (width * 2 bytes per row) straight from the journal,
    // without the GPU. Used for the 200 MP base DNG. Unset otherwise.
    std::function<void(std::size_t, std::vector<std::uint8_t>&)> readFrameHost;
    // Rawr 17U fork (from apos-fandango's rawr-xiaomi14u): journal-backed, copies rows [y0, y0 + rows) of frame i to
    // dst on the CPU, whatever the row window (the LONG stacker reads the frames itself, several times, in strips).
    std::function<void(std::size_t i, std::uint32_t y0, std::uint32_t rows, std::uint16_t* dst)> readRows;
    // Live bursts merged while their journal is still being written: the ring pins may only be released once this
    // says the journal no longer reads the frames. Unset: release freely.
    std::function<bool()> pinsMayRelease;
    // Rawr 17U fork: live bursts, takes the place of pinsMayRelease: each frame goes back once merged and journaled.
    std::shared_ptr<FramePins> pins;
    std::vector<rawr::zsl_ring::RawImageRef> refs;
    std::vector<rawr::raw_gpu_pipeline::BurstFrame> frames;
    std::vector<rawrcam::metadata::FrameMetadataSnapshot> metadata;
    std::vector<rawrcam::color::FrameColorTransform> colors;
    std::uint32_t referenceIndex = 0;
    // Rawr 17U fork: AUTO TRIGGER on LIGHTNING fixed the base on the frame that fired (its timestamp; 0 = none): the
    // press scoring keeps it (MfsrCaptureService), and the frames without the flash are left out of the merge as
    // not matching it.
    std::uint64_t anchorTimestampNs = 0;
    // Full-size bursts start after the shutter press (a separate photo session can take ~0.6 s to open), so the
    // base is the sharpest of their first frames (FullSizeBaseFrame.h): the closest to the press without trusting
    // the first one, which the press can shake. The middle one would land the moment about half a burst later.
    bool pressWindowBase = false;
    // Their per-frame Bayer sharpness (NaN: not measured), index-aligned with frames.
    std::vector<float> pressWindowScores;
    // Full-size quad bursts merged as quad (SessionEngine::prepareFullSizeBurst): the frames are the quad samples after
    // the gain field, the disparity correction and the hot pixel repair; the journal records it (MultiframeTuning).
    bool quadMerge = false;
    rawrcam::metadata::FrameMetadataSnapshot referenceMetadata{};
    rawrcam::color::FrameColorTransform referenceColor{};
};
}  // namespace rawrcam::capture::multiframe
