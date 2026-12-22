// Look engine per-pixel stage: scene colour limit (A) -> colour equalizer, in scene-linear Rec.2020.
// GLSL form of tonemap::look::gamutlimit::apply and tonemap::look::colorequal::apply (src/look/*.cpp, darktable
// channelmixerrgb.c _gamut_mapping and colorequal.c process(), master 2dfd6bb7). Same maths and constants in float,
// rearranged for the GPU (see "Cost" below); the output matches the line-by-line port to float rounding.
// The colour equalizer bends within one 3D-LUT cell for saturated colours, so it runs here per pixel (like
// darktable) instead of in the baked look table (tonemap/look/LookBake.h). The table then holds colour balance,
// curves and colour limit (B); colour limit (A) moves here so the darktable order is kept
// (channelmixerrgb 28.5 -> colorequal 41.2 -> colorbalancergb 41.5 -> rgbcurve 42).
//
// Data (std430, packed by tonemap::look::packPixelStage, layout in tonemap/look/LookPixelStage.h):
//   uvec4 flags   x: bit0 limit on, bit1 limit clip negatives, bit2 equalizer on, bit3 hue curve not flat
//   vec4  params  x: limit compression (1 / gamut, 0 = off), y: equalizer white L*, z: 1 / white L*,
//                 w: log2(15.9330 / white L*)
//   vec4  m[18]   row-major 3x3 matrices, one vec4 per row (w unused):
//                 0 DWG->Rec.2020, 1 Rec.2020->DWG, 2 limit RGB->XYZ D50, 3 limit XYZ D50->RGB,
//                 4 equalizer RGB->XYZ D65, 5 equalizer XYZ D65->RGB
//   vec4  curve[512]  per UCS hue bin over [-pi, pi[: hue shift (rad), saturation gain, brightness gain, gamut M^2
//   vec2  rot[512]    cos and sin of that bin's hue shift
// The includer defines RAWR_LOOK_STAGE_BINDING and includes color/cst.glsl first.
//
// Cost (what changed against the line-by-line form, same results):
//  - no atan / sin / cos: the hue angle is only needed for the table index (a polynomial atan2, error 4e-8 rad),
//    the hue shift is a rotation of the unit chroma vector by the interpolated shift (angle-addition formula with
//    the table's cos / sin and a Taylor series for the sub-bin remainder, error < 1e-7);
//  - the powers of one value are chained in the log2 domain (exp2 / log2 once instead of a pow per use), and
//    common denominators share one reciprocal (chromaticity <-> UCS, UCS -> xyY -> XYZ);
//  - the soft-clip test compares products instead of dividing, the work after it runs only for pixels it clips;
//  - the curve tables are interleaved so one hue lookup reads two cache lines at most;
//  - colour limit (A): the second XYZ round trip after the (identity-for-normal-pixels) luma/chroma step is
//    dropped, XYZ -> u'v' -> xy uses homogeneous forms.

layout(std430, binding = RAWR_LOOK_STAGE_BINDING) readonly buffer RawrLookStageBuffer {
    uvec4 flags;
    vec4 params;
    vec4 m[18];
    vec4 curve[512];
    vec2 rot[512];
} rawrLook;

const uint RAWR_LOOK_LIMIT = 1u, RAWR_LOOK_LIMIT_CLIP = 2u, RAWR_LOOK_EQUALIZER = 4u, RAWR_LOOK_HUE = 8u;
// flags.x bit 4 (16, no table) is the engine's pipeline switch; bit 5: colour limit (B) runs here too (table-free).
const uint RAWR_LOOK_LIMIT_AFTER = 32u;

bool rawrLookStageActive() { return (rawrLook.flags.x & (RAWR_LOOK_LIMIT | RAWR_LOOK_EQUALIZER)) != 0u; }

vec3 rawrLookMul(uint i, vec3 v) {
    return vec3(dot(rawrLook.m[3u * i].xyz, v), dot(rawrLook.m[3u * i + 1u].xyz, v), dot(rawrLook.m[3u * i + 2u].xyz, v));
}

// ---------- scene colour limit: darktable channelmixerrgb _gamut_mapping, bypass adaptation ----------
// XYZ (D50) in and out. uv = CIE 1976-like (4x, 9y) / (-2x + 12y + 3) of the chromaticity, written on XYZ
// directly (x = X / sum), so no division by the sum is needed.
const vec2 RAWR_LIMIT_D50UV = vec2(0.20915914598542354, 0.488075320769787);

// XYZ (D50) -> u'v' (D50 white for black).
vec2 rawrLookLimitUv(vec3 XYZ) {
    if (XYZ.x + XYZ.y + XYZ.z > 0.0) return vec2(4.0 * XYZ.x, 9.0 * XYZ.y) / (XYZ.x + 15.0 * XYZ.y + 3.0 * XYZ.z);
    return RAWR_LIMIT_D50UV;
}

// The pull of _gamut_mapping: u'v' moves towards the white by Delta^compression of the way (never past it), Delta being
// Y times the squared u'v' distance.
vec2 rawrLookLimitPull(vec2 uv, float Y, float compression) {
    vec2 d = RAWR_LIMIT_D50UV - uv;
    float Delta = Y * dot(d, d);
    float corr = compression == 0.0 ? 0.0 : compression == 1.0 ? Delta : (Delta > 0.0 ? exp2(compression * log2(Delta)) : 0.0);
    vec2 t = corr * d + uv;
    return vec2(uv.x > RAWR_LIMIT_D50UV.x ? max(t.x, RAWR_LIMIT_D50UV.x) : min(t.x, RAWR_LIMIT_D50UV.x),
                uv.y > RAWR_LIMIT_D50UV.y ? max(t.y, RAWR_LIMIT_D50UV.y) : min(t.y, RAWR_LIMIT_D50UV.y));
}

// u'v' with the denominator 6u - 16v + 12 of the xy conversion (xy = (9u, 4v) / den), and 12 - 3u - 20v = den (1 - x - y).
// "Plain" when the sanitising of _gamut_mapping does nothing: x >= 0, y >= 2^-16 and x + y < 1. XYZ is then
// Y / (4v) (9u, 4v, 12 - 3u - 20v) with a single division.
bool rawrLookLimitPlain(vec2 uv, out vec3 h) {
    float den = 6.0 * uv.x - 16.0 * uv.y + 12.0;
    h = vec3(9.0 * uv.x, 4.0 * uv.y, 12.0 - 3.0 * uv.x - 20.0 * uv.y);
    return uv.x >= 0.0 && den > 0.0 && h.z > 0.0 && h.y >= 1.52587890625e-05 * den;
}

// u'v' (and Y) -> XYZ (D50): xy, negatives clipped (when asked), y and x + y sanitised.
vec3 rawrLookLimitXyz(vec2 uv, float Y, bool clip) {
    vec3 h;
    if (clip && rawrLookLimitPlain(uv, h)) {
        float k = Y / h.y;
        return vec3(h.x * k, Y, h.z * k);
    }
    vec2 xy = vec2(9.0 * uv.x, 4.0 * uv.y) / (6.0 * uv.x - 16.0 * uv.y + 12.0);
    if (clip) xy = max(xy, vec2(0.0));
    xy.y = max(xy.y, 1.52587890625e-05);
    float s = xy.x + xy.y;
    if (s >= 1.0) xy /= s;
    float yk = Y / xy.y;
    return vec3(xy.x * yk, Y, (1.0 - xy.x - xy.y) * yk);
}

vec3 rawrLookGamutMapping(vec3 XYZ, float compression, bool clip) {
    return rawrLookLimitXyz(rawrLookLimitPull(rawrLookLimitUv(XYZ), XYZ.y, compression), XYZ.y, clip);
}

// darktable _luma_chroma at neutral saturation / lightness (version 3) only rescales a pixel whose norm is below
// NORM_MIN (2^-16) up to that norm and leaves every other pixel as it is (v / n * n).
vec3 rawrLookLumaChroma(vec3 v) {
    float l2 = dot(v, v);
    if (l2 < 2.3283064365386963e-10 && l2 > 0.0) {
        // r = v sqrt(3) / NORM_MIN is rescaled by NORM_MIN / max(|r|, NORM_MIN)
        float r2 = l2 * 1.2884901888e10;
        v *= r2 >= 2.3283064365386963e-10 ? 1.52587890625e-05 * inversesqrt(l2) : 113511.68172483394;
    }
    return v;
}

// GLSL max() leaves NaN undefined (darktable's fmaxf drops it); the stage never receives NaN.
// darktable converts to XYZ and back once more after the luma / chroma step; M3 * M2 is the identity (the clips
// in between only see round-off), so that round trip is left out.
vec3 rawrLookLimitGeneral(vec3 rgb) {
    bool clip = (rawrLook.flags.x & RAWR_LOOK_LIMIT_CLIP) != 0u;
    vec3 t = max(rgb, vec3(clip ? 0.0 : -3.402823466e38));
    t = rawrLookMul(2u, t);
    if (clip) t = max(t, vec3(0.0));
    t = rawrLookMul(3u, rawrLookGamutMapping(t, rawrLook.params.x, clip));
    if (clip) t = max(t, vec3(0.0));
    return rawrLookLumaChroma(t);
}

float rawrLookLimitCorr(float Delta, float compression) {
    return compression == 0.0 ? 0.0 : compression == 1.0 ? Delta : (Delta > 0.0 ? exp2(compression * log2(Delta)) : 0.0);
}

// Colour limit (A), or with twice colour limit (A) and (B) back to back (no colour equalizer between them), for the
// common colour: negative light clipped (clip), Rec.2020 light, the pull at most the whole way (corr <= 1) and
// above the luma / chroma floor (Y >= 1e-4, norm far above 2^-16). Then
//  - the input is inside the Rec.2020 triangle of the u'v' plane, and the pull only moves it along the straight line
//    to the white inside it (convex), so every sanitising step of _gamut_mapping (the xy clips, the y floor, x + y < 1)
//    and every clip after it (the RGB result is inside the cube, up to round-off) is the identity, and so is the
//    per-axis stop at the white; the colour limit is then u'v' -> pull -> XYZ = Y / (4v) (9u, 4v, 12 - 3u - 20v)
//    with one division on each side;
//  - (B) after (A) needs no XYZ -> RGB -> XYZ -> u'v' round trip (M2 M3 is the identity). B is not A again (it pulls
//    by the already reduced distance), it is the same pull applied to A's result.
// Everything else (negative light kept, HDR highlights, near black, a first pull past the white) takes the general
// per-step form, which is darktable's order line by line.
vec3 rawrLookLimit(vec3 rgb, bool twice) {
    if ((rawrLook.flags.x & RAWR_LOOK_LIMIT_CLIP) != 0u) {
        float comp = rawrLook.params.x;
        vec3 XYZ = max(rawrLookMul(2u, max(rgb, vec3(0.0))), vec3(0.0));
        float Y = XYZ.y, sum = XYZ.x + Y + XYZ.z;
        if (sum <= 0.0) return vec3(0.0);
        if (Y >= 1e-4 && Y >= 1.52587890625e-05 * sum) {
            vec2 uv = vec2(4.0 * XYZ.x, 9.0 * Y) / (XYZ.x + 15.0 * Y + 3.0 * XYZ.z);
            vec2 d = RAWR_LIMIT_D50UV - uv;
            float corr = rawrLookLimitCorr(Y * dot(d, d), comp);
            bool fast = corr <= 1.0;
            uv += corr * d;
            if (twice && fast) {
                d = RAWR_LIMIT_D50UV - uv;
                corr = rawrLookLimitCorr(Y * dot(d, d), comp);
                fast = corr <= 1.0;
                uv += corr * d;
            }
            if (fast) {
                vec3 h = vec3(9.0 * uv.x, 4.0 * uv.y, 12.0 - 3.0 * uv.x - 20.0 * uv.y);
                float k = Y / h.y;
                return max(rawrLookMul(3u, vec3(h.x * k, Y, h.z * k)), vec3(0.0));
            }
        }
    }
    vec3 v = rawrLookLimitGeneral(rgb);
    return twice ? rawrLookLimitGeneral(v) : v;
}

// ---------- colour equalizer: darktable colorequal per pixel (no guided filter), darktable UCS 22 ----------
const float RAWR_PI_F = 3.14159265358979323846;
const float RAWR_LSTAR_RANGE = 2.098883786377, RAWR_LSTAR_UPPER = 2.09885, RAWR_HK = 1.33654221029386;
const float RAWR_LOG2_LSTAR_UPPER = 1.0695990642056237;
const float RAWR_UCS_KC = 15.932993652962535;          // chroma scale of J C <-> L* M
const float RAWR_UCS_A = 0.6523997524738018;           // L* exponent in the chroma scale
const float RAWR_UCS_B = 0.6007557017508491;           // M^2 exponent
const float RAWR_UCS_MC = 0.8322850678616855;          // inverse of 2 * B
const float RAWR_LOG2E = 1.4426950408889634;
const float RAWR_BIN_PER_RAD = 81.48733086305042;      // 512 / (2 pi)

// atan2 for the table index: minimax polynomial on [0, 1] (error 4e-8 rad), octant folding.
float rawrLookAtan2(float y, float x) {
    float ax = abs(x), ay = abs(y);
    float mx = max(ax, ay), mn = min(ax, ay);
    float t = mx > 0.0 ? mn / mx : 0.0;
    float t2 = t * t;
    float a = t * (0.9999993355768179 + t2 * (-0.3332986077496301 + t2 * (0.199465655211975 + t2 * (-0.13908628812309703 +
              t2 * (0.09642195260018414 + t2 * (-0.0559122964122915 + t2 * (0.021862935524706854 + t2 * -0.004054560704213821)))))));
    a = ay > ax ? 1.5707963267948966 - a : a;
    a = x < 0.0 ? RAWR_PI_F - a : a;
    return y < 0.0 ? -a : a;
}

// Linear interpolation in a 512-entry table over [-pi, pi[ (darktable lookup_gamut): bin index, next bin, weight.
void rawrLookBin(float xt, out uint i0, out uint i1, out float a) {
    float f = floor(xt);
    int i = int(f);
    i0 = uint(i & 511);
    i1 = uint((i + 1) & 511);
    a = xt - f;
}

// cos and sin of x for |x| < 1 (Taylor, error < 1e-7)
vec2 rawrLookCosSin(float x) {
    float x2 = x * x;
    return vec2(1.0 + x2 * (-0.5 + x2 * (4.1666666666666664e-02 + x2 * (-1.3888888888888889e-03 +
                x2 * (2.4801587301587302e-05 + x2 * -2.7557319223985893e-07)))),
                x * (1.0 + x2 * (-1.6666666666666666e-01 + x2 * (8.3333333333333332e-03 + x2 * (-1.9841269841269841e-04 +
                x2 * 2.7557319223985893e-06)))));
}

// darktable lookup_gamut of the gamut table at a (possibly shifted) bin position
float rawrLookGamutAt(float xt) {
    uint i0, i1;
    float a;
    rawrLookBin(xt, i0, i1, a);
    float y0 = rawrLook.curve[i0].w;
    return (rawrLook.curve[i1].w - y0) * a + y0;
}

vec3 rawrLookEqualizer(vec3 rgb) {
    const vec3 D65xyz = vec3(0.31271, 0.32902, 1.0 - 0.31271 - 0.32902);
    float w = rawrLook.params.y, invW = rawrLook.params.z, logKw = rawrLook.params.w;
    bool hueOn = (rawrLook.flags.x & RAWR_LOOK_HUE) != 0u;
    vec3 XYZ = max(rawrLookMul(4u, rgb), vec3(0.0));
    float Y = XYZ.y;

    // RGB -> darktable UCS u*' v*' chromaticity. U = Un / D and Us = k U / (|U| + k') = k Un / (|Un| + k' D), so
    // the unnormalised XYZ can stay (a colour below 1e-15 counts as the D65 white; its output is that small too).
    vec3 c = XYZ.x + XYZ.y + XYZ.z > 1e-15 ? XYZ : D65xyz;
    float sc = c.x + c.y + c.z;
    float Un = -0.783941002840055 * c.x + 0.277512987809202 * c.y + 0.153836578598858 * sc;
    float Vn = 0.745273540913283 * c.x - 0.205375866083878 * c.y - 0.165478376301988 * sc;
    float Dn = 0.318707282433486 * c.x + 2.16743692732158 * c.y + 0.291320554395942 * sc;
    float d1 = abs(Un) + 1.49217352929 * Dn, d2 = abs(Vn) + 1.52488637914 * Dn;
    float rd = 1.0 / (d1 * d2);
    float Us = 1.39656225667 * Un * d2 * rd, Vs = 1.4513954287 * Vn * d1 * rd;
    vec2 q = vec2(-1.124983854323892 * Us - 0.980483721769325 * Vs, 1.86323315098672 * Us + 1.971853092390862 * Vs);
    float uv2 = dot(q, q);

    // L*, J, C, S, B
    float Yh = Y > 0.0 ? exp2(0.631651345306265 * log2(Y)) : 0.0;
    float Ls = RAWR_LSTAR_RANGE * Yh / (Yh + 1.12426773749357);
    float J0 = Ls * invW;
    float lC0 = logKw + RAWR_UCS_A * log2(Ls) + RAWR_UCS_B * log2(uv2);  // log2 C0; -inf for a grey or black pixel
    float C0 = exp2(lC0);
    float B = J0 * (exp2(RAWR_HK * lC0) + 1.0);
    float S = B > 0.0 ? C0 / B : 0.0;

    float H = rawrLookAtan2(q.y, q.x);
    float xt = (H + RAWR_PI_F) * RAWR_BIN_PER_RAD;
    vec2 rotc = vec2(1.0, 0.0);  // hue shift as cos, sin
    float xtShift = xt;          // table position of the shifted hue
    if (C0 > 1.52587890625e-5) {
        uint i0, i1;
        float a;
        rawrLookBin(xt, i0, i1, a);
        vec4 c0 = rawrLook.curve[i0], c1 = rawrLook.curve[i1];
        float cs = (c1.y - c0.y) * a + c0.y;
        float bc = S * ((c1.z - c0.z) * a + c0.z - 1.0);
        if (hueOn) {
            float dh = c1.x - c0.x;
            vec2 r0 = rawrLook.rot[i0], rx = rawrLookCosSin(dh * a);
            rotc = vec2(r0.x * rx.x - r0.y * rx.y, r0.y * rx.x + r0.x * rx.y);
            xtShift = xt + (dh * a + c0.x) * RAWR_BIN_PER_RAD;
        }
        S = S * (1.0 + 2.0 * (cs - 1.0));
        B = B * (1.0 + 8.0 * bc);
    }
    S = max(S, 0.0);
    B = max(B, 0.0);

    // gamut map: soft clip of S into the Rec.2020 boundary
    float C = S * B;
    float lC = log2(C);
    float J = B / (exp2(RAWR_HK * lC) + 1.0);
    float lJw = log2(J * w);
    float lmaxC = logKw + RAWR_UCS_A * lJw + RAWR_UCS_B * log2(rawrLookGamutAt(xtShift));
    float maxC = exp2(lmaxC);
    float Bb = J * (exp2(RAWR_HK * lmaxC) + 1.0);
    if (Bb > 0.0 ? S * Bb > 0.8 * maxC : S > 0.0) {
        float soft = Bb > 0.0 ? 0.8 * maxC / Bb : 0.0;
        float nrm = Bb > 0.0 ? 0.2 * maxC / Bb : 0.0;
        S = soft + (1.0 - exp2(-(S - soft) / nrm * RAWR_LOG2E)) * nrm;
        C = S * B;
        lC = log2(C);
        J = B / (exp2(RAWR_HK * lC) + 1.0);
        lJw = log2(J * w);
    }

    // JCH -> xyY -> XYZ -> Rec.2020. M = (C w / (15.93 L*^0.652))^0.832 in the log2 domain.
    float L = clamp(J * w, 0.0, RAWR_LSTAR_UPPER);
    float lL = min(lJw, RAWR_LOG2_LSTAR_UPPER);
    float Mc = L != 0.0 ? exp2(RAWR_UCS_MC * (lC - logKw - RAWR_UCS_A * lL)) : 0.0;
    vec2 dir = uv2 > 1e-30 ? q * inversesqrt(uv2) : vec2(0.0);
    dir = vec2(dir.x * rotc.x - dir.y * rotc.y, dir.x * rotc.y + dir.y * rotc.x);
    float Up = Mc * dir.x, Vp = Mc * dir.y;
    float Us2 = -5.037522385190711 * Up - 2.504856328185843 * Vp;
    float Vs2 = 4.760029407436461 * Up + 2.874012963239247 * Vp;
    // U = n1 / e1, V = n2 / e2: xD, yD and div share the denominator e1 e2, which cancels in X / y and Z / y.
    float n1 = -1.49217352929 * Us2, e1 = abs(Us2) - 1.39656225667;
    float n2 = -1.52488637914 * Vs2, e2 = abs(Vs2) - 1.4513954287;
    float e12 = e1 * e2;
    float xDn = 0.167171472114775 * n1 * e2 + 0.141299802443708 * n2 * e1 - 0.00801531300850582 * e12;
    float yDn = -0.150959086409163 * n1 * e2 - 0.155185060382272 * n2 * e1 - 0.00843312433578007 * e12;
    float dDn = 0.940254742367256 * n1 * e2 + 1.0 * n2 * e1 - 0.0256325967652889 * e12;
    float Yo = exp2(1.5831518565279648 * (0.1689856454853773 + lL - log2(RAWR_LSTAR_RANGE - L)));  // L* -> Y
    vec3 XYZo = vec3(0.0);
    if (yDn != 0.0) {
        float k = Yo / yDn;
        XYZo = vec3(k * xDn, Yo, k * (dDn - xDn - yDn));
    }
    return rawrLookMul(5u, XYZo);
}

// Scene-linear Rec.2020 through the stage.
vec3 rawrLookStageLinear(vec3 rgb) {
    if ((rawrLook.flags.x & RAWR_LOOK_LIMIT) != 0u) rgb = rawrLookLimit(rgb, false);
    if ((rawrLook.flags.x & RAWR_LOOK_EQUALIZER) != 0u) rgb = rawrLookEqualizer(rgb);
    return rgb;
}

// DaVinci Intermediate 1.0 as linear light (2^(1 / 0.07329248 - 7) - 0.0075): the look table's input domain ends here.
const float RAWR_DI_MAX_LINEAR = 100.00001228;

// Table-free look (flags bit 5, LookBake.h tableSkippable): linear DaVinci Wide Gamut through colour limit (A), the
// equalizer and colour limit (B), clipped to the table's input domain (0 .. DI 1.0) where the table's DI encode /
// clamp / decode was: after the equalizer (it is its own stage in front of the table) and at the end. Colour limit
// (A) and (B) run back to back inside the table, so without the equalizer the clip is in front of (A) (the table's
// input clamp) and nothing is clipped between them; the equalizer stage itself takes the unclipped colour. This is
// what the look table does for a look without colour balance and curves, with no DaVinci Intermediate conversion.
vec3 rawrLookStageDwgTableless(vec3 dwg) {
    bool equalizer = (rawrLook.flags.x & RAWR_LOOK_EQUALIZER) != 0u;
    if (!equalizer) dwg = clamp(dwg, 0.0, RAWR_DI_MAX_LINEAR);
    vec3 lin = rawrLookMul(0u, dwg);
    bool limitA = (rawrLook.flags.x & RAWR_LOOK_LIMIT) != 0u, limitB = (rawrLook.flags.x & RAWR_LOOK_LIMIT_AFTER) != 0u;
    if (limitA && limitB && !equalizer) {
        lin = rawrLookLimit(lin, true);
    } else {
        if (limitA) lin = rawrLookLimit(lin, false);
        if (equalizer) lin = rawrLookMul(0u, clamp(rawrLookMul(1u, rawrLookEqualizer(lin)), 0.0, RAWR_DI_MAX_LINEAR));
        if (limitB) lin = rawrLookLimit(lin, false);
    }
    return clamp(rawrLookMul(1u, lin), 0.0, RAWR_DI_MAX_LINEAR);
}

// Linear DaVinci Wide Gamut through the stage, encoded as DaVinci Intermediate for the look table. Callers that hold
// the colour in linear light use this and skip the encode / decode pair of rawrLookStageDi.
vec3 rawrLookStageDwgLinear(vec3 dwg) {
    vec3 lin = max(rawrLookMul(1u, rawrLookStageLinear(rawrLookMul(0u, dwg))), vec3(0.0));
    return clamp(rawrEncodeTransfer(lin, RAWR_TF_DAVINCI_INTERMEDIATE), 0.0, 1.0);
}

// DaVinci Wide Gamut / DaVinci Intermediate (the look table's input) through the stage, same encoding back.
vec3 rawrLookStageDi(vec3 di) { return rawrLookStageDwgLinear(rawrDecodeTransfer(di, RAWR_TF_DAVINCI_INTERMEDIATE)); }
