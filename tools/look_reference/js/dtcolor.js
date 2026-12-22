// Shared darktable colour plumbing for the darktable ports (sigmoid.js, gamutfit.js).
// Reference: darktable 57b92fde.
//  - matrices are stored the darktable way: plain 3x3 row arrays; a "transposed" matrix MT is
//    applied as out[r] = sum_k MT[k][r] * in[k]  (src/common/colorspaces_inline_conversions.h:
//    dt_apply_transposed_color_matrix), so applying MT == applying transpose(MT) to a column vector.
//  - built-in RGB profiles are lcms2 matrix-shaper profiles (src/common/colorspaces.c:
//    _create_lcms_profile -> cmsCreateRGBProfile(D65xyY, primaries)); their colorant tags are
//    RGB -> XYZ D50 (Bradford-adapted by lcms2 cmsvirt.c/_cmsBuildRGB2XYZtransferMatrix +
//    _cmsAdaptMatrixToD50). darktable reads them in src/common/colorspaces.c:
//    _colorspaces_get_matrix_from_profile (matrix_in) and inverts with mat3SSEinv (matrix_out).
//    Linear Rec2020 RGB is darktable's default working profile.
// Everything here runs once per bake (prepare time), so it emulates darktable's float32 arithmetic
// (Math.fround after every operation, strict IEEE order, no FMA). That matters: e.g. the sigmoid
// "identity" primaries matrix comes from near-cancelling float products, and doing it in double moves
// the output by ~1e-5. lcms2 itself works in double; darktable casts its results to float.

export const FLT_MAX = 3.4028234663852886e38;
export const FLT_EPSILON = 1.1920928955078125e-7;

// glib macros (NaN-propagating like the C ternaries, not like Math.min/max)
export const MIN = (a, b) => (a < b ? a : b);
export const MAX = (a, b) => (a > b ? a : b);
export const CLAMP = (x, lo, hi) => (x > hi ? hi : x < lo ? lo : x);
// C fminf/fmaxf ignore a NaN operand
export const fminf = (a, b) => (a !== a ? b : b !== b ? a : a < b ? a : b);
export const fmaxf = (a, b) => (a !== a ? b : b !== b ? a : a > b ? a : b);

// src/common/colorspaces.h / colorspaces.c
export const D65xyY = [0.31271, 0.32902];
export const PRIMARIES = {
  rec2020: [[0.708, 0.292], [0.17, 0.797], [0.131, 0.046]],
  srgb: [[0.64, 0.33], [0.3, 0.6], [0.15, 0.06]],
  displayP3: [[0.68, 0.32], [0.265, 0.69], [0.15, 0.06]],
  adobeRgb: [[0.64, 0.33], [0.21, 0.71], [0.15, 0.06]],
};
const D50_XYZ = [0.9642, 1.0, 0.8249]; // lcms2 cmsD50_XYZ (also the MediaWhitePoint tag it writes)
const D50xy = [0.3457, 0.3585];

const f = Math.fround;
// float32 helpers (strict order, as compiled without FP contraction)
const fsub = (a, b) => f(a - b);
const fmul = (a, b) => f(a * b);

export function mul(a, b) {
  // src/common/dttypes.h: dt_colormatrix_mul (dst = m1 * m2), float accumulation
  const d = [[0, 0, 0], [0, 0, 0], [0, 0, 0]];
  for (let k = 0; k < 3; k++)
    for (let i = 0; i < 3; i++) {
      let sum = 0;
      for (let j = 0; j < 3; j++) sum = f(sum + fmul(a[k][j], b[j][i]));
      d[k][i] = sum;
    }
  return d;
}
export const transpose = (m) => [[m[0][0], m[1][0], m[2][0]], [m[0][1], m[1][1], m[2][1]], [m[0][2], m[1][2], m[2][2]]];
// dt_apply_transposed_color_matrix in double (per-pixel use)
export function applyT(v, m) {
  return [
    m[0][0] * v[0] + m[1][0] * v[1] + m[2][0] * v[2],
    m[0][1] * v[0] + m[1][1] * v[1] + m[2][1] * v[2],
    m[0][2] * v[0] + m[1][2] * v[1] + m[2][2] * v[2],
  ];
}
// dt_apply_transposed_color_matrix in float (prepare-time use)
export function applyTF(v, m) {
  return [0, 1, 2].map((r) => f(f(fmul(m[0][r], v[0]) + fmul(m[1][r], v[1])) + fmul(m[2][r], v[2])));
}
// double-precision helpers (lcms2 internals and the reference Rec2020->sRGB derivation)
export function mulD(a, b) {
  const d = [[0, 0, 0], [0, 0, 0], [0, 0, 0]];
  for (let k = 0; k < 3; k++)
    for (let i = 0; i < 3; i++) d[k][i] = a[k][0] * b[0][i] + a[k][1] * b[1][i] + a[k][2] * b[2][i];
  return d;
}
export function apply(m, v) {
  return [
    m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2],
    m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
    m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2],
  ];
}
export function invD(A) {
  const a = (y, x) => A[y - 1][x - 1];
  const det = a(1, 1) * (a(3, 3) * a(2, 2) - a(3, 2) * a(2, 3))
    - a(2, 1) * (a(3, 3) * a(1, 2) - a(3, 2) * a(1, 3))
    + a(3, 1) * (a(2, 3) * a(1, 2) - a(2, 2) * a(1, 3));
  const i = 1 / det;
  return [
    [i * (a(3, 3) * a(2, 2) - a(3, 2) * a(2, 3)), -i * (a(3, 3) * a(1, 2) - a(3, 2) * a(1, 3)), i * (a(2, 3) * a(1, 2) - a(2, 2) * a(1, 3))],
    [-i * (a(3, 3) * a(2, 1) - a(3, 1) * a(2, 3)), i * (a(3, 3) * a(1, 1) - a(3, 1) * a(1, 3)), -i * (a(2, 3) * a(1, 1) - a(2, 1) * a(1, 3))],
    [i * (a(3, 2) * a(2, 1) - a(3, 1) * a(2, 2)), -i * (a(3, 2) * a(1, 1) - a(3, 1) * a(1, 2)), i * (a(2, 2) * a(1, 1) - a(2, 1) * a(1, 2))],
  ];
}
// src/common/matrices.c: mat3SSEinv in float (returns null where darktable returns 1 = singular)
export function inv(A) {
  const a = (y, x) => A[y - 1][x - 1];
  const t = (p, q, r, s) => fsub(fmul(p, q), fmul(r, s)); // p*q - r*s
  const det = f(fsub(fmul(a(1, 1), t(a(3, 3), a(2, 2), a(3, 2), a(2, 3))), fmul(a(2, 1), t(a(3, 3), a(1, 2), a(3, 2), a(1, 3))))
    + fmul(a(3, 1), t(a(2, 3), a(1, 2), a(2, 2), a(1, 3))));
  if (Math.abs(det) < f(1e-7)) return null;
  const i = f(1 / det);
  return [
    [fmul(i, t(a(3, 3), a(2, 2), a(3, 2), a(2, 3))), fmul(-i, t(a(3, 3), a(1, 2), a(3, 2), a(1, 3))), fmul(i, t(a(2, 3), a(1, 2), a(2, 2), a(1, 3)))],
    [fmul(-i, t(a(3, 3), a(2, 1), a(3, 1), a(2, 3))), fmul(i, t(a(3, 3), a(1, 1), a(3, 1), a(1, 3))), fmul(-i, t(a(2, 3), a(1, 1), a(2, 1), a(1, 3)))],
    [fmul(i, t(a(3, 2), a(2, 1), a(3, 1), a(2, 2))), fmul(-i, t(a(3, 2), a(1, 1), a(3, 1), a(1, 2))), fmul(i, t(a(2, 2), a(1, 1), a(2, 1), a(1, 2)))],
  ];
}

const xyToXYZ = ([x, y]) => [x / y, 1, (1 - x - y) / y];

// lcms2 cmsvirt.c/cmswtpnt.c: _cmsBuildRGB2XYZtransferMatrix then _cmsAdaptMatrixToD50 (Bradford)
export function lcmsRGBtoXYZD50(white, prim) {
  const P = [
    [prim[0][0], prim[1][0], prim[2][0]],
    [prim[0][1], prim[1][1], prim[2][1]],
    [1 - prim[0][0] - prim[0][1], 1 - prim[1][0] - prim[1][1], 1 - prim[2][0] - prim[2][1]],
  ];
  const coef = apply(invD(P), xyToXYZ(white));
  const M = P.map((row) => [row[0] * coef[0], row[1] * coef[1], row[2] * coef[2]]);
  const brad = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]];
  const src = apply(brad, xyToXYZ(white));
  const dst = apply(brad, D50_XYZ);
  const cone = [[dst[0] / src[0], 0, 0], [0, dst[1] / src[1], 0], [0, 0, dst[2] / src[2]]];
  const chad = mulD(invD(brad), mulD(cone, brad));
  return mulD(chad, M);
}

// src/common/colorspaces_inline_conversions.h: dt_D50_XYZ_to_xyY (negative XYZ clamped to 0)
function D50XYZtoxy(XYZ) {
  const c = XYZ.map((v) => Math.max(f(v), 0));
  const s = f(f(c[0] + c[1]) + c[2]);
  return s > 0 ? [f(c[0] / s), f(c[1] / s)] : D50xy.map(f);
}

// dt_iop_order_iccprofile_info_t subset (src/common/iop_profile.c: _ioppr_generate_profile_info)
const profileCache = {};
export function profile(name) {
  if (profileCache[name]) return profileCache[name];
  const matrix_in = lcmsRGBtoXYZD50(D65xyY, PRIMARIES[name]).map((r) => r.map(f)); // cmsCIEXYZ double -> float
  const matrix_out = inv(matrix_in);
  const p = {
    name,
    matrix_in,
    matrix_out,
    matrix_in_transposed: transpose(matrix_in),
    matrix_out_transposed: transpose(matrix_out),
    primaries: [0, 1, 2].map((i) => D50XYZtoxy([matrix_in[0][i], matrix_in[1][i], matrix_in[2][i]])),
    whitepoint: D50XYZtoxy(D50_XYZ),
  };
  profileCache[name] = p;
  return p;
}

// src/common/colorspaces.c: dt_make_transposed_matrices_from_primaries_and_whitepoint
function sanitizeY(y) {
  if (y < FLT_EPSILON && y >= 0) return FLT_EPSILON;
  if (y < 0 && y > -FLT_EPSILON) return -FLT_EPSILON;
  return y;
}
export function transposedRGBtoXYZFromPrimaries(primaries, whitepoint) {
  const pm = primaries.map(([x, y0]) => {
    const y = sanitizeY(y0);
    return [f(x / y), 1, f(fsub(fsub(1, x), y) / y)];
  });
  const pinv = inv(pm);
  const y = sanitizeY(whitepoint[1]);
  const scale = applyTF([f(whitepoint[0] / y), 1, f(fsub(fsub(1, whitepoint[0]), y) / y)], pinv);
  return pm.map((row, i) => row.map((v) => fmul(scale[i], v)));
}

// src/common/custom_primaries.c: dt_rotate_and_scale_primary
function intersect(x1, y1, x2, y2, x3, y3, x4, y4) {
  const det = (a, b, c, d) => fsub(fmul(a, d), fmul(b, c));
  const den = det(fsub(x1, x2), fsub(x3, x4), fsub(y1, y2), fsub(y3, y4));
  if (den === 0) return FLT_MAX;
  const t = f(det(fsub(x1, x3), fsub(x3, x4), fsub(y1, y3), fsub(y3, y4)) / den);
  return t >= 0 ? t : FLT_MAX;
}
export function rotateAndScalePrimary(p, scaling, rotation, i) {
  const [wx, wy] = p.whitepoint;
  const angle = f(f(Math.atan2(fsub(p.primaries[i][1], wy), fsub(p.primaries[i][0], wx))) + rotation);
  const c = f(Math.cos(angle));
  const s = f(Math.sin(angle));
  let dist = FLT_MAX;
  for (let k = 0; k < 3; k++) {
    const n = k === 2 ? 0 : k + 1;
    const d = intersect(wx, wy, f(wx + c), f(wy + s), p.primaries[k][0], p.primaries[k][1], p.primaries[n][0], p.primaries[n][1]);
    if (d < dist) dist = d;
  }
  return [f(fmul(fmul(scaling, dist), c) + wx), f(fmul(fmul(scaling, dist), s) + wy)];
}
