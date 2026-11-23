#!/usr/bin/env node
// Check extracted game files on disk against the manifest, in place, with the
// same code the page uses (lib/manifest.js, lib/pfile.js, lib/sha256.js).
// Prints one line per manifest file: status, size, hash verdict, table check.
// Never prints archive contents or entry names.
//
//   node web/tools/check-real.mjs <folder> [<folder>...]   [--no-hash]
//
// Folders are searched recursively for the required names (case-insensitive),
// exactly like the import page. Exit code 0 when every file is ok or warning.

import { open, readdir, stat } from 'node:fs/promises';
import { join } from 'node:path';
import { MANIFEST, matchCandidates, verifyEntry, entryKey, fmtBytes } from '../lib/manifest.js';
import { checkPArchive } from '../lib/pfile.js';
import { Sha256 } from '../lib/sha256.js';

const args = process.argv.slice(2);
const noHash = args.includes('--no-hash');
const dirs = args.filter((a) => !a.startsWith('--'));
if (!dirs.length) { console.error('usage: check-real.mjs <folder>... [--no-hash]'); process.exit(2); }

async function walk(dir, out = []) {
  for (const d of await readdir(dir, { withFileTypes: true })) {
    const p = join(dir, d.name);
    if (d.isDirectory()) await walk(p, out);
    else if (d.isFile()) out.push({ name: d.name, size: (await stat(p)).size, path: p, ref: p });
  }
  return out;
}

const candidates = [];
for (const d of dirs) await walk(d, candidates);
const { matches, ignored } = matchCandidates(MANIFEST, candidates);
let bad = 0;
const t0 = performance.now();
let hashedBytes = 0;
for (const { entry, candidate, rejected } of matches) {
  for (const r of rejected) console.log(`  note ${entryKey(entry)}: ${r.candidate.path}: ${r.reason}`);
  if (!candidate) { console.log(`MISSING  ${entryKey(entry)} (expected ${fmtBytes(entry.size)})`); bad++; continue; }
  const fh = await open(candidate.path);
  try {
    let sha256;
    if (!noHash) {
      const h = new Sha256();
      const buf = new Uint8Array(8 << 20);
      for (let pos = 0; ;) {
        const { bytesRead } = await fh.read(buf, 0, buf.length, pos);
        if (!bytesRead) break;
        h.update(buf.subarray(0, bytesRead));
        pos += bytesRead;
      }
      sha256 = h.hex();
      hashedBytes += candidate.size;
    }
    let pcheck;
    if (entry.kind === 'p') {
      pcheck = await checkPArchive(async (o, l) => { const b = new Uint8Array(l); const { bytesRead } = await fh.read(b, 0, l, o); return b.subarray(0, bytesRead); }, candidate.size);
    }
    const v = verifyEntry(entry, { size: candidate.size, sha256, pcheck });
    if (v.status === 'error') bad++;
    const extra = pcheck ? ` table: ${pcheck.ok ? 'ok' : 'FAIL'} ${pcheck.count} entries, flags ${pcheck.flags}` : '';
    console.log(`${v.status.toUpperCase().padEnd(8)} ${entryKey(entry).padEnd(20)} ${String(candidate.size).padStart(10)}${sha256 ? (sha256 === entry.sha256 ? ' sha256 ok' : ' sha256 DIFFERS') : ''}${extra}`);
    for (const p of v.problems) console.log(`         ${p.severity}: ${p.check}: expected ${p.expected}, found ${p.found}`);
  } finally { await fh.close(); }
}
const secs = (performance.now() - t0) / 1000;
console.log(`\n${matches.length - bad}/${matches.length} usable; ${ignored} other files ignored; ${secs.toFixed(1)} s` + (hashedBytes ? `, hashed ${(hashedBytes / 1048576 / secs).toFixed(0)} MiB/s` : ''));
process.exit(bad ? 1 : 0);
