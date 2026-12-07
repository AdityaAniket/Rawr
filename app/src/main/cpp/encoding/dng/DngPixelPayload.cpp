#include "encoding/dng/DngPixelPayload.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

namespace rawrcam::encoding::dng {
namespace {
float computeHalfToFloat(uint16_t h) noexcept {
    const uint32_t sign = uint32_t(h & 0x8000u) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t fBits = 0;
    if (exp == 0u) {
        if (mant == 0u) {
            fBits = sign;
        } else {
            uint32_t e = 127u - 14u;
            uint32_t m = mant;
            while ((m & 0x0400u) == 0u) {
                m <<= 1;
                --e;
            }
            m &= 0x03FFu;
            fBits = sign | (e << 23) | (m << 13);
        }
    } else if (exp == 31u) {
        return 0.0f;  // Clamp Inf/NaN to 0 at LUT build time
    } else {
        fBits = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &fBits, sizeof(out));
    return (out > 0.0f && std::isfinite(out)) ? out : 0.0f;
}

const std::array<float, 65536>& halfToFloatLut() noexcept {
    static const auto* lut = [] {
        auto* table = new std::array<float, 65536>{};
        for (uint32_t i = 0; i < 65536u; ++i) {
            (*table)[i] = computeHalfToFloat(static_cast<uint16_t>(i));
        }
        return table;
    }();
    return *lut;
}

inline uint16_t floatToUint16(float v) noexcept {
    if (v <= 0.0f) return 0u;
    if (v >= 65535.0f) return 65535u;
    return static_cast<uint16_t>(v + 0.5f);
}

void convertRange(const uint16_t* src, uint16_t* dst, size_t startPixel, size_t endPixel,
                  const float scale[3], const float* lut) noexcept {
    for (size_t i = startPixel; i < endPixel; ++i) {
        const size_t s = i * 4u;
        const size_t d = i * 3u;
        dst[d + 0u] = floatToUint16(lut[src[s + 0u]] * scale[0]);
        dst[d + 1u] = floatToUint16(lut[src[s + 1u]] * scale[1]);
        dst[d + 2u] = floatToUint16(lut[src[s + 2u]] * scale[2]);
    }
}
}  // namespace

std::shared_ptr<std::vector<uint8_t>> convertRgba16fToLinearRgb16(
    const void* rgba16f, uint32_t width, uint32_t height,
    const std::array<float, 3>& whiteBalanceRgb) {
    if (!rgba16f || width == 0 || height == 0) return nullptr;
    const size_t pixelCount = size_t(width) * size_t(height);
    float scale[3]{65535.0f, 65535.0f, 65535.0f};
    for (int c = 0; c < 3; ++c) {
        const float wb = whiteBalanceRgb[size_t(c)];
        if (std::isfinite(wb) && wb > 1.0e-6f) {
            scale[c] = 65535.0f / wb;
        }
    }
    auto out = std::make_shared<std::vector<uint8_t>>(pixelCount * 6u);
    const auto* src = static_cast<const uint16_t*>(rgba16f);
    auto* dst = reinterpret_cast<uint16_t*>(out->data());
    const float* lut = halfToFloatLut().data();

    const uint32_t hw = std::thread::hardware_concurrency();
    const uint32_t threads = (pixelCount >= 250000u && hw > 1u) ? std::min<uint32_t>(6u, hw) : 1u;
    if (threads == 1u) {
        convertRange(src, dst, 0u, pixelCount, scale, lut);
        return out;
    }
    std::vector<std::thread> workers;
    workers.reserve(threads - 1u);
    const size_t chunk = (pixelCount + threads - 1u) / threads;
    for (uint32_t t = 0; t + 1u < threads; ++t) {
        const size_t b = size_t(t) * chunk;
        const size_t e = std::min(pixelCount, b + chunk);
        workers.emplace_back([src, dst, b, e, scale, lut]() {
            convertRange(src, dst, b, e, scale, lut);
        });
    }
    const size_t lastB = size_t(threads - 1u) * chunk;
    if (lastB < pixelCount) {
        convertRange(src, dst, lastB, pixelCount, scale, lut);
    }
    for (auto& w : workers) w.join();
    return out;
}

bool bindDngPixelPayload(TinyDngWriteParams& p, const rawrcam::imaging::RawSnapshot& frame,
                         DngCompression compression, std::string* error) {
    const uint64_t tightRow = uint64_t(frame.width) * 2u;
    if (frame.packedRowStrideBytes == tightRow) {
        p.pixelData = frame.raw16.data();
        p.pixelBytes = frame.raw16.size();
    } else {
        if (frame.packedRowStrideBytes < tightRow) {
            if (error) *error = "packed row stride smaller than row";
            return false;
        }
        p.packedPixels.resize(size_t(tightRow) * frame.height);
        for (uint32_t y = 0; y < frame.height; ++y) {
            std::memcpy(p.packedPixels.data() + size_t(y) * size_t(tightRow),
                        frame.raw16.data() + size_t(y) * size_t(frame.packedRowStrideBytes), size_t(tightRow));
        }
        p.pixelData = p.packedPixels.data();
        p.pixelBytes = p.packedPixels.size();
    }
    if (p.pixelBytes < size_t(tightRow) * frame.height) {
        if (error) *error = "RAW buffer smaller than geometry";
        return false;
    }

    tinydng_write_image& img = p.image;
    img.width = frame.width;
    img.height = frame.height;
    img.samples_per_pixel = 1;
    img.bits_per_sample = 16;
    img.photometric = 0;  // auto -> CFA
    img.data = p.pixelData;
    img.data_size = size_t(tightRow) * frame.height;
    img.cfa = &p.cfa;
    img.raw = &p.raw;
    img.exif = &p.exif;

    const bool ljpeg = compression != DngCompression::Uncompressed;
    p.options.big_endian = 0;
    p.options.as_dng = 1;
    p.options.compression = ljpeg ? 7 : 1;
    p.options.ljpeg_predictor = 1;
    const uint32_t rowBytes = uint32_t(tightRow);
    if (ljpeg) {
        p.tiling.tile_width = kLjpegTileSize;
        p.tiling.tile_length = kLjpegTileSize;
        p.tiling.rows_per_strip = 0;
    } else {
        p.tiling.tile_width = 0;
        p.tiling.tile_length = 0;
        p.tiling.rows_per_strip = std::max<uint32_t>(1u, 65536u / rowBytes);
        if (p.tiling.rows_per_strip > frame.height) p.tiling.rows_per_strip = frame.height;
    }
    return true;
}

bool bindLinearDngPixelPayload(TinyDngWriteParams& p, const DngCaptureContext& captureContext,
                               std::string* error) {
    const uint32_t width = captureContext.linearWidth;
    const uint32_t height = captureContext.linearHeight;
    if (width == 0 || height == 0) {
        if (error) *error = "invalid linear DNG geometry";
        return false;
    }
    const size_t pixelCount = size_t(width) * size_t(height);
    if (captureContext.linearRgb16 && captureContext.linearRgb16->size() >= pixelCount * 6u) {
        p.pixelData = captureContext.linearRgb16->data();
        p.pixelBytes = pixelCount * 6u;
    } else if (captureContext.linearRgba16f && captureContext.linearRgba16f->size() >= pixelCount * 8u) {
        auto converted = convertRgba16fToLinearRgb16(
            captureContext.linearRgba16f->data(), width, height, captureContext.linearWhiteBalanceRgb);
        p.packedPixels = std::move(*converted);
        p.pixelData = p.packedPixels.data();
        p.pixelBytes = p.packedPixels.size();
    } else {
        if (error) *error = "missing linear DNG pixel buffer";
        return false;
    }

    tinydng_write_image& img = p.image;
    img.width = width;
    img.height = height;
    img.samples_per_pixel = 3;
    img.bits_per_sample = 16;
    img.photometric = 34892;  // LinearRaw
    img.data = p.pixelData;
    img.data_size = p.pixelBytes;
    img.cfa = &p.cfa;
    img.raw = &p.raw;
    img.exif = &p.exif;

    p.options.big_endian = 0;
    p.options.as_dng = 1;
    p.options.compression = 7;  // Lossless JPEG (supports spp=3)
    p.options.ljpeg_predictor = 1;
    p.tiling.tile_width = kLjpegTileSize;
    p.tiling.tile_length = kLjpegTileSize;
    p.tiling.rows_per_strip = 0;
    return true;
}

tinydng_status writeTinyDngPayload(tinydng_writer* writer, const TinyDngWriteParams& params, tinydng_error* err) {
    const uint32_t width = params.image.width, height = params.image.height;
    const uint32_t spp = params.image.samples_per_pixel ? params.image.samples_per_pixel : 1u;
    const uint64_t bpp = uint64_t(spp) * 2u;
    const uint64_t tightRow = uint64_t(width) * bpp;
    tinydng_status st = TINYDNG_OK;
    if (params.tiling.tile_width > 0u && params.tiling.tile_length > 0u) {
        const uint32_t tw = params.tiling.tile_width, th = params.tiling.tile_length;
        const uint32_t across = (width + tw - 1u) / tw, down = (height + th - 1u) / th;
        std::vector<uint8_t> tile(size_t(tw) * th * size_t(bpp));
        for (uint32_t t = 0; t < across * down && st == TINYDNG_OK; ++t) {
            const uint32_t x = (t % across) * tw, y = (t / across) * th;
            const uint32_t w = std::min(tw, width - x), h = std::min(th, height - y);
            for (uint32_t r = 0; r < h; ++r)
                std::memcpy(tile.data() + size_t(r) * w * size_t(bpp),
                            params.pixelData + uint64_t(y + r) * tightRow + uint64_t(x) * bpp,
                            size_t(w) * size_t(bpp));
            st = tinydng_writer_write_tile(writer, t, tile.data(), err);
        }
        return st;
    }
    const uint32_t rowsPerStrip = params.tiling.rows_per_strip ? params.tiling.rows_per_strip : height;
    const uint32_t stripCount = (height + rowsPerStrip - 1u) / rowsPerStrip;
    for (uint32_t s = 0; s < stripCount && st == TINYDNG_OK; ++s)
        st = tinydng_writer_write_strip(writer, s, params.pixelData + uint64_t(s) * rowsPerStrip * tightRow, err);
    return st;
}

}  // namespace rawrcam::encoding::dng
