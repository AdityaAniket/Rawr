// Writes the fixtures for native/tonemap_engine/tests/look/test_colorbalance_gamutlimit.cpp: expected outputs of
// js/colorbalance.js and js/gamutlimit.js (the verified references) for random / extreme parameter sets.
// Run: node tools/look_reference/fixtures_cb_gl.mjs
// Output: native/tonemap_engine/tests/look_fixtures/cb_gl.txt
//
// Format (whitespace separated, '#' lines are comments):
//   inputs <N>                      then N lines "r g b" (float32 values, 9 significant digits)
//   set <cb|gl> <label> <rows> [key=value ...]   (keys not listed are at their defaults)
//     then <rows> lines "inputIndex o0 o1 o2" (9 significant digits; NaN / Infinity spelled as JS prints them)
//   end
import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import * as cb from './js/colorbalance.js';
import * as gl from './js/gamutlimit.js';

const here = dirname(fileURLToPath(import.meta.url));
const outDir = join(here, '../../native/tonemap_engine/tests/look_fixtures');
mkdirSync(outDir, { recursive: true });

// ---------- inputs (grey ramp, saturated colours at several levels, random and negative values, extremes, NaN) ----------
const f = Math.fround;
let seed = 12345;
const rnd = () => ((seed = (seed * 1103515245 + 12345) >>> 0) / 4294967296);
const inputs = [];
for (let i = 0; i <= 400; i++) { const v = 0.18 * 2 ** (-12 + 19 * i / 400); inputs.push([v, v, v]); }
const hsv = (h, s, v) => {
  const k = (n) => (n + h / 60) % 6;
  const fn = (n) => v - v * s * Math.max(0, Math.min(k(n), 4 - k(n), 1));
  return [fn(5), fn(3), fn(1)];
};
for (const lev of [0.005, 0.05, 0.18, 0.5, 1, 4, 30, 200])
  for (const s of [1, 0.9, 0.6, 0.3, 0.1])
    for (let h = 0; h < 360; h += 15) inputs.push(hsv(h, s, lev));
for (let i = 0; i < 1500; i++) inputs.push([0, 1, 2].map(() => 0.18 * 2 ** (-12 + 19 * rnd()) * (rnd() < 0.1 ? 0 : 1)));
for (let i = 0; i < 150; i++) {
  const c = [0, 1, 2].map(() => 0.18 * 2 ** (-6 + 9 * rnd()));
  c[i % 3] = -(10 ** (-4 + 2.5 * rnd()));
  inputs.push(c);
}
for (let i = 0; i < 500; i++) { const s = 2 ** (rnd() * 12 - 8); inputs.push([rnd() * s, rnd() * s, rnd() * s].map((v) => v * (rnd() < 0.15 ? -0.2 : 1))); }
inputs.push([0, 0, 0], [1, 1, 1], [1, 0, 0], [0, 1, 0], [0, 0, 1], [1, 1, 0], [0, 1, 1], [1, 0, 1], [200, 0, 0], [0, 0, 200],
  [0.18, 0.18, 0.18], [5, 0, 0], [0, 5, 0], [0, 0, 5], [-1, -1, -1], [-0.5, 0.2, 0.1], [1e-30, 1e-30, 1e-30], [60000, 1, 0.5],
  [NaN, 0.2, 0.1], [Infinity, 0.5, 0.5]);
const inp = inputs.map((c) => c.map(f));

// ---------- colour balance parameter sets ----------
const cbSets = []; // [label, params, full]
cbSets.push(['defaults', {}, true]);
cbSets.push(['global', { chroma_global: 0.3, vibrance: 0.4, saturation_global: -0.3, brilliance_global: 0.2 }, true]);
cbSets.push(['wheels', { shadows_Y: 0.2, shadows_C: 0.3, shadows_H: 120, highlights_Y: -0.2, highlights_C: 0.15, highlights_H: 250,
  midtones_Y: 0.1, midtones_C: 0.08, midtones_H: 40, global_Y: 0.02, global_C: 0.008, global_H: 300, contrast: 0.3, hue_angle: 25 }, true]);
cbSets.push(['ranges', { chroma_shadows: 0.5, chroma_highlights: -0.4, saturation_midtones: 0.6, saturation_highlights: -0.5,
  brilliance_shadows: 0.4, brilliance_highlights: -0.3, shadows_weight: 2, highlights_weight: 0.5, mask_grey_fulcrum: 0.3, white_fulcrum: 1.5 }, true]);
// one control at a time at each soft-range end, then at each hard-range end
for (const c of cb.controls) {
  const lo = c.softMin ?? c.min, hi = c.softMax ?? c.max;
  for (const v of [lo, hi]) if (v !== cb.defaults[c.key]) cbSets.push([`soft_${c.key}`, { [c.key]: v }, false]);
}
for (const c of cb.controls)
  for (const v of [c.min, c.max]) if (v !== cb.defaults[c.key] && v !== (c.softMin ?? c.min) && v !== (c.softMax ?? c.max))
    cbSets.push([`hard_${c.key}`, { [c.key]: v }, false]);
cbSets.push(['hard_midtones_Y_m1', { midtones_Y: -1 }, false], ['hard_fulcrums_0', { mask_grey_fulcrum: 0, grey_fulcrum: 0, contrast: 0.3, chroma_midtones: 0.2 }, false]);
// random over all controls: each control at its default (p 0.2), in its soft range (p 0.6) or hard range (p 0.2)
let pseed = 777;
const prnd = () => ((pseed = (pseed * 1103515245 + 12345) >>> 0) / 4294967296);
for (let k = 0; k < 90; k++) {
  const s = {};
  for (const c of cb.controls) {
    const u = prnd();
    if (u < 0.2) continue;
    let lo = c.min, hi = c.max;
    if (u < 0.8) { lo = c.softMin ?? c.min; hi = c.softMax ?? c.max; }
    if (c.key.endsWith('fulcrum') && c.key !== 'white_fulcrum') lo = Math.max(lo, 0.02);
    if (c.key === 'midtones_Y') lo = Math.max(lo, -0.9);
    if (c.key === 'white_fulcrum') { lo = Math.max(lo, -4); hi = Math.min(hi, 4); }
    s[c.key] = +(lo + (hi - lo) * prnd()).toPrecision(6);
  }
  cbSets.push([`random${k}`, s, false]);
}

// ---------- gamut limit parameter sets ----------
const glSets = [[1, true], [2.5, true], [0, true], [0.5, false], [12, true], [0.05, true], [4, false], [1, false]]
  .map(([gamut, clip]) => [`g${gamut}_c${clip ? 1 : 0}`, { on: true, gamut, clip }, true]);

// ---------- write ----------
const SUB = 256; // rows per non-full set (rotating stride over the input pool)
const fmt = (v) => (Number.isFinite(v) ? v.toPrecision(9) : String(v));
const lines = ['# reference values from an independent port of darktable colorbalancergb.c + channelmixerrgb.c gamut handling', `inputs ${inp.length}`];
for (const c of inp) lines.push(c.map((v) => (Number.isFinite(v) ? v.toPrecision(9) : String(v))).join(' '));
let setNo = 0, rows = 0;
const emit = (mod, label, params, full, fn) => {
  const idx = [];
  if (full) for (let i = 0; i < inp.length; i++) idx.push(i);
  else { const step = inp.length / SUB, off = (setNo * 7919) % inp.length; for (let k = 0; k < SUB; k++) idx.push((off + Math.floor(k * step)) % inp.length); }
  const kv = Object.entries(params).map(([k, v]) => `${k}=${typeof v === 'boolean' ? (v ? 1 : 0) : v}`);
  lines.push(`set ${mod} ${label} ${idx.length} ${kv.join(' ')}`.trimEnd());
  for (const i of idx) { const o = fn(inp[i]); lines.push(`${i} ${o.map(fmt).join(' ')}`); }
  setNo++; rows += idx.length;
};
for (const [label, s, full] of cbSets) { const P = cb.prepare({ ...cb.defaults, ...s }); emit('cb', label, s, full, (c) => cb.apply(c, P)); }
for (const [label, s, full] of glSets) { const P = gl.prepare(s); emit('gl', label, s, full, (c) => gl.apply(c, P)); }
lines.push('end');
const path = join(outDir, 'cb_gl.txt');
writeFileSync(path, lines.join('\n') + '\n');
console.log(`wrote ${path}: ${inp.length} inputs, ${cbSets.length} cb sets, ${glSets.length} gl sets, ${rows} rows`);
