#pragma once
// Rawr 17U fork: DOUBLE (double exposure) and DIPTYCH (half frames side by side), made from two stills' RAW before
// any processing. The pure math, kept apart from the capture types so the host tests build it alone.
#include <cstdint>
#include <vector>

namespace rawrcam::capture::combine {

struct Frame {
    const uint16_t* raw = nullptr;  // packed RAW16, width x height, CFA
    float black[4] = {0, 0, 0, 0};  // by 2x2 site (y & 1) * 2 + (x & 1)
    float gain[4] = {1, 1, 1, 1};   // white-balance gain by site
};

struct Layout {
    uint32_t width = 0, height = 0;  // even
    float white = 1023.0f;           // the white level (shared)
    int colour[4] = {0, 1, 1, 2};    // by site: 0 red, 1 green, 2 blue
};

// DOUBLE: the two exposures laid over each other, as film exposed twice at half its speed each: the mean of both
// above black. `a` is brought to `b`'s white balance (the result keeps b's colour metadata). A 2x2 block with any
// clipped site counts as white (neutral after b's gains) in all four, so a blown highlight laid over a dark part stays neutral (green clips
// first: averaged as it is, it would turn magenta). Out: CFA in `out`, with `b`'s black levels.
void blend(const Layout& layout, const Frame& a, const Frame& b, uint16_t* out);

// DIPTYCH: the middle half of each frame along the long side (x), `a` first, `b` second, a thin black line between.
// gap: the line's width in pixels (rounded to even). Out: CFA with each half's own black.
void diptych(const Layout& layout, const Frame& a, const Frame& b, uint32_t gap, uint16_t* out);

// A small picture of a frame, for the viewfinder (white balanced, a quick tone): RGBA, about `maxWidth` wide.
struct Preview {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
};
Preview preview(const Layout& layout, const Frame& f, uint32_t maxWidth);

}  // namespace rawrcam::capture::combine
