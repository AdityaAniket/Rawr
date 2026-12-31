#include "imaging/BlurCheck.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace rawrcam::imaging {

BlurReading readBlur(const RawView& raw) {
    constexpr int kAcross = 6, kDown = 5;
    constexpr float kHalf = 80.0f, kRim = 0.08f;  // patches of 160 pixels; the lens is softer at the very edges
    constexpr float kVisible = DetailLevel::kSigmas;
    constexpr float kWeak = 0.03f;  // hardly any contrast: the RAW's own steps look like detail there
    BlurReading out;
    if (!raw.data || raw.width < 1600 || raw.height < 1200) return out;
    std::array<float, kAcross * kDown> crisp{};
    float nearest = INFINITY;
    for (int j = 0; j < kDown; ++j)
        for (int i = 0; i < kAcross; ++i) {
            const float x = kRim + (1.0f - 2.0f * kRim) * (float(i) + 0.5f) / kAcross;
            const float y = kRim + (1.0f - 2.0f * kRim) * (float(j) + 0.5f) / kDown;
            const float dx = kHalf / float(raw.width), dy = kHalf / float(raw.height);
            FocusDetail detail;
            if (!measureFocusDetail(raw, {x - dx, y - dy, x + dx, y + dy}, detail, false)) continue;
            const auto& l = detail.whole;
            // What a blur leaves has to stand clear of the noise.
            if (!(l.mid > kVisible * l.midError) || !(l.coarse > kVisible * l.midError)) continue;
            crisp[size_t(out.seen++)] = l.crispness();
            out.best = std::max(out.best, (l.fine - kVisible * l.fineError) / l.coarse);
            if (const float d = std::hypot((x - 0.5f) * float(raw.width), (y - 0.5f) * float(raw.height)); d < nearest) {
                nearest = d;
                out.detail = {x, y};
            }
        }
    if (out.seen > 0) {
        std::sort(crisp.begin(), crisp.begin() + out.seen, std::greater<>());
        const float at = 0.25f * float(out.seen - 1);
        const int low = int(at);
        const float next = crisp[size_t(std::min(low + 1, out.seen - 1))];
        out.quarter = crisp[size_t(low)] + (at - float(low)) * (next - crisp[size_t(low)]);
    }
    // Something close in focus before a blurred background can fall between the patches: the middle, whole, has the last word.
    if (FocusDetail middle; out.blurred() && measureFocusDetail(raw, {0.375f, 0.375f, 0.625f, 0.625f}, middle)) {
        float most = 0.0f;
        for (const auto& l : middle.tiles) most = std::max(most, l.coarse);
        for (const auto& l : middle.tiles)
            if (l.coarse > kWeak * most && l.mid > kVisible * l.midError)
                out.best = std::max(out.best, (l.fine - kVisible * l.fineError) / l.coarse);
    }
    return out;
}

BlurGauge& BlurGauge::instance() {
    static BlurGauge gauge;
    return gauge;
}

void BlurGauge::watch(uint32_t cfa, float black) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfa_ = cfa;
    black_ = black;
    lastNs_ = 0;
    ++serial_;
    reading_.reset();
    on_.store(true, std::memory_order_relaxed);
}

void BlurGauge::stop() {
    if (!on_.exchange(false, std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    ++serial_;
    reading_.reset();
}

bool BlurGauge::wanted(int64_t timestampNs) {
    if (!on_.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (lastNs_ > 0 && timestampNs > lastNs_ && timestampNs - lastNs_ < kEveryNs) return false;
    lastNs_ = timestampNs;
    return true;
}

void BlurGauge::offer(int64_t timestampNs, const uint8_t* data, uint32_t width, uint32_t height, uint32_t strideBytes) {
    RawView view{data, width, height, strideBytes, 0, 0};
    uint64_t serial = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        view.cfa = cfa_;
        view.black = black_;
        serial = serial_;
    }
    auto reading = readBlur(view);
    reading.timestampNs = timestampNs;
    std::lock_guard<std::mutex> lock(mutex_);
    if (serial == serial_) reading_ = reading;  // else another lens meanwhile
}

std::optional<BlurReading> BlurGauge::take() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(reading_, std::nullopt);
}

}  // namespace rawrcam::imaging
