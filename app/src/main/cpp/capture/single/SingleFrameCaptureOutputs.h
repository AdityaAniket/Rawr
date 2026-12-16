#pragma once
#include "capture/single/SingleFrameCaptureContextBuilder.h"
#include "encoding/dng/DngCaptureWriter.h"
#include "encoding/jpeg/JpegCaptureWriter.h"
namespace rawrcam::capture {
// The develop's stage timings (and the flags their lines depend on) into the JPEG's TIMINGS fields.
void applySingleFrameDevelopTimings(encoding::jpeg::JpegCaptureContext& output, const SingleFrameDevelopResult& result);
class SingleFrameCaptureOutputs final {
   public:
    SingleFrameCaptureOutputs(std::string filesDir, CaptureDiagnostic diagnostic)
        : filesDir_(std::move(filesDir)), diagnostic_(std::move(diagnostic)) {}
    ~SingleFrameCaptureOutputs();
    static bool validate(const encoding::dng::DngCaptureContext&, const JpegCaptureRequest&);
    void accept(encoding::dng::DngCaptureContext dng, JpegCaptureRequest jpeg, bool jpegRequested);
    // Resolves a requested Display P3 JPEG against the frozen render: when it applies, `tone` renders in P3 and the
    // JPEG is tagged P3; otherwise both stay sRGB.
    void resolveOutputGamut(tonemap::TonemapParams& tone, bool filmEnabled);
    const JpegCaptureRequest* jpegRequest() const { return jpeg_ ? &*jpeg_ : nullptr; }
    bool wantsLinearDng() const noexcept {
        return dng_ && dng_->outputFd.valid() && dng_->compression == encoding::dng::DngCompression::Linear16;
    }
    bool pending() const noexcept { return dng_.has_value() || jpeg_.has_value(); }
    bool busy() const noexcept { return pending() || dngWriter_.busy() || jpegWriter_.busy(); }
    void prepare(const imaging::RawSnapshot&, const tonemap::TonemapParams&, float, bool);
    bool startDng(std::shared_ptr<const imaging::RawSnapshot> frame, const std::string& recipe);
    bool startLinearDng(std::shared_ptr<const imaging::RawSnapshot> frame, const std::string& recipe,
                        std::shared_ptr<const std::vector<uint8_t>> linearRgba16f, uint32_t width, uint32_t height,
                        std::array<float, 3> wbRgb);
    bool startDngFallbackCfa(std::shared_ptr<const imaging::RawSnapshot> frame, const std::string& recipe);
    bool startJpeg(const SingleFrameDevelopResult& result);
    bool advanceDng();
    bool advanceJpeg();
    void failDng(uint64_t id, const std::string& reason);
    void failJpeg(uint64_t id, const std::string& reason, bool filmFallback = false);
    void cancelDng() noexcept;
    void resetJpeg() noexcept;
    std::string pollDngCompletion();
    std::string pollJpegCompletion();
    bool hasDngCompletion() const noexcept { return dngCompletion_.has_value(); }

   private:
    bool dumpPreJpegPpm(uint64_t, uint32_t, uint32_t, const void*, size_t);
    void emit(const std::string& line) const {
        if (diagnostic_) diagnostic_(line);
    }
    std::string filesDir_;
    CaptureDiagnostic diagnostic_;
    encoding::dng::DngCaptureWriter dngWriter_;
    encoding::jpeg::JpegCaptureWriter jpegWriter_;
    // Pending contexts own their output descriptors until a writer takes them.
    std::optional<encoding::dng::DngCaptureContext> dng_;
    std::optional<JpegCaptureRequest> jpeg_;
    std::optional<encoding::dng::DngWriteCompletion> dngCompletion_;
    std::optional<encoding::jpeg::JpegWriteCompletion> jpegCompletion_;
};
}  // namespace rawrcam::capture
