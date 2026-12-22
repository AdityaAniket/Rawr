// Fixtures for the C++ ports of js/colorequal.js and js/curves.js
// (native/tonemap_engine/src/look/ColorEqualizer.cpp, GradingCurves.cpp; test tests/look/test_colorequal_curves.cpp).
// Run: node tools/look_reference/fixtures_ce_cv.mjs
// Writes native/tonemap_engine/tests/look_fixtures/{colorequal,grading_curves}.bin, little-endian:
//   char[8] "RWLKFX01"; u32 nInputs; f32 inputs[nInputs][3];
//   u32 nSets; per set: u32 nParams; f64 params[nParams]; u32 offset; u32 count; f32 expected[count][3]
//   (set pixel i uses input (offset + i) % nInputs; expected = JS output rounded to float32).
// Params per module:
//   colorequal:     isNeutral, hue[8] (deg), sat[8], bright[8], hue_shift, smoothing_hue, white_level
//   grading_curves: isNeutral, then for L, R, G, B: n, x0, y0, ..., x(n-1), y(n-1)   (unsorted, as given)
import { writeFileSync, mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import * as ce from './js/colorequal.js';
import * as cv from './js/curves.js';

const here = dirname(fileURLToPath(import.meta.url));
const outDir = join(here, '../../native/tonemap_engine/tests/look_fixtures');
mkdirSync(outDir, { recursive: true });
const f = Math.fround;
const PER_SET = 1200;

// ---------- inputs (float32) ----------
let seed = 12345;
const rnd = () => ((seed = (seed * 1103515245 + 12345) >>> 0) / 4294967296);
const inputs = [];
for (let i = 0; i <= 400; i++) { const v = 0.18 * 2 ** (-14 + 23 * i / 400); inputs.push([v, v, v]); } // greys, dark to >1
const hsv = (h, s, v) => {
  const k = (n) => (n + h / 60) % 6;
  const fn = (n) => v - v * s * Math.max(0, Math.min(k(n), 4 - k(n), 1));
  return [fn(5), fn(3), fn(1)];
};
for (const lev of [0.0005, 0.005, 0.05, 0.18, 0.5, 1, 4, 30, 200])
  for (const s of [1, 0.9, 0.6, 0.3, 0.1, 0.03])
    for (let h = 0; h < 360; h += 10) inputs.push(hsv(h + 5 * rnd(), s, lev));        // saturated .. pale, all hues
for (let i = 0; i < 1300; i++) inputs.push([0, 1, 2].map(() => 0.18 * 2 ** (-14 + 23 * rnd()) * (rnd() < 0.1 ? 0 : 1)));
for (let i = 0; i < 200; i++) {                                                         // one negative channel
  const c = [0, 1, 2].map(() => 0.18 * 2 ** (-6 + 9 * rnd()));
  c[i % 3] = -(10 ** (-4 + 3 * rnd()));
  inputs.push(c);
}
for (let i = 0; i < 40; i++) inputs.push([0, 1, 2].map(() => (rnd() - 0.7) * 0.02));   // near-black, mixed signs
inputs.push([0, 0, 0], [1, 1, 1], [1, 0, 0], [0, 1, 0], [0, 0, 1], [1, 1, 0], [0, 1, 1], [1, 0, 1], [200, 0, 0],
  [0, 0, 200], [1e-7, 1e-7, 1e-7], [-1, -1, -1], [0.18, 0.18, 0.18], [1000, 900, 800]);
const inp = inputs.map((c) => c.map(f));

// ---------- writer ----------
function write(name, sets) {
  const chunks = [];
  const u32 = (v) => { const b = Buffer.alloc(4); b.writeUInt32LE(v); chunks.push(b); };
  const f32s = (a) => { const b = Buffer.alloc(4 * a.length); a.forEach((v, i) => b.writeFloatLE(v, 4 * i)); chunks.push(b); };
  const f64s = (a) => { const b = Buffer.alloc(8 * a.length); a.forEach((v, i) => b.writeDoubleLE(v, 8 * i)); chunks.push(b); };
  chunks.push(Buffer.from('RWLKFX01', 'latin1'));
  u32(inp.length); f32s(inp.flat());
  u32(sets.length);
  sets.forEach(({ params, run }, si) => {
    u32(params.length); f64s(params);
    const offset = (si * 997) % inp.length, count = Math.min(PER_SET, inp.length);
    u32(offset); u32(count);
    const out = [];
    for (let i = 0; i < count; i++) out.push(...run(inp[(offset + i) % inp.length]));
    f32s(out);
  });
  const buf = Buffer.concat(chunks);
  writeFileSync(join(outDir, name), buf);
  console.log(`${name}: ${sets.length} sets, ${inp.length} inputs, ${(buf.length / 1024).toFixed(0)} KiB`);
}

// ---------- colorequal ----------
{
  const N = ce.NODE_NAMES;
  const sets = [['defaults', { ...ce.defaults }]];
  const one = (k, v) => ({ ...ce.defaults, [k]: v });
  const all = (pre, v) => ({ ...ce.defaults, ...Object.fromEntries(N.map((n) => [`${pre}_${n}`, v])) });
  sets.push(...[one('sat_green', 0.5), one('sat_blue', 1.6), one('hue_green', -25), one('bright_orange', 0.7),
    one('bright_blue', 1.5), one('hue_red', 180), one('sat_red', 0), one('bright_magenta', 2), one('white_level', -2),
    one('white_level', 16), one('hue_shift', -23), { ...one('hue_shift', 23), sat_cyan: 1.4 },
    { ...one('hue_yellow', 40), smoothing_hue: 0.05 }, { ...one('hue_yellow', 40), smoothing_hue: 2 },
    all('sat', 0), all('sat', 2), all('bright', 0), all('bright', 2), all('hue', 180), all('hue', -180),
    { ...all('hue', 90), smoothing_hue: 0.05 }, { ...all('sat', 2), ...all('bright', 2), white_level: -2 }]
    .map((s) => ['single', s]));
  let ps = 999;
  const prnd = () => ((ps = (ps * 1103515245 + 12345) >>> 0) / 4294967296);
  for (let i = 0; i < 24; i++) {
    const s = { ...ce.defaults };
    const amp = prnd() < 0.5 ? 0.3 : 1;
    for (const n of N) {
      if (prnd() < 0.6) s[`hue_${n}`] = (prnd() * 2 - 1) * 180 * (amp < 1 ? 0.2 : 1);
      if (prnd() < 0.6) s[`sat_${n}`] = 1 + (prnd() * 2 - 1) * amp;
      if (prnd() < 0.6) s[`bright_${n}`] = 1 + (prnd() * 2 - 1) * amp;
    }
    if (prnd() < 0.5) s.hue_shift = (prnd() * 2 - 1) * 23;
    if (prnd() < 0.5) s.smoothing_hue = 0.05 + prnd() * 1.95;
    if (prnd() < 0.5) s.white_level = -2 + prnd() * (prnd() < 0.8 ? 4 : 18);
    sets.push(['random', s]);
  }
  const out = sets.map(([, s0]) => {
    const s = Object.fromEntries(Object.entries(s0).map(([k, v]) => [k, typeof v === 'number' ? f(v) : v]));
    const P = ce.prepare(s);
    const params = [ce.isNeutral(s) ? 1 : 0, ...N.map((n) => s[`hue_${n}`]), ...N.map((n) => s[`sat_${n}`]),
      ...N.map((n) => s[`bright_${n}`]), s.hue_shift, s.smoothing_hue, s.white_level];
    return { params, run: (rgb) => ce.apply(rgb, P) };
  });
  write('colorequal.bin', out);
}

// ---------- curve point generator (stops) ----------
let cs = 4242;
const crnd = () => ((cs = (cs * 1103515245 + 12345) >>> 0) / 4294967296);
function xs(n, lo, hi) {   // n distinct x, spacing >= MIN_DX, 3 decimals
  for (;;) {
    const a = []; for (let i = 0; i < n; i++) a.push(Math.round((lo + crnd() * (hi - lo)) * 1000) / 1000);
    a.sort((p, q) => p - q);
    if (a.every((v, i) => i === 0 || v - a[i - 1] >= cv.MIN_DX)) return a;
  }
}
function shuffle(a) { for (let i = a.length - 1; i > 0; i--) { const j = Math.floor(crnd() * (i + 1)); [a[i], a[j]] = [a[j], a[i]]; } return a; }
function gradingPoints() {
  const r = crnd();
  if (r < 0.2) return [[-8, -8], [6, 6]];                                  // identity
  const n = crnd() < 0.08 ? 16 : 2 + Math.floor(crnd() * 9);               // 2..10 (and capacity 16)
  const x = xs(n, cv.SPAN[0], cv.SPAN[1]);
  const mode = crnd();
  let y;
  if (mode < 0.35) y = x.map((v) => v + (crnd() - 0.5) * 3);               // near diagonal
  else if (mode < 0.6) { let a = -10 + crnd() * 4; y = x.map(() => (a += crnd() * 3)); }   // monotone
  else if (mode < 0.75) y = x.map(() => -10 + crnd() * 18);                // arbitrary
  else if (mode < 0.88) { const c = -4 + crnd() * 6; y = x.map((v, i) => (i % 3 === 1 ? c : i % 3 === 2 ? c : v)); } // flat runs
  else y = x.map((v, i) => v * (crnd() < 0.5 ? 2.5 : 0.4) + (i === n - 1 ? 4 : 0)); // steep / shallow
  return shuffle(x.map((v, i) => [f(v), f(y[i])]));                       // unsorted: prepare sorts
}
// ---------- grading curves ----------
{
  const sets = [cv.defaults(), { L: [[-8, -8], [-2, -2.5], [2, 2.5], [6, 6]] }, { R: [[-8, -7.5], [6, 6.3]] },
    { L: [[-9, -9], [-1, -1], [3, 3.3]] }];   // partial objects: missing channels = identity
  for (let i = 0; i < 46; i++) {
    const s = {};
    for (const k of cv.CHANNELS) s[k] = gradingPoints();
    if (i % 5 === 0) s.L = [[-8, -8], [6, 6]];
    sets.push(s);
  }
  const out = sets.map((s0) => {
    const s = { ...cv.defaults(), ...s0 };
    const P = cv.prepare(s);
    const params = [cv.isNeutral(s) ? 1 : 0];
    for (const k of cv.CHANNELS) { params.push(s[k].length); for (const [a, b] of s[k]) params.push(a, b); }
    return { params, run: (rgb) => cv.apply(rgb, P) };
  });
  write('grading_curves.bin', out);
}
