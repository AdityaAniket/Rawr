#include "encoding/jpeg/JpegCaptureWriter.h"
#include "encoding/jpeg/JpegExif.h"
#include "encoding/jpeg/JpegAspectCrop.h"
#include "encoding/jpeg/JpegIccProfile.h"

#include <android/log.h>
#include <gainmap/UltrahdrMux.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <spng.h>
#include <turbojpeg.h>

#include "StripJpegEncoder.h"
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#include "diagnostics/logging/RuntimeTraceRecorder.h"
#include "encoding/jpeg/JpegTimingsDescription.h"
#include "encoding/jpeg/JpegTimingsFormat.h"
#include "encoding/jpeg/UltraHdrMapFit.h"

namespace rawrcam::encoding::jpeg {
namespace {

bool writeAll(int fd, const unsigned char* data, std::size_t size, std::size_t* written = nullptr) {
    while (size > 0) {
        const ssize_t n = ::write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        if (written) *written += static_cast<std::size_t>(n);
        data += static_cast<std::size_t>(n);
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

std::string xmlEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 64);
    for (char ch : text) {
        switch (ch) {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            case '"':
                out += "&quot;";
                break;
            case '\'':
                out += "&apos;";
                break;
            default:
                out += ch;
                break;
        }
    }
    return out;
}

std::vector<unsigned char> buildXmp(const std::string& description,
                                    const std::optional<rawrcam::metadata::CaptureLevel>& level = std::nullopt,
                                    const std::optional<rawrcam::metadata::CaptureAmbient>& ambient = std::nullopt) {
    static constexpr char kXmpId[] = "http://ns.adobe.com/xap/1.0/";
    const std::string escaped = xmlEscape(description);
    const std::string xml =
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description xmlns:dc=\"http://purl.org/dc/elements/1.1/\"" +
        rawrcam::metadata::rawrXmpAttributes(level, ambient) +
        "><dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">" +
        escaped +
        "</rdf:li></rdf:Alt></dc:description>"
        "</rdf:Description></rdf:RDF></x:xmpmeta>";
    std::vector<unsigned char> payload;
    payload.insert(payload.end(), kXmpId, kXmpId + sizeof(kXmpId));  // includes required NUL
    payload.insert(payload.end(), xml.begin(), xml.end());
    return payload;
}

// UltraHDR gain map chroma subsampling (owner decision 2026-11-23: 4:2:0).
constexpr int kGainMapSubsampling = TJSAMP_420;
int tjSubsampling(ChromaSubsampling s) {
    switch (s) {
        case ChromaSubsampling::Yuv444:
            return TJSAMP_444;
        case ChromaSubsampling::Yuv422:
            return TJSAMP_422;
        case ChromaSubsampling::Yuv420:
            return TJSAMP_420;
        case ChromaSubsampling::Png444_16:
            return TJSAMP_444;
    }
    return TJSAMP_420;
}

inline std::uint16_t floatToUnorm16(float v) noexcept {
    if (!std::isfinite(v) || v <= 0.0f) return 0u;
    if (v >= 1.0f) return 65535u;
    return static_cast<std::uint16_t>(v * 65535.0f + 0.5f);
}

std::vector<unsigned char> cropPlanesF32(const float* src, std::uint32_t width, std::uint32_t /*height*/,
                                         const PixelCrop& c) {
    const std::size_t srcRow = static_cast<std::size_t>(width) * 16u;
    const std::size_t dstRow = static_cast<std::size_t>(c.width) * 16u;
    std::vector<unsigned char> out(dstRow * c.height);
    const auto* srcBytes = reinterpret_cast<const unsigned char*>(src);
    for (std::uint32_t y = 0; y < c.height; ++y) {
        std::memcpy(out.data() + static_cast<std::size_t>(y) * dstRow,
                    srcBytes + static_cast<std::size_t>(c.y + y) * srcRow + static_cast<std::size_t>(c.x) * 16u,
                    dstRow);
    }
    return out;
}

std::vector<unsigned char> resizePlanesF32(const float* src, std::uint32_t srcW, std::uint32_t srcH,
                                           std::uint32_t dstW, std::uint32_t dstH) {
    std::vector<unsigned char> out(static_cast<std::size_t>(dstW) * dstH * 16u);
    if (!src || !srcW || !srcH || !dstW || !dstH) return out;
    auto* dst = reinterpret_cast<float*>(out.data());
    struct Tap {
        int i[4];
        float w[4];
    };
    auto taps = [](std::uint32_t from, std::uint32_t to) {
        std::vector<Tap> t(to);
        const double scale = double(from) / to;
        for (std::uint32_t d = 0; d < to; ++d) {
            const double s = (d + 0.5) * scale - 0.5;
            const int base = int(std::floor(s));
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                const int idx = std::clamp(base - 1 + k, 0, int(from) - 1);
                const float wgt = detail::catmullRom(float(s - (base - 1 + k)));
                t[d].i[k] = idx;
                t[d].w[k] = wgt;
                sum += wgt;
            }
            if (sum != 0.0f)
                for (float& w : t[d].w) w /= sum;
        }
        return t;
    };
    const auto tx = taps(srcW, dstW), ty = taps(srcH, dstH);
    const std::size_t srcRowFloats = static_cast<std::size_t>(srcW) * 4u;
    const std::size_t dstRowFloats = static_cast<std::size_t>(dstW) * 4u;
    auto work = [&](std::uint32_t y0, std::uint32_t y1) {
        std::vector<float> cache(4u * dstRowFloats);
        int cached[4] = {-1, -1, -1, -1};
        auto row = [&](int sy) -> const float* {
            const int slot = sy & 3;
            float* r = cache.data() + static_cast<std::size_t>(slot) * dstRowFloats;
            if (cached[slot] != sy) {
                const float* s = src + static_cast<std::size_t>(sy) * srcRowFloats;
                for (std::uint32_t x = 0; x < dstW; ++x) {
                    const Tap& t = tx[x];
                    for (int c = 0; c < 4; ++c) {
                        float v = 0.0f;
                        for (int k = 0; k < 4; ++k) v += t.w[k] * s[static_cast<std::size_t>(t.i[k]) * 4u + c];
                        r[static_cast<std::size_t>(x) * 4u + c] = v;
                    }
                }
                cached[slot] = sy;
            }
            return r;
        };
        for (std::uint32_t y = y0; y < y1; ++y) {
            const Tap& t = ty[y];
            const float* r[4];
            for (int k = 0; k < 4; ++k) r[k] = row(t.i[k]);
            float* d = dst + static_cast<std::size_t>(y) * dstRowFloats;
            for (std::size_t i = 0; i < dstRowFloats; ++i) {
                const float v = t.w[0] * r[0][i] + t.w[1] * r[1][i] + t.w[2] * r[2][i] + t.w[3] * r[3][i];
                d[i] = std::clamp(v, 0.0f, 1.0f);
            }
        }
    };
    const std::uint32_t threads = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    std::vector<std::thread> pool;
    const std::uint32_t chunk = (dstH + threads - 1u) / threads;
    for (std::uint32_t t = 0; t < threads; ++t) {
        const std::uint32_t a = t * chunk, b = std::min(dstH, a + chunk);
        if (a < b) pool.emplace_back(work, a, b);
    }
    for (auto& th : pool) th.join();
    return out;
}

bool encodePng48(const unsigned char* srcPixels, bool isRgba32f, std::uint32_t width, std::uint32_t height,
                 JpegCaptureContext& context, int fd, double& encodeMsOut, std::string& error) {
    const auto tStart = std::chrono::steady_clock::now();
    const std::uint16_t orient = context.exifOrientation;
    const bool swapDims = (orient >= 5u && orient <= 8u);
    const std::uint32_t outW = swapDims ? height : width;
    const std::uint32_t outH = swapDims ? width : height;
    const std::size_t outPixelCount = static_cast<std::size_t>(outW) * static_cast<std::size_t>(outH);
    std::vector<unsigned char> rgb16be(outPixelCount * 6u);

    auto mapSrcIndex = [width, height, orient](std::uint32_t dx, std::uint32_t dy) noexcept -> std::size_t {
        std::uint32_t sx = dx, sy = dy;
        switch (orient) {
            case 2u: sx = width - 1u - dx; sy = dy; break;
            case 3u: sx = width - 1u - dx; sy = height - 1u - dy; break;
            case 4u: sx = dx; sy = height - 1u - dy; break;
            case 5u: sx = dy; sy = dx; break;
            case 6u: sx = dy; sy = height - 1u - dx; break;
            case 7u: sx = width - 1u - dy; sy = height - 1u - dx; break;
            case 8u: sx = width - 1u - dy; sy = dx; break;
            default: sx = dx; sy = dy; break;
        }
        return static_cast<std::size_t>(sy) * width + sx;
    };

    // Note: orient == 6 (Rotate 90 CW) on display means pixel (dx, dy) in upright image comes from
    // src (dy, height - 1 - dx); check against present.frag:
    //   exifOrientation == 6 => vec2(q.y, 1.0 - q.x) => src x = dy, src y = height - 1 - dx. Exact match!
    const float* rgba32f = isRgba32f ? reinterpret_cast<const float*>(srcPixels) : nullptr;
    for (std::uint32_t dy = 0; dy < outH; ++dy) {
        unsigned char* row = rgb16be.data() + static_cast<std::size_t>(dy) * outW * 6u;
        for (std::uint32_t dx = 0; dx < outW; ++dx) {
            const std::size_t si = (orient == 1u) ? (static_cast<std::size_t>(dy) * width + dx) : mapSrcIndex(dx, dy);
            unsigned char* px = row + static_cast<std::size_t>(dx) * 6u;
            if (isRgba32f) {
                const std::uint16_t r = floatToUnorm16(rgba32f[si * 4u + 0u]);
                const std::uint16_t g = floatToUnorm16(rgba32f[si * 4u + 1u]);
                const std::uint16_t b = floatToUnorm16(rgba32f[si * 4u + 2u]);
                px[0] = static_cast<unsigned char>(r >> 8u);
                px[1] = static_cast<unsigned char>(r & 0xffu);
                px[2] = static_cast<unsigned char>(g >> 8u);
                px[3] = static_cast<unsigned char>(g & 0xffu);
                px[4] = static_cast<unsigned char>(b >> 8u);
                px[5] = static_cast<unsigned char>(b & 0xffu);
            } else {
                const unsigned char r = srcPixels[si * 4u + 0u];
                const unsigned char g = srcPixels[si * 4u + 1u];
                const unsigned char b = srcPixels[si * 4u + 2u];
                px[0] = r; px[1] = r;
                px[2] = g; px[3] = g;
                px[4] = b; px[5] = b;
            }
        }
    }

    spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    if (!ctx) {
        error = "spng_ctx_new failed";
        return false;
    }
    spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    spng_set_option(ctx, SPNG_IMG_COMPRESSION_LEVEL, 1);
    spng_set_option(ctx, SPNG_FILTER_CHOICE, SPNG_FILTER_CHOICE_SUB);
    struct spng_ihdr ihdr{};
    ihdr.width = outW;
    ihdr.height = outH;
    ihdr.bit_depth = 16;
    ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR;
    if (const int err = spng_set_ihdr(ctx, &ihdr); err != 0) {
        error = std::string("spng_set_ihdr failed: ") + spng_strerror(err);
        spng_ctx_free(ctx);
        return false;
    }
    const bool displayP3 = context.outputGamut == OutputGamut::DisplayP3;
    std::vector<std::uint8_t> iccProfile = icc_detail::buildProfile(displayP3);
    bool iccAttached = false;
    if (!iccProfile.empty()) {
        struct spng_iccp iccp{};
        const char* profileName = displayP3 ? "Display P3" : "sRGB IEC61966-2.1";
        std::strncpy(iccp.profile_name, profileName, sizeof(iccp.profile_name) - 1);
        iccp.profile_len = iccProfile.size();
        iccp.profile = reinterpret_cast<char*>(iccProfile.data());
        if (spng_set_iccp(ctx, &iccp) == 0) {
            iccAttached = true;
        }
    }
    if (!iccAttached) {
        spng_set_srgb(ctx, 0);
    }
    // Embed eXIf chunk (raw TIFF payload without the 6-byte "Exif\0\0" JPEG prefix).
    // Pixels are physically rotated upright above, so EXIF Orientation is set to 1.
    context.exifOrientation = 1u;
    const auto exifPayload = buildExif(context, outW, outH);
    if (exifPayload.size() > 6u &&
        std::memcmp(exifPayload.data(), "Exif\0\0", 6u) == 0) {
        struct spng_exif spngExif{};
        spngExif.length = exifPayload.size() - 6u;
        spngExif.data = const_cast<char*>(reinterpret_cast<const char*>(exifPayload.data() + 6u));
        spng_set_exif(ctx, &spngExif);
    }
    if (const int err = spng_encode_image(ctx, rgb16be.data(), rgb16be.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
        err != 0) {
        error = std::string("spng_encode_image failed: ") + spng_strerror(err);
        spng_ctx_free(ctx);
        return false;
    }
    std::size_t pngSize = 0;
    int bufErr = 0;
    void* pngBuf = spng_get_png_buffer(ctx, &pngSize, &bufErr);
    if (!pngBuf || bufErr != 0 || pngSize == 0) {
        error = std::string("spng_get_png_buffer failed: ") + spng_strerror(bufErr);
        if (pngBuf) std::free(pngBuf);
        spng_ctx_free(ctx);
        return false;
    }
    encodeMsOut = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tStart).count();
    const bool wrote = writeAll(fd, static_cast<const unsigned char*>(pngBuf), pngSize);
    if (!wrote) {
        error = "PNG write failed: " + std::string(std::strerror(errno));
    }
    std::free(pngBuf);
    spng_ctx_free(ctx);
    return wrote;
}

}  // namespace

JpegCaptureWriter::~JpegCaptureWriter() { reset(); }

namespace {
const std::vector<unsigned char>& iccFor(const JpegCaptureContext& context) {
    return iccApp2Segment(context.outputGamut == OutputGamut::DisplayP3);
}
// Pure byte mux (MPF + GContainer/hdrgm XMP + ISO 21496-1); ported constants
// live in gainmap::UltrahdrMux.
 bool assembleUltraHdr(const unsigned char* baseJpeg, std::size_t baseSize, const unsigned char* mapJpeg,
                       std::size_t mapSize, const std::vector<unsigned char>& exif, const JpegCaptureContext& context,
                       gainmap::UltrahdrMuxParts& out, std::string& error) {
     gainmap::UltrahdrMuxParams params;
     params.gainMapMinLog2 = context.ultraHdr.gainMapMinLog2;
     params.gainMapMaxLog2 = context.ultraHdr.gainMapMaxLog2;
     params.gamma = context.ultraHdr.gamma;
     params.offsetSdr = context.ultraHdr.offsetSdr;
     params.offsetHdr = context.ultraHdr.offsetHdr;
     params.hdrCapacityMinLog2 = context.ultraHdr.hdrCapacityMinLog2;
     params.hdrCapacityMaxLog2 = context.ultraHdr.hdrCapacityMaxLog2;
     params.multiChannel = context.ultraHdr.multiChannelMap;
     params.iccApp2 = iccFor(context).data();
     params.iccApp2Size = iccFor(context).size();
    gainmap::UltrahdrMuxResult result = gainmap::UltrahdrMux::assembleParts(
        baseJpeg, baseSize, mapJpeg, mapSize, exif.empty() ? nullptr : exif.data(), exif.size(), params, out);
    if (!result.ok) {
        error = result.error.empty() ? "ultrahdr_mux_failed" : result.error;
        return false;
    }
    return true;
}

// Legacy SDR fallback when the UltraHDR assembly fails (gain map encode or
// mux error, oversize metadata). Writes the already-encoded base JPEG with
// EXIF + XMP so the shot survives as SDR instead of a 0-byte file. Returns
// false only if the fallback itself cannot be written.
bool writeUltraHdrFallback(int fd, const unsigned char* baseJpeg, std::size_t baseSize, JpegCaptureContext& context,
                           std::uint32_t width, std::uint32_t height, double baseMs, std::uint64_t requestId,
                           const std::string& originalError, double& encodeMsOut) {
    // Honest timings: the file is SDR, so the description drops the gainmap
    // stage instead of claiming UltraHDR.
    context.imageDescription = appendProcessingTimes(context, baseMs);
    const auto exif = buildExif(context, width, height);
    const auto xmp = buildXmp(context.imageDescription, context.level, context.ambient);
    if (exif.size() + 2u > 65535u || xmp.size() + 2u > 65535u) return false;
    const unsigned char exifHeader[4] = {
        0xFFu,
        0xE1u,
        static_cast<unsigned char>(((exif.size() + 2u) >> 8u) & 0xffu),
        static_cast<unsigned char>((exif.size() + 2u) & 0xffu),
    };
    const unsigned char xmpHeader[4] = {
        0xFFu,
        0xE1u,
        static_cast<unsigned char>(((xmp.size() + 2u) >> 8u) & 0xffu),
        static_cast<unsigned char>((xmp.size() + 2u) & 0xffu),
    };
    if (!writeAll(fd, baseJpeg, 2u) || !writeAll(fd, exifHeader, sizeof(exifHeader)) ||
        !writeAll(fd, exif.data(), exif.size()) || !writeAll(fd, xmpHeader, sizeof(xmpHeader)) ||
        !writeAll(fd, xmp.data(), xmp.size()) ||
        !writeAll(fd, iccFor(context).data(), iccFor(context).size()) || !writeAll(fd, baseJpeg + 2u, baseSize - 2u)) {
        return false;
    }
    encodeMsOut = baseMs;
    __android_log_print(ANDROID_LOG_WARN, "RawrCamNative",
                        "JPEG_UHDR_FALLBACK requestId=%llu original_error=%s fallback=legacy_sdr",
                        (unsigned long long)requestId, originalError.c_str());
    return true;
}
// The strip-parallel encoder (pixels identical to one tj3Compress8 with these settings); false = encode on one
// thread as before. The output, like tj3Compress8's, is released with tj3Free.
bool encodeParallel(const unsigned char* pixels, std::uint32_t width, std::uint32_t height, int quality, int subsamp,
                    std::uint64_t requestId, unsigned char** jpeg, std::size_t* size, StripJpeg* segmented = nullptr) {
    // `adb shell setprop debug.rawr.jpeg_strips 0` encodes on one thread (A/B checks of the strip encoder).
    char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.rawr.jpeg_strips", prop) > 0 && prop[0] == '0') {
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "JPEG_STRIPS requestId=%llu one_thread reason=debug_prop",
                            (unsigned long long)requestId);
        return false;
    }
    int strips = 0;
    std::string why;
    const bool encoded = segmented
        ? segmented->encodeRgba8(pixels, static_cast<int>(width), static_cast<int>(height), quality, subsamp, &why)
        : encodeStripsRgba8(pixels, static_cast<int>(width), static_cast<int>(height), quality, subsamp, jpeg, size,
                            &strips, &why);
    if (encoded) {
        if (segmented) {
            strips = segmented->stripsUsed();
            *size = segmented->byteSize();
        }
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "JPEG_STRIPS requestId=%llu strips=%d",
                            (unsigned long long)requestId, strips);
        return true;
    }
    __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "JPEG_STRIPS requestId=%llu one_thread reason=%s",
                        (unsigned long long)requestId, why.c_str());
    return false;
}

// From Steve's Galaxy build: the burst's detail for a digitally zoomed photo (JpegCaptureContext::zoomDetail).
void addZoomDetail(JpegCaptureContext& context, std::vector<unsigned char>& enlarged, std::uint32_t width, std::uint32_t height,
                   const std::vector<unsigned char>& window, std::uint32_t x, std::uint32_t y, std::uint32_t windowWidth,
                   std::uint32_t windowHeight) {
    if (!context.zoomDetail) return;
    const auto line = context.zoomDetail(enlarged.data(), width, height, window.data(), x, y, windowWidth, windowHeight);
    context.zoomDetail = {};  // what it holds is not needed any more
    if (!line.empty() && !context.imageDescription.empty()) context.imageDescription += line;
}
}  // namespace

bool JpegCaptureWriter::busy() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return busy_;
}

bool JpegCaptureWriter::start(std::uint64_t requestId, const void* rgba8, std::size_t rgbaBytes, std::uint32_t width,
                              std::uint32_t height, JpegCaptureContext context) {
    if (requestId == 0 || !rgba8 || width == 0 || height == 0 || !context.outputFd.valid() || context.quality < 95 ||
        context.quality > 100) {
        __android_log_print(ANDROID_LOG_WARN, "RawrCamNative", "JPEG_WRITER_REJECTED requestId=%llu invalid_args",
                            (unsigned long long)requestId);
        return false;
    }
    const std::uint64_t required8 = static_cast<std::uint64_t>(width) * height * 4u;
    const std::uint64_t requiredF32 = static_cast<std::uint64_t>(width) * height * 16u;
    const bool isRgba32f =
        (context.subsampling == ChromaSubsampling::Png444_16 &&
         requiredF32 <= std::numeric_limits<std::size_t>::max() &&
         rgbaBytes == static_cast<std::size_t>(requiredF32));
    if (!isRgba32f &&
        (required8 > std::numeric_limits<std::size_t>::max() || rgbaBytes != static_cast<std::size_t>(required8))) {
        __android_log_print(ANDROID_LOG_WARN, "RawrCamNative", "JPEG_WRITER_REJECTED requestId=%llu size_mismatch",
                            (unsigned long long)requestId);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_ || completion_) {
            __android_log_print(ANDROID_LOG_WARN, "RawrCamNative", "JPEG_WRITER_REJECTED requestId=%llu busy=%d",
                                (unsigned long long)requestId, busy_ ? 1 : 0);
            return false;
        }
        busy_ = true;
    }
    joinWorker();
    const auto* pixels = static_cast<const unsigned char*>(rgba8);
    std::vector<unsigned char> aspectPixels;
    std::uint32_t originX = 0, originY = 0;  // of the aspect crop, for the zoom detail
    if (context.aspectNum && context.aspectDen) {
        const auto crop = aspectCrop(width, height, context.aspectNum, context.aspectDen);
        if (crop.width != width || crop.height != height) {
            aspectPixels = isRgba32f
                               ? cropPlanesF32(reinterpret_cast<const float*>(pixels), width, height, crop)
                               : cropPlanes(pixels, width, height, 1, crop);
            __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                "JPEG_ASPECT_CROP requestId=%llu aspect=%u:%u %ux%u -> %ux%u",
                                (unsigned long long)requestId, context.aspectNum, context.aspectDen, width, height,
                                crop.width, crop.height);
            pixels = aspectPixels.data();
            width = crop.width;
            height = crop.height;
            originX = crop.x;
            originY = crop.y;
        }
    }
    if (context.digitalZoom > 1.001f) {
        // Rawr 17U fork: digital zoom - the centre window, scaled back to the size the aspect left (GCam style).
        const auto crop = zoomCrop(width, height, context.digitalZoom);
        if (isRgba32f) {
            const auto window = cropPlanesF32(reinterpret_cast<const float*>(pixels), width, height, crop);
            aspectPixels = resizePlanesF32(reinterpret_cast<const float*>(window.data()), crop.width, crop.height,
                                           width, height);
        } else {
            const auto window = cropPlanes(pixels, width, height, 1, crop);
            aspectPixels = resizePlanes(window.data(), crop.width, crop.height, 1, width, height);
            addZoomDetail(context, aspectPixels, width, height, window, originX + crop.x, originY + crop.y, crop.width,
                          crop.height);
        }
        pixels = aspectPixels.data();
        if (gZoomedFocal35.load(std::memory_order_relaxed)) context.focal35Zoom = context.digitalZoom;
        context.digitalZoomRatio = std::array<std::uint32_t, 2>{std::uint32_t(std::lround(context.digitalZoom * 100.0f)), 100u};
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "JPEG_DIGITAL_ZOOM requestId=%llu zoom=%.2f %ux%u of %ux%u",
                            (unsigned long long)requestId, double(context.digitalZoom), crop.width, crop.height, width,
                            height);
    }
    try {
        worker_ = std::thread([this, requestId, pixels, isRgba32f, width, height, aspectPixels = std::move(aspectPixels),
                               context = std::move(context)]() mutable {
            // Background priority: file encoding must never preempt camera or
            // preview threads, especially on throttled silicon.
            ::setpriority(PRIO_PROCESS, 0, 10);
            JpegWriteCompletion done{};
            done.requestId = requestId;
            done.displayName = context.displayName;
            done.filmFallbackMemory = context.filmFallbackMemory;
            const int fd = context.outputFd.get();
            diagnostics::RuntimeTraceRecorder::instance().record(diagnostics::RuntimeTraceStage::JpegEncodeBegin, 0,
                                                                 requestId);
            const auto t0 = std::chrono::steady_clock::now();
            if (context.subsampling == ChromaSubsampling::Png444_16) {
                try {
                    double pngEncodeMs = 0.0;
                    if (encodePng48(pixels, isRgba32f, width, height, context, fd, pngEncodeMs, done.error)) {
                        done.encodeMs = pngEncodeMs;
                    }
                } catch (const std::exception& error) {
                    done.error = error.what();
                } catch (...) {
                    done.error = "png_encoding_failed";
                }
                if (done.error.empty()) {
                    const auto fs0 = std::chrono::steady_clock::now();
                    if (::fsync(fd) != 0) done.error = "fsync failed: " + std::string(std::strerror(errno));
                    const auto fs1 = std::chrono::steady_clock::now();
                    done.fsyncMs = std::chrono::duration<double, std::milli>(fs1 - fs0).count();
                }
                struct stat st{};
                if (done.error.empty() && ::fstat(fd, &st) == 0 && st.st_size >= 0)
                    done.fileBytes = static_cast<std::uint64_t>(st.st_size);
                if (::close(context.outputFd.release()) != 0 && done.error.empty())
                    done.error = "close failed: " + std::string(std::strerror(errno));
                done.success = done.error.empty();
                if (done.success) {
                    __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                        "PNG_WRITE_DONE requestId=%llu src=%s bytes=%llu encodeMs=%.1f fsyncMs=%.1f",
                                        (unsigned long long)done.requestId, isRgba32f ? "fp32" : "rgba8", (unsigned long long)done.fileBytes,
                                        done.encodeMs, done.fsyncMs);
                } else {
                    __android_log_print(ANDROID_LOG_ERROR, "RawrCamNative", "PNG_WRITE_FAIL requestId=%llu error=%s",
                                        (unsigned long long)done.requestId, done.error.c_str());
                }
                diagnostics::RuntimeTraceRecorder::instance().record(diagnostics::RuntimeTraceStage::JpegEncodeEnd, 0,
                                                                     requestId, -1, 0, 0, done.success ? 1u : 0u);
                std::lock_guard<std::mutex> lock(mutex_);
                completion_ = std::move(done);
                busy_ = false;
                return;
            }
            tjhandle handle = tj3Init(TJINIT_COMPRESS);
            unsigned char* jpegBuf = nullptr;
            std::size_t jpegSize = 0;
            StripJpeg segmented;
            // A/B the allocation change in the same APK, with identical pixels,
            // encoder settings and GPU work. Default remains the segmented path.
            char streamProp[PROP_VALUE_MAX] = {};
            const bool streamStrips = __system_property_get("debug.rawr.jpeg_stream", streamProp) <= 0 ||
                                      streamProp[0] != '0';
            try {
                if (!handle) {
                    done.error = "tj3Init failed";
                } else if (tj3Set(handle, TJPARAM_QUALITY, context.quality) != 0 ||
                           tj3Set(handle, TJPARAM_SUBSAMP, tjSubsampling(context.subsampling)) != 0 ||
                           // Explicitly select libjpeg-turbo's accurate integer DCT (ISLOW-equivalent).
                           // This is already the TurboJPEG default, but setting FASTDCT=0 makes the
                           // production contract and device diagnostics independent of library defaults.
                           tj3Set(handle, TJPARAM_FASTDCT, 0) != 0) {
                    done.error = tj3GetErrorStr(handle);
                } else if (!encodeParallel(pixels, width, height, context.quality, tjSubsampling(context.subsampling),
                                           requestId, &jpegBuf, &jpegSize, streamStrips ? &segmented : nullptr) &&
                           tj3Compress8(handle, pixels, static_cast<int>(width), 0, static_cast<int>(height), TJPF_RGBA,
                                        &jpegBuf, &jpegSize) != 0) {
                    done.error = tj3GetErrorStr(handle);
                } else if (jpegSize < 2 || (!segmented.byteSize() &&
                           (!jpegBuf || jpegBuf[0] != 0xFFu || jpegBuf[1] != 0xD8u))) {
                    done.error = "libjpeg-turbo returned invalid JPEG SOI";
                } else {
                    const auto encodedAt = std::chrono::steady_clock::now();
                    done.encodeMs = std::chrono::duration<double, std::milli>(encodedAt - t0).count();
                    context.imageDescription = appendProcessingTimes(context, done.encodeMs);
                    const auto exif = buildExif(context, width, height);
                    const auto xmp = buildXmp(context.imageDescription, context.level, context.ambient);
                    if (exif.size() + 2u > 65535u || xmp.size() + 2u > 65535u) {
                        done.error = "metadata APP1 payload too large";
                    } else {
                        const unsigned char exifHeader[4] = {
                            0xFFu,
                            0xE1u,
                            static_cast<unsigned char>(((exif.size() + 2u) >> 8u) & 0xffu),
                            static_cast<unsigned char>((exif.size() + 2u) & 0xffu),
                        };
                        const unsigned char xmpHeader[4] = {
                            0xFFu,
                            0xE1u,
                            static_cast<unsigned char>(((xmp.size() + 2u) >> 8u) & 0xffu),
                            static_cast<unsigned char>((xmp.size() + 2u) & 0xffu),
                        };
                        const unsigned char soi[] = {0xFFu, 0xD8u};
                        // Metadata is inserted after SOI as before. The strip path writes the same
                        // joined JPEG as bounded chunks, avoiding a full compressed-image copy.
                        bool firstChunk = true;
                        const auto writeBody = [&] {
                            if (!segmented.byteSize()) return writeAll(fd, jpegBuf + 2u, jpegSize - 2u);
                            return segmented.writeTo([&](const unsigned char* data, std::size_t size) {
                                if (firstChunk) {
                                    data += 2u;
                                    size -= 2u;
                                    firstChunk = false;
                                }
                                return writeAll(fd, data, size);
                            });
                        };
                        if (!writeAll(fd, soi, sizeof(soi)) || !writeAll(fd, exifHeader, sizeof(exifHeader)) ||
                            !writeAll(fd, exif.data(), exif.size()) || !writeAll(fd, xmpHeader, sizeof(xmpHeader)) ||
                            !writeAll(fd, xmp.data(), xmp.size()) ||
                            !writeAll(fd, iccFor(context).data(), iccFor(context).size()) || !writeBody()) {
                            done.error = "JPEG write failed: " + std::string(std::strerror(errno));
                        }
                    }
                }
            } catch (const std::exception& error) {
                done.error = error.what();
            } catch (...) {
                done.error = "jpeg_encoding_failed";
            }
            if (jpegBuf) tj3Free(jpegBuf);
            segmented.reset();
            if (handle) tj3Destroy(handle);
            if (done.error.empty()) {
                const auto fs0 = std::chrono::steady_clock::now();
                if (::fsync(fd) != 0) done.error = "fsync failed: " + std::string(std::strerror(errno));
                const auto fs1 = std::chrono::steady_clock::now();
                done.fsyncMs = std::chrono::duration<double, std::milli>(fs1 - fs0).count();
            }
            struct stat st{};
            if (done.error.empty() && ::fstat(fd, &st) == 0 && st.st_size >= 0)
                done.fileBytes = static_cast<std::uint64_t>(st.st_size);
            // Closed explicitly: a failed close can mean lost data on some file systems.
            if (::close(context.outputFd.release()) != 0 && done.error.empty())
                done.error = "close failed: " + std::string(std::strerror(errno));
            done.success = done.error.empty();
            if (done.success) {
                __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                    "JPEG_WRITE_DONE requestId=%llu bytes=%llu encodeMs=%.1f fsyncMs=%.1f",
                                    (unsigned long long)done.requestId, (unsigned long long)done.fileBytes,
                                    done.encodeMs, done.fsyncMs);
            } else {
                __android_log_print(ANDROID_LOG_ERROR, "RawrCamNative", "JPEG_WRITE_FAIL requestId=%llu error=%s",
                                    (unsigned long long)done.requestId, done.error.c_str());
            }
            diagnostics::RuntimeTraceRecorder::instance().record(diagnostics::RuntimeTraceStage::JpegEncodeEnd, 0,
                                                                 requestId, -1, 0, 0, done.success ? 1u : 0u);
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

bool JpegCaptureWriter::startUltraHdr(std::uint64_t requestId, const void* rgba8, std::size_t rgbaBytes,
                                      std::uint32_t width, std::uint32_t height, const void* mapRgba8,
                                      std::size_t mapBytes, std::uint32_t mapWidth, std::uint32_t mapHeight,
                                      JpegCaptureContext context) {
    if (!context.ultraHdr.enabled || context.subsampling == ChromaSubsampling::Png444_16) {
        context.ultraHdr.enabled = false;
        return start(requestId, rgba8, rgbaBytes, width, height, std::move(context));
    }
    if (requestId == 0 || !rgba8 || width == 0 || height == 0 || !mapRgba8 || mapWidth == 0 || mapHeight == 0 ||
        !context.outputFd.valid() || context.quality < 95 || context.quality > 100) {
        __android_log_print(ANDROID_LOG_WARN, "RawrCamNative", "JPEG_UHDR_REJECTED requestId=%llu invalid_args",
                            (unsigned long long)requestId);
        return false;
    }
    const std::uint64_t required = static_cast<std::uint64_t>(width) * height * 4u;
    const std::uint64_t mapRequired = static_cast<std::uint64_t>(mapWidth) * mapHeight * 4u;
    if (required > std::numeric_limits<std::size_t>::max() || rgbaBytes != static_cast<std::size_t>(required) ||
        mapRequired > std::numeric_limits<std::size_t>::max() / 2u ||
        (mapBytes != static_cast<std::size_t>(mapRequired) && mapBytes != static_cast<std::size_t>(mapRequired * 2u))) {
        __android_log_print(ANDROID_LOG_WARN, "RawrCamNative", "JPEG_UHDR_REJECTED requestId=%llu size_mismatch",
                            (unsigned long long)requestId);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_ || completion_) {
            __android_log_print(ANDROID_LOG_WARN, "RawrCamNative", "JPEG_UHDR_REJECTED requestId=%llu busy=%d",
                                (unsigned long long)requestId, busy_ ? 1 : 0);
            return false;
        }
        busy_ = true;
    }
    joinWorker();
    const auto* pixels = static_cast<const unsigned char*>(rgba8);
    const auto* mapPixels = static_cast<const unsigned char*>(mapRgba8);
    const bool mapHasChromaticityPlane = mapBytes == mapRequired * 2u;
    const bool hasCaptureColor =
        context.fittedGainMap ? context.fittedGainMap->captureColor : mapHasChromaticityPlane;
    const int mapQuality = hasCaptureColor ? 95 : std::clamp(context.ultraHdr.gainmapQuality, 1, 100);
    std::vector<unsigned char> aspectPixels, aspectMap;
    std::uint32_t originX = 0, originY = 0;  // of the aspect crop, for the zoom detail
    // The crop copies the image (hundreds of MB at 200 MP): an allocation failure must release the writer.
    try {
        if (context.aspectNum && context.aspectDen) {
            const auto crop = aspectCrop(width, height, context.aspectNum, context.aspectDen);
            if (crop.width != width || crop.height != height) {
                const auto mapCrop = scaledCrop(crop, width, height, mapWidth, mapHeight);
                aspectPixels = cropPlanes(pixels, width, height, 1, crop);
                // GPU-fitted capture-colour maps arrive as one fitted plane:
                // the chromaticity plane was already folded into the remap.
                aspectMap = cropPlanes(mapPixels, mapWidth, mapHeight, mapHasChromaticityPlane ? 2u : 1u, mapCrop);
                __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                    "JPEG_ASPECT_CROP requestId=%llu aspect=%u:%u %ux%u -> %ux%u map %ux%u -> %ux%u",
                                    (unsigned long long)requestId, context.aspectNum, context.aspectDen, width, height,
                                    crop.width, crop.height, mapWidth, mapHeight, mapCrop.width, mapCrop.height);
                pixels = aspectPixels.data();
                width = crop.width;
                height = crop.height;
                originX = crop.x;
                originY = crop.y;
                mapPixels = aspectMap.data();
                mapWidth = mapCrop.width;
                mapHeight = mapCrop.height;
            }
        }
        if (context.digitalZoom > 1.001f) {
            // Rawr 17U fork: digital zoom, the image and its gain map alike (see the SDR path).
            // From Ed's #236: a GPU-fitted capture-colour map is one plane, so count the planes the map really has.
            const std::uint32_t mapPlanes = mapHasChromaticityPlane ? 2u : 1u;
            const auto crop = zoomCrop(width, height, context.digitalZoom);
            const auto mapCrop = scaledCrop(crop, width, height, mapWidth, mapHeight);
            const auto window = cropPlanes(pixels, width, height, 1, crop);
            aspectPixels = resizePlanes(window.data(), crop.width, crop.height, 1, width, height);
            addZoomDetail(context, aspectPixels, width, height, window, originX + crop.x, originY + crop.y, crop.width, crop.height);
            pixels = aspectPixels.data();
            const auto mapWindow = cropPlanes(mapPixels, mapWidth, mapHeight, mapPlanes, mapCrop);
            aspectMap = resizePlanes(mapWindow.data(), mapCrop.width, mapCrop.height, mapPlanes, mapWidth, mapHeight);
            mapPixels = aspectMap.data();
            if (gZoomedFocal35.load(std::memory_order_relaxed)) context.focal35Zoom = context.digitalZoom;
            context.digitalZoomRatio = std::array<std::uint32_t, 2>{std::uint32_t(std::lround(context.digitalZoom * 100.0f)), 100u};
            __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "JPEG_DIGITAL_ZOOM requestId=%llu zoom=%.2f %ux%u of %ux%u hdr",
                                (unsigned long long)requestId, double(context.digitalZoom), crop.width, crop.height, width,
                                height);
        }
        worker_ = std::thread([this, requestId, pixels, width, height, mapPixels, mapWidth, mapHeight, mapQuality,
                               hasCaptureColor, aspectPixels = std::move(aspectPixels),
                               aspectMap = std::move(aspectMap), context = std::move(context)]() mutable {
            ::setpriority(PRIO_PROCESS, 0, 10);
            JpegWriteCompletion done{};
            done.requestId = requestId;
            done.displayName = context.displayName;
            done.filmFallbackMemory = context.filmFallbackMemory;
            const int fd = context.outputFd.get();
            diagnostics::RuntimeTraceRecorder::instance().record(diagnostics::RuntimeTraceStage::JpegEncodeBegin, 0,
                                                                 requestId);
            const auto t0 = std::chrono::steady_clock::now();
            tjhandle baseHandle = tj3Init(TJINIT_COMPRESS);
            tjhandle mapHandle = tj3Init(TJINIT_COMPRESS);
            unsigned char* baseBuf = nullptr;
            std::size_t baseSize = 0;
            unsigned char* mapBuf = nullptr;
            std::size_t mapSize = 0;
            double baseMs = 0.0;
            double mapMs = 0.0;
            try {
                if (!baseHandle || !mapHandle) {
                    done.error = "tj3Init failed";
                } else if (tj3Set(baseHandle, TJPARAM_QUALITY, context.quality) != 0 ||
                           tj3Set(baseHandle, TJPARAM_SUBSAMP, tjSubsampling(context.subsampling)) != 0 ||
                           tj3Set(baseHandle, TJPARAM_FASTDCT, 0) != 0) {
                    done.error = tj3GetErrorStr(baseHandle);
                 } else if (tj3Set(mapHandle, TJPARAM_QUALITY, mapQuality) != 0 ||
                            // Gain map 4:2:0: brightness (luma) stays full
                            // resolution; only the colour of coloured HDR
                            // highlights halves. The map encodes ~30-40%
                            // faster than 4:4:4. The writer fits the ceiling,
                            // shoulder and chroma knee on a copy (fitAndRemapMap).
                            tj3Set(mapHandle, TJPARAM_SUBSAMP, kGainMapSubsampling) != 0 ||
                           tj3Set(mapHandle, TJPARAM_FASTDCT, 0) != 0) {
                    done.error = tj3GetErrorStr(mapHandle);
                } else {
                     // The base encode runs beside the fit + map encode: both
                     // only read `pixels`, so the file is byte-identical to
                     // the serial order and the critical path drops by the
                     // base encode.
                     std::string baseError;
                     std::thread baseWorker([&] {
                         ::setpriority(PRIO_PROCESS, 0, 10);
                         if (!encodeParallel(pixels, width, height, context.quality,
                                             tjSubsampling(context.subsampling), requestId, &baseBuf, &baseSize) &&
                             tj3Compress8(baseHandle, pixels, static_cast<int>(width), 0, static_cast<int>(height),
                                          TJPF_RGBA, &baseBuf, &baseSize) != 0) {
                             baseError = tj3GetErrorStr(baseHandle);
                         } else if (baseSize < 2 || baseBuf[0] != 0xFFu || baseBuf[1] != 0xD8u) {
                             baseError = "libjpeg-turbo returned invalid base JPEG SOI";
                         }
                         baseMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                                      .count();
                     });
                     struct JoinOnExit {
                         std::thread& thread;
                         ~JoinOnExit() {
                             if (thread.joinable()) thread.join();
                         }
                     } joinBase{baseWorker};
                     std::string uhError;
                     // A fitted GPU map carries its encoding range from the render fence.
                     // Other callers supply the original map and fit a worker-local copy.
                     std::vector<unsigned char> fittedMap;
                     float fittedMax = context.ultraHdr.gainMapMaxLog2;
                     const unsigned char* mapEncodePixels = mapPixels;
                     const auto fitT0 = std::chrono::steady_clock::now();
                     const bool didFit = context.fittedGainMap.has_value() ||
                         fitAndRemapMap(mapPixels, mapWidth, mapHeight, context.ultraHdr, fittedMap, fittedMax,
                                        pixels, width, height);
                     bool colorRestored = false;
                     if (context.fittedGainMap) {
                         const auto& fit = *context.fittedGainMap;
                         fittedMax = fit.ceiling;
                         context.ultraHdr.hdrCapacityMaxLog2 = fit.ceiling;
                         context.ultraHdr.gainMapMinLog2 = fit.encodedMin;
                         context.ultraHdr.gainMapMaxLog2 = fit.encodedMax;
                         colorRestored = fit.captureColor;
                     } else if (didFit) {
                         mapEncodePixels = fittedMap.data();
                         context.ultraHdr.gainMapMaxLog2 = fittedMax;
                         context.ultraHdr.hdrCapacityMaxLog2 = fittedMax;
                         if (hasCaptureColor) {
                             const auto* chromaticity = mapPixels + size_t(mapWidth) * mapHeight * 4;
                             colorRestored = restoreHighlightColor(
                                 fittedMap, chromaticity, mapWidth, mapHeight, pixels, width, height,
                                 context.ultraHdr, fittedMax, context.ultraHdr.gainMapMinLog2,
                                 context.ultraHdr.gainMapMaxLog2);
                         }
                     }
                     const auto fitT1 = std::chrono::steady_clock::now();
                     __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                         "JPEG_UHDR_FIT requestId=%llu fit=%d max=%.2f base=%.2f/%.2f fitMs=%.1f mapPx=%ux%u color=%d range=%.2f/%.2f backend=%s",
                                         (unsigned long long)requestId, didFit ? 1 : 0, fittedMax,
                                         context.ultraHdr.baseShare, context.ultraHdr.baseExponent,
                                         context.fittedGainMap
                                             ? context.gainmapFitMs
                                             : std::chrono::duration<double, std::milli>(fitT1 - fitT0).count(),
                                         mapWidth,
                                         mapHeight, colorRestored ? 1 : 0, context.ultraHdr.gainMapMinLog2,
                                         context.ultraHdr.gainMapMaxLog2, context.fittedGainMap ? "gpu" : "cpu");
                     if (!encodeParallel(mapEncodePixels, mapWidth, mapHeight, mapQuality, kGainMapSubsampling, requestId,
                                         &mapBuf, &mapSize) &&
                         tj3Compress8(mapHandle, mapEncodePixels, static_cast<int>(mapWidth), 0,
                                      static_cast<int>(mapHeight), TJPF_RGBA, &mapBuf, &mapSize) != 0) {
                        uhError = tj3GetErrorStr(mapHandle);
                    } else if (mapSize < 2 || mapBuf[0] != 0xFFu || mapBuf[1] != 0xD8u) {
                        uhError = "libjpeg-turbo returned invalid gain map JPEG SOI";
                    }
                    mapMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fitT0).count();
                    baseWorker.join();
                    const double bothMs =
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                    __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                        "JPEG_UHDR_ENCODE requestId=%llu baseMs=%.1f mapPathMs=%.1f wallMs=%.1f",
                                        (unsigned long long)requestId, baseMs, mapMs, bothMs);
                    if (!baseError.empty()) {
                        done.error = baseError;
                    } else if (uhError.empty()) {
                        // Printed JPEG number is the wall time of both turbo
                        // encodes (they overlap); the mux below folds into
                        // done.encodeMs (logcat-exact) and is excluded from
                        // the printed total by contract.
                        context.imageDescription = appendProcessingTimes(context, bothMs, mapMs, true);
                        const auto exif = buildExif(context, width, height);
                        if (exif.size() + 2u > 65535u) {
                            uhError = "metadata APP1 payload too large";
                        } else {
                            gainmap::UltrahdrMuxParts file;
                            std::string muxError;
                            if (!assembleUltraHdr(baseBuf, baseSize, mapBuf, mapSize, exif, context, file, muxError)) {
                                uhError = muxError;
                            } else {
                                const auto encodedAt = std::chrono::steady_clock::now();
                                done.encodeMs = std::chrono::duration<double, std::milli>(encodedAt - t0).count();
                                // Encoded input buffers remain alive until after these writes.
                                // Only metadata is owned by the mux; avoid a full-file copy.
                                std::size_t written = 0;
                                if (!writeAll(fd, file.primaryHeader.data(), file.primaryHeader.size(), &written) ||
                                    !writeAll(fd, file.primaryScan, file.primaryScanSize, &written) ||
                                    !writeAll(fd, file.secondaryHeader.data(), file.secondaryHeader.size(), &written) ||
                                    !writeAll(fd, file.secondaryBody, file.secondaryBodySize, &written)) {
                                    const auto error = "JPEG write failed: " + std::string(std::strerror(errno));
                                    // Fallback appends to the same destination. It is safe only
                                    // when no successful write has advanced it, even on pipes.
                                    if (written == 0) uhError = error;
                                    else done.error = error;
                                }
                            }
                        }
                    }
                    if (baseError.empty() && !uhError.empty()) {
                        // Degrade to SDR instead of losing the shot: the base
                        // pixels are already encoded, so splice EXIF + XMP
                        // around them exactly like the legacy path.
                        double fallbackEncodeMs = 0.0;
                        if (writeUltraHdrFallback(fd, baseBuf, baseSize, context, width, height, baseMs, requestId,
                                                  uhError, fallbackEncodeMs)) {
                            done.encodeMs = fallbackEncodeMs;
                        } else {
                            done.error = uhError;
                        }
                    }
                }
            } catch (const std::exception& error) {
                done.error = error.what();
            } catch (...) {
                done.error = "jpeg_encoding_failed";
            }
            if (baseBuf) tj3Free(baseBuf);
            if (mapBuf) tj3Free(mapBuf);
            if (baseHandle) tj3Destroy(baseHandle);
            if (mapHandle) tj3Destroy(mapHandle);
            if (done.error.empty()) {
                const auto fs0 = std::chrono::steady_clock::now();
                if (::fsync(fd) != 0) done.error = "fsync failed: " + std::string(std::strerror(errno));
                const auto fs1 = std::chrono::steady_clock::now();
                done.fsyncMs = std::chrono::duration<double, std::milli>(fs1 - fs0).count();
            }
            struct stat st{};
            if (done.error.empty() && ::fstat(fd, &st) == 0 && st.st_size >= 0)
                done.fileBytes = static_cast<std::uint64_t>(st.st_size);
            // Closed explicitly: a failed close can mean lost data on some file systems.
            if (::close(context.outputFd.release()) != 0 && done.error.empty())
                done.error = "close failed: " + std::string(std::strerror(errno));
            done.success = done.error.empty();
            if (done.success) {
                __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                    "JPEG_UHDR_DONE requestId=%llu bytes=%llu encodeMs=%.1f fsyncMs=%.1f",
                                    (unsigned long long)done.requestId, (unsigned long long)done.fileBytes,
                                    done.encodeMs, done.fsyncMs);
            } else {
                __android_log_print(ANDROID_LOG_ERROR, "RawrCamNative", "JPEG_UHDR_FAIL requestId=%llu error=%s",
                                    (unsigned long long)done.requestId, done.error.c_str());
            }
            diagnostics::RuntimeTraceRecorder::instance().record(diagnostics::RuntimeTraceStage::JpegEncodeEnd, 0,
                                                                 requestId, -1, 0, 0, done.success ? 1u : 0u);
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

std::optional<JpegWriteCompletion> JpegCaptureWriter::pollCompletion() {
    std::optional<JpegWriteCompletion> out;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!completion_) return std::nullopt;
        out = std::move(completion_);
        completion_.reset();
    }
    joinWorker();
    return out;
}

void JpegCaptureWriter::reset() noexcept {
    joinWorker();
    std::lock_guard<std::mutex> lock(mutex_);
    busy_ = false;
    completion_.reset();
}

void JpegCaptureWriter::joinWorker() {
    if (worker_.joinable()) worker_.join();
}

}  // namespace rawrcam::encoding::jpeg
