#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rawrcam::encoding::jpeg {

// A compact ICC v2 matrix/TRC profile for the sRGB output the renders are encoded in, wrapped as the JPEG APP2
// "ICC_PROFILE" segment. EXIF ColorSpace=1 alone leaves the space implied; some viewers and web paths then guess
// a wider display space, which shows more saturated colour. With the profile every reader converts the same way.
//
// Colorants are built from the sRGB primaries, adapted from D65 to the ICC PCS white (D50) with Bradford, so the
// profile needs no tabulated constants. The shared TRC is the sRGB curve sampled at 1024 points.
namespace icc_detail {

using Mat3 = std::array<std::array<double, 3>, 3>;
using Vec3 = std::array<double, 3>;

inline Vec3 mul(const Mat3& m, const Vec3& v) {
    return {m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2], m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
            m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2]};
}

inline Mat3 mul(const Mat3& a, const Mat3& b) {
    Mat3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) r[i][j] += a[i][k] * b[k][j];
    return r;
}

inline Mat3 inverse(const Mat3& m) {
    const double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1], c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2],
                 c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    const double det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    const double d = 1.0 / det;
    return {{{c00 * d, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * d, (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * d},
             {c01 * d, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * d, (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * d},
             {c02 * d, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * d, (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * d}}};
}

inline void put32(std::vector<std::uint8_t>& o, std::uint32_t v) {
    o.push_back(std::uint8_t(v >> 24));
    o.push_back(std::uint8_t(v >> 16));
    o.push_back(std::uint8_t(v >> 8));
    o.push_back(std::uint8_t(v));
}
inline void put16(std::vector<std::uint8_t>& o, std::uint32_t v) {
    o.push_back(std::uint8_t(v >> 8));
    o.push_back(std::uint8_t(v));
}
inline void putS15(std::vector<std::uint8_t>& o, double v) {
    put32(o, std::uint32_t(std::int32_t(std::lround(v * 65536.0))));
}
inline void putSig(std::vector<std::uint8_t>& o, const char* s) {
    for (int i = 0; i < 4; ++i) o.push_back(std::uint8_t(s[i]));
}
inline void pad4(std::vector<std::uint8_t>& o) {
    while (o.size() % 4) o.push_back(0);
}

inline double srgbToLinear(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }

// Matrix/TRC profile with the sRGB transfer curve and either the sRGB or the Display P3 primaries (both D65).
inline std::vector<std::uint8_t> buildProfile(bool displayP3) {
    // Primaries and D65 white (xy), the D50 PCS white, and the Bradford cone matrix.
    const double srgbXy[3][2] = {{0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}};
    const double p3Xy[3][2] = {{0.68, 0.32}, {0.265, 0.69}, {0.15, 0.06}};
    const double(&xy)[3][2] = displayP3 ? p3Xy : srgbXy;
    const Vec3 d65{0.95045592705, 1.0, 1.08905775076}, d50{0.9642, 1.0, 0.8249};
    const Mat3 bradford{{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}};

    Mat3 prim{};  // columns = primaries (XYZ with Y scaled so that R+G+B equals the white)
    for (int c = 0; c < 3; ++c) {
        prim[0][c] = xy[c][0] / xy[c][1];
        prim[1][c] = 1.0;
        prim[2][c] = (1.0 - xy[c][0] - xy[c][1]) / xy[c][1];
    }
    const Vec3 scale = mul(inverse(prim), d65);
    Mat3 rgbToXyz{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) rgbToXyz[r][c] = prim[r][c] * scale[c];

    const Vec3 coneSrc = mul(bradford, d65), coneDst = mul(bradford, d50);
    const Mat3 coneScale{{{coneDst[0] / coneSrc[0], 0, 0}, {0, coneDst[1] / coneSrc[1], 0}, {0, 0, coneDst[2] / coneSrc[2]}}};
    const Mat3 adapt = mul(inverse(bradford), mul(coneScale, bradford));
    const Mat3 colorants = mul(adapt, rgbToXyz);

    // Tag payloads.
    const auto xyzTag = [](double x, double y, double z) {
        std::vector<std::uint8_t> t;
        putSig(t, "XYZ ");
        put32(t, 0);
        putS15(t, x);
        putS15(t, y);
        putS15(t, z);
        return t;
    };
    const auto textTag = [](const char* s) {
        std::vector<std::uint8_t> t;
        putSig(t, "text");
        put32(t, 0);
        for (const char* p = s; *p; ++p) t.push_back(std::uint8_t(*p));
        t.push_back(0);
        return t;
    };
    const char* desc = displayP3 ? "Display P3" : "sRGB IEC61966-2.1";
    std::vector<std::uint8_t> descTag;
    putSig(descTag, "desc");
    put32(descTag, 0);
    put32(descTag, std::uint32_t(std::strlen(desc) + 1));
    for (const char* p = desc; *p; ++p) descTag.push_back(std::uint8_t(*p));
    descTag.push_back(0);
    put32(descTag, 0);  // Unicode language code
    put32(descTag, 0);  // Unicode count
    put16(descTag, 0);  // ScriptCode code
    descTag.push_back(0);  // ScriptCode count
    descTag.insert(descTag.end(), 67, 0);
    std::vector<std::uint8_t> curv;
    putSig(curv, "curv");
    put32(curv, 0);
    put32(curv, 1024);
    for (int i = 0; i < 1024; ++i) put16(curv, std::uint32_t(std::lround(srgbToLinear(i / 1023.0) * 65535.0)));

    struct Tag {
        const char* sig;
        std::vector<std::uint8_t> data;
        std::size_t sharedWith;  // index of an earlier tag whose payload this one points at (SIZE_MAX = own data)
    };
    constexpr std::size_t own = std::size_t(-1);
    std::vector<Tag> tags;
    tags.push_back({"desc", descTag, own});
    tags.push_back({"cprt", textTag("No copyright, use freely"), own});
    tags.push_back({"wtpt", xyzTag(d50[0], d50[1], d50[2]), own});
    tags.push_back({"rXYZ", xyzTag(colorants[0][0], colorants[1][0], colorants[2][0]), own});
    tags.push_back({"gXYZ", xyzTag(colorants[0][1], colorants[1][1], colorants[2][1]), own});
    tags.push_back({"bXYZ", xyzTag(colorants[0][2], colorants[1][2], colorants[2][2]), own});
    tags.push_back({"rTRC", curv, own});
    tags.push_back({"gTRC", {}, 6});
    tags.push_back({"bTRC", {}, 6});

    const std::size_t tableEnd = 128 + 4 + tags.size() * 12;
    std::vector<std::uint8_t> body;
    std::vector<std::size_t> offsets(tags.size()), sizes(tags.size());
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].sharedWith != own) {
            offsets[i] = offsets[tags[i].sharedWith];
            sizes[i] = sizes[tags[i].sharedWith];
            continue;
        }
        offsets[i] = tableEnd + body.size();
        sizes[i] = tags[i].data.size();
        body.insert(body.end(), tags[i].data.begin(), tags[i].data.end());
        pad4(body);
    }

    std::vector<std::uint8_t> p;
    put32(p, std::uint32_t(tableEnd + body.size()));
    put32(p, 0);                // preferred CMM
    put32(p, 0x02100000u);      // version 2.1
    putSig(p, "mntr");          // device class: display
    putSig(p, "RGB ");
    putSig(p, "XYZ ");
    for (std::uint32_t v : {2026u, 1u, 1u, 0u, 0u, 0u}) put16(p, v);  // creation date
    putSig(p, "acsp");
    put32(p, 0);  // platform
    put32(p, 0);  // flags
    put32(p, 0);  // manufacturer
    put32(p, 0);  // model
    put32(p, 0);
    put32(p, 0);  // attributes
    put32(p, 0);  // rendering intent: perceptual
    putS15(p, d50[0]);
    putS15(p, d50[1]);
    putS15(p, d50[2]);
    put32(p, 0);  // creator
    p.insert(p.end(), 44, 0);  // profile ID + reserved
    put32(p, std::uint32_t(tags.size()));
    for (std::size_t i = 0; i < tags.size(); ++i) {
        putSig(p, tags[i].sig);
        put32(p, std::uint32_t(offsets[i]));
        put32(p, std::uint32_t(sizes[i]));
    }
    p.insert(p.end(), body.begin(), body.end());
    return p;
}

inline std::vector<std::uint8_t> wrapApp2(const std::vector<std::uint8_t>& profile) {
    std::vector<std::uint8_t> s{0xFF, 0xE2};
    put16(s, std::uint32_t(2 + 12 + 2 + profile.size()));
    for (const char* p = "ICC_PROFILE"; *p; ++p) s.push_back(std::uint8_t(*p));
    s.push_back(0);
    s.push_back(1);  // chunk 1
    s.push_back(1);  // of 1
    s.insert(s.end(), profile.begin(), profile.end());
    return s;
}

}  // namespace icc_detail

// The APP2 segment (marker, length, "ICC_PROFILE\0", sequence 1 of 1, profile), ready to write after the XMP
// segment. Built once per variant. The profile is far below the 64 KB single-segment limit.
inline const std::vector<std::uint8_t>& iccApp2Segment(bool displayP3) {
    static const std::vector<std::uint8_t> segments[2] = {
        icc_detail::wrapApp2(icc_detail::buildProfile(false)), icc_detail::wrapApp2(icc_detail::buildProfile(true))};
    return segments[displayP3 ? 1 : 0];
}
inline const std::vector<std::uint8_t>& iccProfileBytes(bool displayP3) {
    static const std::vector<std::uint8_t> profiles[2] = {
        icc_detail::buildProfile(false), icc_detail::buildProfile(true)};
    return profiles[displayP3 ? 1 : 0];
}
inline const std::vector<std::uint8_t>& srgbIccApp2Segment() { return iccApp2Segment(false); }

}  // namespace rawrcam::encoding::jpeg
