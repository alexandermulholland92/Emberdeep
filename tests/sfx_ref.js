// Turns the browser build's SFX_BANK into src/sfx_bank.h for the Vita build.
//   node tests/sfx_ref.js emberdeep.html > src/sfx_bank.h   (make sfxbank)
// make sfxcheck regenerates it and fails if the checked-in copy differs, so
// a sound changed in the browser can't quietly go missing on the Vita.
'use strict';
const fs = require('fs');
const html = fs.readFileSync(process.argv[2] || 'emberdeep.html', 'utf8');
const a = html.indexOf('var SFX_BANK'), b = html.indexOf('// end SFX_BANK');
if (a < 0 || b < 0) { console.error('no SFX_BANK in ' + process.argv[2]); process.exit(1); }
const SFX_BANK = new Function(html.slice(a, b) + '\nreturn SFX_BANK;')();

function num(x) {
  if (!isFinite(x)) throw new Error('bad number ' + x);
  const s = String(x);
  return (/[.e]/.test(s) ? s : s + '.0') + 'f';
}
const names = Object.keys(SFX_BANK);
const out = [];
out.push('/* GENERATED from the SFX_BANK in emberdeep.html by tests/sfx_ref.js.');
out.push('   Do not edit: change the browser table and run `make sfxbank`.');
out.push('   Layer: delay, wave, f0, f1, glide, filter, fc0, fc1, ftau, q,');
out.push('          attack, hold, release, vol (see the browser for what each means) */');
out.push('#ifndef EMBERDEEP_SFX_BANK_H');
out.push('#define EMBERDEEP_SFX_BANK_H');
out.push('');
out.push('enum {');
names.forEach((n, i) => out.push('    SFX_' + n.toUpperCase() + (i === names.length - 1 ? '' : ',')));
out.push('};');
out.push('#define SFX_COUNT ' + names.length);
out.push('');
out.push('#endif');
out.push('');
out.push('#ifdef SFX_BANK_TABLE');
out.push('static const float kSfxLayer[][14] = {');
const idx = [];
let k = 0;
names.forEach((n) => {
  const d = SFX_BANK[n];
  idx.push([d.v, k, d.l.length, n]);
  d.l.forEach((L) => {
    if (L.length !== 14) throw new Error(n + ': a layer needs 14 numbers');
    if (L[5] === 2 && !(L[9] > 0)) throw new Error(n + ': a bandpass needs a Q above 0');
    out.push('    { ' + L.map(num).join(', ') + ' },   /* ' + n + ' */');
    k++;
  });
});
out.push('};');
out.push('static const struct { float var; int first, count; } kSfx[SFX_COUNT] = {');
idx.forEach((r) => out.push('    { ' + num(r[0]) + ', ' + r[1] + ', ' + r[2] + ' },   /* ' + r[3] + ' */'));
out.push('};');
out.push('#endif');
process.stdout.write(out.join('\n') + '\n');
