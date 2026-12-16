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
        case ChromaSubsampling::Png444:
        case ChromaSubsampling::Png444_16:
            return TJSAMP_444;
    }
    return TJSAMP_420;
}

inline float halfToFloat(std::uint16_t h) noexcept {
    const std::uint32_t sign = static_cast<std::uint32_t>(h & 0x8000u) << 16;
    const std::uint32_t exp = (h >> 10) & 0x1Fu;
    const std::uint32_t mant = h & 0x03FFu;
    std::uint32_t f = 0;
    if (exp == 0) {
        if (mant != 0) {
            float v = static_cast<float>(mant) * (1.0f / 16777216.0f);
            return (h & 0x8000u) ? -v : v;
        }
        f = sign;
    } else if (exp == 31u) {
        f = sign | 0x7F800000u | (mant << 13);
    } else {
        f = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &f, sizeof(out));
    return out;
}

inline std::uint16_t halfToUnorm16(std::uint16_t h) noexcept {
    const float v = halfToFloat(h);
    if (!(v > 0.0f)) return 0u;
    if (v >= 1.0f) return 65535u;
    return static_cast<std::uint16_t>(v * 65535.0f + 0.5f);
}

constexpr unsigned char kDisplayP3IccProfile[] = {
    0x00, 0x00, 0x0a, 0x04, 0x6c, 0x63, 0x6d, 0x73, 0x02, 0x10, 0x00, 0x00, 0x6d, 0x6e, 0x74, 0x72,
    0x52, 0x47, 0x42, 0x20, 0x58, 0x59, 0x5a, 0x20, 0x07, 0xea, 0x00, 0x0c, 0x00, 0x09, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x61, 0x63, 0x73, 0x70, 0x41, 0x50, 0x50, 0x4c, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf6, 0xd6, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xd3, 0x2d,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x0a, 0x64, 0x65, 0x73, 0x63, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x00, 0x00, 0x65,
    0x63, 0x70, 0x72, 0x74, 0x00, 0x00, 0x01, 0x64, 0x00, 0x00, 0x00, 0x16, 0x77, 0x74, 0x70, 0x74,
    0x00, 0x00, 0x01, 0x7c, 0x00, 0x00, 0x00, 0x14, 0x72, 0x58, 0x59, 0x5a, 0x00, 0x00, 0x01, 0x90,
    0x00, 0x00, 0x00, 0x14, 0x67, 0x58, 0x59, 0x5a, 0x00, 0x00, 0x01, 0xa4, 0x00, 0x00, 0x00, 0x14,
    0x62, 0x58, 0x59, 0x5a, 0x00, 0x00, 0x01, 0xb8, 0x00, 0x00, 0x00, 0x14, 0x72, 0x54, 0x52, 0x43,
    0x00, 0x00, 0x01, 0xcc, 0x00, 0x00, 0x08, 0x0c, 0x67, 0x54, 0x52, 0x43, 0x00, 0x00, 0x01, 0xcc,
    0x00, 0x00, 0x08, 0x0c, 0x62, 0x54, 0x52, 0x43, 0x00, 0x00, 0x01, 0xcc, 0x00, 0x00, 0x08, 0x0c,
    0x63, 0x68, 0x61, 0x64, 0x00, 0x00, 0x09, 0xd8, 0x00, 0x00, 0x00, 0x2c, 0x64, 0x65, 0x73, 0x63,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0b, 0x44, 0x69, 0x73, 0x70, 0x6c, 0x61, 0x79, 0x20,
    0x50, 0x33, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x74, 0x65, 0x78, 0x74, 0x00, 0x00, 0x00, 0x00, 0x50, 0x75, 0x62, 0x6c,
    0x69, 0x63, 0x20, 0x44, 0x6f, 0x6d, 0x61, 0x69, 0x6e, 0x00, 0x00, 0x00, 0x58, 0x59, 0x5a, 0x20,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf6, 0xd6, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xd3, 0x2d,
    0x58, 0x59, 0x5a, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x83, 0xdf, 0x00, 0x00, 0x3d, 0xbf,
    0xff, 0xff, 0xff, 0xbb, 0x58, 0x59, 0x5a, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4a, 0xbf,
    0x00, 0x00, 0xb1, 0x37, 0x00, 0x00, 0x0a, 0xb9, 0x58, 0x59, 0x5a, 0x20, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x28, 0x38, 0x00, 0x00, 0x11, 0x0b, 0x00, 0x00, 0xc8, 0xb9, 0x63, 0x75, 0x72, 0x76,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x0a, 0x00, 0x0f,
    0x00, 0x14, 0x00, 0x19, 0x00, 0x1e, 0x00, 0x23, 0x00, 0x28, 0x00, 0x2d, 0x00, 0x32, 0x00, 0x37,
    0x00, 0x3b, 0x00, 0x40, 0x00, 0x45, 0x00, 0x4a, 0x00, 0x4f, 0x00, 0x54, 0x00, 0x59, 0x00, 0x5e,
    0x00, 0x63, 0x00, 0x68, 0x00, 0x6d, 0x00, 0x72, 0x00, 0x77, 0x00, 0x7c, 0x00, 0x81, 0x00, 0x86,
    0x00, 0x8b, 0x00, 0x90, 0x00, 0x95, 0x00, 0x9a, 0x00, 0x9f, 0x00, 0xa4, 0x00, 0xa9, 0x00, 0xae,
    0x00, 0xb2, 0x00, 0xb7, 0x00, 0xbc, 0x00, 0xc1, 0x00, 0xc6, 0x00, 0xcb, 0x00, 0xd0, 0x00, 0xd5,
    0x00, 0xdb, 0x00, 0xe0, 0x00, 0xe5, 0x00, 0xeb, 0x00, 0xf0, 0x00, 0xf6, 0x00, 0xfb, 0x01, 0x01,
    0x01, 0x07, 0x01, 0x0d, 0x01, 0x13, 0x01, 0x19, 0x01, 0x1f, 0x01, 0x25, 0x01, 0x2b, 0x01, 0x32,
    0x01, 0x38, 0x01, 0x3e, 0x01, 0x45, 0x01, 0x4c, 0x01, 0x52, 0x01, 0x59, 0x01, 0x60, 0x01, 0x67,
    0x01, 0x6e, 0x01, 0x75, 0x01, 0x7c, 0x01, 0x83, 0x01, 0x8b, 0x01, 0x92, 0x01, 0x9a, 0x01, 0xa1,
    0x01, 0xa9, 0x01, 0xb1, 0x01, 0xb9, 0x01, 0xc1, 0x01, 0xc9, 0x01, 0xd1, 0x01, 0xd9, 0x01, 0xe1,
    0x01, 0xe9, 0x01, 0xf2, 0x01, 0xfa, 0x02, 0x03, 0x02, 0x0c, 0x02, 0x14, 0x02, 0x1d, 0x02, 0x26,
    0x02, 0x2f, 0x02, 0x38, 0x02, 0x41, 0x02, 0x4b, 0x02, 0x54, 0x02, 0x5d, 0x02, 0x67, 0x02, 0x71,
    0x02, 0x7a, 0x02, 0x84, 0x02, 0x8e, 0x02, 0x98, 0x02, 0xa2, 0x02, 0xac, 0x02, 0xb6, 0x02, 0xc1,
    0x02, 0xcb, 0x02, 0xd5, 0x02, 0xe0, 0x02, 0xeb, 0x02, 0xf5, 0x03, 0x00, 0x03, 0x0b, 0x03, 0x16,
    0x03, 0x21, 0x03, 0x2d, 0x03, 0x38, 0x03, 0x43, 0x03, 0x4f, 0x03, 0x5a, 0x03, 0x66, 0x03, 0x72,
    0x03, 0x7e, 0x03, 0x8a, 0x03, 0x96, 0x03, 0xa2, 0x03, 0xae, 0x03, 0xba, 0x03, 0xc7, 0x03, 0xd3,
    0x03, 0xe0, 0x03, 0xec, 0x03, 0xf9, 0x04, 0x06, 0x04, 0x13, 0x04, 0x20, 0x04, 0x2d, 0x04, 0x3b,
    0x04, 0x48, 0x04, 0x55, 0x04, 0x63, 0x04, 0x71, 0x04, 0x7e, 0x04, 0x8c, 0x04, 0x9a, 0x04, 0xa8,
    0x04, 0xb6, 0x04, 0xc4, 0x04, 0xd3, 0x04, 0xe1, 0x04, 0xf0, 0x04, 0xfe, 0x05, 0x0d, 0x05, 0x1c,
    0x05, 0x2b, 0x05, 0x3a, 0x05, 0x49, 0x05, 0x58, 0x05, 0x67, 0x05, 0x77, 0x05, 0x86, 0x05, 0x96,
    0x05, 0xa6, 0x05, 0xb5, 0x05, 0xc5, 0x05, 0xd5, 0x05, 0xe5, 0x05, 0xf6, 0x06, 0x06, 0x06, 0x16,
    0x06, 0x27, 0x06, 0x37, 0x06, 0x48, 0x06, 0x59, 0x06, 0x6a, 0x06, 0x7b, 0x06, 0x8c, 0x06, 0x9d,
    0x06, 0xaf, 0x06, 0xc0, 0x06, 0xd1, 0x06, 0xe3, 0x06, 0xf5, 0x07, 0x07, 0x07, 0x19, 0x07, 0x2b,
    0x07, 0x3d, 0x07, 0x4f, 0x07, 0x61, 0x07, 0x74, 0x07, 0x86, 0x07, 0x99, 0x07, 0xac, 0x07, 0xbf,
    0x07, 0xd2, 0x07, 0xe5, 0x07, 0xf8, 0x08, 0x0b, 0x08, 0x1f, 0x08, 0x32, 0x08, 0x46, 0x08, 0x5a,
    0x08, 0x6e, 0x08, 0x82, 0x08, 0x96, 0x08, 0xaa, 0x08, 0xbe, 0x08, 0xd2, 0x08, 0xe7, 0x08, 0xfb,
    0x09, 0x10, 0x09, 0x25, 0x09, 0x3a, 0x09, 0x4f, 0x09, 0x64, 0x09, 0x79, 0x09, 0x8f, 0x09, 0xa4,
    0x09, 0xba, 0x09, 0xcf, 0x09, 0xe5, 0x09, 0xfb, 0x0a, 0x11, 0x0a, 0x27, 0x0a, 0x3d, 0x0a, 0x54,
    0x0a, 0x6a, 0x0a, 0x81, 0x0a, 0x98, 0x0a, 0xae, 0x0a, 0xc5, 0x0a, 0xdc, 0x0a, 0xf3, 0x0b, 0x0b,
    0x0b, 0x22, 0x0b, 0x39, 0x0b, 0x51, 0x0b, 0x69, 0x0b, 0x80, 0x0b, 0x98, 0x0b, 0xb0, 0x0b, 0xc8,
    0x0b, 0xe1, 0x0b, 0xf9, 0x0c, 0x12, 0x0c, 0x2a, 0x0c, 0x43, 0x0c, 0x5c, 0x0c, 0x75, 0x0c, 0x8e,
    0x0c, 0xa7, 0x0c, 0xc0, 0x0c, 0xd9, 0x0c, 0xf3, 0x0d, 0x0d, 0x0d, 0x26, 0x0d, 0x40, 0x0d, 0x5a,
    0x0d, 0x74, 0x0d, 0x8e, 0x0d, 0xa9, 0x0d, 0xc3, 0x0d, 0xde, 0x0d, 0xf8, 0x0e, 0x13, 0x0e, 0x2e,
    0x0e, 0x49, 0x0e, 0x64, 0x0e, 0x7f, 0x0e, 0x9b, 0x0e, 0xb6, 0x0e, 0xd2, 0x0e, 0xee, 0x0f, 0x09,
    0x0f, 0x25, 0x0f, 0x41, 0x0f, 0x5e, 0x0f, 0x7a, 0x0f, 0x96, 0x0f, 0xb3, 0x0f, 0xcf, 0x0f, 0xec,
    0x10, 0x09, 0x10, 0x26, 0x10, 0x43, 0x10, 0x61, 0x10, 0x7e, 0x10, 0x9b, 0x10, 0xb9, 0x10, 0xd7,
    0x10, 0xf5, 0x11, 0x13, 0x11, 0x31, 0x11, 0x4f, 0x11, 0x6d, 0x11, 0x8c, 0x11, 0xaa, 0x11, 0xc9,
    0x11, 0xe8, 0x12, 0x07, 0x12, 0x26, 0x12, 0x45, 0x12, 0x64, 0x12, 0x84, 0x12, 0xa3, 0x12, 0xc3,
    0x12, 0xe3, 0x13, 0x03, 0x13, 0x23, 0x13, 0x43, 0x13, 0x63, 0x13, 0x83, 0x13, 0xa4, 0x13, 0xc5,
    0x13, 0xe5, 0x14, 0x06, 0x14, 0x27, 0x14, 0x49, 0x14, 0x6a, 0x14, 0x8b, 0x14, 0xad, 0x14, 0xce,
    0x14, 0xf0, 0x15, 0x12, 0x15, 0x34, 0x15, 0x56, 0x15, 0x78, 0x15, 0x9b, 0x15, 0xbd, 0x15, 0xe0,
    0x16, 0x03, 0x16, 0x26, 0x16, 0x49, 0x16, 0x6c, 0x16, 0x8f, 0x16, 0xb2, 0x16, 0xd6, 0x16, 0xfa,
    0x17, 0x1d, 0x17, 0x41, 0x17, 0x65, 0x17, 0x89, 0x17, 0xae, 0x17, 0xd2, 0x17, 0xf7, 0x18, 0x1b,
    0x18, 0x40, 0x18, 0x65, 0x18, 0x8a, 0x18, 0xaf, 0x18, 0xd5, 0x18, 0xfa, 0x19, 0x20, 0x19, 0x45,
    0x19, 0x6b, 0x19, 0x91, 0x19, 0xb7, 0x19, 0xdd, 0x1a, 0x04, 0x1a, 0x2a, 0x1a, 0x51, 0x1a, 0x77,
    0x1a, 0x9e, 0x1a, 0xc5, 0x1a, 0xec, 0x1b, 0x14, 0x1b, 0x3b, 0x1b, 0x63, 0x1b, 0x8a, 0x1b, 0xb2,
    0x1b, 0xda, 0x1c, 0x02, 0x1c, 0x2a, 0x1c, 0x52, 0x1c, 0x7b, 0x1c, 0xa3, 0x1c, 0xcc, 0x1c, 0xf5,
    0x1d, 0x1e, 0x1d, 0x47, 0x1d, 0x70, 0x1d, 0x99, 0x1d, 0xc3, 0x1d, 0xec, 0x1e, 0x16, 0x1e, 0x40,
    0x1e, 0x6a, 0x1e, 0x94, 0x1e, 0xbe, 0x1e, 0xe9, 0x1f, 0x13, 0x1f, 0x3e, 0x1f, 0x69, 0x1f, 0x94,
    0x1f, 0xbf, 0x1f, 0xea, 0x20, 0x15, 0x20, 0x41, 0x20, 0x6c, 0x20, 0x98, 0x20, 0xc4, 0x20, 0xf0,
    0x21, 0x1c, 0x21, 0x48, 0x21, 0x75, 0x21, 0xa1, 0x21, 0xce, 0x21, 0xfb, 0x22, 0x27, 0x22, 0x55,
    0x22, 0x82, 0x22, 0xaf, 0x22, 0xdd, 0x23, 0x0a, 0x23, 0x38, 0x23, 0x66, 0x23, 0x94, 0x23, 0xc2,
    0x23, 0xf0, 0x24, 0x1f, 0x24, 0x4d, 0x24, 0x7c, 0x24, 0xab, 0x24, 0xda, 0x25, 0x09, 0x25, 0x38,
    0x25, 0x68, 0x25, 0x97, 0x25, 0xc7, 0x25, 0xf7, 0x26, 0x27, 0x26, 0x57, 0x26, 0x87, 0x26, 0xb7,
    0x26, 0xe8, 0x27, 0x18, 0x27, 0x49, 0x27, 0x7a, 0x27, 0xab, 0x27, 0xdc, 0x28, 0x0d, 0x28, 0x3f,
    0x28, 0x71, 0x28, 0xa2, 0x28, 0xd4, 0x29, 0x06, 0x29, 0x38, 0x29, 0x6b, 0x29, 0x9d, 0x29, 0xd0,
    0x2a, 0x02, 0x2a, 0x35, 0x2a, 0x68, 0x2a, 0x9b, 0x2a, 0xcf, 0x2b, 0x02, 0x2b, 0x36, 0x2b, 0x69,
    0x2b, 0x9d, 0x2b, 0xd1, 0x2c, 0x05, 0x2c, 0x39, 0x2c, 0x6e, 0x2c, 0xa2, 0x2c, 0xd7, 0x2d, 0x0c,
    0x2d, 0x41, 0x2d, 0x76, 0x2d, 0xab, 0x2d, 0xe1, 0x2e, 0x16, 0x2e, 0x4c, 0x2e, 0x82, 0x2e, 0xb7,
    0x2e, 0xee, 0x2f, 0x24, 0x2f, 0x5a, 0x2f, 0x91, 0x2f, 0xc7, 0x2f, 0xfe, 0x30, 0x35, 0x30, 0x6c,
    0x30, 0xa4, 0x30, 0xdb, 0x31, 0x12, 0x31, 0x4a, 0x31, 0x82, 0x31, 0xba, 0x31, 0xf2, 0x32, 0x2a,
    0x32, 0x63, 0x32, 0x9b, 0x32, 0xd4, 0x33, 0x0d, 0x33, 0x46, 0x33, 0x7f, 0x33, 0xb8, 0x33, 0xf1,
    0x34, 0x2b, 0x34, 0x65, 0x34, 0x9e, 0x34, 0xd8, 0x35, 0x13, 0x35, 0x4d, 0x35, 0x87, 0x35, 0xc2,
    0x35, 0xfd, 0x36, 0x37, 0x36, 0x72, 0x36, 0xae, 0x36, 0xe9, 0x37, 0x24, 0x37, 0x60, 0x37, 0x9c,
    0x37, 0xd7, 0x38, 0x14, 0x38, 0x50, 0x38, 0x8c, 0x38, 0xc8, 0x39, 0x05, 0x39, 0x42, 0x39, 0x7f,
    0x39, 0xbc, 0x39, 0xf9, 0x3a, 0x36, 0x3a, 0x74, 0x3a, 0xb2, 0x3a, 0xef, 0x3b, 0x2d, 0x3b, 0x6b,
    0x3b, 0xaa, 0x3b, 0xe8, 0x3c, 0x27, 0x3c, 0x65, 0x3c, 0xa4, 0x3c, 0xe3, 0x3d, 0x22, 0x3d, 0x61,
    0x3d, 0xa1, 0x3d, 0xe0, 0x3e, 0x20, 0x3e, 0x60, 0x3e, 0xa0, 0x3e, 0xe0, 0x3f, 0x21, 0x3f, 0x61,
    0x3f, 0xa2, 0x3f, 0xe2, 0x40, 0x23, 0x40, 0x64, 0x40, 0xa6, 0x40, 0xe7, 0x41, 0x29, 0x41, 0x6a,
    0x41, 0xac, 0x41, 0xee, 0x42, 0x30, 0x42, 0x72, 0x42, 0xb5, 0x42, 0xf7, 0x43, 0x3a, 0x43, 0x7d,
    0x43, 0xc0, 0x44, 0x03, 0x44, 0x47, 0x44, 0x8a, 0x44, 0xce, 0x45, 0x12, 0x45, 0x55, 0x45, 0x9a,
    0x45, 0xde, 0x46, 0x22, 0x46, 0x67, 0x46, 0xab, 0x46, 0xf0, 0x47, 0x35, 0x47, 0x7b, 0x47, 0xc0,
    0x48, 0x05, 0x48, 0x4b, 0x48, 0x91, 0x48, 0xd7, 0x49, 0x1d, 0x49, 0x63, 0x49, 0xa9, 0x49, 0xf0,
    0x4a, 0x37, 0x4a, 0x7d, 0x4a, 0xc4, 0x4b, 0x0c, 0x4b, 0x53, 0x4b, 0x9a, 0x4b, 0xe2, 0x4c, 0x2a,
    0x4c, 0x72, 0x4c, 0xba, 0x4d, 0x02, 0x4d, 0x4a, 0x4d, 0x93, 0x4d, 0xdc, 0x4e, 0x25, 0x4e, 0x6e,
    0x4e, 0xb7, 0x4f, 0x00, 0x4f, 0x49, 0x4f, 0x93, 0x4f, 0xdd, 0x50, 0x27, 0x50, 0x71, 0x50, 0xbb,
    0x51, 0x06, 0x51, 0x50, 0x51, 0x9b, 0x51, 0xe6, 0x52, 0x31, 0x52, 0x7c, 0x52, 0xc7, 0x53, 0x13,
    0x53, 0x5f, 0x53, 0xaa, 0x53, 0xf6, 0x54, 0x42, 0x54, 0x8f, 0x54, 0xdb, 0x55, 0x28, 0x55, 0x75,
    0x55, 0xc2, 0x56, 0x0f, 0x56, 0x5c, 0x56, 0xa9, 0x56, 0xf7, 0x57, 0x44, 0x57, 0x92, 0x57, 0xe0,
    0x58, 0x2f, 0x58, 0x7d, 0x58, 0xcb, 0x59, 0x1a, 0x59, 0x69, 0x59, 0xb8, 0x5a, 0x07, 0x5a, 0x56,
    0x5a, 0xa6, 0x5a, 0xf5, 0x5b, 0x45, 0x5b, 0x95, 0x5b, 0xe5, 0x5c, 0x35, 0x5c, 0x86, 0x5c, 0xd6,
    0x5d, 0x27, 0x5d, 0x78, 0x5d, 0xc9, 0x5e, 0x1a, 0x5e, 0x6c, 0x5e, 0xbd, 0x5f, 0x0f, 0x5f, 0x61,
    0x5f, 0xb3, 0x60, 0x05, 0x60, 0x57, 0x60, 0xaa, 0x60, 0xfc, 0x61, 0x4f, 0x61, 0xa2, 0x61, 0xf5,
    0x62, 0x49, 0x62, 0x9c, 0x62, 0xf0, 0x63, 0x43, 0x63, 0x97, 0x63, 0xeb, 0x64, 0x40, 0x64, 0x94,
    0x64, 0xe9, 0x65, 0x3d, 0x65, 0x92, 0x65, 0xe7, 0x66, 0x3d, 0x66, 0x92, 0x66, 0xe8, 0x67, 0x3d,
    0x67, 0x93, 0x67, 0xe9, 0x68, 0x3f, 0x68, 0x96, 0x68, 0xec, 0x69, 0x43, 0x69, 0x9a, 0x69, 0xf1,
    0x6a, 0x48, 0x6a, 0x9f, 0x6a, 0xf7, 0x6b, 0x4f, 0x6b, 0xa7, 0x6b, 0xff, 0x6c, 0x57, 0x6c, 0xaf,
    0x6d, 0x08, 0x6d, 0x60, 0x6d, 0xb9, 0x6e, 0x12, 0x6e, 0x6b, 0x6e, 0xc4, 0x6f, 0x1e, 0x6f, 0x78,
    0x6f, 0xd1, 0x70, 0x2b, 0x70, 0x86, 0x70, 0xe0, 0x71, 0x3a, 0x71, 0x95, 0x71, 0xf0, 0x72, 0x4b,
    0x72, 0xa6, 0x73, 0x01, 0x73, 0x5d, 0x73, 0xb8, 0x74, 0x14, 0x74, 0x70, 0x74, 0xcc, 0x75, 0x28,
    0x75, 0x85, 0x75, 0xe1, 0x76, 0x3e, 0x76, 0x9b, 0x76, 0xf8, 0x77, 0x56, 0x77, 0xb3, 0x78, 0x11,
    0x78, 0x6e, 0x78, 0xcc, 0x79, 0x2a, 0x79, 0x89, 0x79, 0xe7, 0x7a, 0x46, 0x7a, 0xa5, 0x7b, 0x04,
    0x7b, 0x63, 0x7b, 0xc2, 0x7c, 0x21, 0x7c, 0x81, 0x7c, 0xe1, 0x7d, 0x41, 0x7d, 0xa1, 0x7e, 0x01,
    0x7e, 0x62, 0x7e, 0xc2, 0x7f, 0x23, 0x7f, 0x84, 0x7f, 0xe5, 0x80, 0x47, 0x80, 0xa8, 0x81, 0x0a,
    0x81, 0x6b, 0x81, 0xcd, 0x82, 0x30, 0x82, 0x92, 0x82, 0xf4, 0x83, 0x57, 0x83, 0xba, 0x84, 0x1d,
    0x84, 0x80, 0x84, 0xe3, 0x85, 0x47, 0x85, 0xab, 0x86, 0x0e, 0x86, 0x72, 0x86, 0xd7, 0x87, 0x3b,
    0x87, 0x9f, 0x88, 0x04, 0x88, 0x69, 0x88, 0xce, 0x89, 0x33, 0x89, 0x99, 0x89, 0xfe, 0x8a, 0x64,
    0x8a, 0xca, 0x8b, 0x30, 0x8b, 0x96, 0x8b, 0xfc, 0x8c, 0x63, 0x8c, 0xca, 0x8d, 0x31, 0x8d, 0x98,
    0x8d, 0xff, 0x8e, 0x66, 0x8e, 0xce, 0x8f, 0x36, 0x8f, 0x9e, 0x90, 0x06, 0x90, 0x6e, 0x90, 0xd6,
    0x91, 0x3f, 0x91, 0xa8, 0x92, 0x11, 0x92, 0x7a, 0x92, 0xe3, 0x93, 0x4d, 0x93, 0xb6, 0x94, 0x20,
    0x94, 0x8a, 0x94, 0xf4, 0x95, 0x5f, 0x95, 0xc9, 0x96, 0x34, 0x96, 0x9f, 0x97, 0x0a, 0x97, 0x75,
    0x97, 0xe0, 0x98, 0x4c, 0x98, 0xb8, 0x99, 0x24, 0x99, 0x90, 0x99, 0xfc, 0x9a, 0x68, 0x9a, 0xd5,
    0x9b, 0x42, 0x9b, 0xaf, 0x9c, 0x1c, 0x9c, 0x89, 0x9c, 0xf7, 0x9d, 0x64, 0x9d, 0xd2, 0x9e, 0x40,
    0x9e, 0xae, 0x9f, 0x1d, 0x9f, 0x8b, 0x9f, 0xfa, 0xa0, 0x69, 0xa0, 0xd8, 0xa1, 0x47, 0xa1, 0xb6,
    0xa2, 0x26, 0xa2, 0x96, 0xa3, 0x06, 0xa3, 0x76, 0xa3, 0xe6, 0xa4, 0x56, 0xa4, 0xc7, 0xa5, 0x38,
    0xa5, 0xa9, 0xa6, 0x1a, 0xa6, 0x8b, 0xa6, 0xfd, 0xa7, 0x6e, 0xa7, 0xe0, 0xa8, 0x52, 0xa8, 0xc4,
    0xa9, 0x37, 0xa9, 0xa9, 0xaa, 0x1c, 0xaa, 0x8f, 0xab, 0x02, 0xab, 0x75, 0xab, 0xe9, 0xac, 0x5c,
    0xac, 0xd0, 0xad, 0x44, 0xad, 0xb8, 0xae, 0x2d, 0xae, 0xa1, 0xaf, 0x16, 0xaf, 0x8b, 0xb0, 0x00,
    0xb0, 0x75, 0xb0, 0xea, 0xb1, 0x60, 0xb1, 0xd6, 0xb2, 0x4b, 0xb2, 0xc2, 0xb3, 0x38, 0xb3, 0xae,
    0xb4, 0x25, 0xb4, 0x9c, 0xb5, 0x13, 0xb5, 0x8a, 0xb6, 0x01, 0xb6, 0x79, 0xb6, 0xf0, 0xb7, 0x68,
    0xb7, 0xe0, 0xb8, 0x59, 0xb8, 0xd1, 0xb9, 0x4a, 0xb9, 0xc2, 0xba, 0x3b, 0xba, 0xb5, 0xbb, 0x2e,
    0xbb, 0xa7, 0xbc, 0x21, 0xbc, 0x9b, 0xbd, 0x15, 0xbd, 0x8f, 0xbe, 0x0a, 0xbe, 0x84, 0xbe, 0xff,
    0xbf, 0x7a, 0xbf, 0xf5, 0xc0, 0x70, 0xc0, 0xec, 0xc1, 0x67, 0xc1, 0xe3, 0xc2, 0x5f, 0xc2, 0xdb,
    0xc3, 0x58, 0xc3, 0xd4, 0xc4, 0x51, 0xc4, 0xce, 0xc5, 0x4b, 0xc5, 0xc8, 0xc6, 0x46, 0xc6, 0xc3,
    0xc7, 0x41, 0xc7, 0xbf, 0xc8, 0x3d, 0xc8, 0xbc, 0xc9, 0x3a, 0xc9, 0xb9, 0xca, 0x38, 0xca, 0xb7,
    0xcb, 0x36, 0xcb, 0xb6, 0xcc, 0x35, 0xcc, 0xb5, 0xcd, 0x35, 0xcd, 0xb5, 0xce, 0x36, 0xce, 0xb6,
    0xcf, 0x37, 0xcf, 0xb8, 0xd0, 0x39, 0xd0, 0xba, 0xd1, 0x3c, 0xd1, 0xbe, 0xd2, 0x3f, 0xd2, 0xc1,
    0xd3, 0x44, 0xd3, 0xc6, 0xd4, 0x49, 0xd4, 0xcb, 0xd5, 0x4e, 0xd5, 0xd1, 0xd6, 0x55, 0xd6, 0xd8,
    0xd7, 0x5c, 0xd7, 0xe0, 0xd8, 0x64, 0xd8, 0xe8, 0xd9, 0x6c, 0xd9, 0xf1, 0xda, 0x76, 0xda, 0xfb,
    0xdb, 0x80, 0xdc, 0x05, 0xdc, 0x8a, 0xdd, 0x10, 0xdd, 0x96, 0xde, 0x1c, 0xde, 0xa2, 0xdf, 0x29,
    0xdf, 0xaf, 0xe0, 0x36, 0xe0, 0xbd, 0xe1, 0x44, 0xe1, 0xcc, 0xe2, 0x53, 0xe2, 0xdb, 0xe3, 0x63,
    0xe3, 0xeb, 0xe4, 0x73, 0xe4, 0xfc, 0xe5, 0x84, 0xe6, 0x0d, 0xe6, 0x96, 0xe7, 0x1f, 0xe7, 0xa9,
    0xe8, 0x32, 0xe8, 0xbc, 0xe9, 0x46, 0xe9, 0xd0, 0xea, 0x5b, 0xea, 0xe5, 0xeb, 0x70, 0xeb, 0xfb,
    0xec, 0x86, 0xed, 0x11, 0xed, 0x9c, 0xee, 0x28, 0xee, 0xb4, 0xef, 0x40, 0xef, 0xcc, 0xf0, 0x58,
    0xf0, 0xe5, 0xf1, 0x72, 0xf1, 0xff, 0xf2, 0x8c, 0xf3, 0x19, 0xf3, 0xa7, 0xf4, 0x34, 0xf4, 0xc2,
    0xf5, 0x50, 0xf5, 0xde, 0xf6, 0x6d, 0xf6, 0xfb, 0xf7, 0x8a, 0xf8, 0x19, 0xf8, 0xa8, 0xf9, 0x38,
    0xf9, 0xc7, 0xfa, 0x57, 0xfa, 0xe7, 0xfb, 0x77, 0xfc, 0x07, 0xfc, 0x98, 0xfd, 0x29, 0xfd, 0xba,
    0xfe, 0x4b, 0xfe, 0xdc, 0xff, 0x6d, 0xff, 0xff, 0x73, 0x66, 0x33, 0x32, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x0c, 0x42, 0x00, 0x00, 0x05, 0xde, 0xff, 0xff, 0xf3, 0x25, 0x00, 0x00, 0x07, 0x93,
    0x00, 0x00, 0xfd, 0x90, 0xff, 0xff, 0xfb, 0xa1, 0xff, 0xff, 0xfd, 0xa2, 0x00, 0x00, 0x03, 0xdc,
    0x00, 0x00, 0xc0, 0x6e
};

inline bool isPngSubsampling(ChromaSubsampling s) noexcept {
    return s == ChromaSubsampling::Png444 || s == ChromaSubsampling::Png444_16;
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
    const std::uint64_t required = static_cast<std::uint64_t>(width) * height * 4u;
    const bool is16Bit = (context.subsampling == ChromaSubsampling::Png444_16 && rgbaBytes == static_cast<std::size_t>(required * 2u));
    if (required > std::numeric_limits<std::size_t>::max() ||
        (!is16Bit && rgbaBytes != static_cast<std::size_t>(required))) {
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
    if (context.aspectNum && context.aspectDen) {
        const auto crop = aspectCrop(width, height, context.aspectNum, context.aspectDen);
        if (crop.width != width || crop.height != height) {
            if (is16Bit) {
                const std::size_t bpp = 8u;
                aspectPixels.resize(static_cast<std::size_t>(crop.width) * crop.height * bpp);
                for (std::uint32_t row = 0; row < crop.height; ++row) {
                    const unsigned char* srcRow = pixels + (static_cast<std::size_t>(crop.y + row) * width + crop.x) * bpp;
                    std::memcpy(aspectPixels.data() + static_cast<std::size_t>(row) * crop.width * bpp, srcRow, static_cast<std::size_t>(crop.width) * bpp);
                }
            } else {
                aspectPixels = cropPlanes(pixels, width, height, 1, crop);
            }
            __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                "JPEG_ASPECT_CROP requestId=%llu aspect=%u:%u %ux%u -> %ux%u",
                                (unsigned long long)requestId, context.aspectNum, context.aspectDen, width, height,
                                crop.width, crop.height);
            pixels = aspectPixels.data();
            width = crop.width;
            height = crop.height;
        }
    }
    if (!is16Bit && context.digitalZoom > 1.001f) {
        // Rawr 17U fork: digital zoom - the centre window, scaled back to the size the aspect left (GCam style).
        const auto crop = zoomCrop(width, height, context.digitalZoom);
        const auto window = cropPlanes(pixels, width, height, 1, crop);
        aspectPixels = resizePlanes(window.data(), crop.width, crop.height, 1, width, height);
        pixels = aspectPixels.data();
        context.digitalZoomRatio = std::array<std::uint32_t, 2>{std::uint32_t(std::lround(context.digitalZoom * 100.0f)), 100u};
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "JPEG_DIGITAL_ZOOM requestId=%llu zoom=%.2f %ux%u of %ux%u",
                            (unsigned long long)requestId, double(context.digitalZoom), crop.width, crop.height, width,
                            height);
    }
    try {
        worker_ = std::thread([this, requestId, pixels, width, height, is16Bit, aspectPixels = std::move(aspectPixels),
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
            if (isPngSubsampling(context.subsampling)) {
                spng_ctx* pngCtx = spng_ctx_new(SPNG_CTX_ENCODER);
                void* pngBuf = nullptr;
                try {
                    if (!pngCtx) {
                        done.error = "spng_ctx_new failed";
                    } else {
                        const std::size_t pixelCount = static_cast<std::size_t>(width) * height;
                        std::vector<unsigned char> rgb;
                        struct spng_ihdr ihdr{};
                        ihdr.width = width;
                        ihdr.height = height;
                        ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR;
                        if (is16Bit) {
                            ihdr.bit_depth = 16;
                            rgb.resize(pixelCount * 6u);
                            const auto* src16 = reinterpret_cast<const std::uint16_t*>(pixels);
                            for (std::size_t i = 0; i < pixelCount; ++i) {
                                const std::uint16_t r = halfToUnorm16(src16[i * 4u + 0u]);
                                const std::uint16_t g = halfToUnorm16(src16[i * 4u + 1u]);
                                const std::uint16_t b = halfToUnorm16(src16[i * 4u + 2u]);
                                rgb[i * 6u + 0u] = static_cast<unsigned char>(r >> 8);
                                rgb[i * 6u + 1u] = static_cast<unsigned char>(r & 0xFFu);
                                rgb[i * 6u + 2u] = static_cast<unsigned char>(g >> 8);
                                rgb[i * 6u + 3u] = static_cast<unsigned char>(g & 0xFFu);
                                rgb[i * 6u + 4u] = static_cast<unsigned char>(b >> 8);
                                rgb[i * 6u + 5u] = static_cast<unsigned char>(b & 0xFFu);
                            }
                        } else {
                            ihdr.bit_depth = 8;
                            rgb.resize(pixelCount * 3u);
                            for (std::size_t i = 0; i < pixelCount; ++i) {
                                rgb[i * 3u + 0u] = pixels[i * 4u + 0u];
                                rgb[i * 3u + 1u] = pixels[i * 4u + 1u];
                                rgb[i * 3u + 2u] = pixels[i * 4u + 2u];
                            }
                        }
                        spng_set_option(pngCtx, SPNG_ENCODE_TO_BUFFER, 1);
                        spng_set_option(pngCtx, SPNG_IMG_COMPRESSION_LEVEL, 1);
                        spng_set_option(pngCtx, SPNG_FILTER_CHOICE, SPNG_FILTER_CHOICE_SUB);
                        spng_set_ihdr(pngCtx, &ihdr);
                        if (context.outputGamut == OutputGamut::DisplayP3) {
                            const auto& p3 = iccProfileBytes(true);
                            struct spng_iccp iccp{};
                            std::snprintf(iccp.profile_name, sizeof(iccp.profile_name), "Display P3");
                            iccp.profile_len = p3.size();
                            iccp.profile = const_cast<char*>(reinterpret_cast<const char*>(p3.data()));
                            spng_set_iccp(pngCtx, &iccp);
                        } else {
                            spng_set_srgb(pngCtx, 0);
                        }
                        const auto exif = buildExif(context, width, height);
                        struct spng_exif spngExif{};
                        if (exif.size() > 6u) {
                            spngExif.data = reinterpret_cast<char*>(const_cast<unsigned char*>(exif.data() + 6u));
                            spngExif.length = exif.size() - 6u;
                            spng_set_exif(pngCtx, &spngExif);
                        }
                        int err = spng_encode_image(pngCtx, rgb.data(), rgb.size(), SPNG_FMT_RAW, SPNG_ENCODE_FINALIZE);
                        std::size_t pngSize = 0;
                        if (!err) pngBuf = spng_get_png_buffer(pngCtx, &pngSize, &err);
                        if (err || !pngBuf || pngSize == 0) {
                            done.error = std::string("PNG encode failed: ") + spng_strerror(err);
                        } else {
                            done.encodeMs = std::chrono::duration<double, std::milli>(
                                                std::chrono::steady_clock::now() - t0).count();
                            if (!writeAll(fd, static_cast<const unsigned char*>(pngBuf), pngSize)) {
                                done.error = "PNG write failed: " + std::string(std::strerror(errno));
                            }
                        }
                    }
                } catch (const std::exception& error) {
                    done.error = error.what();
                } catch (...) {
                    done.error = "png_encoding_failed";
                }
                std::free(pngBuf);
                if (pngCtx) spng_ctx_free(pngCtx);
                if (done.error.empty()) {
                    const auto fs0 = std::chrono::steady_clock::now();
                    if (::fsync(fd) != 0) done.error = "fsync failed: " + std::string(std::strerror(errno));
                    done.fsyncMs = std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - fs0).count();
                }
                struct stat st{};
                if (done.error.empty() && ::fstat(fd, &st) == 0 && st.st_size > 0) {
                    done.fileBytes = static_cast<std::uint64_t>(st.st_size);
                }
                if (::close(context.outputFd.release()) != 0 && done.error.empty())
                    done.error = "close failed: " + std::string(std::strerror(errno));
                done.success = done.error.empty();
                if (!done.success) {
                    __android_log_print(ANDROID_LOG_ERROR, "RawrCamNative", "PNG_ENCODE_FAIL requestId=%llu err=%s",
                                        (unsigned long long)requestId, done.error.c_str());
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
    if (!context.ultraHdr.enabled) {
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
    const bool hasCaptureColor =
        context.fittedGainMap ? context.fittedGainMap->captureColor : mapBytes == mapRequired * 2u;
    const int mapQuality = hasCaptureColor ? 95 : std::clamp(context.ultraHdr.gainmapQuality, 1, 100);
    std::vector<unsigned char> aspectPixels, aspectMap;
    if (context.aspectNum && context.aspectDen) {
        const auto crop = aspectCrop(width, height, context.aspectNum, context.aspectDen);
        if (crop.width != width || crop.height != height) {
            const auto mapCrop = scaledCrop(crop, width, height, mapWidth, mapHeight);
            aspectPixels = cropPlanes(pixels, width, height, 1, crop);
            aspectMap = cropPlanes(mapPixels, mapWidth, mapHeight, hasCaptureColor ? 2u : 1u, mapCrop);
            __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                "JPEG_ASPECT_CROP requestId=%llu aspect=%u:%u %ux%u -> %ux%u map %ux%u -> %ux%u",
                                (unsigned long long)requestId, context.aspectNum, context.aspectDen, width, height,
                                crop.width, crop.height, mapWidth, mapHeight, mapCrop.width, mapCrop.height);
            pixels = aspectPixels.data();
            width = crop.width;
            height = crop.height;
            mapPixels = aspectMap.data();
            mapWidth = mapCrop.width;
            mapHeight = mapCrop.height;
        }
    }
    if (context.digitalZoom > 1.001f) {
        // Rawr 17U fork: digital zoom, the image and its gain map alike (see the SDR path).
        const std::uint32_t mapPlanes = hasCaptureColor ? 2u : 1u;
        const auto crop = zoomCrop(width, height, context.digitalZoom);
        const auto mapCrop = scaledCrop(crop, width, height, mapWidth, mapHeight);
        const auto window = cropPlanes(pixels, width, height, 1, crop);
        aspectPixels = resizePlanes(window.data(), crop.width, crop.height, 1, width, height);
        pixels = aspectPixels.data();
        const auto mapWindow = cropPlanes(mapPixels, mapWidth, mapHeight, mapPlanes, mapCrop);
        aspectMap = resizePlanes(mapWindow.data(), mapCrop.width, mapCrop.height, mapPlanes, mapWidth, mapHeight);
        mapPixels = aspectMap.data();
        context.digitalZoomRatio = std::array<std::uint32_t, 2>{std::uint32_t(std::lround(context.digitalZoom * 100.0f)), 100u};
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "JPEG_DIGITAL_ZOOM requestId=%llu zoom=%.2f %ux%u of %ux%u hdr",
                            (unsigned long long)requestId, double(context.digitalZoom), crop.width, crop.height, width,
                            height);
    }
    try {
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
                                         std::chrono::duration<double, std::milli>(fitT1 - fitT0).count(), mapWidth,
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
