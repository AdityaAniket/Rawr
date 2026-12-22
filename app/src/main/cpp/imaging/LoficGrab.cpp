#include "imaging/LoficGrab.h"

#include <android/log.h>
#include <sys/system_properties.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>

namespace rawrcam::imaging {
namespace {

struct Frame {
    int64_t timestampNs = 0;
    std::vector<uint8_t> bytes;
    uint32_t width = 0, rows = 0;
};
struct Result {
    int64_t timestampNs = 0;
    int32_t iso = 0;
    int64_t exposureNs = 0;
    std::array<float, 3> neutral{0, 0, 0};
    std::vector<float> lensShading;
    uint32_t lensShadingCols = 0, lensShadingRows = 0;
    LoficRequest request;
};

std::mutex mutex;
std::condition_variable changed;
bool wanting = false;
bool sessionActive = false;
uint64_t sessionGeneration = 0;
LoficGrab::ExposureIntent gExposureIntent{};
std::atomic<uint64_t> gCaptureExposure{0};  // exposureNs << 24 | request iso
uint32_t viewfinderRows = 0;
std::deque<Frame> longs, shorts;  // a few recent frames of each while a grab is wanted
std::deque<Result> results;       // recent results, always (they arrive about a frame after the RAWs)

constexpr size_t kFrames = 3;
// Rawr 17U fork, LOFIC multi-frame: after a pair is taken the frames that follow it are kept too (up to followDepth
// pairs, oldest first), so a burst is made of consecutive frames instead of one in three.
constexpr size_t kFollowMax = 4;
size_t followDepth = 0;
bool following = false;

// Live LOFIC AE meter ring (protected by `mutex`): samples stored by RawFrameIngress and stamped with exact
// (exposureNs, iso) when offerResult arrives for that timestampNs.
struct MeterEntry {
    lofic_ae::MeterSample sample{};
    int64_t arrivalMonoNs = 0;
};
constexpr size_t kResults = 16;
constexpr size_t kMeterRing = kResults;  // At per-frame cadence results can trail several paired planes.
constexpr size_t kMeterPending = 8;
std::array<MeterEntry, kMeterRing> meterRing{};
size_t meterNext = 0;
std::deque<lofic_ae::SparseMeterPlane> meterLongs, meterShorts;

int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool hasFrame(const std::deque<Frame>& list, int64_t timestampNs) {
    for (const auto& f : list)
        if (f.timestampNs == timestampNs) return true;
    return false;
}

bool acceptingMeterFrames() {
    return sessionActive && !wanting && gExposureIntent.liveMeterEnabled &&
           gCaptureExposure.load(std::memory_order_relaxed) == 0u;
}

void offerLivePlane(int64_t timestampNs, const uint8_t* data, size_t rowBytes, uint32_t width, uint32_t rows,
                    bool isLong) {
    std::unique_lock<std::mutex> lock(mutex);
    if (!acceptingMeterFrames()) return;
    const uint64_t generation = sessionGeneration;
    lock.unlock();
    auto plane = lofic_ae::sampleLivePlane(timestampNs, data, rowBytes, width, rows, isLong);
    if (plane.values.empty()) return;

    lock.lock();
    if (generation != sessionGeneration || !acceptingMeterFrames()) return;
    auto& own = isLong ? meterLongs : meterShorts;
    auto& other = isLong ? meterShorts : meterLongs;
    const auto sameFrame = [&](const lofic_ae::SparseMeterPlane& candidate) {
        return candidate.timestampNs == timestampNs && candidate.width == width;
    };
    const auto found = std::find_if(other.begin(), other.end(), sameFrame);
    if (found == other.end()) {
        if (std::none_of(own.begin(), own.end(), sameFrame)) {
            own.push_back(std::move(plane));
            if (own.size() > kMeterPending) own.pop_front();
        }
        return;
    }
    const auto matched = std::move(*found);
    other.erase(found);
    lock.unlock();
    auto sample = isLong ? lofic_ae::sampleLivePair(plane, matched) : lofic_ae::sampleLivePair(matched, plane);
    if (sample.totalSamples == 0u) return;

    lock.lock();
    if (generation != sessionGeneration || !acceptingMeterFrames()) return;
    for (const auto& result : results) {
        if (result.timestampNs == timestampNs && result.exposureNs > 0 && result.iso > 0) {
            sample.exposureNs = result.exposureNs;
            sample.iso = result.iso;
            break;
        }
    }
    meterRing[meterNext] = MeterEntry{sample, steadyNowNs()};
    meterNext = (meterNext + 1u) % kMeterRing;
}

// A burst's frame: kept in order while there is room. A full list makes room only by dropping a front frame whose
// other half never came (lost on the way), once 150 ms have gone by.
void followKeep(std::deque<Frame>& list, const std::deque<Frame>& other, int64_t timestampNs, const uint8_t* data,
                size_t bytes, uint32_t width, uint32_t rows) {
    if (hasFrame(list, timestampNs)) return;
    if (list.size() >= followDepth) {
        if (list.empty() || hasFrame(other, list.front().timestampNs) ||
            timestampNs - list.front().timestampNs < 150'000'000)
            return;
        list.pop_front();
    }
    Frame f;
    f.timestampNs = timestampNs;
    f.width = width;
    f.rows = rows;
    f.bytes.assign(data, data + bytes);
    list.push_back(std::move(f));
}

void keep(std::deque<Frame>& list, int64_t timestampNs, const uint8_t* data, size_t bytes, uint32_t width,
          uint32_t rows) {
    Frame f;
    f.timestampNs = timestampNs;
    f.width = width;
    f.rows = rows;
    f.bytes.assign(data, data + bytes);
    list.push_back(std::move(f));
    while (list.size() > kFrames) list.pop_front();
}

}  // namespace

LoficGrab& LoficGrab::instance() {
    static LoficGrab grab;
    return grab;
}

void LoficGrab::request() {
    std::lock_guard<std::mutex> lock(mutex);
    if (!sessionActive) return;
    longs.clear();
    shorts.clear();
    wanting = true;
    following = false;
}

void LoficGrab::follow(uint32_t depth) {
    std::lock_guard<std::mutex> lock(mutex);
    followDepth = std::min<size_t>(depth, kFollowMax);
    if (followDepth == 0) {
        following = false;
        wanting = false;
        longs.clear();
        shorts.clear();
    }
}

namespace {
// The last shot's exposure (kept after it is cleared: its frames are still on their way) and the viewfinder's
// exposure just before it.
uint64_t gShotExposure = 0;  // exposureNs << 24 | reported iso
double gShotViewfinder = 0.0;
int64_t gShotClearedAtNs = 0;
}  // namespace

void LoficGrab::setCaptureExposure(int64_t exposureNs, int32_t iso) {
    std::lock_guard<std::mutex> lock(mutex);
    const bool valid = exposureNs > 0 && exposureNs < (int64_t(1) << 40) && iso > 0 && iso <= 0xFFFFFF;
    if (valid && !sessionActive) return;
    const uint64_t packed = valid ? (uint64_t(exposureNs) << 24 | uint64_t(iso)) : 0u;
    if (valid) {
        const double ratio = gExposureIntent.reportedPerRequest;
        const double reported = std::isfinite(ratio) && ratio > 0.0 ? double(iso) * ratio : double(iso);
        const auto reportedIso = int32_t(std::round(std::clamp(reported, 1.0, double(0xFFFFFF))));
        if (gCaptureExposure.load(std::memory_order_relaxed) == 0u) {
            gShotViewfinder = 0.0;
            // Keep the same pre-shot reference for a retry at a different exposure.
            for (auto r = results.rbegin(); r != results.rend(); ++r) {
                if (r->iso > 0 && r->exposureNs > 0 && !(r->iso == reportedIso && r->exposureNs == exposureNs)) {
                    gShotViewfinder = double(r->iso) * double(r->exposureNs);
                    break;
                }
            }
        }
        gShotExposure = gShotViewfinder > 0.0 ? (uint64_t(exposureNs) << 24 | uint64_t(reportedIso)) : 0u;
        gShotClearedAtNs = 0;
    } else if (gCaptureExposure.load(std::memory_order_relaxed) != 0u) {
        gShotClearedAtNs = steadyNowNs();
    }
    gCaptureExposure.store(packed, std::memory_order_relaxed);
}

double LoficGrab::shotViewfinderExposure(int32_t iso, int64_t exposureNs) const {
    std::lock_guard<std::mutex> lock(mutex);
    const uint64_t shot = gShotExposure;
    if (shot == 0 || iso <= 0 || exposureNs <= 0 ||
        (gShotClearedAtNs != 0 && steadyNowNs() - gShotClearedAtNs > 500'000'000LL))
        return 0.0;
    // The camera can report the exposure it took a little off the one asked for (rounded to its line time): the first
    // shot of loficvf4 was not recognised for that. Within 2% (and the same ISO) is the shot.
    const int64_t asked = int64_t(shot >> 24);
    if (int32_t(shot & 0xFFFFFFu) != iso || std::llabs(exposureNs - asked) > std::max<int64_t>(asked / 50, 20000))
        return 0.0;
    return gShotViewfinder;
}

std::pair<int64_t, int32_t> LoficGrab::captureExposure() const {
    const uint64_t v = gCaptureExposure.load(std::memory_order_relaxed);
    return {int64_t(v >> 24), int32_t(v & 0xFFFFFFu)};
}

namespace detail {
ViewfinderShorts& viewfinderShorts() {
    static ViewfinderShorts shorts;
    return shorts;
}
}  // namespace detail

namespace {
std::atomic<int32_t> gViewfinderIso{0};
double gViewfinderTargetLogE = 0.0;
int64_t gViewfinderTargetAtNs = 0;
int64_t gNormalShutterNs = 0;
int64_t gNormalShutterAtNs = 0;
}  // namespace

void LoficGrab::keepViewfinderShort(int64_t timestampNs, const uint8_t* data, size_t rowBytes, uint32_t rows) {
    if (!data || rows == 0 || rowBytes == 0) return;
    auto& kept = detail::viewfinderShorts();
    std::lock_guard<std::mutex> lock(kept.mutex);
    auto& slot = kept.ring[kept.next];
    kept.next = (kept.next + 1u) % 3u;
    slot.bytes.resize(rowBytes * rows);
    std::memcpy(slot.bytes.data(), data, rowBytes * rows);
    slot.timestampNs = timestampNs;
    slot.rowBytes = rowBytes;
    slot.rows = rows;
}

int32_t LoficGrab::viewfinderIso() const { return gViewfinderIso.load(std::memory_order_relaxed); }

bool LoficGrab::viewfinderMergeEnabled() {
    static std::atomic<uint32_t> calls{0};
    static std::atomic<bool> enabled{true};
    if ((calls.fetch_add(1, std::memory_order_relaxed) % 60u) == 0u) {
        char value[PROP_VALUE_MAX] = {};
        enabled.store(!(__system_property_get("debug.rawr.lofic_vf_merge", value) > 0 && value[0] == '0'),
                      std::memory_order_relaxed);
    }
    return enabled.load(std::memory_order_relaxed);
}

bool LoficGrab::captureAeEnabled() {
    static std::atomic<uint32_t> calls{0};
    static std::atomic<bool> enabled{true};
    if ((calls.fetch_add(1, std::memory_order_relaxed) % 30u) == 0u) {
        char value[PROP_VALUE_MAX] = {};
        enabled.store(!(__system_property_get("debug.rawr.lofic_ae", value) > 0 && value[0] == '0'),
                      std::memory_order_relaxed);
    }
    return enabled.load(std::memory_order_relaxed);
}

bool LoficGrab::liveAeEnabled() {
#ifndef NDEBUG
    static std::atomic<uint32_t> calls{0};
    static std::atomic<bool> enabled{false};
    if ((calls.fetch_add(1, std::memory_order_relaxed) % 30u) == 0u) {
        char value[PROP_VALUE_MAX] = {};
        enabled.store(__system_property_get("debug.rawr.lofic_live_ae", value) > 0 && value[0] == '1',
                      std::memory_order_relaxed);
    }
    return enabled.load(std::memory_order_relaxed);
#else
    return false;
#endif
}

void LoficGrab::noteViewfinderExposure(double reportedExposureProduct, float shownGain) {
    const double product = reportedExposureProduct * double(shownGain);
    if (!std::isfinite(product) || !(product > 0.0)) return;
    std::lock_guard<std::mutex> lock(mutex);
    if (!sessionActive) return;
    const double ratio = gExposureIntent.reportedPerRequest;
    gViewfinderTargetLogE = std::log2(product / (ratio > 0.0 ? ratio : 1.0));
    gViewfinderTargetAtNs = steadyNowNs();
}

std::optional<double> LoficGrab::viewfinderTargetLogExposure(int64_t nowNs) const {
    std::lock_guard<std::mutex> lock(mutex);
    if (!sessionActive || gViewfinderTargetAtNs <= 0 || nowNs - gViewfinderTargetAtNs > 2'000'000'000LL)
        return std::nullopt;
    return gViewfinderTargetLogE;
}

void LoficGrab::noteNormalShutterNs(int64_t shutterNs, int64_t nowNs) {
    std::lock_guard<std::mutex> lock(mutex);
    if (!sessionActive || wanting || gCaptureExposure.load(std::memory_order_relaxed) != 0u) return;
    gNormalShutterNs = shutterNs;
    gNormalShutterAtNs = nowNs;
}

int64_t LoficGrab::normalShutterNs(int64_t nowNs) const {
    std::lock_guard<std::mutex> lock(mutex);
    if (!sessionActive || gNormalShutterAtNs <= 0 || nowNs < gNormalShutterAtNs ||
        nowNs - gNormalShutterAtNs > 500'000'000LL) return 0;
    return gNormalShutterNs;
}

void LoficGrab::setExposureIntent(const ExposureIntent& intent) {
    std::lock_guard<std::mutex> lock(mutex);
    if (!sessionActive) return;
    if (intent.mode != gExposureIntent.mode || intent.lockedIso != gExposureIntent.lockedIso ||
        intent.liveMeterEnabled != gExposureIntent.liveMeterEnabled || intent.metering != gExposureIntent.metering)
        gNormalShutterAtNs = 0;
    if (gExposureIntent.liveMeterEnabled && !intent.liveMeterEnabled) {
        meterLongs.clear();
        meterShorts.clear();
        meterRing = {};
        meterNext = 0;
    }
    gExposureIntent = intent;
}

LoficGrab::ExposureIntent LoficGrab::exposureIntent() const {
    std::lock_guard<std::mutex> lock(mutex);
    return gExposureIntent;
}

bool LoficGrab::liveMeterWanted() const {
    std::lock_guard<std::mutex> lock(mutex);
    return acceptingMeterFrames();
}

void LoficGrab::sampleLiveMeter(int64_t timestampNs, const uint8_t* longData, uint32_t width, uint32_t rows) {
    offerLivePlane(timestampNs, longData, size_t(width / 4u) * 7u, width, rows, true);
}

void LoficGrab::offerMeterShort(int64_t timestampNs, const uint8_t* data, size_t rowBytes, uint32_t width,
                                uint32_t rows) {
    offerLivePlane(timestampNs, data, rowBytes, width, rows, false);
}

std::optional<lofic_ae::MeterSample> LoficGrab::latestMeterSample(int64_t nowNs) const {
    std::lock_guard<std::mutex> lock(mutex);
    if (!sessionActive || !gExposureIntent.liveMeterEnabled) return std::nullopt;
    const MeterEntry* best = nullptr;
    for (const auto& e : meterRing) {
        if (!e.sample.valid()) continue;
        if (e.arrivalMonoNs <= 0 || nowNs - e.arrivalMonoNs > 1'500'000'000LL) continue;
        if (!best || e.sample.timestampNs > best->sample.timestampNs) best = &e;
    }
    return best ? std::optional<lofic_ae::MeterSample>(best->sample) : std::nullopt;
}

void LoficGrab::setActive(bool active) {
    std::lock_guard<std::mutex> lock(mutex);
    if (sessionActive == active) return;
    sessionActive = active;
    ++sessionGeneration;
    viewfinderRows = 0;
    if (!active) {
        wanting = false;
        following = false;
        followDepth = 0;
        longs.clear();
        shorts.clear();
        results.clear();
        meterLongs.clear();
        meterShorts.clear();
        meterRing = {};
        meterNext = 0;
        gViewfinderTargetLogE = 0.0;
        gViewfinderTargetAtNs = 0;
        gNormalShutterAtNs = 0;
        gNormalShutterNs = 0;
        gExposureIntent = {};
        gCaptureExposure.store(0, std::memory_order_relaxed);
        gShotExposure = 0;
        gShotViewfinder = 0.0;
        gShotClearedAtNs = 0;
        gViewfinderIso.store(0, std::memory_order_relaxed);
        changed.notify_all();
    }
}

void LoficGrab::noteRows(uint32_t rows) {
    std::lock_guard<std::mutex> lock(mutex);
    if (sessionActive) viewfinderRows = rows;
}

uint32_t LoficGrab::lastRows() const {
    std::lock_guard<std::mutex> lock(mutex);
    return viewfinderRows;
}

namespace {
std::atomic<float> shortHeadroom{0.0f};
std::atomic<int64_t> shortHeadroomAtNs{0};
}  // namespace

void LoficGrab::noteShortHeadroom(float ev, int64_t nowNs) {
    shortHeadroom.store(ev, std::memory_order_relaxed);
    shortHeadroomAtNs.store(nowNs, std::memory_order_relaxed);
}

std::optional<float> LoficGrab::shortHeadroomEv(int64_t nowNs) const {
    const int64_t at = shortHeadroomAtNs.load(std::memory_order_relaxed);
    if (at <= 0 || nowNs - at > 1'500'000'000LL || !active()) return std::nullopt;
    return shortHeadroom.load(std::memory_order_relaxed);
}

float LoficGrab::sampleShortHeadroomEv(const uint8_t* data, size_t rowBytes, uint32_t rows, uint32_t width) {
    // RAW10: 4 pixels in 5 bytes, bytes 0..3 hold each pixel's top 8 bits. Black 64, clip 1023.
    // Odd row stride (11) covers both even (B, G1) and odd (G2, R) BGGR rows so Blue highlights are never skipped.
    if (!data || rows == 0 || width < 4) return 0.0f;
    uint32_t histogram[256] = {};
    uint32_t count = 0;
    const size_t groups = width / 4u;
    for (uint32_t y = 0; y < rows; y += 11)
        for (size_t g = 0; g < groups; g += 6) {
            const uint8_t* p = data + size_t(y) * rowBytes + g * 5u;
            for (int k = 0; k < 4; ++k) ++histogram[p[k]];
            count += 4;
        }
    if (count == 0) return 0.0f;
    const uint32_t above = std::max<uint32_t>(1u, count / 1000u);  // 99.9th percentile
    uint32_t seen = 0;
    int msb = 255;
    for (; msb > 0; --msb) {
        seen += histogram[msb];
        if (seen >= above) break;
    }
    const float peak = float(msb) * 4.0f + 2.0f;
    return std::max(0.0f, std::log2((1023.0f - 64.0f) / std::max(1.0f, peak - 64.0f)));
}

bool LoficGrab::active() const {
    std::lock_guard<std::mutex> lock(mutex);
    return sessionActive;
}

bool LoficGrab::wanted() const {
    std::lock_guard<std::mutex> lock(mutex);
    return wanting;
}

void LoficGrab::offerLong(int64_t timestampNs, const uint8_t* data, uint32_t width, uint32_t rows) {
    std::lock_guard<std::mutex> lock(mutex);
    if (!wanting || timestampNs <= 0 || !data || width == 0 || width % 4u != 0u || rows == 0) return;
    if (following) {
        followKeep(longs, shorts, timestampNs, data, size_t(rows) * width / 4u * 7u, width, rows);
        changed.notify_all();
        return;
    }
    keep(longs, timestampNs, data, size_t(rows) * width / 4u * 7u, width, rows);
    changed.notify_all();
}

void LoficGrab::offerShort(int64_t timestampNs, const uint8_t* data, uint32_t width, uint32_t rows) {
    std::lock_guard<std::mutex> lock(mutex);
    if (!wanting || timestampNs <= 0 || !data || width == 0 || width % 4u != 0u || rows == 0) return;
    if (following) {
        followKeep(shorts, longs, timestampNs, data, size_t(rows) * width / 4u * 5u, width, rows);
        changed.notify_all();
        return;
    }
    // Until the first pair is taken, keep early Shorts for a delayed Long. Once Long has passed that window,
    // replace the old Shorts so the next Long can match a current Short.
    if (shorts.size() >= kFrames) {
        if (longs.empty() || longs.back().timestampNs <= shorts.back().timestampNs) return;
        shorts.clear();
    }
    keep(shorts, timestampNs, data, size_t(rows) * width / 4u * 5u, width, rows);
    changed.notify_all();
}

void LoficGrab::offerResult(int64_t timestampNs, int32_t iso, int64_t exposureNs, const std::array<float, 3>& neutral,
                            const std::vector<float>& lensShading, uint32_t lensShadingCols, uint32_t lensShadingRows,
                            LoficRequest request) {
    const bool shading = lensShadingCols >= 2 && lensShadingRows >= 2 &&
                         lensShading.size() == size_t(lensShadingCols) * lensShadingRows * 4u;
    std::lock_guard<std::mutex> lock(mutex);
    if (!sessionActive || timestampNs <= 0) return;
    if (iso > 0) gViewfinderIso.store(iso, std::memory_order_relaxed);
    // Stamp any live AE meter sample waiting for this frame's exact CaptureResult.
    for (auto& e : meterRing) {
        if (e.sample.timestampNs == timestampNs && e.sample.totalSamples > 0u && iso > 0 && exposureNs > 0) {
            e.sample.exposureNs = exposureNs;
            e.sample.iso = iso;
        }
    }
    results.push_back({timestampNs, iso, exposureNs, neutral, shading ? lensShading : std::vector<float>{},
                       shading ? lensShadingCols : 0u, shading ? lensShadingRows : 0u, request});
    while (results.size() > kResults) results.pop_front();
    changed.notify_all();
}

std::optional<LoficPair> LoficGrab::wait(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(mutex);
    if (!sessionActive || !wanting) return std::nullopt;
    const uint64_t generation = sessionGeneration;
    const auto findPair = [&]() -> std::optional<std::pair<size_t, size_t>> {
        const auto matches = [](const Frame& a, const Frame& b) {
            return a.timestampNs == b.timestampNs && a.width == b.width;
        };
        if (following) {  // the oldest pair: the frames in the order they were taken
            for (size_t l = 0; l < longs.size(); ++l)
                for (size_t s = 0; s < shorts.size(); ++s)
                    if (matches(shorts[s], longs[l])) return std::make_pair(l, s);
            return std::nullopt;
        }
        for (size_t l = longs.size(); l-- > 0;)
            for (size_t s = 0; s < shorts.size(); ++s)
                if (matches(shorts[s], longs[l])) return std::make_pair(l, s);
        return std::nullopt;
    };
    std::optional<std::pair<size_t, size_t>> found;
    changed.wait_until(lock, deadline,
                       [&] { return generation != sessionGeneration || (found = findPair()).has_value(); });
    if (generation != sessionGeneration) return std::nullopt;
    if (!found) {
        __android_log_print(ANDROID_LOG_WARN, "RawrLofic",
                            "LOFIC_NO_PAIR longs=%zu [%lld..%lld] shorts=%zu [%lld..%lld]", longs.size(),
                            longs.empty() ? 0LL : (long long)longs.front().timestampNs,
                            longs.empty() ? 0LL : (long long)longs.back().timestampNs, shorts.size(),
                            shorts.empty() ? 0LL : (long long)shorts.front().timestampNs,
                            shorts.empty() ? 0LL : (long long)shorts.back().timestampNs);
        wanting = following;  // a burst goes on waiting for its next frame
        longs.clear();
        shorts.clear();
        return std::nullopt;
    }
    LoficPair pair;
    Frame& l = longs[found->first];
    Frame& s = shorts[found->second];
    pair.timestampNs = l.timestampNs;
    pair.width = l.width;
    pair.rows = std::min(l.rows, s.rows);
    pair.longBytes = std::move(l.bytes);
    pair.shortBytes = std::move(s.bytes);
    if (followDepth > 0) {
        // The frames after this one stay (and keep coming) for the next wait.
        following = true;
        const auto older = [&](const Frame& f) { return f.timestampNs <= pair.timestampNs; };
        longs.erase(std::remove_if(longs.begin(), longs.end(), older), longs.end());
        shorts.erase(std::remove_if(shorts.begin(), shorts.end(), older), shorts.end());
    } else {
        wanting = false;
        longs.clear();
        shorts.clear();
    }
    // The completed result follows its RAWs by about a frame. Wait for that result, up to 500 ms more.
    // If it arrives without usable exposure metadata, no later update for this frame is expected.
    const auto resultDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    const auto findResult = [&]() -> const Result* {
        for (const auto& r : results)
            if (r.timestampNs == pair.timestampNs) return &r;
        return nullptr;
    };
    const Result* result = nullptr;
    changed.wait_until(lock, resultDeadline, [&] {
        return generation != sessionGeneration || (result = findResult()) != nullptr;
    });
    if (generation != sessionGeneration) return std::nullopt;
    pair.resultMatched = result && result->iso > 0 && result->exposureNs > 0;
    if (pair.resultMatched) pair.request = result->request;
    if (!result && !results.empty()) result = &results.back();  // Legacy fallback, explicitly unconfirmed.
    if (result) {
        pair.iso = result->iso;
        pair.exposureNs = result->exposureNs;
        pair.neutral = result->neutral;
        pair.lensShading = result->lensShading;
        pair.lensShadingCols = result->lensShadingCols;
        pair.lensShadingRows = result->lensShadingRows;
    }
    return pair;
}

}  // namespace rawrcam::imaging
