#include "encoding/dng/DngCaptureWriter.h"
#include "diagnostics/timing/CaptureStageTimer.h"

#include <sys/resource.h>
#include <sys/stat.h>
#include <tinydng.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

#include "encoding/dng/DngMetadataAdapter.h"

namespace rawrcam::encoding::dng {
namespace {
// Seekable-fd sink for the TinyDNG streaming writer. Coalesces the many
// small encoder/header writes into 1MB pwrite batches; large strips bypass
// the buffer. Each DNG byte is written exactly once, in increasing offset
// order, except the final header patch at offset 0 (which flushes first).
class FdWriteIo {
   public:
    explicit FdWriteIo(int fd) : fd_(fd) { buffer_.reserve(kBufferBytes); }

    static size_t writeThunk(tinydng_write_io* io, uint64_t off, const void* data, size_t len) {
        return static_cast<FdWriteIo*>(io->backend)->write(off, data, len);
    }
    static uint64_t sizeThunk(tinydng_write_io* io) { return static_cast<FdWriteIo*>(io->backend)->highWater(); }
    tinydng_write_io io() {
        tinydng_write_io out{};
        out.write = &FdWriteIo::writeThunk;
        out.size = &FdWriteIo::sizeThunk;
        out.close = nullptr;
        out.backend = this;
        return out;
    }

    size_t write(uint64_t off, const void* data, size_t len) {
        if (len == 0) return 0;
        if (!buffer_.empty() && off != pos_ && !flush()) return 0;
        if (len >= kBufferBytes && buffer_.empty()) {
            if (!writeAll(off, data, len)) return 0;
            pos_ = off + len;
            highWater_ = std::max(highWater_, pos_);
            return len;
        }
        if (buffer_.empty() && off != pos_) {
            // Small non-sequential write (the final header patch): direct.
            if (!writeAll(off, data, len)) return 0;
            pos_ = off + len;
            highWater_ = std::max(highWater_, pos_);
            return len;
        }
        if (buffer_.size() + len > kBufferBytes && !flush()) return 0;
        if (buffer_.empty()) {
            bufOff_ = off;
        } else if (off != pos_) {
            return 0;
        }
        const auto* bytes = static_cast<const uint8_t*>(data);
        buffer_.insert(buffer_.end(), bytes, bytes + len);
        pos_ = off + len;
        highWater_ = std::max(highWater_, pos_);
        return len;
    }
    bool flush() {
        if (buffer_.empty()) return true;
        const bool ok = writeAll(bufOff_, buffer_.data(), buffer_.size());
        buffer_.clear();
        return ok;
    }
    uint64_t highWater() const { return highWater_; }
    double pwriteMs() const { return pwriteMs_; }

   private:
    static constexpr size_t kBufferBytes = 1u << 20;
    bool writeAll(uint64_t off, const void* data, size_t len) {
        const auto* p = static_cast<const uint8_t*>(data);
        size_t remaining = len;
        uint64_t cur = off;
        while (remaining > 0) {
#ifndef NDEBUG
            const double writeBegin = diagnostics::captureMonoMs();
#endif
            const ssize_t n = ::pwrite(fd_, p, remaining, static_cast<off_t>(cur));
#ifndef NDEBUG
            const int writeErrno = errno;
            pwriteMs_ += diagnostics::captureMonoMs() - writeBegin;
            errno = writeErrno;
#endif
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            p += static_cast<size_t>(n);
            cur += static_cast<uint64_t>(n);
            remaining -= static_cast<size_t>(n);
        }
        return true;
    }
    double pwriteMs_ = 0.0;
    int fd_ = -1;
    uint64_t pos_ = 0;
    uint64_t highWater_ = 0;
    uint64_t bufOff_ = 0;
    std::vector<uint8_t> buffer_;
};

std::string errorText(const tinydng_error& e) {
    return e.message[0] ? std::string("tinydng: ") + e.message : std::string("tinydng_write_failed");
}
}  // namespace

DngCaptureWriter::~DngCaptureWriter() { joinWorker(); }

bool DngCaptureWriter::busy() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return busy_;
}

bool DngCaptureWriter::start(std::shared_ptr<const rawrcam::imaging::RawSnapshot> frame, DngCaptureContext context) {
    // A rejected request closes its destination as context goes out of scope.
    if (!frame || !context.outputFd.valid()) return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_ || completion_) return false;
        busy_ = true;
    }
    try {
        worker_ = std::thread([this, frame = std::move(frame), context = std::move(context)]() mutable {
            // Background priority: file encoding must never preempt camera or
            // preview threads, especially on throttled silicon.
            ::setpriority(PRIO_PROCESS, 0, 10);
            diagnostics::CaptureStageTimer dngTiming("dng_encode_write_and_fsync", frame->requestId);
            CAPTURE_TIMING_LOG( "DNG_BEGIN requestId=%llu name=%s raw=%ux%u",
                static_cast<unsigned long long>(frame->requestId), context.displayName.c_str(), frame->width, frame->height);
            DngWriteCompletion done{};
            done.requestId = frame->requestId;
            done.displayName = context.displayName;
            const int fd = context.outputFd.get();
#ifndef NDEBUG
            double pwriteMs = 0.0;
#endif
            try {
                diagnostics::CaptureStageTimer metadataTiming("dng_metadata_adapt", frame->requestId);
                std::string adaptError;
                auto params = makeTinyDngWriteParams(*frame, context, &adaptError);
                metadataTiming.finish();
                if (!params) {
                    done.error = "metadata_adapter: " + adaptError;
                } else {
                    params->rebind();
                    diagnostics::CaptureStageTimer writeTiming("dng_encode_and_write", frame->requestId);
                    const auto writeStart = std::chrono::steady_clock::now();
                    tinydng_error err{};
                    tinydng_config cfg{};
                    tinydng_context* tctx = tinydng_context_create(&cfg, &err);
                    if (!tctx) {
                        done.error = errorText(err);
                    } else {
                        FdWriteIo fdio(fd);
                        tinydng_write_io io = fdio.io();
                        tinydng_writer* writer = nullptr;
                        tinydng_status st = tinydng_writer_create(tctx, io, &params->image, &params->options,
                                                                  &params->tiling, &writer, &err);
                        uint64_t endBytes = 0;
                        if (st != TINYDNG_OK) {
                            done.error = errorText(err);
                        } else {
                            st = writeTinyDngPayload(writer, *params, &err);
                            if (st == TINYDNG_OK) st = tinydng_writer_finish(writer, &err);
                            if (st != TINYDNG_OK) {
                                done.error = errorText(err);
                            } else if (!fdio.flush()) {
                                done.error = "output: failed writing buffered DNG bytes";
                            } else {
                                endBytes = fdio.highWater();
                            }
                        }
                        if (done.error.empty()) {
                            // Compressed payloads vary in size; drop any stale
                            // tail when the fd is reused (MediaStore).
                            if (::ftruncate(fd, static_cast<off_t>(endBytes)) != 0) {
                                done.error = "ftruncate failed: " + std::string(std::strerror(errno));
                            } else {
                                done.fileBytes = endBytes;
                            }
                        }
#ifndef NDEBUG
                        pwriteMs = fdio.pwriteMs();
#endif
                        tinydng_context_destroy(tctx);
                    }
                    writeTiming.finish();
                    const auto writeEnd = std::chrono::steady_clock::now();
                    done.writeMs = std::chrono::duration<double, std::milli>(writeEnd - writeStart).count();
                    if (done.error.empty() && done.fileBytes == 0) {
                        struct stat stbuf{};
                        if (::fstat(fd, &stbuf) == 0 && stbuf.st_size >= 0)
                            done.fileBytes = static_cast<uint64_t>(stbuf.st_size);
                    }
                    if (done.error.empty()) {
                        diagnostics::CaptureStageTimer syncTiming("dng_fsync", frame->requestId);
                        const auto fsyncStart = std::chrono::steady_clock::now();
                        if (::fsync(fd) != 0) done.error = "fsync failed: " + std::string(std::strerror(errno));
                        const auto fsyncEnd = std::chrono::steady_clock::now();
                        done.fsyncMs = std::chrono::duration<double, std::milli>(fsyncEnd - fsyncStart).count();
                    }
                    // (fileBytes fallback above covers unexpected paths; the
                    // primary value is the writer high-water mark.)
                }
            } catch (const std::exception& error) {
                done.error = error.what();
            } catch (...) {
                done.error = "dng_encoding_failed";
            }
            // Closed explicitly: a failed close can mean lost data on some file systems.
            if (::close(context.outputFd.release()) != 0 && done.error.empty())
                done.error = "close failed: " + std::string(std::strerror(errno));
            done.success = done.error.empty();
            CAPTURE_TIMING_LOG(
                "DNG_TIMING requestId=%llu name=%s writeMs=%.3f pwriteMs=%.3f nonPwriteMs=%.3f fsyncMs=%.3f bytes=%llu success=%d",
                static_cast<unsigned long long>(frame->requestId), done.displayName.c_str(), done.writeMs, pwriteMs,
                std::max(0.0, done.writeMs - pwriteMs), done.fsyncMs,
                static_cast<unsigned long long>(done.fileBytes), done.success ? 1 : 0);
            std::lock_guard<std::mutex> lock(mutex_);
            completion_ = std::move(done);
            busy_ = false;
        });
    } catch (...) {
        // The unstarted closure, which owns the destination, has already closed it.
        std::lock_guard<std::mutex> lock(mutex_);
        busy_ = false;
        return false;
    }
    return true;
}


bool DngCaptureWriter::startLinearRgb16(std::shared_ptr<const rawrcam::imaging::RawSnapshot> frameMeta,
                                        std::vector<uint16_t> rgb16, uint32_t width, uint32_t height,
                                        DngCaptureContext context) {
    const uint64_t expectedSamples = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 3u;
    if (!frameMeta || !context.outputFd.valid() || width == 0 || height == 0 ||
        rgb16.size() != expectedSamples) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_ || completion_) return false;
        busy_ = true;
    }
    try {
        worker_ = std::thread([this, frameMeta = std::move(frameMeta), rgb16 = std::move(rgb16),
                               width, height, context = std::move(context)]() mutable {
            ::setpriority(PRIO_PROCESS, 0, 10);
            diagnostics::CaptureStageTimer dngTiming("linear_dng_encode_write_and_fsync", frameMeta->requestId);
            DngWriteCompletion done{};
            done.requestId = frameMeta->requestId;
            done.displayName = context.displayName;
            const int fd = context.outputFd.get();
            try {
                std::string adaptError;
                auto params = makeTinyDngWriteParams(*frameMeta, context, &adaptError);
                if (!params) {
                    done.error = "metadata_adapter: " + adaptError;
                } else {
                    params->rebind();
                    // Convert CFA metadata into a processed 16-bit lossless LinearRaw DNG:
                    // denoising, defringing, FCC, LSC/vignette, highlight reconstruction, and
                    // sharpening are already baked into rgb16, while color matrices and exposure
                    // remain editable for applying looks downstream.
                    tinydng_raw_info& raw = params->raw;
                    for (int i = 0; i < 4; ++i) {
                        raw.black_level[i] = 0;
                        raw.black_level_exact[i] = 0.0;
                        raw.white_level[i] = 65535;
                    }
                    raw.black_level_present = 1;
                    raw.has_black_level_exact = 0;
                    raw.has_black_level_repeat = 0;
                    raw.white_level_present = 1;
                    raw.has_active_area = 0;
                    raw.has_crop = 0;
                    raw.has_cfa_layout = 0;
                    raw.linearization_table = nullptr;
                    raw.linearization_table_count = 0;
                    raw.noise_profile_count = 0;
                    // Post-WB scene-linear RGB: keep neutral at [1, 1, 1] so exposure/WB/looks adjust cleanly.
                    raw.as_shot_neutral[0] = 1.0;
                    raw.as_shot_neutral[1] = 1.0;
                    raw.as_shot_neutral[2] = 1.0;
                    raw.has_as_shot_neutral = 1;
                    raw.gainmaps = nullptr;
                    raw.gainmap_count = 0;
                    raw.vignettes = nullptr;
                    raw.vignette_count = 0;
                    raw.opcodes = nullptr;
                    raw.opcode_count = 0;

                    tinydng_write_image& img = params->image;
                    img.width = width;
                    img.height = height;
                    img.samples_per_pixel = 3;
                    img.bits_per_sample = 16;
                    img.sample_format = TINYDNG_SAMPLEFORMAT_UINT;
                    img.photometric = 34892;  // LinearRaw
                    img.cfa = nullptr;
                    img.data = reinterpret_cast<const uint8_t*>(rgb16.data());
                    img.data_size = rgb16.size() * sizeof(uint16_t);

                    constexpr uint32_t kTile = 256u;
                    tinydng_write_options writeOpts{};
                    writeOpts.big_endian = 0;
                    writeOpts.as_dng = 1;
                    writeOpts.compression = TINYDNG_COMPRESSION_NEW_JPEG;  // Lossless JPEG (7)
                    writeOpts.ljpeg_predictor = 1;
                    tinydng_tiling tiling{};
                    tiling.tile_width = kTile;
                    tiling.tile_length = kTile;
                    tiling.rows_per_strip = 0;

                    const auto writeStart = std::chrono::steady_clock::now();
                    tinydng_error err{};
                    tinydng_config cfg{};
                    tinydng_context* tctx = tinydng_context_create(&cfg, &err);
                    if (!tctx) {
                        done.error = errorText(err);
                    } else {
                        FdWriteIo fdio(fd);
                        tinydng_write_io io = fdio.io();
                        tinydng_writer* writer = nullptr;
                        tinydng_status st = tinydng_writer_create(tctx, io, &img, &writeOpts, &tiling, &writer, &err);
                        uint64_t endBytes = 0;
                        if (st != TINYDNG_OK) {
                            done.error = errorText(err);
                        } else {
                            const uint32_t across = (width + kTile - 1u) / kTile;
                            const uint32_t down = (height + kTile - 1u) / kTile;
                            std::vector<uint16_t> tile(static_cast<size_t>(kTile) * kTile * 3u);
                            const size_t srcRowSamples = static_cast<size_t>(width) * 3u;
                            for (uint32_t ty = 0; ty < down && st == TINYDNG_OK; ++ty) {
                                for (uint32_t tx = 0; tx < across && st == TINYDNG_OK; ++tx) {
                                    const uint32_t x0 = tx * kTile;
                                    const uint32_t y0 = ty * kTile;
                                    const uint32_t tw = std::min(kTile, width - x0);
                                    const uint32_t th = std::min(kTile, height - y0);
                                    for (uint32_t y = 0; y < th; ++y) {
                                        std::memcpy(tile.data() + static_cast<size_t>(y) * tw * 3u,
                                                    rgb16.data() + static_cast<size_t>(y0 + y) * srcRowSamples +
                                                        static_cast<size_t>(x0) * 3u,
                                                    static_cast<size_t>(tw) * 3u * sizeof(uint16_t));
                                    }
                                    st = tinydng_writer_write_tile(writer, ty * across + tx, tile.data(), &err);
                                }
                            }
                            if (st == TINYDNG_OK) st = tinydng_writer_finish(writer, &err);
                            if (st != TINYDNG_OK) {
                                done.error = errorText(err);
                            } else if (!fdio.flush()) {
                                done.error = "output: failed writing buffered Linear DNG bytes";
                            } else {
                                endBytes = fdio.highWater();
                            }
                        }
                        if (done.error.empty()) {
                            if (::ftruncate(fd, static_cast<off_t>(endBytes)) != 0) {
                                done.error = "ftruncate failed: " + std::string(std::strerror(errno));
                            } else {
                                done.fileBytes = endBytes;
                            }
                        }
                        tinydng_context_destroy(tctx);
                    }
                    const auto writeEnd = std::chrono::steady_clock::now();
                    done.writeMs = std::chrono::duration<double, std::milli>(writeEnd - writeStart).count();
                    if (done.error.empty()) {
                        const auto fsyncStart = std::chrono::steady_clock::now();
                        if (::fsync(fd) != 0) done.error = "fsync failed: " + std::string(std::strerror(errno));
                        const auto fsyncEnd = std::chrono::steady_clock::now();
                        done.fsyncMs = std::chrono::duration<double, std::milli>(fsyncEnd - fsyncStart).count();
                    }
                }
            } catch (const std::exception& error) {
                done.error = error.what();
            } catch (...) {
                done.error = "linear_dng_encoding_failed";
            }
            if (::close(context.outputFd.release()) != 0 && done.error.empty())
                done.error = "close failed: " + std::string(std::strerror(errno));
            done.success = done.error.empty();
            CAPTURE_TIMING_LOG(
                "LINEAR_DNG_TIMING requestId=%llu name=%s writeMs=%.3f fsyncMs=%.3f bytes=%llu success=%d",
                static_cast<unsigned long long>(frameMeta->requestId), done.displayName.c_str(), done.writeMs,
                done.fsyncMs, static_cast<unsigned long long>(done.fileBytes), done.success ? 1 : 0);
            std::lock_guard<std::mutex> lock(mutex_);
            completion_ = std::move(done);
            busy_ = false;
        });
    } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        busy_ = false;
        return false;
    }
    return true;
}

std::optional<DngWriteCompletion> DngCaptureWriter::pollCompletion() {
    std::optional<DngWriteCompletion> out;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!completion_) return std::nullopt;
        out = std::move(completion_);
        completion_.reset();
    }
    joinWorker();
    return out;
}

void DngCaptureWriter::joinWorker() {
    if (worker_.joinable()) worker_.join();
}

}  // namespace rawrcam::encoding::dng
