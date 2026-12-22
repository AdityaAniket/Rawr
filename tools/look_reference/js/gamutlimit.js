// Scene colour limit (darktable colour calibration gamut handling), run after camera colour
// and again after grading so no grading tool hands impossible colours to the tonemap.
//
// Port of darktable src/iop/channelmixerrgb.c (master 2dfd6bb7, tests/dtsrc_cc): the per-pixel loop of
// _loop_switch() with adaptation "none (bypass)" (DT_ADAPTATION_RGB) and an identity channel mix, i.e. only the
// module's gamut handling: params "gamut compression" ($DEFAULT 1, commit_params: d->gamut = 1 / p->gamut) and
// "clip negative RGB from gamut" ($DEFAULT TRUE).
//   max(in, clip ? 0 : -FLT_MAX) -> XYZ (D50) -> clip -> _gamut_mapping() -> RGB -> clip -> _luma_chroma
//   (neutral: only rescales pixels with |RGB| < 2^-16 up to that norm) -> clip -> XYZ -> clip -> RGB -> clip
// max/min follow C fmaxf/fminf (a NaN operand is dropped), as darktable does.
// _gamut_mapping(): in CIE 1976 u'v', move the chromaticity toward the D50 white by Y * |delta|^2 (to the power
// 1 / gamut compression), never past the white; clip x, y >= 0; sanitise x + y < 1 (src/common/
// colorspaces_inline_conversions.h for xyY / uvY). Working profile = darktable linear Rec2020 (js/colorbalance.js
// WORKING); its white (1, 1, 1) maps to D50, so "toward D50" = toward the working-space white.
// Note: like darktable, the pull depends on absolute brightness Y, so it runs after EV.

import { WORKING } from './colorbalance.js';
export const defaults = { on: true, gamut: 1, clip: true };
export const controls = [
  { key: 'on', label: 'On', type: 'toggle', help: 'Pull impossible colours back in at constant brightness (darktable colour calibration gamut handling)' },
  { key: 'gamut', label: 'Gamut compression', min: 0, max: 12, softMax: 4, step: 0.01, help: 'darktable: how strongly very saturated colours are pulled toward white; 0 = off, 1 = default' },
  { key: 'clip', label: 'Clip negative RGB', type: 'toggle', help: 'darktable: clip colours outside the working space (negative RGB / XYZ)' },
];
export const isNeutral = p => !p || p.on === false;

const NORM_MIN = 1.52587890625e-05, INVERSE_SQRT_3 = 0.5773502691896258, FLT_MAX = 3.4028234663852886e38;
const D50xy = [0.34567, 0.35850], D50uv = [0.20915914598542354, 0.488075320769787];   // colorspaces.h D50xyY
const fmax = (a, b) => Number.isNaN(a) ? b : Number.isNaN(b) ? a : Math.max(a, b);   // C fmaxf / fminf
const fmin = (a, b) => Number.isNaN(a) ? b : Number.isNaN(b) ? a : Math.min(a, b);
const mv = (m, c) => [m[0][0] * c[0] + m[0][1] * c[1] + m[0][2] * c[2], m[1][0] * c[0] + m[1][1] * c[1] + m[1][2] * c[2], m[2][0] * c[0] + m[2][1] * c[1] + m[2][2] * c[2]];
const vmax = (c, lo) => [fmax(c[0], lo), fmax(c[1], lo), fmax(c[2], lo)];   // dt_vector_max_nan
const clipneg = c => vmax(c, 0);                                               // dt_vector_clipneg_nan (NaN -> 0)
const enorm = c => fmax(Math.sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]), NORM_MIN);   // math.h euclidean_norm
// channelmixerrgb.c _luma_chroma() at neutral saturation / lightness, version 3
function lumaChroma(c) {
  let norm = enorm(c); const avg = fmax((c[0] + c[1] + c[2]) / 3, NORM_MIN);
  if (!(norm > 0 && avg > 0)) return c;
  norm *= INVERSE_SQRT_3;
  const r = c.map(v => v / norm).map(v => fmax(v, v < 0 ? v : 0));
  norm /= enorm(r) * INVERSE_SQRT_3;
  return r.map(v => v * norm);
}

function gamutMapping(XYZ, compression, clip) {
  const sum = XYZ[0] + XYZ[1] + XYZ[2], Y = XYZ[1];
  let x = sum > 0 ? XYZ[0] / sum : D50xy[0], y = sum > 0 ? XYZ[1] / sum : D50xy[1];
  let den = -2 * x + 12 * y + 3; const uv = [4 * x / den, 9 * y / den];
  const d = [D50uv[0] - uv[0], D50uv[1] - uv[1]], Delta = Y * (d[0] * d[0] + d[1] * d[1]);
  const corr = compression === 0 ? 0 : compression === 1 ? Delta : Math.pow(Delta, compression);
  for (let c = 0; c < 2; c++) { const t = corr * d[c] + uv[c]; uv[c] = uv[c] > D50uv[c] ? fmax(t, D50uv[c]) : fmin(t, D50uv[c]); }
  den = 6 * uv[0] - 16 * uv[1] + 12; x = 9 * uv[0] / den; y = 4 * uv[1] / den;
  if (clip) { x = fmax(x, 0); y = fmax(y, 0); }
  y = fmax(y, NORM_MIN);
  const s = x + y; if (s >= 1) { x /= s; y /= s; }
  return y === 0 ? [0, 0, 0] : [Y * x / y, Y, Y * (1 - x - y) / y];
}
export function prepare(p) { p = { ...defaults, ...p }; return { c: p.gamut === 0 ? 0 : 1 / p.gamut, clip: !!p.clip }; }
export function apply(rgb, P) {
  const IN = WORKING.IN, OUT = WORKING.OUT;
  let t = vmax(rgb, P.clip ? 0 : -FLT_MAX);
  t = mv(IN, t); if (P.clip) t = clipneg(t);
  t = mv(OUT, gamutMapping(t, P.c, P.clip)); if (P.clip) t = clipneg(t);
  t = lumaChroma(t); if (P.clip) t = clipneg(t);
  t = mv(IN, t); if (P.clip) t = clipneg(t);
  t = mv(OUT, t); if (P.clip) t = clipneg(t);
  return t;
}
