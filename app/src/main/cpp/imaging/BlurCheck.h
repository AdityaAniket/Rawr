#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

#include "imaging/FocusDetail.h"

namespace rawrcam::imaging {

// Rawr 17U fork (Paulo, Dec 31): whether the picture as a whole is out of focus, from the viewfinder's own RAW frame, for
// camera/FocusRescue.h. Steve's detail measure (FocusDetail.h) over 30 patches spread over the frame: where a patch has something to
// see, its fine detail against its coarse one says how sharp it is, whatever its brightness. One subject in focus is enough for a
// picture to be fine, so all of them have to be blurred, and the middle, looked at closely, too.
// The limits come from RAW files of his 1x: of 104 in focus none is called blurred. With 20 pixels of blur added 35 of 62 are, with 28
// 46 of 61, with 38 (everything metres away, the lens at 35 cm) 51 of 61. With a sharp subject before such a background: 7 of 61
// when it is a fifth of the frame wide, 17 when it is a twelfth; the look then finds it where it is and lets go (FocusRescue.h).
struct BlurReading {
    int64_t timestampNs = 0;
    int seen = 0;           // patches with something to judge
    float quarter = 0.0f;   // the crispness (DetailLevel) the better quarter of them reaches
    float best = 0.0f;      // that of the best one, less its doubt
    std::array<float, 2> detail{0.5f, 0.5f};  // where in the frame: the one nearest the middle
    static constexpr int kPatches = 4;
    static constexpr float kQuarter = 0.22f, kBest = 0.45f;
    [[nodiscard]] bool judged() const { return seen >= kPatches; }
    [[nodiscard]] bool blurred() const { return judged() && quarter < kQuarter && best < kBest; }
};
BlurReading readBlur(const RawView& raw);

// Between the RAW ingress (which has the frames) and the camera controller.
class BlurGauge {
   public:
    static constexpr int64_t kEveryNs = 130'000'000;
    static BlurGauge& instance();
    void watch(uint32_t cfa, float black);
    void stop();
    bool wanted(int64_t timestampNs);  // one call per frame
    void offer(int64_t timestampNs, const uint8_t* data, uint32_t width, uint32_t height, uint32_t strideBytes);
    std::optional<BlurReading> take();  // the newest, once

   private:
    std::atomic<bool> on_{false};
    std::mutex mutex_;
    uint32_t cfa_ = 0;
    uint64_t serial_ = 0;
    float black_ = 0.0f;
    int64_t lastNs_ = 0;
    std::optional<BlurReading> reading_;
};

}  // namespace rawrcam::imaging
