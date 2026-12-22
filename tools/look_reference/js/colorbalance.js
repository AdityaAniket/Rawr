// Port of darktable "color balance rgb" (colorbalancergb), full per-pixel process():
//   4-way colour wheels (global offset, shadows lift, highlights gain, mid-tones power; each as
//   luminance + hue + chroma), hue shift, linear chroma + vibrance (global and per luminance range),
//   contrast around a grey fulcrum, perceptual saturation / brilliance (global and per range), and the
//   luminance-mask shaping (shadows / highlights fall-off, mask grey fulcrum, white fulcrum).
// Reference: darktable commit 2dfd6bb7ca5f36bd78755192a71b6a07188ac552 (master, fetched 2026-12-18;
//   copies in tests/dtsrc_cb/), files:
//   src/iop/colorbalancergb.c: dt_iop_colorbalancergb_params_t (ranges/defaults), commit_params()
//     (wheel vectors, weights, fulcrums), opacity_masks(), process() (per-pixel maths), gui_init()
//     (soft ranges, tooltips);
//   src/common/colorspaces_inline_conversions.h (Yrg / grading RGB / dt UCS 22 conversions),
//   src/common/darktable_ucs_22_helpers.h (gamut LUT, soft_clip), src/common/chromatic_adaptation.h,
//   src/common/colorspaces.c (linear Rec2020 working profile).
//
// Saturation formula: darktable UCS (2022) = DT_COLORBALANCE_SATURATION_DTUCS, the module default
// (params v5 `saturation_formula` $DEFAULT: 1). The legacy JzAzBz (2021) branch is not ported.
// Grading-RGB power: exact pow (darktable debug builds; release builds use the polynomial
// dt_vector_powf of src/common/math.h, a ~1e-3 relative approximation; not reproduced).
//
// Fast paths (prepare() sets flags, apply() skips what is an identity at the darktable defaults):
//   - masks: opacity_masks() only when a per-range chroma/saturation/brilliance or the shadows /
//     highlights wheel is active (otherwise every mask product is 0 and the slope factor is 1);
//   - grading: grading-RGB offset/slope/power + Y power + Y contrast only when one of the wheels or
//     contrast is active (otherwise process()'s round trip LMS -> grading RGB -> Yrg -> LMS is an
//     identity up to float rounding);
//   - hue: hue rotation only when hue_angle != 0.
// With every wheel / per-range / hue / contrast control at its default the output is bit-identical to
// the previous global-only port (tests/colorbalance_check.mjs checks this and the full maths against
// a C transliteration of process(), tests/colorbalance_ref.c).
//
// Pipeline context (darktable defaults): working profile = darktable's built-in "linear Rec2020 RGB"
// (lcms cmsCreateRGBProfile, D65 white xy 0.31271/0.32902, Bradford-adapted to D50 by lcms).
// The module's gamut mapping uses that working profile's gamut (the gamut LUT is built from it).
//
// Note: even with every control at its default the module is not a strict no-op (as in darktable when
// the module is enabled): negatives are clipped, chroma is clipped to the Yrg/LMS triangle, the UCS
// saturation step soft-compresses colours with very high chroma/brightness ratio, and saturation is
// soft-clipped to the working (Rec2020) gamut boundary.

// darktable colorbalancergb.c dt_iop_colorbalancergb_params_t $DEFAULT values (hues in degrees, the
// GUI convention: red at 0; commit_params() shifts by ANGLE_SHIFT = -30 deg into Yrg).
export const defaults = {
  // global
  hue_angle: 0,
  vibrance: 0,
  contrast: 0,
  chroma_global: 0,
  saturation_global: 0,
  brilliance_global: 0,
  global_Y: 0, global_C: 0, global_H: 0, // global offset wheel
  // 4-way wheels
  shadows_Y: 0, shadows_C: 0, shadows_H: 0, // shadows lift
  midtones_Y: 0, midtones_C: 0, midtones_H: 0, // power
  highlights_Y: 0, highlights_C: 0, highlights_H: 0, // highlights gain
  // per luminance range
  chroma_shadows: 0, chroma_midtones: 0, chroma_highlights: 0,
  saturation_shadows: 0, saturation_midtones: 0, saturation_highlights: 0,
  brilliance_shadows: 0, brilliance_midtones: 0, brilliance_highlights: 0,
  // masks / thresholds
  shadows_weight: 1,
  highlights_weight: 1,
  mask_grey_fulcrum: 0.1845,
  white_fulcrum: 0, // EV; also sets the dt UCS white: L_white = L*(2^white_fulcrum)
  grey_fulcrum: 0.1845, // contrast fulcrum
};

// min/max: params $MIN/$MAX. softMin/softMax: gui_init dt_bauhaus_slider_set_soft_range (the slider's
// default span; omitted where darktable sets none). help: gui_init tooltips. Units are the raw params
// (darktable shows the luminance/chroma/% sliders x100). Wheel controls carry wheel + role so a UI can
// draw one wheel per group (hue = angle, chroma = radius, luminance = side slider).
const wheelControls = (wheel, group, yR, cSoft, yHelp, hHelp, cHelp) => [
  { key: `${wheel}_Y`, label: 'Luminance', min: -1, max: 1, softMin: -yR, softMax: yR, step: yR / 100, help: yHelp, group, wheel, role: 'luminance' },
  { key: `${wheel}_H`, label: 'Hue', min: 0, max: 360, step: 0.5, help: hHelp, group, wheel, role: 'hue', unit: 'deg' },
  { key: `${wheel}_C`, label: 'Chroma', min: 0, max: 1, softMin: 0, softMax: cSoft, step: cSoft / 100, help: cHelp, group, wheel, role: 'chroma' },
];
const rangeControl = (kind, range, help) => ({
  key: `${kind}_${range}`, label: `${kind[0].toUpperCase()}${kind.slice(1)} ${range === 'midtones' ? 'mid-tones' : range}`,
  min: -1, max: 1, step: 0.01, help, group: 'Per-range',
});
export const controls = [
  // Global (master tab + global offset wheel)
  { key: 'hue_angle', label: 'Hue shift', min: -180, max: 180, step: 0.5, unit: 'deg', help: 'rotate all hues by an angle, at the same luminance', group: 'Global' },
  { key: 'vibrance', label: 'Global vibrance', min: -1, max: 1, softMin: -0.5, softMax: 0.5, step: 0.01, help: 'increase colorfulness mostly on low-chroma colors', group: 'Global' },
  { key: 'contrast', label: 'Contrast', min: -1, max: 1, softMin: -0.5, softMax: 0.5, step: 0.01, help: 'increase the contrast at constant chromaticity', group: 'Global' },
  { key: 'chroma_global', label: 'Global chroma', min: -1, max: 1, softMin: -0.5, softMax: 0.5, step: 0.01, help: 'increase colorfulness at same luminance globally', group: 'Global' },
  { key: 'saturation_global', label: 'Global saturation', min: -1, max: 1, step: 0.01, help: 'add or remove saturation by an absolute amount', group: 'Global' },
  { key: 'brilliance_global', label: 'Global brilliance', min: -1, max: 1, step: 0.01, help: 'add or remove brilliance by an absolute amount', group: 'Global' },
  ...wheelControls('global', 'Global', 0.05, 0.01, 'global luminance offset', 'hue of the global color offset', 'chroma of the global color offset'),
  // 4-way wheels
  ...wheelControls('shadows', 'Shadows', 1.0, 0.5, 'luminance gain in shadows', 'hue of the color gain in shadows', 'chroma of the color gain in shadows'),
  ...wheelControls('midtones', 'Midtones', 0.25, 0.1, 'luminance exponent in mid-tones', 'hue of the color exponent in mid-tones', 'chroma of the color exponent in mid-tones'),
  ...wheelControls('highlights', 'Highlights', 0.5, 0.2, 'luminance gain in highlights', 'hue of the color gain in highlights', 'chroma of the color gain in highlights'),
  // per luminance range
  ...['shadows', 'midtones', 'highlights'].map((r) => rangeControl('chroma', r, `increase colorfulness at same luminance mostly in ${r === 'midtones' ? 'mid-tones' : r}`)),
  ...['shadows', 'midtones', 'highlights'].map((r) => rangeControl('saturation', r, 'increase or decrease saturation proportionally to the original pixel saturation')),
  ...['shadows', 'midtones', 'highlights'].map((r) => rangeControl('brilliance', r, 'increase or decrease brilliance proportionally to the original pixel brilliance')),
  // masks (darktable "masks" tab: luminance ranges + threshold)
  { key: 'shadows_weight', label: 'Shadows fall-off', min: 0, max: 3, step: 0.01, help: 'weight of the shadows over the whole tonal range', group: 'Masks', advanced: true },
  { key: 'mask_grey_fulcrum', label: 'Mask middle-grey fulcrum', min: 0, max: 1, step: 0.001, help: 'position of the middle-gray reference for masking', group: 'Masks', advanced: true },
  { key: 'highlights_weight', label: 'Highlights fall-off', min: 0, max: 3, step: 0.01, help: 'weights of highlights over the whole tonal range', group: 'Masks', advanced: true },
  { key: 'white_fulcrum', label: 'White fulcrum (EV)', min: -16, max: 16, softMin: -2, softMax: 2, step: 0.1, help: 'peak white luminance value used to normalize the power function', group: 'Masks', advanced: true },
  { key: 'grey_fulcrum', label: 'Contrast grey fulcrum', min: 0, max: 1, softMin: 0.1, softMax: 0.5, step: 0.001, help: 'peak gray luminance value used to normalize the power function', group: 'Masks', advanced: true },
];

// true when every control is at its darktable default (the module is then the near-identity
// described above; callers may skip it)
export function isNeutral(params) {
  if (!params) return true;
  for (const k in defaults) if (params[k] !== undefined && params[k] !== defaults[k]) return false;
  return true;
}

const f32 = Math.fround;
const FLT_MIN = 1.1754943508222875e-38;
const M_PI_F = f32(Math.PI);
const DT_2PI_F = f32(2 * Math.PI);
const LUT_ELEM = 512; // darktable src/common/math.h

// ---------- 3x3 helpers (row-major, out = M * v) ----------
const mul33 = (A, B) => {
  const C = [[0, 0, 0], [0, 0, 0], [0, 0, 0]];
  for (let i = 0; i < 3; i++)
    for (let j = 0; j < 3; j++) C[i][j] = A[i][0] * B[0][j] + A[i][1] * B[1][j] + A[i][2] * B[2][j];
  return C;
};
const roundM = (M) => M.map((r) => r.map(f32)); // darktable stores matrices as float
// darktable src/common/matrices.c: mat3SSEinv (cofactor inverse)
const inv33 = (a) => {
  const A = (y, x) => a[y - 1][x - 1];
  const det = A(1, 1) * (A(3, 3) * A(2, 2) - A(3, 2) * A(2, 3))
    - A(2, 1) * (A(3, 3) * A(1, 2) - A(3, 2) * A(1, 3))
    + A(3, 1) * (A(2, 3) * A(1, 2) - A(2, 2) * A(1, 3));
  const d = 1 / det;
  return [
    [d * (A(3, 3) * A(2, 2) - A(3, 2) * A(2, 3)), -d * (A(3, 3) * A(1, 2) - A(3, 2) * A(1, 3)), d * (A(2, 3) * A(1, 2) - A(2, 2) * A(1, 3))],
    [-d * (A(3, 3) * A(2, 1) - A(3, 1) * A(2, 3)), d * (A(3, 3) * A(1, 1) - A(3, 1) * A(1, 3)), -d * (A(2, 3) * A(1, 1) - A(2, 1) * A(1, 3))],
    [d * (A(3, 2) * A(2, 1) - A(3, 1) * A(2, 2)), -d * (A(3, 2) * A(1, 1) - A(3, 1) * A(1, 2)), d * (A(2, 2) * A(1, 1) - A(2, 1) * A(1, 2))],
  ];
};

// ---------- working profile: darktable linear Rec2020 (lcms cmsCreateRGBProfile) ----------
// lcms: _cmsBuildRGB2XYZtransferMatrix + _cmsAdaptMatrixToD50 (Bradford, D50 = 0.9642, 1, 0.8249)
function lcmsRgbToXyzD50(white, prim) {
  const [xn, yn] = white;
  const [[xr, yr], [xg, yg], [xb, yb]] = prim;
  const P = [[xr, xg, xb], [yr, yg, yb], [1 - xr - yr, 1 - xg - yg, 1 - xb - yb]];
  const Pi = inv33(P);
  const W = [xn / yn, 1, (1 - xn - yn) / yn];
  const c = [0, 1, 2].map((i) => Pi[i][0] * W[0] + Pi[i][1] * W[1] + Pi[i][2] * W[2]);
  const M = [[c[0] * xr, c[1] * xg, c[2] * xb], [c[0] * yr, c[1] * yg, c[2] * yb],
    [c[0] * (1 - xr - yr), c[1] * (1 - xg - yg), c[2] * (1 - xb - yb)]];
  const brad = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]];
  const src = W, dst = [0.9642, 1.0, 0.8249];
  const cs = [0, 1, 2].map((i) => brad[i][0] * src[0] + brad[i][1] * src[1] + brad[i][2] * src[2]);
  const cd = [0, 1, 2].map((i) => brad[i][0] * dst[0] + brad[i][1] * dst[1] + brad[i][2] * dst[2]);
  const D = [[cd[0] / cs[0], 0, 0], [0, cd[1] / cs[1], 0], [0, 0, cd[2] / cs[2]]];
  const chad = mul33(inv33(brad), mul33(D, brad));
  return mul33(chad, M);
}
const D65xy = [0.31271, 0.32902]; // darktable src/common/colorspaces.h D65xyY
const REC2020_PRIM = [[0.708, 0.292], [0.17, 0.797], [0.131, 0.046]];
const WORK_IN = roundM(lcmsRgbToXyzD50(D65xy, REC2020_PRIM)); // work_profile->matrix_in
const WORK_OUT = roundM(inv33(WORK_IN)); // work_profile->matrix_out (mat3SSEinv)

// darktable src/common/chromatic_adaptation.h
const XYZ_D50_to_D65_CAT16 = [
  [9.89466254e-01, -4.00304626e-02, 4.40530317e-02],
  [-5.40518733e-03, 1.00666069e+00, -1.75551955e-03],
  [-4.03920992e-04, 1.50768030e-02, 1.30210211e+00]];
const XYZ_D65_to_D50_CAT16 = [
  [1.01085433e+00, 4.07086103e-02, -3.41445825e-02],
  [5.42814201e-03, 9.93581926e-01, 1.15592039e-03],
  [2.50722468e-04, -1.14918759e-02, 7.67964947e-01]];
// darktable src/common/colorspaces_inline_conversions.h
const XYZ_D65_to_LMS_2006_D65 = [
  [0.257085, 0.859943, -0.031061],
  [-0.394427, 1.175800, 0.106423],
  [0.064856, -0.076250, 0.559067]];
const LMS_2006_D65_to_XYZ_D65 = [
  [1.80794659, -1.29971660, 0.34785879],
  [0.61783960, 0.39595453, -0.04104687],
  [-0.12546960, 0.20478038, 1.74274183]];

// process(): input_matrix = XYZ_D65_to_LMS_2006 * CAT16(D50->D65) * matrix_in
const RGB_TO_XYZ65 = mul33(XYZ_D50_to_D65_CAT16, WORK_IN);
const IN_M = mul33(XYZ_D65_to_LMS_2006_D65, RGB_TO_XYZ65);
// output_matrix = matrix_out * CAT16(D65->D50)
const OUT_M = mul33(WORK_OUT, XYZ_D65_to_D50_CAT16);
const LMS2XYZ = LMS_2006_D65_to_XYZ_D65;

// ---------- darktable UCS 22 (colorspaces_inline_conversions.h) ----------
const L_STAR_RANGE = Math.fround(2.098883786377);   // darktable defines both as float
const L_STAR_UPPER = Math.fround(2.09885);
const Y_to_L_star = (Y) => { const Yh = Math.pow(Y, 0.631651345306265); return L_STAR_RANGE * Yh / (Yh + 1.12426773749357); };
const L_star_to_Y = (L) => Math.pow(1.12426773749357 * L / (L_STAR_RANGE - L), 1.5831518565279648);

// xyY_to_dt_UCS_UV -> writes into out[0..1]
function xy_to_UV(x, y, out) {
  let U = -0.783941002840055 * x + 0.277512987809202 * y + 0.153836578598858;
  let V = 0.745273540913283 * x - 0.205375866083878 * y - 0.165478376301988;
  const D = 0.318707282433486 * x + 2.16743692732158 * y + 0.291320554395942;
  const div = D >= 0 ? Math.max(FLT_MIN, D) : Math.min(-FLT_MIN, D);
  U /= div; V /= div;
  const Us = 1.39656225667 * U / (Math.abs(U) + 1.49217352929);
  const Vs = 1.4513954287 * V / (Math.abs(V) + 1.52488637914);
  out[0] = -1.124983854323892 * Us - 0.980483721769325 * Vs;
  out[1] = 1.86323315098672 * Us + 1.971853092390862 * Vs;
}

// darktable_ucs_22_helpers.h: Delta_H, dt_UCS_22_build_gamut_LUT (stores M^2 per hue)
const Delta_H = (a, b) => { let d = a - b; d += d < -M_PI_F ? DT_2PI_F : 0; d -= d > M_PI_F ? DT_2PI_F : 0; return d; };
function buildGamutLUT(M /* RGB -> XYZ D65 */) {
  const lut = new Float64Array(LUT_ELEM), cnt = new Float64Array(LUT_ELEM);
  const wx = f32(D65xy[0]), wy = f32(D65xy[1]);
  const xyOf = (c) => { const X = Math.max(M[0][c], 0), Y = Math.max(M[1][c], 0), Z = Math.max(M[2][c], 0); const s = X + Y + Z; return [X / s, Y / s]; };
  const [rx, ry] = xyOf(0), [gx, gy] = xyOf(1), [bx, by] = xyOf(2);
  const hr = Math.atan2(ry - wy, rx - wx), hg = Math.atan2(gy - wy, gx - wx), hb = Math.atan2(by - wy, bx - wx);
  const uv = [0, 0];
  const N = 50 * LUT_ELEM;
  for (let i = 0; i < N; i++) {
    const angle = -M_PI_F + i / N * DT_2PI_F;
    const ta = Math.tan(angle);
    const t1 = Delta_H(angle, hb) / Delta_H(hr, hb);
    const t2 = Delta_H(angle, hr) / Delta_H(hg, hr);
    const t3 = Delta_H(angle, hg) / Delta_H(hb, hg);
    let x = 0, y = 0;
    if (t1 >= 0 && t1 <= 1) {
      const t = (wy - by + ta * (bx - wx)) / (ry - by + ta * (bx - rx));
      x = bx + t * (rx - bx); y = by + t * (ry - by);
    } else if (t2 >= 0 && t2 <= 1) {
      const t = (wy - ry + ta * (rx - wx)) / (gy - ry + ta * (rx - gx));
      x = rx + t * (gx - rx); y = ry + t * (gy - ry);
    } else if (t3 >= 0 && t3 <= 1) {
      const t = (wy - gy + ta * (gx - wx)) / (by - gy + ta * (gx - bx));
      x = gx + t * (bx - gx); y = gy + t * (by - gy);
    }
    xy_to_UV(x, y, uv);
    const hue = Math.atan2(uv[1], uv[0]);
    let idx = Math.round((LUT_ELEM - 1) * (hue + M_PI_F) / DT_2PI_F);
    if (idx < 0) idx += LUT_ELEM;
    if (idx >= LUT_ELEM) idx -= LUT_ELEM;
    lut[idx] += uv[0] * uv[0] + uv[1] * uv[1];
    cnt[idx] += 1;
  }
  for (let k = 0; k < LUT_ELEM; k++) lut[k] /= Math.max(1, cnt[k]);
  return lut;
}
// darktable_ucs_22_helpers.h: lookup_gamut (note: indexes with LUT_ELEM, the builder with LUT_ELEM-1;
// that mismatch is in the reference and is kept)
function lookupGamut(lut, hue) {
  const xt = LUT_ELEM * (hue + M_PI_F) / DT_2PI_F;
  const xp = Math.floor(xt), xn = Math.ceil(xt);
  const xi = xp & (LUT_ELEM - 1), xii = xn & (LUT_ELEM - 1);
  const y0 = lut[xi];
  if (xi === xii) return y0;
  const a = xt - xp;
  if (a === 0) return y0;
  if (a === 1) return lut[xii];
  return (lut[xii] - y0) * a + y0; // mixf
}
const softClip = (x, s, h) => { const n = h - s; return x > s ? s + (1 - Math.exp(-(x - s) / n)) * n : x; };

let GAMUT_LUT = null; // depends only on the working profile

const D65_r = 0.21902143, D65_g = 0.54371398; // Yrg white (Yrg_to_Ych)
const HK = 1.33654221029386;

// colorspaces_inline_conversions.h Ych_to_gradingRGB (Ych_to_Yrg -> Yrg_to_LMS -> LMS_to_gradingRGB)
function Ych_to_gradingRGB(Y, c, cos_h, sin_h) {
  const r = c * cos_h + D65_r, g = c * sin_h + D65_g, b = 1 - r - g;
  const l = 0.95 * r + 0.38 * g, m = 0.05 * r + 0.62 * g + 0.03 * b, s = 0.97 * b;
  const den = 0.68990272 * l + 0.34832189 * m;
  const a = den === 0 ? 0 : Y / den;
  const L = l * a, M = m * a, S = s * a;
  return [1.08771930 * L - 0.66666667 * M + 0.02061856 * S, -0.0877193 * L + 1.66666667 * M - 0.05154639 * S, 1.03092784 * S];
}
// colorbalancergb.c: #define CONVENTIONAL_DEG_TO_YRG_RAD(x) (deg2radf(x + ANGLE_SHIFT)), ANGLE_SHIFT -30
const wheelRGB = (C, Hdeg) => { const h = (Hdeg - 30) * Math.PI / 180; return Ych_to_gradingRGB(1, C, Math.cos(h), Math.sin(h)); };

export function prepare(params) {
  const p = { ...defaults, ...params };
  if (!GAMUT_LUT) GAMUT_LUT = buildGamutLUT(RGB_TO_XYZ65);
  const P = {
    chroma: p.chroma_global,
    vib: p.vibrance,
    vibAbs: Math.abs(p.vibrance),
    satA: Math.max(1 + p.saturation_global, 0),
    brilB: Math.max(1 + p.brilliance_global, 0),
    lut: GAMUT_LUT,
    Lw: Y_to_L_star(Math.pow(2, p.white_fulcrum)), // L_white = Y_to_dt_UCS_L_star(exp2f(white_fulcrum))
  };

  // ---- colorbalancergb.c commit_params() ----
  P.chromaR = [p.chroma_shadows, p.chroma_midtones, p.chroma_highlights];
  P.satR = [p.saturation_shadows, p.saturation_midtones, p.saturation_highlights];
  P.brilR = [p.brilliance_shadows, p.brilliance_midtones, p.brilliance_highlights];
  P.satG = p.saturation_global;
  P.brilG = p.brilliance_global;
  const perRange = [...P.chromaR, ...P.satR, ...P.brilR].some((v) => v !== 0);

  // measure the grading RGB of a pure white
  const norm = Ych_to_gradingRGB(1, 0, 1, 0);
  const gl = wheelRGB(p.global_C, p.global_H);
  const sh = wheelRGB(p.shadows_C, p.shadows_H);
  const hi = wheelRGB(p.highlights_C, p.highlights_H);
  const mi = wheelRGB(p.midtones_C, p.midtones_H);
  P.global = [0, 1, 2].map((c) => (gl[c] - norm[c]) + norm[c] * p.global_Y);
  P.shadows = [0, 1, 2].map((c) => 1 + (sh[c] - norm[c]) + p.shadows_Y);
  P.highlights = [0, 1, 2].map((c) => 1 + (hi[c] - norm[c]) + p.highlights_Y);
  P.midtones = [0, 1, 2].map((c) => 1 / (1 + (mi[c] - norm[c])));
  P.midtonesY = 1 / (1 + p.midtones_Y);
  P.wf = Math.pow(2, p.white_fulcrum); // d->white_fulcrum = exp2f(p->white_fulcrum)
  P.sw = 2 + p.shadows_weight * 2;
  P.hw = 2 + p.highlights_weight * 2;
  P.mw = (P.sw * P.sw) * (P.hw * P.hw) / (P.sw * P.sw + P.hw * P.hw);
  P.mgf = Math.pow(p.mask_grey_fulcrum, 0.4101205819200422);
  P.contrast = 1 + p.contrast;
  P.grey = p.grey_fulcrum;
  const ha = p.hue_angle * Math.PI / 180; // deg2radf
  P.hcos = Math.cos(ha); P.hsin = Math.sin(ha);

  // fast-path flags (see header): a wheel with chroma 0 has no hue, so H alone never activates it
  const shadowsOn = p.shadows_Y !== 0 || p.shadows_C !== 0;
  const highlightsOn = p.highlights_Y !== 0 || p.highlights_C !== 0;
  P.slope = shadowsOn || highlightsOn;
  P.offset = p.global_Y !== 0 || p.global_C !== 0;
  P.power = p.midtones_C !== 0;
  P.powerY = p.midtones_Y !== 0;
  P.contrastOn = p.contrast !== 0;
  P.rgbOps = P.offset || P.slope || P.power;
  // the Yrg pass also runs after any grading-RGB op: its Y power clamps negative luminance to 0
  // (powf(MAX(Y / white_fulcrum, 0), midtones_Y)), which an offset or a slope can produce
  P.yOps = P.powerY || P.contrastOn || P.rgbOps;
  P.masks = perRange || P.slope;
  P.hue = p.hue_angle !== 0;
  return P;
}

// colorbalancergb.c opacity_masks(): writes [alpha (shadows), gamma (mid-tones), beta (highlights)]
const OP = new Float64Array(3);
function opacityMasks(x, P) {
  const x_offset = x - P.mgf;
  const x_offset_norm = x_offset / P.mgf;
  const alpha = 1 / (1 + Math.exp(x_offset_norm * P.sw));
  const beta = 1 / (1 + Math.exp(-x_offset_norm * P.hw));
  const ac = 1 - alpha, bc = 1 - beta;
  OP[0] = alpha;
  OP[1] = Math.exp(-(x_offset * x_offset) * P.mw / 4) * (ac * ac) * (bc * bc) * 8;
  OP[2] = beta;
}
const dot3 = (o, v) => o[0] * v[0] + o[1] * v[1] + o[2] * v[2]; // scalar_product
// pow with C semantics where JS differs: pow(1, +-inf) = 1 (midtones_Y = -1 gives an infinite exponent)
const cpow = (x, y) => (x === 1 ? 1 : Math.pow(x, y));

export function apply(rgb, P) {
  const L_WHITE = P.Lw;
  // clip pipeline RGB
  const R = Math.max(rgb[0], 0), G = Math.max(rgb[1], 0), B = Math.max(rgb[2], 0);
  const M = IN_M;
  // -> CIE 2006 LMS D65
  let L = M[0][0] * R + M[0][1] * G + M[0][2] * B;
  let Mm = M[1][0] * R + M[1][1] * G + M[1][2] * B;
  let S = M[2][0] * R + M[2][1] * G + M[2][2] * B;

  // LMS_to_Yrg
  let Y = 0.68990272 * L + 0.34832189 * Mm;
  const sum = L + Mm + S;
  let l = 0, m = 0, s = 0;
  if (sum !== 0) { l = L / sum; m = Mm / sum; s = S / sum; }
  let r = 1.08771930 * l - 0.66666667 * m + 0.02061856 * s;
  let g = -0.0877193 * l + 1.66666667 * m - 0.05154639 * s;
  // Yrg_to_Ych
  let rr = r - D65_r, gg = g - D65_g;
  let c = Math.sqrt(gg * gg + rr * rr);
  let cos_h = c !== 0 ? rr / c : 1;
  let sin_h = c !== 0 ? gg / c : 0;
  Y = Math.max(Y, 0);

  // opacities for luma masks (process(): powf(Ych[0], 0.4101205819200422f), centre middle grey in 50 %)
  if (P.masks) opacityMasks(Math.pow(Y, 0.4101205819200422), P);
  // hue shift, done before the chroma steps so the gamut check runs at the output hue (process())
  if (P.hue) {
    const ch = cos_h, sh = sin_h;
    cos_h = P.hcos * ch + -P.hsin * sh;
    sin_h = P.hsin * ch + P.hcos * sh;
  }

  // linear chroma + vibrance (scene-referred Yrg chroma)
  const vib = P.vib * (1 - Math.pow(c, P.vibAbs));
  if (P.masks) c *= Math.max(1 + (P.chroma + dot3(OP, P.chromaR)) + vib, 0);
  else c *= Math.max(1 + P.chroma + vib, 0);

  // gamut_check_Yrg
  {
    r = c * cos_h + D65_r; g = c * sin_h + D65_g;
    let maxc = c;
    if (r < 0) maxc = Math.min(-D65_r / cos_h, maxc);
    if (g < 0) maxc = Math.min(-D65_g / sin_h, maxc);
    if (r + g > 1) maxc = Math.min((1 - D65_r - D65_g) / (cos_h + sin_h), maxc);
    c = maxc;
  }
  // Ych_to_Yrg, Yrg_to_LMS
  r = c * cos_h + D65_r; g = c * sin_h + D65_g;
  const b = 1 - r - g;
  l = 0.95 * r + 0.38 * g; m = 0.05 * r + 0.62 * g + 0.03 * b; s = 0.97 * b;
  const den = 0.68990272 * l + 0.34832189 * m;
  const a = den === 0 ? 0 : Y / den;
  L = l * a; Mm = m * a; S = s * a;

  // ---- 4-way colour balance in grading RGB, then Y power and contrast (process()) ----
  // Each sub-step is skipped when it is an identity (see header).
  if (P.rgbOps) {
    // LMS_to_gradingRGB
    let gR = 1.08771930 * L - 0.66666667 * Mm + 0.02061856 * S;
    let gG = -0.0877193 * L + 1.66666667 * Mm - 0.05154639 * S;
    let gB = 1.03092784 * S;
    if (P.offset) { const o = P.global; gR += o[0]; gG += o[1]; gB += o[2]; } // global: offset
    if (P.slope) { // highlights, shadows: 2 slopes with masking
      const sh = P.shadows, hi = P.highlights, a0 = OP[0], b0 = OP[2], ac = 1 - a0, bc = 1 - b0;
      gR *= bc * (ac + a0 * sh[0]) + b0 * hi[0];
      gG *= bc * (ac + a0 * sh[1]) + b0 * hi[1];
      gB *= bc * (ac + a0 * sh[2]) + b0 * hi[2];
    }
    if (P.power) { // mid-tones: per-channel power around the white fulcrum, sign kept
      const mt = P.midtones, wf = P.wf;
      gR = (gR < 0 ? -1 : 1) * cpow(Math.abs(gR) / wf, mt[0]) * wf;
      gG = (gG < 0 ? -1 : 1) * cpow(Math.abs(gG) / wf, mt[1]) * wf;
      gB = (gB < 0 ? -1 : 1) * cpow(Math.abs(gB) / wf, mt[2]) * wf;
    }
    // gradingRGB_to_LMS
    L = 0.95 * gR + 0.38 * gG; Mm = 0.05 * gR + 0.62 * gG + 0.03 * gB; S = 0.97 * gB;
  }
  if (P.yOps) {
    // LMS_to_Yrg
    let Yg = 0.68990272 * L + 0.34832189 * Mm;
    const su = L + Mm + S;
    l = 0; m = 0; s = 0;
    if (su !== 0) { l = L / su; m = Mm / su; s = S / su; }
    r = 1.08771930 * l - 0.66666667 * m + 0.02061856 * s;
    g = -0.0877193 * l + 1.66666667 * m - 0.05154639 * s;
    // Y mid-tones power (gamma), Y fulcrumed contrast
    if (P.powerY) Yg = cpow(Math.max(Yg / P.wf, 0), P.midtonesY) * P.wf;
    else Yg = Math.max(Yg, 0); // exponent 1: only the clamp remains
    if (P.contrastOn) Yg = P.grey * Math.pow(Yg / P.grey, P.contrast);
    // Yrg_to_LMS
    const bb = 1 - r - g;
    l = 0.95 * r + 0.38 * g; m = 0.05 * r + 0.62 * g + 0.03 * bb; s = 0.97 * bb;
    const dn = 0.68990272 * l + 0.34832189 * m;
    const aa = dn === 0 ? 0 : Yg / dn;
    L = l * aa; Mm = m * aa; S = s * aa;
  }
  // LMS_to_XYZ
  let X = Math.max(LMS2XYZ[0][0] * L + LMS2XYZ[0][1] * Mm + LMS2XYZ[0][2] * S, 0);
  let YY = Math.max(LMS2XYZ[1][0] * L + LMS2XYZ[1][1] * Mm + LMS2XYZ[1][2] * S, 0);
  let Z = Math.max(LMS2XYZ[2][0] * L + LMS2XYZ[2][1] * Mm + LMS2XYZ[2][2] * S, 0);

  // ---- perceptual saturation / brilliance, darktable UCS 22 ----
  // dt_D65_XYZ_to_xyY
  const xs = X + YY + Z;
  let x = xs > 0 ? X / xs : f32(D65xy[0]);
  let y = xs > 0 ? YY / xs : f32(D65xy[1]);
  // xyY_to_dt_UCS_JCH
  const uv = [0, 0];
  xy_to_UV(x, y, uv);
  const Ls = Y_to_L_star(YY);
  const M2 = uv[0] * uv[0] + uv[1] * uv[1];
  let J = Ls / L_WHITE;
  let C = 15.932993652962535 * Math.pow(Ls, 0.6523997524738018) * Math.pow(M2, 0.6007557017508491) / L_WHITE;
  const H = Math.atan2(uv[1], uv[0]);
  // dt_UCS_JCH_to_HCB
  let Bh = J * (Math.pow(C, HK) + 1);
  let Ch = C;

  const radius = Math.sqrt(Ch * Ch + Bh * Bh);
  const sin_T = radius > 0 ? Ch / radius : 0;
  const cos_T = radius > 0 ? Bh / radius : 0;
  const Pp = Math.max(FLT_MIN, Ch);
  const W = sin_T * Ch + cos_T * Bh;
  const max_a = Math.sqrt(Pp * Pp + W * W) / Pp;
  let satA = P.satA, brilB = P.brilB;
  if (P.masks) {
    satA = Math.max(1 + P.satG + dot3(OP, P.satR), 0);
    brilB = Math.max(1 + P.brilG + dot3(OP, P.brilR), 0);
  }
  const sa = softClip(satA, 0.5 * max_a, max_a);
  const P_prime = (sa - 1) * Pp;
  const W_prime = Math.sqrt(Pp * Pp * (1 - sa * sa) + W * W) * brilB;
  Ch = Math.max(cos_T * P_prime + sin_T * W_prime, 0);
  Bh = Math.max(-sin_T * P_prime + cos_T * W_prime, 0);
  // dt_UCS_HCB_to_JCH
  J = Bh / (Math.pow(Ch, HK) + 1);
  C = Ch;

  // gamut mapping against the working (Rec2020) gamut
  const maxM2 = lookupGamut(P.lut, H);
  const maxC = 15.932993652962535 * Math.pow(J * L_WHITE, 0.6523997524738018) * Math.pow(maxM2, 0.6007557017508491) / L_WHITE;
  const Bb = J * (Math.pow(maxC, HK) + 1);
  const Sb = Bb > 0 ? maxC / Bb : 0;
  let Sat = Bh > 0 ? Ch / Bh : 0;
  Sat = softClip(Sat, 0.8 * Sb, Sb);
  // dt_UCS_HSB_to_JCH
  C = Sat * Bh;
  J = Bh / (Math.pow(C, HK) + 1);

  // dt_UCS_JCH_to_xyY
  const Lj = J * L_WHITE; // CLAMPF(a, mn, mx) = a >= mn ? (a <= mx ? a : mx) : mn
  const Lst = Lj >= 0 ? (Lj <= L_STAR_UPPER ? Lj : L_STAR_UPPER) : 0;
  const Mc = Lst !== 0 ? Math.pow(C * L_WHITE / (15.932993652962535 * Math.pow(Lst, 0.6523997524738018)), 0.8322850678616855) : 0;
  const Up = Mc * Math.cos(H), Vp = Mc * Math.sin(H);
  const Us = -5.037522385190711 * Up - 2.504856328185843 * Vp;
  const Vs = 4.760029407436461 * Up + 2.874012963239247 * Vp;
  const U = -1.49217352929 * Us / (Math.abs(Us) - 1.39656225667);
  const V = -1.52488637914 * Vs / (Math.abs(Vs) - 1.4513954287);
  const xD = 0.167171472114775 * U + 0.141299802443708 * V - 0.00801531300850582;
  const yD = -0.150959086409163 * U - 0.155185060382272 * V - 0.00843312433578007;
  const dD = 0.940254742367256 * U + 1.0 * V - 0.0256325967652889;
  const div = dD >= 0 ? Math.max(FLT_MIN, dD) : Math.min(-FLT_MIN, dD);
  x = xD / div; y = yD / div;
  const Yo = L_star_to_Y(Lst);
  // dt_xyY_to_XYZ
  if (y === 0) { X = 0; YY = 0; Z = 0; } else { X = Yo * x / y; YY = Yo; Z = Yo * (1 - x - y) / y; }

  // back to pipeline RGB, clip negatives
  const o = OUT_M;
  return [
    Math.max(o[0][0] * X + o[0][1] * YY + o[0][2] * Z, 0),
    Math.max(o[1][0] * X + o[1][1] * YY + o[1][2] * Z, 0),
    Math.max(o[2][0] * X + o[2][1] * YY + o[2][2] * Z, 0),
  ];
}
// darktable's linear Rec2020 working profile matrices (RGB <-> XYZ D50), shared with js/gamutlimit.js
export const WORKING = { IN: WORK_IN, OUT: WORK_OUT };
