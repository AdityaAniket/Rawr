#include "encoding/dng/DngPixelPayload.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace rawrcam::encoding::dng {
namespace {
inline float halfToFloat(uint16_t h) noexcept {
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
        fBits = sign | 0x7F800000u | (mant << 13);
    } else {
        fBits = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &fBits, sizeof(out));
    return out;
}

inline uint16_t floatToUint16(float v) noexcept {
    if (!std::isfinite(v) || v <= 0.0f) return 0u;
    if (v >= 65535.0f) return 65535u;
    return static_cast<uint16_t>(v + 0.5f);
}
}  // namespace

bool bindDngPixelPayload(TinyDngWriteParams& p, const rawrcam::imaging::RawSnapshot& frame,
                         DngCompression compression, std::string* error) {
    // --- Pixels (tighten stride when padded) ---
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

    // --- Image + options ---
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
    if (!captureContext.linearRgba16f || width == 0 || height == 0) {
        if (error) *error = "missing linear DNG RGBA16F buffer";
        return false;
    }
    const size_t pixelCount = size_t(width) * size_t(height);
    if (captureContext.linearRgba16f->size() < pixelCount * 8u) {
        if (error) *error = "linear DNG RGBA16F buffer smaller than geometry";
        return false;
    }

    const bool isFloat32 = captureContext.compression == DngCompression::Linear32f;
    const float mul = isFloat32 ? 1.0f : 65535.0f;
    float scale[3]{mul, mul, mul};
    for (int c = 0; c < 3; ++c) {
        const float wb = captureContext.linearWhiteBalanceRgb[size_t(c)];
        if (std::isfinite(wb) && wb > 1.0e-6f) {
            scale[c] = mul / wb;
        }
    }

    const auto* src = reinterpret_cast<const uint16_t*>(captureContext.linearRgba16f->data());
    tinydng_write_image& img = p.image;
    img.width = width;
    img.height = height;
    img.samples_per_pixel = 3;
    img.photometric = 34892;  // LinearRaw
    img.cfa = &p.cfa;
    img.raw = &p.raw;
    img.exif = &p.exif;
    p.options.big_endian = 0;
    p.options.as_dng = 1;

    if (isFloat32) {
        p.packedPixels.resize(pixelCount * 12u);
        auto* dst = reinterpret_cast<float*>(p.packedPixels.data());
        for (size_t i = 0; i < pixelCount; ++i) {
            const size_t s = i * 4u;
            const size_t d = i * 3u;
            for (int c = 0; c < 3; ++c) {
                const float v = halfToFloat(src[s + size_t(c)]) * scale[c];
                dst[d + size_t(c)] = (std::isfinite(v) && v > 0.0f) ? v : 0.0f;
            }
        }
        p.pixelData = p.packedPixels.data();
        p.pixelBytes = p.packedPixels.size();
        img.bits_per_sample = 32;
        img.sample_format = TINYDNG_SAMPLEFORMAT_IEEEFP;
        img.data = p.pixelData;
        img.data_size = p.pixelBytes;
        p.options.compression = 1;  // Uncompressed IEEE float
        p.tiling.tile_width = 0;
        p.tiling.tile_length = 0;
        const uint32_t rowBytes = width * 12u;
        p.tiling.rows_per_strip = std::max<uint32_t>(1u, 65536u / rowBytes);
        if (p.tiling.rows_per_strip > height) p.tiling.rows_per_strip = height;
    } else {
        p.packedPixels.resize(pixelCount * 6u);
        auto* dst = reinterpret_cast<uint16_t*>(p.packedPixels.data());
        for (size_t i = 0; i < pixelCount; ++i) {
            const size_t s = i * 4u;
            const size_t d = i * 3u;
            dst[d + 0u] = floatToUint16(halfToFloat(src[s + 0u]) * scale[0]);
            dst[d + 1u] = floatToUint16(halfToFloat(src[s + 1u]) * scale[1]);
            dst[d + 2u] = floatToUint16(halfToFloat(src[s + 2u]) * scale[2]);
        }
        p.pixelData = p.packedPixels.data();
        p.pixelBytes = p.packedPixels.size();
        img.bits_per_sample = 16;
        img.sample_format = TINYDNG_SAMPLEFORMAT_UINT;
        img.data = p.pixelData;
        img.data_size = p.pixelBytes;
        p.options.compression = 7;  // Lossless JPEG (supports spp=3)
        p.options.ljpeg_predictor = 1;
        p.tiling.tile_width = kLjpegTileSize;
        p.tiling.tile_length = kLjpegTileSize;
        p.tiling.rows_per_strip = 0;
    }
    return true;
}

tinydng_status writeTinyDngPayload(tinydng_writer* writer, const TinyDngWriteParams& params, tinydng_error* err) {
    const uint32_t width = params.image.width, height = params.image.height;
    const uint32_t spp = params.image.samples_per_pixel ? params.image.samples_per_pixel : 1u;
    const uint32_t bps = params.image.bits_per_sample ? params.image.bits_per_sample : 16u;
    const uint64_t bpp = uint64_t(spp) * (bps / 8u);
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
