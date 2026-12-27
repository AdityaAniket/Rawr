// Rexture shared helpers. Reference: tmp-free summary of the algorithm lives in merge_rexture/README.md.
// CFA codes: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR (same as RawMergeCommon CfaPattern). RX_CFA_QUAD (bit 2) marks quad-Bayer
// frames merged directly: every colour covers a 2 x 2 block, the blocks in the order of the low two bits. Passes that read a
// Bayer image (the merged own-site CFA, its fallback demosaic, the Bayer copy of the base) use rxBayerCfa(cfa).
const int RX_CFA_QUAD = 4;
// Quad certainty (rx_finalize, rx_fb_flags RX_QUAD variants): a pixel trusts its merge only from about 2.5 effective frames. A
// quad frame's samples of a colour near a pixel can be one far corner, so a merge of one or two frames can set a pixel's colour
// from a single distant sample (coloured dots at moving edges); below this the pixel takes the remosaiced base.
#ifndef RX_QUAD_NEFF_LO
#define RX_QUAD_NEFF_LO 1.25
#endif
#ifndef RX_QUAD_NEFF_HI
#define RX_QUAD_NEFF_HI 2.5
#endif
bool rxIsQuad(int cfa) { return (cfa & RX_CFA_QUAD) != 0; }
int rxBayerCfa(int cfa) { return cfa & 3; }

// Offsets (x, y) of the red site inside a 2x2 Bayer cell (for quad: of the red block inside a 2x2 cell of blocks).
ivec2 rxRedOffset(int cfa) {
    cfa &= 3;
    return ivec2((cfa == 1 || cfa == 3) ? 1 : 0, (cfa == 2 || cfa == 3) ? 1 : 0);
}

// A normalised sample at or above this is treated as clipped. Below the white level on purpose: some sensors clip a
// colour a few percent under it (V2562 35 mm red at about 0.978).
const float RX_CLIP_NORM = 0.95;

// Exposure ladder (RX_LADDER variants): shorter frames after an equal-exposure burst, for highlights far above the base's
// clip. peak: the largest sample the frame reads for the pixel, normalised in its own frame (footprintPeak).
// A sample fades out near its own clip; a short frame's sample only counts where the next longer exposure is near clipping
// (longerGain: that exposure's gain to the base, 1 for the base's own). A clipped sample says the pixel is at least that
// frame's clip level, so where nothing measured it the shortest clipped frame's level is kept, and it outweighs a short
// frame that reads far below a longer frame's clip (a lamp that was off for that exposure).
#ifdef RX_LADDER
const float RX_LADDER_OUT_LO = 0.80, RX_LADDER_IN_LO = 0.20, RX_LADDER_IN_HI = 0.35, RX_LADDER_FLOOR = 5e-5, RX_LADDER_CLIPPED = 1e-3;
float rxLadderWeight(float peak, float gain, float longerGain) {
    float w = 1.0 - smoothstep(RX_LADDER_OUT_LO, RX_CLIP_NORM, peak);
    if (gain <= 1.0) return w;   // the normal frames' clipped samples get no vote: thirty would outvote the few short ones
    // A short frame keeps a trace of weight below its turn and a larger one when clipped, higher for a shorter frame.
    return max(w * max(smoothstep(RX_LADDER_IN_LO, RX_LADDER_IN_HI, peak * gain / longerGain), RX_LADDER_FLOOR),
               (1.0 - w) * RX_LADDER_CLIPPED * clamp(gain / 256.0, 0.5, 8.0));
}
#endif

// At fixed ISO, scaling a longer frame by gain reduces its shot coefficient by gain and its read variance by gain².
float rxShadowVarianceRatio(float x, float gain, float alpha, float beta) {
    float shot = alpha * max(x, 0.0);
    return max(gain * gain, (gain * shot + gain * gain * beta) / max(shot + beta, 1e-20));
}

float rxShadowNoiseWeight(float varianceRatio) {
    return min(16.0, 1.0 / max(varianceRatio, 1e-20));
}

// Merged own-site CFA (rx_finalize's RX_MERGED_CFA variant), the input of the fallback demosaic: the merged value of each
// pixel's own colour stored as uint16 = RX_MCFA_BLACK + x * RX_MCFA_SCALE, finer than any sensor's codes and with room for
// noise below black. Read it as a raw frame with black RX_MCFA_BLACK and white RX_MCFA_BLACK + RX_MCFA_SCALE.
const float RX_MCFA_BLACK = 4096.0, RX_MCFA_SCALE = 57344.0;

// Normalised value of a raw sample at (already clamped) site q. Coordinates are clamped to the image first and the
// phase of the clamped site is used: identical to normalising the whole image and edge-padding it.
float rxNormFromRaw(float rawValue, ivec2 qClamped, vec4 black, float white) {
    int phase = (qClamped.y & 1) * 2 + (qClamped.x & 1);
    float b = black[phase];
    float den = max(1.0, white - b);
    return (rawValue - b) / den;
}

// ---- covariance (kernel) helpers -------------------------------------------------------------------------------------
// Packed (cxx, cxy, cyy). The 4 neighbouring half-resolution covariances of output pixel o are fetched by the caller
// (image formats cannot be passed to functions); RX_COV_NEIGHBOURS does it for an image named `covI`.
// cov_inverse_at: bilinear (edge clamp) at ((oy - .5) / 2, (ox - .5) / 2), then the 2x2 inverse used by the kernel weight.
#define RX_COV_NEIGHBOURS(COVI, O, A, B, C, D, F)                                                                    \
    {                                                                                                                \
        vec2 k_ = (vec2(O) - 0.5) / 2.0;                                                                             \
        vec2 b_ = floor(k_);                                                                                         \
        F = k_ - b_;                                                                                                 \
        ivec2 sz_ = imageSize(COVI);                                                                                 \
        ivec2 lo_ = clamp(ivec2(b_), ivec2(0), sz_ - 1), hi_ = clamp(ivec2(b_) + 1, ivec2(0), sz_ - 1);              \
        A = imageLoad(COVI, ivec2(lo_.x, lo_.y)).xyz;                                                                \
        B = imageLoad(COVI, ivec2(hi_.x, lo_.y)).xyz;                                                                \
        C = imageLoad(COVI, ivec2(lo_.x, hi_.y)).xyz;                                                                \
        D = imageLoad(COVI, ivec2(hi_.x, hi_.y)).xyz;                                                                \
    }

// f = (fx, fy). Returns the inverse (qxx, qxy, qyy).
vec3 rxCovInverse(vec3 a, vec3 b, vec3 c, vec3 d, vec2 f) {
    vec3 t = a + f.x * (b - a);
    vec3 u = c + f.x * (d - c);
    vec3 cv = t + f.y * (u - t);
    float det = cv.x * cv.z - cv.y * cv.y;
    bool good = !isnan(det) && !isinf(det) && abs(det) > 1e-10;
    float idet = good ? 1.0 / det : 0.0;
    return vec3(good ? idet * cv.z : 1.0, good ? -idet * cv.y : 0.0, good ? idet * cv.x : 1.0);
}

// Colour of the CFA site q: 0 R, 1 G, 2 B. A quad site takes its block's colour.
int rxChannel(ivec2 q, int cfa) {
    if (rxIsQuad(cfa)) q >>= 1;
    cfa &= 3;
    int px = (q.x ^ ((cfa == 1 || cfa == 3) ? 1 : 0)) & 1;
    int py = (q.y ^ ((cfa == 2 || cfa == 3) ? 1 : 0)) & 1;
    return (py == 0 && px == 0) ? 0 : ((py == 1 && px == 1) ? 2 : 1);
}

// ---- float-float (double-single) arithmetic ---------------------------------------------------------------------------
// The reference sums tile costs in float64; block-match and candidate winners are decided by strict '<' on those sums, so
// ties and near-ties must be resolved from (almost) exactly rounded sums. Values are (hi, lo) with hi = fl(hi + lo).
void rxFfAdd(inout float hi, inout float lo, float xh, float xl) {
    precise float s = hi + xh;
    precise float bb = s - hi;
    precise float err = (hi - (s - bb)) + (xh - bb);
    precise float t = lo + err + xl;
    precise float z = s + t;
    lo = t - (z - s);
    hi = z;
}
// a - b exactly as (hi, lo)
void rxFfDiff(float a, float b, out float hi, out float lo) {
    precise float d = a - b;
    precise float bb = d - a;
    precise float e = (a - (d - bb)) + (-b - bb);
    hi = d;
    lo = e;
}
// |e| and e^2 of an exact difference (hi, lo), as (hi, lo)
void rxFfAbs(float dh, float dl, out float th, out float tl) {
    th = abs(dh);
    tl = dh < 0.0 ? -dl : dl;
}
void rxFfSquare(float dh, float dl, out float th, out float tl) {
    precise float p = dh * dh;
    th = p;
    tl = fma(dh, dh, -p) + 2.0 * dh * dl;
}
bool rxFfLess(float ah, float al, float bh, float bl) { return ah < bh || (ah == bh && al < bl); }
