// Grading curves L / R / G / B on scene light, before the tonemap, x and y in stops from mid-grey (all grading
// runs before the tonemap).
//
// References:
// - Interpolation: darktable src/common/curve_tools.c (master 2dfd6bb7) monotone_hermite_set() for the tangents
//   (Fritsch & Carlson 1980 limiter, tau > 9) and catmull_rom_val() for evaluation (darktable's spline_val table
//   evaluates MONOTONE_HERMITE with catmull_rom_val: the same cubic Hermite basis). Ported line by line below.
// - Modes: darktable src/iop/rgbcurve.c process(): "RGB, linked channels" with preserve colors = luminance
//   (the module default) = our L curve: ratio = curve(Y) / Y applied to R, G, B; "RGB, independent channels" =
//   our R / G / B curves, each on its own channel. L runs first, then R / G / B.
// - Beyond the outer points darktable extrapolates with a fitted power law (dt_iop_estimate_exp /
//   dt_iop_eval_exp), which is a straight line in log-log. In stops that is a straight line: we continue with
//   the end tangent (darktable's own end tangent m[n-1] = last segment slope).
//
// Ours (flagged): the stops axis itself (darktable's rgbcurve works on linear 0..1; we chose stops, as log
// grading spaces like ACEScct do), the axis span, the end-tangent continuation instead of a fit through the
// last points, and leaving values <= 0 unchanged (no log).

export const SPAN = [-10, 8];            // stops from 0.18 shown on the graph (matches the tonemap graph's x axis)
export const MIN_DX = 0.1;               // stops; darktable DT_IOP_RGBCURVE_MIN_X_DISTANCE = 0.0025 of its 0..1 span
export const CHANNELS = ['L', 'R', 'G', 'B'];
const identity = () => [[-8, -8], [6, 6]];
export const defaults = () => ({ L: identity(), R: identity(), G: identity(), B: identity() });

const EPSILON = 2 * 1.1754943508222875e-38;   // curve_tools.c: 2 * FLT_MIN
// darktable monotone_hermite_set(), verbatim (m has n + 1 entries, the loop touches m[n]).
export function tangents(x, y) {
  const n = x.length; if (n < 2) return null;
  for (let i = 0; i < n - 1; i++) if (x[i + 1] <= x[i]) return null;
  const delta = new Float64Array(n), m = new Float64Array(n + 1);
  for (let i = 0; i < n - 1; i++) delta[i] = (y[i + 1] - y[i]) / (x[i + 1] - x[i]);
  delta[n - 1] = delta[n - 2];
  m[0] = delta[0]; m[n - 1] = delta[n - 1];
  for (let i = 1; i < n - 1; i++) m[i] = (delta[i - 1] + delta[i]) * 0.5;
  for (let i = 0; i < n; i++) {
    if (Math.abs(delta[i]) < EPSILON) { m[i] = 0; m[i + 1] = 0; }
    else {
      const alpha = m[i] / delta[i], beta = m[i + 1] / delta[i], tau = alpha * alpha + beta * beta;
      if (tau > 9) { m[i] = 3 * alpha * delta[i] / Math.sqrt(tau); m[i + 1] = 3 * beta * delta[i] / Math.sqrt(tau); }
    }
  }
  return m;
}
// darktable catmull_rom_val() inside the points; end-tangent lines outside (see header).
export function evalCurve(c, v) {
  const { x, y, m } = c, n = x.length;
  if (v <= x[0]) return y[0] + m[0] * (v - x[0]);
  if (v >= x[n - 1]) return y[n - 1] + m[n - 1] * (v - x[n - 1]);
  let i = n - 2;
  for (let k = 0; k < n - 2; k++) if (v < x[k + 1]) { i = k; break; }
  const h = x[i + 1] - x[i], t = (v - x[i]) / h, t2 = t * t, t3 = t2 * t;
  return (2 * t3 - 3 * t2 + 1) * y[i] + (t3 - 2 * t2 + t) * h * m[i] + (-2 * t3 + 3 * t2) * y[i + 1] + (t3 - t2) * h * m[i + 1];
}
const isIdentity = pts => pts.every(([a, b]) => Math.abs(a - b) < 1e-9);
export const isNeutral = p => !p || CHANNELS.every(k => !p[k] || isIdentity(p[k]));

function build(pts) {
  const s = [...pts].sort((a, b) => a[0] - b[0]), x = s.map(q => q[0]), y = s.map(q => q[1]);
  return { x, y, m: tangents(x, y), id: isIdentity(s) };
}
export function prepare(p) {
  const q = { ...defaults(), ...(p || {}) }, P = {};
  for (const k of CHANNELS) P[k] = build(q[k]);
  return P;
}
const L2G = Math.log2(0.18), LN2 = Math.LN2;
const stop = v => Math.log2(v) - L2G, lin = s => Math.exp((s + L2G) * LN2);
// rgb: scene-linear Rec.2020 (D65). Luminance weights = Rec.2020 Y (darktable dt_rgb_norm luminance with the
// linear Rec.2020 working profile).
export function apply(rgb, P) {
  let [r, g, b] = rgb;
  if (!P.L.id) {
    const Y = 0.2627 * r + 0.6780 * g + 0.0593 * b;
    if (Y > 0) { const s = stop(Y), k = lin(evalCurve(P.L, s)) / Y; r *= k; g *= k; b *= k; }
  }
  if (!P.R.id && r > 0) r = lin(evalCurve(P.R, stop(r)));
  if (!P.G.id && g > 0) g = lin(evalCurve(P.G, stop(g)));
  if (!P.B.id && b > 0) b = lin(evalCurve(P.B, stop(b)));
  return [r, g, b];
}
