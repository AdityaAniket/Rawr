#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "encoding/dng/DngCaptureContext.h"
#include "imaging/RawSnapshot.h"

namespace rawrcam::encoding::dng {

struct DngWriteCompletion {
    uint64_t requestId = 0;
    bool success = false;
    std::string displayName;
    std::string error;
    double writeMs = 0.0;
    double fsyncMs = 0.0;
    uint64_t fileBytes = 0;
};

// Owns asynchronous DNG serialization to a caller-provided file descriptor only.
// Android storage/MediaStore lifecycle remains Kotlin-owned. The worker retains
// immutable shared ownership of rawrcam::imaging::RawSnapshot; Camera2/AImage/Vulkan never enter here.
class DngCaptureWriter final {
   public:
    DngCaptureWriter() = default;
    ~DngCaptureWriter();

    DngCaptureWriter(const DngCaptureWriter&) = delete;
    DngCaptureWriter& operator=(const DngCaptureWriter&) = delete;

    // Consumes outputFd on every outcome, including start rejection.
    bool start(std::shared_ptr<const rawrcam::imaging::RawSnapshot> frame, DngCaptureContext context);
    // Writes a processed 16-bit lossless LinearRaw DNG (Compression=7, Photometric=34892, SPP=3, BPS=16)
    // from pre-denoised/defringed scene-linear RGB16 pixels while keeping color & exposure editable.
    // Consumes outputFd on every outcome, including start rejection.
    bool startLinearRgb16(std::shared_ptr<const rawrcam::imaging::RawSnapshot> frameMeta,
                          std::vector<uint16_t> rgb16, uint32_t width, uint32_t height,
                          DngCaptureContext context);
    std::optional<DngWriteCompletion> pollCompletion();
    bool busy() const noexcept;

   private:
    void joinWorker();
    mutable std::mutex mutex_;
    std::thread worker_;
    bool busy_ = false;
    std::optional<DngWriteCompletion> completion_;
};

}  // namespace rawrcam::encoding::dng
