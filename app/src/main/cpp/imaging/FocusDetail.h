#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace rawrcam::imaging {

// From Steve's patch for this fork (v57), as he wrote it; used here by camera/IszFocusSearch.h.
// Rawr 17U fork (v57): how much detail the tapped area shows, from the viewfinder's own RAW frame. The camera's "focused"
// only says that its scan ended to its liking; it says so with the lens on the trees behind a dark or plain subject.
//
// Detail = the mean product of the two green planes' differences. Their noise is independent, so it averages to zero
// instead of passing for detail, which a plain gradient would report in a dark area.
struct DetailLevel {
    float fine = 0, fineError = 0;  // differences 4 pixels (2 Bayer cells) apart over the area's brightness squared, and their standard error
    float mid = 0, midError = 0;    // 8 pixels apart: what is left to see in the dark
    float coarse = 0;               // 16 pixels apart: survives a strong blur
    static constexpr float kSigmas = 5.0f;
    bool fineVisible() const { return fine > kSigmas * fineError && fine > 0; }
    bool midVisible() const { return mid > kSigmas * midError && mid > 0; }
    // 0.3..1.5 where the picture is sharp, below 0.1 under a strong blur, whatever the contrast and brightness.
    float crispness() const { return coarse > 0 ? fine / coarse : 0.0f; }
};
// The tapped area in tiles, each to be compared with itself at other lens positions: a bright strip of background at its
// edge is one more tile then, not the loudest voice (it outweighs a dark subject a hundred times in a plain sum).
struct FocusDetail {
    static constexpr int kSide = 6, kTiles = kSide * kSide;
    std::array<DetailLevel, kTiles> tiles;
    DetailLevel whole;  // all of the area at once: when it is too dark for any tile alone
};

struct RawView {
    const uint8_t* data = nullptr;
    uint32_t width = 0, height = 0, strideBytes = 0;
    uint32_t cfa = 0;       // Camera2: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
    float black = 0;
    // Side of the same-colour blocks: 1 Bayer, 2 the in-sensor zooms' 2x2 blocks (cfa is then the blocks' order).
    uint32_t block = 1;
};
// rect: x0, y0, x1, y1 of the frame, 0..1. False when the area is too small or empty.
// tiles: false (this fork) measures the whole area only, for many small ones (BlurCheck.h).
bool measureFocusDetail(const RawView& raw, const std::array<float, 4>& rect, FocusDetail& out, bool tiles = true);

// Between the RAW ingress (which has the frames) and the camera controller (which has their lens positions).
class FocusGauge {
   public:
    struct Reading { int64_t timestampNs = 0; FocusDetail detail; };
    static FocusGauge& instance();
    // every: 1 measures each frame, n every n-th.
    void watch(const std::array<float, 4>& rect, uint32_t cfa, uint32_t block, float black, uint32_t every = 1);
    void stop();
    bool wanted();  // one call per frame
    void offer(int64_t timestampNs, const uint8_t* data, uint32_t width, uint32_t height, uint32_t strideBytes);
    std::vector<Reading> take();

   private:
    std::atomic<bool> on_{false};
    std::mutex mutex_;
    std::array<float, 4> rect_{};
    uint32_t cfa_ = 0, block_ = 1, every_ = 1, tick_ = 0;
    uint64_t serial_ = 0;
    float black_ = 0;
    std::vector<Reading> readings_;
};

}  // namespace rawrcam::imaging
