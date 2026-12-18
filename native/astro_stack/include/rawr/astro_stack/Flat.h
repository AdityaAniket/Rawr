#pragma once
// Flat field for Night Astro (Dec 10): the lens's light falloff, measured once per lens and aperture from an evenly
// lit frame (a white T-shirt over the lens against the dusk sky, or a white screen), the way astrophotographers take
// flats. The X14U's 1x RAW gets about 20-25% of the centre's light in the corners; the camera's own shading map only
// corrects part of that, which shows once Astro takes the sky down to near black.
//
// The viewfinder's RAW frames are averaged into a coarse grid per 2x2 CFA position, a smooth surface is fitted to each
// (log light, polynomial up to degree 4 plus a sixth-power radial term; the fit is what is kept, so the cloth's weave and the noise drop out),
// and the result is checked: bright enough and unclipped, smooth (a fold or a spot leaves residuals), and centred (side
// light tilts it). Applied as the frame's lens-shading map (Camera2 layout), so the JPEG renderer and the DNG's GainMap
// both use it.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace rawr::astro_stack {

class FlatAccumulator {
   public:
    // Grid cells over the colour planes (W/2 x H/2).
    static constexpr std::uint32_t kGridW = 64, kGridH = 48;
    void reset(std::uint32_t width, std::uint32_t height);
    // One RAW frame (width x height codes); black per 2x2 position (y & 1) * 2 + (x & 1); white = clip level.
    void add(const std::uint16_t* raw, const float black[4], float white);
    std::uint32_t frames() const { return frames_; }
    std::uint32_t width() const { return width_; }
    std::uint32_t height() const { return height_; }
    // Mean level per cell and position (codes above black), and the clipped share of all samples.
    const std::vector<double>& sum(int phase) const { return sum_[std::size_t(phase)]; }
    double clippedShare() const { return samples_ ? double(clipped_) / double(samples_) : 0.0; }
    float white() const { return white_; }

   private:
    std::uint32_t width_ = 0, height_ = 0, frames_ = 0;
    std::array<std::vector<double>, 4> sum_;
    std::vector<std::uint32_t> count_;
    std::uint64_t clipped_ = 0, samples_ = 0;
    float white_ = 0;
};

// The fitted flat: per 2x2 position, polynomial coefficients of log light over normalized coordinates u, v in [-1, 1]
// (x, y over the frame); relative light = exp(poly) * scale (1 = the brightest point of that position's fit).
struct Flat {
    // Log light: 1, u, v, u2, uv, v2, u3, u2v, uv2, v3, u4, u3v, u2v2, uv3, v4, (u2 + v2)^3.
    static constexpr int kTerms = 16;
    std::uint32_t width = 0, height = 0;  // RAW size it was measured at
    std::array<std::array<double, kTerms>, 4> coef{};
    std::array<double, 4> scale{1, 1, 1, 1};  // 1 / the fit's maximum (relative light = poly * scale)
    // Relative light at RAW pixel (x, y), position (y & 1) * 2 + (x & 1); also usable at any (x, y) in [0, W) x [0, H).
    double relative(int phase, double x, double y) const;
};

struct FlatCheck {
    bool ok = false;
    std::string reason;          // first failed check ("" when ok)
    double level = 0;            // centre level, share of (white - black)
    double clipped = 0;          // clipped share of samples
    double roughness = 0;        // rms of (cells - fit) / fit, over the cells, worst position
    double tilt = 0;             // |left - right| or |top - bottom| at 0.6 of the way out, / their mean, worst
    double offCentre = 0;        // distance of the fit's brightest point from the centre (half-diagonals)
    double corner = 0;           // relative light in the darkest corner (green)
    std::uint32_t frames = 0;
};

// Fits the accumulated frames. Thresholds: level 0.03-0.92 (Dec 10: 0.08 was too strict for a T-shirt at the
// viewfinder's exposure; 16 frames averaged over the cells fit cleanly from 3%), clipped < 0.1%, roughness < 2%, tilt < 10%, the
// brightest point within 0.35 of the centre, corners darker than the centre. strict = false accepts any fit (adb).
FlatCheck fitFlat(const FlatAccumulator& acc, const float black[4], Flat& out, bool strict = true);

// Serialized flat (little endian; "RFLT", version 2).
std::vector<std::uint8_t> serializeFlat(const Flat& f);
bool deserializeFlat(const std::uint8_t* data, std::size_t size, Flat& out);

// Camera2-layout lens-shading gains (cols x rows points over the frame's corners, 4 channels per point in
// [R, G_even, G_odd, B] order, gain = 1 / relative light >= 1). cfa: RGGB 0, GRBG 1, GBRG 2, BGGR 3 (the CFA code of
// the RAW the flat was measured on). Also returns the gains per 2x2 position in the same grid (for the look).
void flatShadingMap(const Flat& f, std::uint32_t cfa, std::uint32_t cols, std::uint32_t rows,
                    std::vector<float>& camera2Gains, std::array<std::vector<float>, 4>& gainsByPhase);

}  // namespace rawr::astro_stack
