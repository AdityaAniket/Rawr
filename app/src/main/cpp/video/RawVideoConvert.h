#pragma once

// Rawr 17U fork: RAW video (.rraw, see RawVideoWriter.h) to CinemaDNG - one DNG per frame plus a WAV of the audio.
// The frames' lossless JPEG tiles are already CinemaDNG's compressed form, so a compressed DNG takes them as they are
// (Compression 7, one tile per stored tile); an uncompressed DNG (for apps without lossless JPEG) decodes them.
// Each DNG gets its frame's own levels, white balance, ISO and shutter (the "META" record of the same timestamp),
// and (Rawr 17U fork) the lens shading map in force as GainMap opcodes, as the photos' DNGs carry it.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#include "geometry/LensDistortion.h"
#include <memory>
#include <string>
#include <vector>

namespace rawrcam::video {

struct RawDngParams {
    int cfa = 0;  // CameraCharacteristics: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
    int orientation = 1;  // TIFF orientation
    int fps = 30;
    int illuminant1 = 0, illuminant2 = 0;  // 0 = none
    // Row-major 3x3; empty = none.
    std::vector<double> colorMatrix1, colorMatrix2, forwardMatrix1, forwardMatrix2, calibration1, calibration2;
    // For frames without a META record: black per CFA position (row-major 2x2), white, neutral.
    std::array<double, 4> black{0, 0, 0, 0};
    double white = 0;
    std::array<double, 3> neutral{1, 1, 1};
    double focalLengthMm = 0, aperture = 0;
    std::string make, model, uniqueModel, software;
    // Rawr 17U fork: the lens profile's distortion on the raw frame (rawWidth x rawHeight), written as a
    // WarpRectilinear opcode (as the photos' DNGs) when the recording had video distortion correction on.
    std::optional<geometry::LensDistortionModel> distortion;
    uint32_t rawWidth = 0, rawHeight = 0;
};

class RawVideoConverter final {
   public:
    ~RawVideoConverter();
    /** Indexes the file (records' headers only). Takes ownership of [fd]. */
    bool open(int fd, std::string& error);
    void close();
    [[nodiscard]] const std::string& headerJson() const { return header_; }
    [[nodiscard]] size_t frameCount() const { return frames_.size(); }
    [[nodiscard]] uint64_t audioBytes() const { return audioBytes_; }
    [[nodiscard]] bool truncated() const { return truncated_; }
    /** Also lays the frames on the recording's frame rate: a frame the camera or the writer missed is filled with
     *  the one before, so the DNG sequence keeps the recording's length and stays in step with the sound. */
    void setParams(const RawDngParams& params);
    /** DNGs in the sequence (frames plus fills). */
    [[nodiscard]] size_t outputCount() const { return timeline_.size(); }
    [[nodiscard]] size_t filledCount() const { return timeline_.size() - std::min(timeline_.size(), frames_.size()); }
    /** The camera's average rate over the recording. */
    [[nodiscard]] double measuredFps() const;
    /** Writes DNG [index] of the sequence to [outFd] (not closed). */
    bool writeDng(size_t index, int outFd, bool compressed, std::string& error) {
        return writeDng(index, outFd, compressed, error, nullptr, 1.0, 0);
    }
    /**
     * Rawr 17U fork, burst viewer: [count] frames from DNG [first] merged into one DNG on [outFd] with apos-fandango's
     * CPU stacker (rawr-xiaomi14u native/astro_stack, as LONG uses it): [combine] 3 = each frame aligned to the
     * middle one, then averaged (STACK: less noise, moving things smoothed); 2 = lighten (TRAILS: brightest moment
     * where something passed, no alignment). The DNG is uncompressed 16-bit with the levels widened, the middle
     * frame's metadata and the frames' summed exposure time. [report]: a line for the log.
     */
    bool mergeDng(size_t first, size_t count, int combine, int outFd, std::string& error, std::string& report);
    /** Rows [y0, y0 + rows) of DNG [index]'s frame, decoded (only the tiles they touch). */
    bool readRows(size_t index, uint32_t y0, uint32_t rows, uint16_t* dst, std::string& error) const;
    /**
     * Rawr 17U fork, burst viewer: frame [index] of the sequence as a small sRGB picture (0xAARRGGBB), one pixel per
     * 2^[shift] x 2^[shift] CFA quads (shift 2 on 4096x3072: 512x384): black level, the frame's white balance, the
     * camera's forward matrix, a brightness that puts the frame's mean at mid grey (at most 4 stops up), sRGB gamma.
     * Not rotated. A look at the frame, not a development.
     */
    bool thumbnail(size_t index, int shift, std::vector<uint32_t>& argb, uint32_t& outWidth, uint32_t& outHeight,
                   std::string& error);
    /** The audio as a WAV, aligned to the first frame (silence before the first chunk). Bytes written, -1 = error. */
    int64_t writeWav(int outFd, std::string& error);

   private:
    struct FrameRef {
        uint64_t offset;  // payload
        uint32_t bytes;
        int64_t ts;
    };
    struct ShadingMap {
        uint32_t cols = 0, rows = 0;
        std::vector<float> gains;  // rows x cols x (R, G even rows, G odd rows, B)
    };
    struct Meta {
        int64_t ts;
        std::array<float, 4> blackRggb;
        float white;
        std::array<float, 3> neutral;
        int32_t iso;
        int64_t exposureNs;
        std::shared_ptr<const ShadingMap> shading;  // the map in force (a META without one keeps the last)
    };
    bool readAt(uint64_t offset, void* dst, size_t bytes) const;
    bool writeDng(size_t index, int outFd, bool compressed, std::string& error, const std::vector<uint16_t>* merged,
                  double levelScale, int64_t exposureOverrideNs);
    // Header "burstIntervalMs" (DRIVE on INTERVAL): the frames' own spacing lays the sequence, not the frame rate.
    int intervalMs_ = 0;
    const Meta* metaFor(int64_t ts) const;
    std::vector<uint8_t> shadingOpcodes(const ShadingMap& map, uint32_t width, uint32_t height) const;

    int fd_ = -1;
    std::string header_;
    std::vector<FrameRef> frames_;
    std::vector<uint32_t> timeline_;  // DNG index -> frame index
    std::vector<Meta> metas_;
    std::vector<FrameRef> audio_;
    uint64_t audioBytes_ = 0;
    int audioRate_ = 48000, audioChannels_ = 2;
    bool truncated_ = false;
    RawDngParams params_;
    // Header: the stored frame's place in the raw frame ("area") and the area the shading maps span.
    int areaX_ = 0;
    // The distortion on a stored frame (raw-frame model shifted by the area's columns); set by setParams.
    std::optional<geometry::LensDistortionModel> frameDistortion_;
    int mapX_ = 0, mapY_ = 0, mapWidth_ = 0, mapHeight_ = 0;
};

}  // namespace rawrcam::video
