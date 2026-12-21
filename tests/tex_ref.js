/* Reference renderer for the procedural surfaces.
 *
 * Lifts the noise primitives and the surface recipes verbatim out of the
 * browser build (emberdeep.html) and evaluates them with the same
 * height-then-shade order buildSurface() uses, writing raw RGBA. The C
 * port in src/texture.c must reproduce these bytes exactly.
 *
 *   node tests/tex_ref.js <emberdeep.html> <out-dir>
 */
'use strict';
const fs = require('fs');
const path = require('path');

const htmlPath = process.argv[2];
const outDir = process.argv[3];
if (!htmlPath || !outDir) {
  console.error('usage: node tests/tex_ref.js <emberdeep.html> <out-dir>');
  process.exit(2);
}
const html = fs.readFileSync(htmlPath, 'utf8');

/* pull the two contiguous regions we need straight out of the page, so the
   reference is the shipped code rather than a paraphrase of it */
function slice(startMarker, endMarker) {
  const a = html.indexOf(startMarker);
  const b = html.indexOf(endMarker, a);
  if (a < 0 || b < 0) throw new Error('could not locate ' + startMarker);
  return html.slice(a, b);
}
const blockNoise = slice('var TEX_WORLD', 'function finishTexture');
const blockRecipes = slice('function tint(k, r, g, b, out)', 'function surfMat(');

/* buildSurface stands in for the real one: the browser version also derives
   a normal map and a roughness map, and only the colour map is portable to
   the Vita's fixed-function pipeline. The colour path is identical. */
const shim = `
function buildSurface(size, spec) { return { size: size, spec: spec }; }
return buildSurfaces();
`;

const surfaces = new Function(blockNoise + blockRecipes + shim)();

const ORDER = ['floorStone', 'wallMason', 'rock', 'bone', 'cloth',
               'leather', 'metal', 'wood', 'skin', 'hide'];

fs.mkdirSync(outDir, { recursive: true });
for (const name of ORDER) {
  const { size, spec } = surfaces[name];
  const H = new Float64Array(size * size);
  for (let y = 0; y < size; y++)
    for (let x = 0; x < size; x++)
      H[y * size + x] = spec.height(x / size, y / size);

  const cd = new Uint8ClampedArray(size * size * 4);
  const out = [0, 0, 0];
  for (let y = 0; y < size; y++)
    for (let x = 0; x < size; x++) {
      const i = y * size + x;
      spec.shade(H[i], x / size, y / size, out);
      cd[i * 4] = out[0]; cd[i * 4 + 1] = out[1];
      cd[i * 4 + 2] = out[2]; cd[i * 4 + 3] = 255;
    }
  const file = path.join(outDir, name + '.raw');
  fs.writeFileSync(file, Buffer.from(cd.buffer));
  console.log(`${name.padEnd(11)} ${size}x${size}  ${file}`);
}

/* ---- the per-floor stone sets (PART 0b), colour and glow maps ----
   The same sample-then-variant order bakeSurface() uses; the glow map is
   written whole (black where nothing glows) even when the browser would
   skip it for having no glow at all. */
const blockSetsA = slice('var TEX_FLOOR', 'function bakeSurface(');
const blockSetsB = slice('function grit(', 'var THEME_SURF');
const sets = new Function(blockNoise + blockSetsA + blockSetsB +
  'return { FLOOR_SETS: FLOOR_SETS, FLOOR_SEEDS: FLOOR_SEEDS, glowRGB: glowRGB, cl01: cl01 };')();

function newMaps(n) {
  const m = { col: new Uint8ClampedArray(n * 4), glo: new Uint8ClampedArray(n * 4) };
  for (let i = 3; i < n * 4; i += 4) m.glo[i] = 255;
  return m;
}
const gc = [0, 0, 0];
function put(w, o, j) {
  o.col[j] = w.r; o.col[j + 1] = w.g; o.col[j + 2] = w.b; o.col[j + 3] = 255;
  if (w.e > 0.004) {
    sets.glowRGB(sets.cl01(w.e), gc);
    o.glo[j] = gc[0]; o.glo[j + 1] = gc[1]; o.glo[j + 2] = gc[2];
  }
}
for (const key of ['undercroft', 'ossuary', 'emberdeep']) {
  const set = sets.FLOOR_SETS[key](sets.FLOOR_SEEDS[key]);
  const s = { h: 0, r: 0, g: 0, b: 0, ro: 1, e: 0 };
  const fl = newMaps(512 * 512);
  for (let y = 0; y < 512; y++)
    for (let x = 0; x < 512; x++) {
      s.e = 0; s.ro = 1;
      set.floor(x / 512, y / 512, s);
      put(s, fl, (y * 512 + x) * 4);
    }
  /* the wall and its lower variant share one sample pass, and the samplers
     keep state between texels, so they are baked together */
  const wall = newMaps(256 * 256), low = newMaps(256 * 256);
  for (let y = 0; y < 256; y++)
    for (let x = 0; x < 256; x++) {
      const j = (y * 256 + x) * 4;
      s.e = 0; s.ro = 1;
      set.wall(x / 256, y / 256, s);
      const t = { h: s.h, r: s.r, g: s.g, b: s.b, ro: s.ro, e: s.e };
      set.low(x / 256, y / 256, t);
      put(s, wall, j);
      put(t, low, j);
    }
  for (const [name, m] of [['floor', fl], ['wall', wall], ['wallLow', low]]) {
    fs.writeFileSync(path.join(outDir, key + '_' + name + '.raw'), Buffer.from(m.col.buffer));
    fs.writeFileSync(path.join(outDir, key + '_' + name + '_glow.raw'), Buffer.from(m.glo.buffer));
    console.log((key + '_' + name).padEnd(20) + ' colour + glow');
  }
}
