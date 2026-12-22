// Rawr 17U fork: DRIVE on DOUBLE / DIPTYCH (see CombineSession.h). The frame handling follows TrailsSession (copied
// from apos-fandango's Rawr X14U): the CFA site mapping and the result adopted as a still's frame.
#include "capture/single/CombineSession.h"

#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <cstring>

#include "capture/single/CombineMath.h"

#define COMBINE_LOG(...) __android_log_print(ANDROID_LOG_INFO, "RawrCombine", __VA_ARGS__)

namespace rawrcam::capture {

namespace {
// Camera2 CFA (RGGB=0, GRBG=1, GBRG=2, BGGR=3): for each 2x2 site (y & 1) * 2 + (x & 1), its index in the physical
// R, Gr, Gb, B order of black levels and gains, and its colour (0 red, 1 green, 2 blue). As in TrailsSession.
constexpr int kPhysical[4][4] = {{0, 1, 2, 3}, {1, 0, 3, 2}, {2, 3, 0, 1}, {3, 2, 1, 0}};
constexpr int kColour[4] = {0, 1, 1, 2};

const char* kindName(CombineSession::Kind k) { return k == CombineSession::Kind::Diptych ? "DIPTYCH" : "DOUBLE"; }
}  // namespace

CombineSession& CombineSession::instance() {
    static CombineSession session;
    return session;
}

void CombineSession::arm(Kind kind, uint32_t previewWidth) {
    std::lock_guard<std::mutex> lock(mutex_);
    armed_ = true;
    resultRequested_ = false;
    kind_ = kind;
    previewWidth_ = previewWidth ? previewWidth : 960;
    kept_.clear();
    template_ = {};
    status_ = {};
    status_.kind = int(kind);
    preview_ = {};
    COMBINE_LOG("COMBINE_ARM kind=%s", kindName(kind));
}

void CombineSession::disarm() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (armed_ || !kept_.empty()) COMBINE_LOG("COMBINE_DISARM frames=%zu", kept_.size());
    armed_ = false;
    resultRequested_ = false;
    kept_.clear();
    template_ = {};
    preview_ = {};
    status_ = {};
}

bool CombineSession::armed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return armed_;
}

bool CombineSession::offer(const SingleFrameSnapshot& snapshot) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!armed_ || resultRequested_ || kept_.size() >= 2 || !snapshot.frame) return false;
    const auto& f = *snapshot.frame;
    const auto& md = f.metadata;
    // Packed RAW16 with its camera context only; not the 200 MP route (its JPEG develops from a separate binned
    // copy); the second frame the same size as the first.
    const bool sameSize = kept_.empty() || (kept_[0].frame->width == f.width && kept_[0].frame->height == f.height);
    if (f.raw16.empty() || !md.cameraContext || f.jpegBayer || !sameSize ||
        f.packedRowStrideBytes != f.width * sizeof(uint16_t) || (f.width & 1u) || (f.height & 1u)) {
        ++status_.refused;
        COMBINE_LOG("COMBINE_REFUSED requestId=%llu size=%ux%u sameSize=%d bayer200=%d",
                    static_cast<unsigned long long>(f.requestId), f.width, f.height, sameSize ? 1 : 0, f.jpegBayer ? 1 : 0);
        return false;
    }
    Kept k;
    k.frame = std::make_shared<imaging::RawSnapshot>();
    k.frame->requestId = f.requestId;
    k.frame->timestampNs = f.timestampNs;
    k.frame->width = f.width;
    k.frame->height = f.height;
    k.frame->packedRowStrideBytes = f.packedRowStrideBytes;
    k.frame->sourceRowStrideBytes = f.sourceRowStrideBytes;
    k.frame->sourcePixelStrideBytes = f.sourcePixelStrideBytes;
    k.frame->metadata = f.metadata;
    k.frame->colorState = f.colorState;
    k.frame->raw16 = f.raw16;  // its own copy: the still's buffer goes on to its own outputs
    const uint32_t cfa = md.cameraContext->rawPreviewCfa < 4 ? md.cameraContext->rawPreviewCfa : 0;
    for (int s = 0; s < 4; ++s) {
        const int phys = kPhysical[cfa][s];
        k.black[s] = md.blackLevelPhysicalRggb[phys];
        k.gain[s] = md.colorCorrectionGainsRggb[phys] > 0 ? md.colorCorrectionGainsRggb[phys] : 1.0f;
    }
    if (kept_.empty()) {
        // DOUBLE: the first frame's ghost for the viewfinder.
        combine::Layout L;
        L.width = f.width;
        L.height = f.height;
        L.white = md.effectiveWhiteLevel > 0 ? md.effectiveWhiteLevel : 1023.0f;
        for (int s = 0; s < 4; ++s) L.colour[s] = kColour[kPhysical[cfa][s]];
        combine::Frame fr;
        fr.raw = reinterpret_cast<const uint16_t*>(k.frame->raw16.data());
        std::memcpy(fr.black, k.black, sizeof(fr.black));
        std::memcpy(fr.gain, k.gain, sizeof(fr.gain));
        auto pv = combine::preview(L, fr, previewWidth_);
        preview_.width = pv.width;
        preview_.height = pv.height;
        preview_.rgba = std::move(pv.rgba);
        ++preview_.version;
    } else {
        // The second frame stands in for the result's metadata (camera, colour, tone, focus).
        template_.tonemapParams = snapshot.tonemapParams;
        template_.aePostGain = snapshot.aePostGain;
        template_.filmEnabled = snapshot.filmEnabled;
        template_.filmLook = snapshot.filmLook;
        template_.copyResult = snapshot.copyResult;
    }
    kept_.push_back(std::move(k));
    status_.frames = uint32_t(kept_.size());
    COMBINE_LOG("COMBINE_KEPT kind=%s n=%u requestId=%llu size=%ux%u exposureMs=%.2f iso=%d", kindName(kind_), status_.frames,
                static_cast<unsigned long long>(f.requestId), f.width, f.height, double(md.exposureTimeNs) / 1e6,
                int(md.sensitivity));
    return true;
}

bool CombineSession::preview(uint32_t sinceVersion, Preview& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (preview_.rgba.empty() || preview_.version == sinceVersion) return false;
    out = preview_;
    return true;
}

CombineSession::Status CombineSession::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Status s = status_;
    s.kind = armed_ ? int(kind_) : 0;
    s.resultPending = resultRequested_;
    return s;
}

bool CombineSession::requestResult() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (kept_.size() < 2) return false;
    resultRequested_ = true;
    return true;
}

std::optional<SingleFrameSnapshot> CombineSession::takeResult() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!resultRequested_ || kept_.size() < 2) return std::nullopt;
    resultRequested_ = false;
    const auto begin = std::chrono::steady_clock::now();
    const Kept& a = kept_[0];
    const Kept& b = kept_[1];
    const auto& md = b.frame->metadata;
    combine::Layout L;
    L.width = b.frame->width;
    L.height = b.frame->height;
    L.white = md.effectiveWhiteLevel > 0 ? md.effectiveWhiteLevel : 1023.0f;
    const uint32_t cfa = md.cameraContext && md.cameraContext->rawPreviewCfa < 4 ? md.cameraContext->rawPreviewCfa : 0;
    for (int s = 0; s < 4; ++s) L.colour[s] = kColour[kPhysical[cfa][s]];
    combine::Frame fa, fb;
    fa.raw = reinterpret_cast<const uint16_t*>(a.frame->raw16.data());
    fb.raw = reinterpret_cast<const uint16_t*>(b.frame->raw16.data());
    std::memcpy(fa.black, a.black, sizeof(fa.black));
    std::memcpy(fa.gain, a.gain, sizeof(fa.gain));
    std::memcpy(fb.black, b.black, sizeof(fb.black));
    std::memcpy(fb.gain, b.gain, sizeof(fb.gain));
    auto frame = std::make_shared<imaging::RawSnapshot>(*b.frame);  // b's metadata; no 200 MP copy (refused above)
    frame->raw16.assign(std::size_t(L.width) * L.height * sizeof(uint16_t), 0);
    auto* out = reinterpret_cast<uint16_t*>(frame->raw16.data());
    if (kind_ == Kind::Diptych)
        combine::diptych(L, fa, fb, std::max(2u, L.width / 400u), out);
    else
        combine::blend(L, fa, fb, out);
    SingleFrameSnapshot result = template_;
    result.frame = std::move(frame);
    COMBINE_LOG("COMBINE_RESULT kind=%s size=%ux%u ms=%.0f", kindName(kind_), L.width, L.height,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
    // The set is over.
    armed_ = false;
    kept_.clear();
    template_ = {};
    preview_ = {};
    return result;
}

}  // namespace rawrcam::capture
