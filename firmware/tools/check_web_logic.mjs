// check_web_logic.mjs - checks the web page's own copies of the drive's rules against the shared
// vectors (Node 18+, no packages):
//   node tools/check_web_logic.mjs          (from firmware/)
// - web/core/fold.js        against catalogue/fold-vectors.json  (the catalogue's search key)
// - web/core/diskname.js    against test/test_library/disk_names.json (also run by test_library)
// - web/core/crc32.js       against known CRC32s
// Prints each mismatch; the exit code is the number of failures.
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const { fold } = await import(new URL('../web/core/fold.js', import.meta.url));
const { parseDiskName } = await import(new URL('../web/core/diskname.js', import.meta.url));
const { crc32, crcHex } = await import(new URL('../web/core/crc32.js', import.meta.url));

let failures = 0, checked = 0;
const fail = msg => { failures++; console.log(`FAIL ${msg}`); };

for (const [input, want] of JSON.parse(readFileSync(join(root, 'catalogue/fold-vectors.json'), 'utf8'))) {
  checked++;
  const got = fold(input);
  if (got !== want) fail(`fold(${JSON.stringify(input)}) = ${JSON.stringify(got)}, expected ${JSON.stringify(want)}`);
}
const folds = checked;

for (const v of JSON.parse(readFileSync(join(root, 'test/test_library/disk_names.json'), 'utf8'))) {
  checked++;
  const p = parseDiskName(v.name);
  for (const k of ['base', 'n', 'of', 'year', 'publisher'])
    if (p[k] !== v[k]) fail(`parseDiskName(${JSON.stringify(v.name)}).${k} = ${JSON.stringify(p[k])}, expected ${JSON.stringify(v[k])}`);
}

const enc = s => new TextEncoder().encode(s);
for (const [s, want] of [['', '00000000'], ['123456789', 'cbf43926'], ['The quick brown fox jumps over the lazy dog', '414fa339']]) {
  checked++;
  if (crcHex(crc32(enc(s))) !== want) fail(`crc32(${JSON.stringify(s)}) = ${crcHex(crc32(enc(s)))}, expected ${want}`);
}
checked++;
if (crcHex(crc32(enc('56789'), crc32(enc('1234')))) !== 'cbf43926') fail('crc32 continued from a previous value');

console.log(`${checked - failures}/${checked} passed (${folds} fold vectors, disk names, CRC32)`);
process.exit(failures);
