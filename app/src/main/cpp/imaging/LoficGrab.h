#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "imaging/LoficAutoExposure.h"

namespace rawrcam::imaging {

// A LOFIC photo from the "1x LOFIC" lens (Xiaomi 17 Ultra, Anton Tretiakov's X17U LOFIC RAW v1.0 spec): the
// Long (packed RAW14) and Short (RAW10) of one frame, with that frame's capture result. The shutter asks for one
// (request), the RAW ingress and the drained Short reader offer frames, the result processor offers results, and
// the caller waits for the pair.
struct LoficRequest {
    uint64_t serial = 0;
    int64_t exposureNs = 0;
    int32_t iso = 0;
    bool capture = false;
};

struct LoficPair {
    LoficRequest request;
    std::vector<uint8_t> longBytes;   // rows * width*7/4
    std::vector<uint8_t> shortBytes;  // rows * width*5/4
    uint32_t width = 0;
    uint32_t rows = 0;
    int64_t timestampNs = 0;
    int32_t iso = 0;
    int64_t exposureNs = 0;
    std::array<float, 3> neutral{0, 0, 0};  // AsShotNeutral; zeros when the result had none
    bool resultMatched = false;
    // Rawr 17U fork: the frame's lens-shading map (Camera2 interleaved R, G_even, G_odd, B), for the DNG's GainMap;
    // empty when the result had none.
    std::vector<float> lensShading;
    uint32_t lensShadingCols = 0, lensShadingRows = 0;
};

class LoficGrab {
   public:
    static LoficGrab& instance();
    // Starts a new grab; any frame offered after this can complete it.
    void request();
    // Rawr 17U fork, LOFIC multi-frame: with depth > 0, once a pair is taken the frames after it are kept (up to
    // depth pairs, 4 at most) and wait() gives them in order, with no request() in between (request() starts over).
    // follow(0) ends it: until then every frame is copied.
    void follow(uint32_t depth);
    // A LOFIC session is running (set by the camera session).
    void setActive(bool active);
    bool active() const;
    bool wanted() const;
    // Rows the Long fills in the viewfinder's frames (sampled), 0 until known: 3072 with the root module, 2304
    // (the HAL's 16:9 LOFIC readout, no real Short gain) without it.
    void noteRows(uint32_t rows);
    uint32_t lastRows() const;
    // Rawr 17U fork, adaptive LOFIC exposure: EV between the viewfinder Short's bright end (99.9th percentile) and
    // its clip, sampled every few frames (CameraDeviceSession's Short reader); nullopt when stale or no session.
    void noteShortHeadroom(float ev, int64_t nowNs);
    std::optional<float> shortHeadroomEv(int64_t nowNs) const;
    // EV of RAW10 headroom above the 99.9th percentile of a sparse sample of packed RAW10 rows (MSB bytes only).
    static float sampleShortHeadroomEv(const uint8_t* data, size_t rowBytes, uint32_t rows, uint32_t width);
    void offerLong(int64_t timestampNs, const uint8_t* data, uint32_t width, uint32_t rows);
    void offerShort(int64_t timestampNs, const uint8_t* data, uint32_t width, uint32_t rows);
    void offerResult(int64_t timestampNs, int32_t iso, int64_t exposureNs, const std::array<float, 3>& neutral,
                     const std::vector<float>& lensShading = {}, uint32_t lensShadingCols = 0,
                     uint32_t lensShadingRows = 0, LoficRequest request = {});
    // Rawr 17U fork, LOFIC exposure at the shutter: in Auto or S the shutter can ask the camera for a specific
    // (exposureNs, iso) with AE off until cleared with (0, 0). Read by the camera lane (NativeCameraController).
    void setCaptureExposure(int64_t exposureNs, int32_t iso);
    // {exposureNs, iso}; {0, 0} when none.
    std::pair<int64_t, int32_t> captureExposure() const;
    // Rawr 17U fork (Paulo, Dec 8: the viewfinder flashed bright while a LOFIC photo was taken): the viewfinder's own
    // exposure (ISO x ns) just before the shutter took its exposure, for frames that carry the shot's exposure
    // (reported ISO and shutter corresponding to the last setCaptureExposure); 0 for other frames. The preview
    // scales those frames back to the viewfinder's brightness as it already does for brighter still frames.
    double shotViewfinderExposure(int32_t iso, int64_t exposureNs) const;

    // Rawr 17U fork, live LOFIC AE (LoficAutoExposure.h): sparse-sample a viewfinder (Long, Short) pair into a
    // 64-bin merged electron histogram and match it to its exact CaptureResult (exposureNs, iso) by timestamp.
    void sampleLiveMeter(int64_t timestampNs, const uint8_t* longData, uint32_t width, uint32_t rows);
    void offerMeterShort(int64_t timestampNs, const uint8_t* data, size_t rowBytes, uint32_t width, uint32_t rows);
    std::optional<lofic_ae::MeterSample> latestMeterSample(int64_t nowNs) const;
    bool liveMeterWanted() const;
    static bool captureAeEnabled();
    // A/B only: opt back into the old paired preview with debug.rawr.lofic_live_ae=1.
    static bool liveAeEnabled();
    // Viewfinder's displayed target log2(shutterNs * iso), published by the frame lane so LoficSaver's DNG
    // BaselineExposure matches what the viewfinder showed (including userEv, NightLook, and post-gain).
    void noteViewfinderExposure(double reportedExposureProduct, float shownGain);
    std::optional<double> viewfinderTargetLogExposure(int64_t nowNs) const;
    // Independent scene-key shutter. Capture freezes it before asking for any override.
    void noteNormalShutterNs(int64_t shutterNs, int64_t nowNs);
    int64_t normalShutterNs(int64_t nowNs) const;
    // Authoritative camera exposure intent (mode: 0 Auto, 1 Manual, 2 ShutterPriority, 3 IsoPriority) published by
    // NativeCameraController so LoficSaver can drive Auto, S-ETTR, and I-ETTR cleanly without parsing UI strings.
    struct ExposureIntent {
        int32_t mode = -1;
        int64_t lockedShutterNs = 0;
        int32_t lockedIso = 0;
        int64_t shutterMinNs = 62'500;
        int64_t shutterMaxNs = 1'000'000'000;
        bool useViewfinderExposure = false;
        int64_t deferredShutterNs = 0;
        int32_t deferredIso = 0;
        int64_t autoShutterMaxNs = 0;
        int32_t isoMin = lofic_ae::kIsoBase;
        int32_t isoMax = lofic_ae::kIsoAnalogMax;
        int64_t flickerPeriodNs = 0;
        double reportedPerRequest = 1.0;
        bool liveMeterEnabled = false;
        float maxShutterDropEv = lofic_ae::kDefaultMaxShutterDropEv;
        int32_t metering = 0;
    };
    void setExposureIntent(const ExposureIntent& intent);
    ExposureIntent exposureIntent() const;

    // Rawr 17U fork, LOFIC viewfinder (phase 2, LoficViewfinderMerge.h): the last few Shorts, kept so the viewfinder
    // upload can merge its Long with the Short of the same frame, and the viewfinder's latest ISO (for k).
    void keepViewfinderShort(int64_t timestampNs, const uint8_t* data, size_t rowBytes, uint32_t rows);
    // Runs fn on the kept Short of this frame, or the nearest within 70 ms (under its lock); false when none.
    template <typename Fn>
    bool withViewfinderShort(int64_t timestampNs, Fn&& fn) const;
    int32_t viewfinderIso() const;
    // The viewfinder merge is on (debug.rawr.lofic_vf_merge, "0" turns it off), re-read every 60th call.
    static bool viewfinderMergeEnabled();
    // The pair, once both RAWs of one frame are in; waits up to timeout for the frame's result too.
    std::optional<LoficPair> wait(std::chrono::milliseconds timeout);

   private:
    LoficGrab() = default;
};

namespace detail {
struct ViewfinderShorts {
    struct Short {
        int64_t timestampNs = 0;
        size_t rowBytes = 0;
        uint32_t rows = 0;
        std::vector<uint8_t> bytes;
    };
    mutable std::mutex mutex;
    Short ring[3];
    uint32_t next = 0;
};
ViewfinderShorts& viewfinderShorts();
}  // namespace detail

template <typename Fn>
bool LoficGrab::withViewfinderShort(int64_t timestampNs, Fn&& fn) const {
    auto& kept = detail::viewfinderShorts();
    std::lock_guard<std::mutex> lock(kept.mutex);
    // The Short of the same frame; if it is not in yet (its reader runs on its own thread), the nearest one within
    // 70 ms, so the viewfinder never shows a frame without the merge (it would flicker).
    const detail::ViewfinderShorts::Short* best = nullptr;
    int64_t bestDt = 70'000'000;
    for (const auto& s : kept.ring) {
        if (s.rows == 0) continue;
        const int64_t dt = s.timestampNs > timestampNs ? s.timestampNs - timestampNs : timestampNs - s.timestampNs;
        if (dt <= bestDt) {
            bestDt = dt;
            best = &s;
        }
    }
    if (!best) return false;
    fn(best->bytes.data(), best->rowBytes, best->rows);
    return true;
}

}  // namespace rawrcam::imaging
