#pragma once
// Rawr 17U fork: a photo made of many equal frames (NIGHT ASTRO, STAR TRAILS), for the EXIF's composite image fields
// (Exif 2.32: CompositeImage 0xA460, SourceImageNumberOfCompositeImage 0xA461, SourceExposureTimesOfCompositeImage
// 0xA462). ExposureTime holds one number only.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace rawrcam::metadata {

struct SourceFrames {
    std::uint32_t taken = 0;      // 0: one ordinary frame, nothing is written
    std::uint32_t used = 0;
    std::int64_t frameNs = 0;     // each frame's exposure
    std::int64_t periodNs = 0;    // from the first frame's start to the last one's end
    [[nodiscard]] bool present() const noexcept { return taken > 1 && taken <= 65535 && used <= taken && frameNs > 0; }
};

// "15 s", "2.5 s", "1/2 s".
inline std::string frameTimeText(double seconds) {
    char text[32];
    if (seconds >= 1.0) std::snprintf(text, sizeof text, "%.3g s", seconds);
    else std::snprintf(text, sizeof text, "1/%.0f s", seconds > 0 ? 1.0 / seconds : 0.0);
    return text;
}

// 0xA462's bytes, little endian as both files are: seven RATIONALs (the period, all frames' exposure, the used ones',
// longest of all / used, shortest of all / used), the number of sequences, the frames in it, each frame's exposure.
// Empty past 1000 frames: the JPEG's EXIF block holds 64 KB, and the counts say the rest.
inline std::vector<unsigned char> sourceExposureTimes(const SourceFrames& f) {
    if (!f.present() || f.taken > 1000) return {};
    std::vector<unsigned char> out;
    const auto put = [&](std::uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) out.push_back(static_cast<unsigned char>(v >> (8 * i)));
    };
    const auto milliseconds = [&](std::int64_t ns) {
        put(static_cast<std::uint32_t>((ns + 500'000) / 1'000'000), 4);
        put(1000, 4);
    };
    const std::int64_t all = f.frameNs * f.taken;
    milliseconds(f.periodNs > all ? f.periodNs : all);
    milliseconds(all);
    milliseconds(f.frameNs * f.used);
    for (int i = 0; i < 4; ++i) milliseconds(f.frameNs);
    put(1, 2);
    put(f.taken, 2);
    for (std::uint32_t i = 0; i < f.taken; ++i) milliseconds(f.frameNs);
    return out;
}

}  // namespace rawrcam::metadata
