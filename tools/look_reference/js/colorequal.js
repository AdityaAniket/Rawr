// darktable "color equalizer": port of darktable src/iop/colorequal.c (darktable master 2dfd6bb7, params v4),
// per-pixel path of process() (CPU) + commit_params(): _periodic_RBF_interpolate with pseudo_solve
// (src/iop/choleski.h), dt_UCS_22_build_gamut_LUT / lookup_gamut / gamut_map_HSB
// (src/common/darktable_ucs_22_helpers.h) and the darktable UCS 22 conversions
// (src/common/colorspaces_inline_conversions.h).
// Input/output: scene-linear Rec2020 D65 (darktable's default working profile, built like
// src/common/colorspaces.c), one pixel. Runs after colour balance, before the tonemap.
//
// Colour space: darktable UCS 22 (Aurelien Pierre 2022) in its HSB form: hue = atan2(V*', U*') in radians,
// saturation S = C / B, brightness B = J * (C^1.33654 + 1) (Helmholtz-Kohlrausch), J = L* / L*_white,
// L*_white = Y_to_dt_UCS_L_star(2^white_level).
//
// Nodes: 8 per curve, evenly spaced every 45 deg starting at "red", in UCS hue: node k sits at
//   20 deg + k * 45 deg + node placement (hue_shift), i.e. red 20, orange 65, yellow 110, green 155,
//   cyan 200 (= -160), blue 245 (= -115), lavender 290 (= -70), magenta 335 (= -25) deg of UCS hue
//   (darktable offsets by 20 deg because sRGB red sits at ~20 deg of dt UCS hue: _conventional_hue_deg_to_ucs_rad).
// Interpolation around the hue circle: periodic radial-basis-function interpolation, NOT a spline
//   (_periodic_RBF_interpolate, theory: eng.aurelienpierre.com/2022/06/interpolating-hue-angles):
//   kernel phi(d) = exp( sum_{l=0}^{m-1} exp(-l^2 / c) * cos(l * d) ), m = ceil(3 sqrt(c)),
//   weights lambda solved from A lambda = node values (A_ij = phi(h_i - h_j)) by least squares (normal
//   equations + Cholesky in double; if Cholesky fails darktable silently uses the raw node values as
//   weights, kept here), curve(h) = sum_k lambda_k phi(h - h_k), sampled into a 512-entry LUT over
//   [-pi, pi[ and read back with linear interpolation (lookup_gamut).
//   c = pi for saturation and brightness; c = pi / smoothing_hue ("hue curve") for the hue curve.
//   Saturation and brightness LUTs are clipped at 0; the hue LUT is not.
//   Consequence (in the reference, kept): RBF interpolation does not reproduce a constant, so with all
//   nodes at 1 (default) the saturation/brightness curves ripple between nodes, down to 0.99854 at the
//   mid-points (period 45 deg). Enabled at defaults darktable therefore lowers saturation of colours
//   between nodes by up to 0.29 % and brightness by up to 1.2 % * S (B *= 1 + 8 S (curve - 1)).
// Per pixel (process() steps 1, 3, 5 with the guided filter off):
//   hue += hue_curve(h)                                 (hue sliders are degrees, stored as radians)
//   S   = max(0, S * (1 + 2 (sat_curve(h) - 1)))        (SAT_EFFECT = 2)
//   B   = max(0, B * (1 + 8 * S_in * (bright_curve(h) - 1)))  (BRIGHT_EFFECT = 8, weighted by INPUT saturation)
//   then gamut_map_HSB: S soft-clipped (exponential, from 80 % of the boundary) to the working (Rec2020) gamut
//   boundary at constant brightness and hue; corrections are skipped for chroma <= 2^-16 (neutral).
// The "saturation threshold" and "contrast" parameters (a logistic weight of the RGB saturation
// (max-min)/max, blurred) and the white-level/max-brightness dependent "bright_shift" are used ONLY inside the
// guided filter: with use_filter off they have no effect at all (they are exported in `filterControls`
// for completeness, not in `controls`).
//
// NOT PORTED - "use guided filter" (params use_filter, $DEFAULT: TRUE, i.e. ON by default in darktable; also
// skipped by darktable itself in fast/preview-thumbnail pipes, `run_fast`). It is spatial:
//   step 2 (_prefilter_chromaticity): the pixel's UCS chromaticity (U*', V*') is replaced by a 2-channel
//     guided-filter smoothing of itself (gaussian sigma = 0.5 * chroma_size px ("hue analysis radius",
//     default 1.5 px) at full-res scale, eps 1e-5, computed downsampled by up to 4x for large radii), mixed
//     with the original by the logistic saturation weight w(S_rgb - sat_shift). That smoothed (U, V) is what
//     the whole rest of process() uses: the curve lookups (local mean hue instead of the pixel's own hue) AND
//     the HSB that is converted back to RGB, so with the filter on darktable also lightly blurs the chroma
//     of saturated areas, even with all curves flat.
//   step 4 (_guide_with_chromaticity): the saturation-correction and brightness-correction maps are each
//     fitted as a local affine function of (U, V) (guided filter, sigma = 0.5 * param_size px "effect
//     radius", default 1 px, eps 1e-6; the brightness map is pre-blurred at 0.1 sigma) and then
//       sat_corr    = 1 + (filtered - 1) * w(S_rgb - sat_shift)
//       bright_corr = filtered * (1 - clip(saturation-gradient)) * w(S_rgb - bright_shift)
//     where S_rgb is the gaussian-blurred (max-min)/max of the INPUT RGB, w(x) = 1 / (1 + exp(-(30 + 20
//     contrast) x)) (a 4096-entry table), sat_shift = -0.015 + 0.3 (5 threshold)^2 (default threshold 0.1
//     -> 0.06), bright_shift = sat_shift + 0.01 max(1, max bright node) * min(5, sqrt(param_size)) (default
//     0.07), and the saturation gradient is a squared Scharr gradient of S_rgb (halo suppression).
//     The hue correction itself is NOT filtered (only S and B corrections are).
//   What this port therefore differs by, per pixel, vs darktable with the filter on:
//     - low-saturation pixels: darktable fades the S/B corrections out below ~6-7 % RGB saturation
//       (w = 0.5 at S_rgb = shift, 0.18 / 0.82 at -/+0.05, 0.05 / 0.95 at -/+0.1 around it); this port applies
//       the full curve (brightness is still scaled by the UCS saturation). Near-neutral pixels (greys, pale
//       sky, skin highlights) get more S/B change here; the hue shift is at full strength in both.
//     - edges between differently saturated areas: darktable suppresses brightness changes there; not here.
//     - noisy chroma: darktable looks up the curves with ~1.5 px averaged chromaticity; here the pixel's own
//       hue, so chroma noise near a band edge can flicker between bands (more visible with steep curves).
//     - the mild chroma smoothing of step 2 (see above) is absent here.
//     - uniform, well-saturated areas (S_rgb >~ 0.2, smooth): same result up to the guided filter's own
//       smoothing.
//
// Precision: darktable runs in float32. The curve LUTs (prepare) are built in emulated float32 like the C
// (Math.fround after every operation; matches darktable's LUTs to <= 2e-6, libm cosf/expf ulp differences);
// the gamut LUT (stored M^2) and the per-pixel path run in double.
// Verified against tests/colorequal_ref.c by tests/colorequal_check.mjs (2026-12-18, 54 parameter sets x 3789
// pixels): vs the same C with double pixel maths <= 2e-6 for outputs <= 1, <= 8e-6 up to 256; vs float32 C
// <= 4e-5 (outputs <= 1), which is darktable's own float32 rounding (float C vs double C differ by the same).
// Strong brightness boosts push dt UCS L* toward its upper limit, where Y = (1.124 L / (2.0989 - L))^1.583
// is ill-conditioned: there (outputs > 256) float and double darktable already differ by up to ~5 %.
// Speed: ~190 ns/px (node 24, M-series Mac, loaded machine).
import { mul, profile } from './dtcolor.js';

const f = Math.fround;
const NODES = 8;
const LUT_ELEM = 512; // src/common/math.h
const M_PI_F = f(Math.PI);
const DT_2PI_F = f(2 * Math.PI);
const FLT_MIN = 1.1754943508222875e-38;
const NORM_MIN = 1.52587890625e-5; // math.h: 2^-16
const SAT_EFFECT = 2.0;
const BRIGHT_EFFECT = 8.0;
const SLIDER_BRIGHTNESS = 0.65; // GUI: brightness used to paint the slider tracks
const ANGLE_SHIFT = 20;

export const NODE_NAMES = ['red', 'orange', 'yellow', 'green', 'cyan', 'blue', 'lavender', 'magenta'];

// dt_iop_colorequal_params_t $DEFAULTs (v4). Sat/bright nodes are gains stored 0..2 (1 = no change;
// darktable displays them as % with offset -100, so 0..2 shows as -100 %..+100 %); hue nodes are degrees.
export const defaults = {
  threshold: 0.1, smoothing_hue: 1.0, contrast: 0.0,
  white_level: 1.0, chroma_size: 1.5, param_size: 1.0, use_filter: true,
  ...Object.fromEntries(NODE_NAMES.map((n) => [`sat_${n}`, 1.0])),
  ...Object.fromEntries(NODE_NAMES.map((n) => [`hue_${n}`, 0.0])),
  ...Object.fromEntries(NODE_NAMES.map((n) => [`bright_${n}`, 1.0])),
  hue_shift: 0.0,
};

// Hard ranges = params $MIN/$MAX. darktable's gui_init sets a soft range only on white_level (-2..+2 EV);
// the 24 node sliders have none. `display` = how darktable shows the value (shown = value * scale + offset).
const PCT = { scale: 100, offset: -100, unit: '%' };
export const controls = [
  ...NODE_NAMES.map((n) => ({ key: `hue_${n}`, label: n, group: 'Hue', min: -180, max: 180, step: 0.5, display: { unit: '°' } })),
  ...NODE_NAMES.map((n) => ({ key: `sat_${n}`, label: n, group: 'Saturation', min: 0, max: 2, step: 0.005, display: PCT })),
  ...NODE_NAMES.map((n) => ({ key: `bright_${n}`, label: n, group: 'Brightness', min: 0, max: 2, step: 0.005, display: PCT })),
  { key: 'hue_shift', label: 'node placement', min: -23, max: 23, step: 1, advanced: true, display: { unit: '°' },
    help: 'shift nodes to lower or higher hue' },
  { key: 'smoothing_hue', label: 'hue curve', min: 0.05, max: 2, step: 0.01, advanced: true,
    help: 'change for sharper or softer hue curve (hue curve only)' },
  { key: 'white_level', label: 'white level', min: -2, max: 16, softMin: -2, softMax: 2, step: 0.05, advanced: true,
    display: { unit: ' EV' }, help: 'sets the dt UCS white (L*_white); restricts brightness corrections' },
];
// Parameters that only act inside the (unported) guided filter: no effect in this port.
export const filterControls = [
  { key: 'use_filter', label: 'use guided filter', type: 'toggle' },
  { key: 'chroma_size', label: 'hue analysis radius', min: 1, max: 10, step: 0.1, display: { unit: ' px' } },
  { key: 'threshold', label: 'saturation threshold', min: 0, max: 0.3, step: 0.001, display: { unit: '%' } },
  { key: 'contrast', label: 'contrast', min: -1, max: 1, step: 0.001 },
  { key: 'param_size', label: 'effect radius', min: 1, max: 128, step: 0.1, display: { unit: ' px' } },
];

// True when all 24 nodes are at their defaults. darktable's color equalizer is OFF by default; skipping it here
// equals that default pipeline. (Enabled-at-defaults darktable is NOT an exact identity: RBF ripple, see header,
// plus the gamut soft clip of saturation above 80 % of the Rec2020 boundary.)
export function isNeutral(params = {}) {
  const p = { ...defaults, ...params };
  return NODE_NAMES.every((n) => p[`hue_${n}`] === 0 && p[`sat_${n}`] === 1 && p[`bright_${n}`] === 1);
}

// ---------- working profile (dtcolor.js = darktable float matrices) ----------
const CAT_D50_D65 = [ // src/common/chromatic_adaptation.h XYZ_D50_to_D65_CAT16
  [9.89466254e-01, -4.00304626e-02, 4.40530317e-02],
  [-5.40518733e-03, 1.00666069e+00, -1.75551955e-03],
  [-4.03920992e-04, 1.50768030e-02, 1.30210211e+00]].map((r) => r.map(f));
const CAT_D65_D50 = [ // XYZ_D65_to_D50_CAT16
  [1.01085433e+00, 4.07086103e-02, -3.41445825e-02],
  [5.42814201e-03, 9.93581926e-01, 1.15592039e-03],
  [2.50722468e-04, -1.14918759e-02, 7.67964947e-01]].map((r) => r.map(f));
const WORK = profile('rec2020');
const IN_M = mul(CAT_D50_D65, WORK.matrix_in);   // process(): input_matrix (RGB -> XYZ D65)
const OUT_M = mul(WORK.matrix_out, CAT_D65_D50); // output_matrix (XYZ D65 -> RGB)

// ---------- darktable UCS 22 ----------
const L_STAR_RANGE = Math.fround(2.098883786377);   // darktable defines both as float
const L_STAR_UPPER = Math.fround(2.09885);
const HK = 1.33654221029386;
const Y_to_L_star = (Y) => { const Yh = Math.pow(Y, 0.631651345306265); return L_STAR_RANGE * Yh / (Yh + 1.12426773749357); };
const L_star_to_Y = (L) => Math.pow(1.12426773749357 * L / (L_STAR_RANGE - L), 1.5831518565279648);
const D65x = f(0.31271), D65y = f(0.32902);

function xy_to_UV(x, y, out) { // xyY_to_dt_UCS_UV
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

// dt_UCS_JCH_to_xyY + dt_xyY_to_XYZ + output matrix, writes RGB.
// pL = L^0.6523997524738018 when the caller already has it (else -1).
function JCH_to_RGB(J, C, H, w, M, pL = -1) {
  const L = J * w > L_STAR_UPPER ? L_STAR_UPPER : J * w < 0 ? 0 : J * w; // CLAMPF
  if (L !== J * w || pL < 0) pL = Math.pow(L, 0.6523997524738018);
  const Mc = L !== 0 ? Math.pow(C * w / (15.932993652962535 * pL), 0.8322850678616855) : 0;
  const Up = Mc * Math.cos(H), Vp = Mc * Math.sin(H);
  const Us = -5.037522385190711 * Up - 2.504856328185843 * Vp;
  const Vs = 4.760029407436461 * Up + 2.874012963239247 * Vp;
  const U = -1.49217352929 * Us / (Math.abs(Us) - 1.39656225667);
  const V = -1.52488637914 * Vs / (Math.abs(Vs) - 1.4513954287);
  const xD = 0.167171472114775 * U + 0.141299802443708 * V - 0.00801531300850582;
  const yD = -0.150959086409163 * U - 0.155185060382272 * V - 0.00843312433578007;
  const dD = 0.940254742367256 * U + 1.0 * V - 0.0256325967652889;
  const div = dD >= 0 ? Math.max(FLT_MIN, dD) : Math.min(-FLT_MIN, dD);
  const x = xD / div, y = yD / div, Y = L_star_to_Y(L);
  let X = 0, Yo = 0, Z = 0;
  if (y !== 0) { X = Y * x / y; Yo = Y; Z = Y * (1 - x - y) / y; }
  return [M[0][0] * X + M[0][1] * Yo + M[0][2] * Z, M[1][0] * X + M[1][1] * Yo + M[1][2] * Z, M[2][0] * X + M[2][1] * Yo + M[2][2] * Z];
}

// ---------- gamut LUT (darktable_ucs_22_helpers.h) ----------
const Delta_H = (a, b) => { let d = a - b; d += d < -M_PI_F ? DT_2PI_F : 0; d -= d > M_PI_F ? DT_2PI_F : 0; return d; };
function buildGamutLUT(M /* RGB -> XYZ D65 */) {
  const lut = new Float64Array(LUT_ELEM), cnt = new Float64Array(LUT_ELEM);
  const xyOf = (c) => { const X = Math.max(M[0][c], 0), Y = Math.max(M[1][c], 0), Z = Math.max(M[2][c], 0); const s = X + Y + Z; return [X / s, Y / s]; };
  const [rx, ry] = xyOf(0), [gx, gy] = xyOf(1), [bx, by] = xyOf(2);
  const wx = D65x, wy = D65y;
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
// lookup_gamut: linear interpolation in a 512-entry LUT over [-pi, pi[, wrapping (also used for the curves)
function lookup(lut, hue) {
  const xt = LUT_ELEM * (hue + M_PI_F) / DT_2PI_F;
  const xp = Math.floor(xt);
  const xi = xp & (LUT_ELEM - 1), xii = Math.ceil(xt) & (LUT_ELEM - 1);
  const y0 = lut[xi];
  if (xi === xii) return y0;
  const a = xt - xp;
  return a === 0 ? y0 : (lut[xii] - y0) * a + y0; // mixf
}
const softClip = (x, s, h) => { const n = h - s; return x > s ? s + (1 - Math.exp(-(x - s) / n)) * n : x; };
// gamut_map_HSB: returns the new saturation
function gamutMapS(H, S, B, gamutLUT, w) {
  const C = S * B;
  const J = B / (Math.pow(C, HK) + 1);
  const maxM2 = lookup(gamutLUT, H);
  const maxC = 15.932993652962535 * Math.pow(J * w, 0.6523997524738018) * Math.pow(maxM2, 0.6007557017508491) / w;
  const Bb = J * (Math.pow(maxC, HK) + 1);
  const Sb = Bb > 0 ? maxC / Bb : 0;
  return softClip(S, 0.8 * Sb, Sb);
}

let GAMUT_LUT = null; // working (Rec2020) gamut, depends only on the profile
let GAMUT_SRGB = null; // display (sRGB) gamut for the slider colours

// ---------- commit_params: periodic RBF interpolation, emulated float32 ----------
const deg2radf = (d) => f(f(d * M_PI_F) / 180);
const hueNode = (k, hs) => deg2radf(f(f(f(f(k * 360) / NODES) + f(hs)) + ANGLE_SHIFT)); // _get_hue_node
const cosineCoeff = (l, c) => f(Math.exp(f(f(-l * l) / c)));

// src/iop/choleski.h pseudo_solve (normal equations, Cholesky-Banachiewicz in double). y modified in place
// only if the decomposition succeeds (as darktable).
function pseudoSolve(A /* n*n float */, y, n) {
  const As = new Float64Array(n * n), ys = new Float64Array(n), L = new Float64Array(n * n), x = new Float64Array(n);
  for (let i = 0; i < n; i++)
    for (let j = 0; j <= i; j++) { let s = 0; for (let k = 0; k < n; k++) s += A[k * n + i] * A[k * n + j]; As[i * n + j] = s; }
  for (let i = 0; i < n; i++) { let s = 0; for (let k = 0; k < n; k++) s += A[k * n + i] * y[k]; ys[i] = s; }
  if (!(As[0] > 0)) return false;
  let valid = true;
  for (let i = 0; i < n; i++)
    for (let j = 0; j <= i; j++) {
      let s = 0;
      for (let k = 0; k < j; k++) s += L[i * n + k] * L[j * n + k];
      if (i === j) { const t = As[i * n + i] - s; if (t < 0) { valid = false; L[i * n + j] = NaN; } else L[i * n + j] = Math.sqrt(t); }
      else { const t = L[j * n + j]; if (t === 0) { valid = false; L[i * n + j] = NaN; } else L[i * n + j] = (As[i * n + j] - s) / t; }
    }
  if (!valid) return false;
  for (let i = 0; i < n; i++) {
    let s = ys[i]; for (let j = 0; j < i; j++) s -= L[i * n + j] * x[j];
    const t = L[i * n + i]; if (t === 0) return false; x[i] = s / t;
  }
  for (let i = n - 1; i >= 0; i--) {
    let s = x[i]; for (let j = n - 1; j > i; j--) s -= L[j * n + i] * ys[j];
    const t = L[i * n + i]; if (t === 0) return false; ys[i] = s / t;
  }
  for (let i = 0; i < n; i++) y[i] = f(ys[i]);
  return true;
}

// _periodic_RBF_interpolate -> Float32Array(512) over [-pi, pi[
function rbfLUT(values, smoothing, hueShift, clip) {
  const c = f(smoothing);
  const m = Math.ceil(f(3 * f(Math.sqrt(c))));
  const coef = []; for (let l = 0; l < m; l++) coef.push(cosineCoeff(l, c));
  const nodes = []; for (let k = 0; k < NODES; k++) nodes.push(hueNode(k, hueShift));
  const kern = (d) => { let s = 0; for (let l = 0; l < m; l++) s = f(s + f(coef[l] * f(Math.cos(f(l * d))))); return s; };
  const A = new Float32Array(NODES * NODES);
  for (let i = 0; i < NODES; i++)
    for (let j = 0; j < NODES; j++) A[i * NODES + j] = f(Math.exp(kern(Math.abs(f(nodes[i] - nodes[j])))));
  const y = values.map(f);
  pseudoSolve(A, y, NODES);
  const lut = new Float32Array(LUT_ELEM);
  for (let i = 0; i < LUT_ELEM; i++) {
    const hue = f(deg2radf(f(f(i * 360) / LUT_ELEM)) - M_PI_F);
    let v = 0;
    for (let k = 0; k < NODES; k++) v = f(v + f(y[k] * f(Math.exp(kern(Math.abs(f(hue - nodes[k])))))));
    lut[i] = clip ? Math.max(0, v) : v;
  }
  return lut;
}

export function prepare(params = {}) {
  const p = { ...defaults, ...params };
  if (!GAMUT_LUT) GAMUT_LUT = buildGamutLUT(IN_M);
  const hs = f(p.hue_shift);
  const pick = (pre) => NODE_NAMES.map((n) => f(p[`${pre}_${n}`]));
  return {
    lutSat: rbfLUT(pick('sat'), M_PI_F, hs, true),
    lutHue: rbfLUT(pick('hue').map(deg2radf), f(f(1 / f(p.smoothing_hue)) * M_PI_F), hs, false),
    lutBright: rbfLUT(pick('bright'), M_PI_F, hs, true),
    white: Y_to_L_star(f(Math.pow(2, f(p.white_level)))), // _prepare_process: Y_to_dt_UCS_L_star(exp2f(white_level))
    gamut: GAMUT_LUT,
  };
}

const uv = [0, 0];
export function apply(rgb, P) {
  const r = rgb[0], g = rgb[1], b = rgb[2], M = IN_M, w = P.white;
  // step 1: RGB -> XYZ D65 -> xyY -> dt UCS U*'V*', L*
  const X = Math.max(M[0][0] * r + M[0][1] * g + M[0][2] * b, 0);
  const Y = Math.max(M[1][0] * r + M[1][1] * g + M[1][2] * b, 0);
  const Z = Math.max(M[2][0] * r + M[2][1] * g + M[2][2] * b, 0);
  const sum = X + Y + Z;
  xy_to_UV(sum > 0 ? X / sum : D65x, sum > 0 ? Y / sum : D65y, uv);
  const Ls = Y_to_L_star(Y);
  // step 3: LUV -> JCH -> HSB, curve lookups
  const J0 = Ls / w;
  const C0 = 15.932993652962535 * Math.pow(Ls, 0.6523997524738018) * Math.pow(uv[0] * uv[0] + uv[1] * uv[1], 0.6007557017508491) / w;
  let H = Math.atan2(uv[1], uv[0]);
  let B = J0 * (Math.pow(C0, HK) + 1);
  let S = B > 0 ? C0 / B : 0;
  if (C0 > NORM_MIN) {
    const ch = lookup(P.lutHue, H), cs = lookup(P.lutSat, H);
    const bc = S * (lookup(P.lutBright, H) - 1);
    // step 5
    H += ch;
    S = Math.max(0, S * (1 + SAT_EFFECT * (cs - 1)));
    B = Math.max(0, B * (1 + BRIGHT_EFFECT * bc));
  } else {
    S = Math.max(0, S); B = Math.max(0, B);
  }
  // gamut_map_HSB, inlined so the JCH of an unclipped pixel and (J w)^0.652 are reused for the way back
  // (bit-identical to gamutMapS() followed by dt_UCS_HSB_to_XYZ)
  let C = S * B;
  let J = B / (Math.pow(C, HK) + 1);
  const pJw = Math.pow(J * w, 0.6523997524738018);
  const maxC = 15.932993652962535 * pJw * Math.pow(lookup(P.gamut, H), 0.6007557017508491) / w;
  const Bb = J * (Math.pow(maxC, HK) + 1);
  const Sb = Bb > 0 ? maxC / Bb : 0;
  const soft = 0.8 * Sb;
  if (S > soft) { // soft_clip
    const nrm = Sb - soft;
    S = soft + (1 - Math.exp(-(S - soft) / nrm)) * nrm;
    C = S * B;
    J = B / (Math.pow(C, HK) + 1);
    return JCH_to_RGB(J, C, H, w, OUT_M);
  }
  return JCH_to_RGB(J, C, H, w, OUT_M, pJw);
}

// UCS hue (degrees, 0..360) and HSB saturation of a working-RGB pixel, as the curves see it (e.g. for a picker
// that tells which node a clicked colour falls on: node k sits at 20 + 45 k + hue_shift).
export function hueOf(rgb, P = null) {
  const r = rgb[0], g = rgb[1], b = rgb[2], M = IN_M, w = P ? P.white : Y_to_L_star(2);
  const X = Math.max(M[0][0] * r + M[0][1] * g + M[0][2] * b, 0);
  const Y = Math.max(M[1][0] * r + M[1][1] * g + M[1][2] * b, 0);
  const Z = Math.max(M[2][0] * r + M[2][1] * g + M[2][2] * b, 0);
  const sum = X + Y + Z;
  xy_to_UV(sum > 0 ? X / sum : D65x, sum > 0 ? Y / sum : D65y, uv);
  const Ls = Y_to_L_star(Y);
  const C = 15.932993652962535 * Math.pow(Ls, 0.6523997524738018) * Math.pow(uv[0] * uv[0] + uv[1] * uv[1], 0.6007557017508491) / w;
  const B = Ls / w * (Math.pow(C, HK) + 1);
  return { hueDeg: (Math.atan2(uv[1], uv[0]) * 180 / Math.PI + 360) % 360, saturation: B > 0 ? C / B : 0 };
}

// ---------- GUI helpers: slider track colours (colorequal.c _init_sliders / _build_dt_UCS_HSB_gradients) ----------
// Display assumed sRGB (darktable uses the display profile, white-adapted to D65 with CAT16).
const SRGB = profile('srgb');
const SRGB_IN = mul(CAT_D50_D65, SRGB.matrix_in);
const SRGB_OUT = mul(SRGB.matrix_out, CAT_D65_D50);
const oetf = (v) => (v <= 0.0031308 ? 12.92 * v : 1.055 * Math.pow(v, 1 / 2.4) - 0.055);
let MAX_SAT = 0;
function displayColour(H, S, B) {
  if (!GAMUT_SRGB) {
    GAMUT_SRGB = buildGamutLUT(SRGB_IN);
    // get_minimum_saturation(gamut_LUT, 0.2, 1)
    let mmin = Infinity; for (let k = 0; k < LUT_ELEM; k++) mmin = Math.min(mmin, GAMUT_SRGB[k]);
    const maxC = 15.932993652962535 * Math.pow(0.2, 0.6523997524738018) * Math.pow(mmin, 0.6007557017508491);
    const Bb = 0.2 * (Math.pow(maxC, HK) + 1);
    MAX_SAT = maxC / Bb;
  }
  const s = gamutMapS(H, S, B, GAMUT_SRGB, 1);
  const C = s * B;
  const lin = JCH_to_RGB(B / (Math.pow(C, HK) + 1), C, H, 1, SRGB_OUT);
  const rgb = lin.map((v) => Math.min(1, Math.max(0, oetf(Math.min(1, Math.max(0, v))))));
  return { rgb, hex: '#' + rgb.map((v) => Math.round(v * 255).toString(16).padStart(2, '0')).join('') };
}
// One display sRGB colour per node (hue at the node, darktable's slider saturation, brightness 0.65).
export function nodeHues(params = {}) {
  const p = { ...defaults, ...params };
  displayColour(0, 0, 0.5); // init MAX_SAT
  return NODE_NAMES.map((n, k) => {
    const h = hueNode(k, p.hue_shift);
    return { key: n, label: n, hueDeg: h * 180 / Math.PI, ...displayColour(h, MAX_SAT, SLIDER_BRIGHTNESS) };
  });
}
// Slider track gradient stops as darktable paints them: group 'Hue' = full hue circle centred on the node,
// 'Saturation' = 0..max saturation, 'Brightness' = 0..1 brightness. Returns n display sRGB hex strings.
export function trackStops(params, group, k, n = 8) {
  const p = { ...defaults, ...params };
  displayColour(0, 0, 0.5);
  const h = hueNode(k, p.hue_shift), out = [];
  for (let i = 0; i < n; i++) {
    const t = i / (n - 1);
    if (group === 'Hue') out.push(displayColour(h - M_PI_F + t * DT_2PI_F, MAX_SAT, SLIDER_BRIGHTNESS).hex);
    else if (group === 'Saturation') out.push(displayColour(h, t * MAX_SAT, SLIDER_BRIGHTNESS).hex);
    else out.push(displayColour(h, MAX_SAT, t * (1 - 0.001) + 0.001).hex);
  }
  return out;
}
