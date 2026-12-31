#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Zoom detail, from Steve's Galaxy build of Rawr 17U (v7.7-alpha3, Dec 29), taken as it is. A digitally zoomed photo is a crop of the finished 12 MP picture enlarged back to full
// size, so at 1.9x it holds 3.5 MP of real pixels. The hand moves the camera a little between the frames of a burst, so
// together they sampled the scene between those pixels too. This puts what they saw there into the enlarged picture.
//
// It runs after the merge and the render and changes neither: the green samples of the burst's frames, read back from
// the journal and aligned to the base frame, are fitted by a picture on the sensor's grid (what 12 MP can hold), and only
// what that picture cannot explain is added, as a brightness ratio. Where frames disagree (something moved), in noise, and
// near clipping nothing is added and the plain enlargement stays. The idea of going back to the frames after the merge is
// Prism RAW 0.8.0's (PredatorWoah, GPL-3.0); the method is Steve's.
namespace rawrcam::capture::multiframe {

// Settings > Multiframe > Zoom detail.
inline std::atomic<bool> gZoomDetailEnabled{false};

inline constexpr float kZoomDetailMinZoom = 1.2f;  // below, the picture is hardly enlarged
inline constexpr std::size_t kZoomDetailMinFrames = 3;
inline constexpr std::size_t kZoomDetailMaxFrames = 8;

class ZoomDetail final {
   public:
    // An area in raw pixels.
    struct Window {
        int x = 0, y = 0, width = 0, height = 0;
    };
    // Flow of a frame against the base one, both cut to the same area: per 16 px cell, x and y; the frame's sample at
    // o + flow is the base's at o. False: the frame is not used.
    class Aligner {
       public:
        virtual ~Aligner() = default;
        virtual void reference(const std::uint16_t* raw) = 0;
        virtual bool align(const std::uint16_t* raw, std::vector<float>& flow, int& gridW, int& gridH) = 0;
    };
    struct Input {
        int width = 0, height = 0;               // of the raw frames
        std::uint32_t cfa = 0;                   // 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
        std::array<float, 4> black{};            // per raster phase (y & 1) * 2 + (x & 1)
        float white = 1.0f;
        float noiseSlope = 0.0f, noiseOffset = 0.0f;  // variance of a normalised sample x: slope * x + offset
        std::vector<std::size_t> frames;         // the base one first
        std::vector<float> gain;                 // per entry of [frames]: brings it to the base's exposure
        std::function<void(std::size_t, std::vector<std::uint8_t>&)> read;  // packed RAW16
        std::function<std::unique_ptr<Aligner>(int width, int height)> makeAligner;  // for the cut-out area
        int threads = 4;
    };
    struct Report {
        bool applied = false;
        std::size_t frames = 0;
        float slope = 0.0f;        // display contrast per raw contrast, measured
        float agreement = 0.0f;    // correlation of the picture's fine detail with the raw's
        float meanChange = 0.0f;   // mean |ratio - 1|
        double ms = 0.0;
        std::string note;          // why not, when not applied
    };

    explicit ZoomDetail(Input input) : in_(std::move(input)) {}

    // [rgba]: the enlarged picture (width x height, RGBA8, sensor orientation) that shows [window] of the raw frame;
    // [source]: the picture before enlarging, one pixel per raw pixel of [window]. Never throws; on any trouble the
    // picture is left as it was.
    Report apply(unsigned char* rgba, int width, int height, const unsigned char* source, const Window& window) const noexcept;

   private:
    Report run(unsigned char* rgba, int width, int height, const unsigned char* source, const Window& window) const;
    Input in_;
};

}  // namespace rawrcam::capture::multiframe
