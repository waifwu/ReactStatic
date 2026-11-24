#!/usr/bin/env node
// How much of each archive the import stores (lib/ptrim.js), computed from your
// extracted files on disk, and optionally checked against file-access traces of
// the recompiled game (MBR_FILE_TRACE, made by port-work/tools/trace_reads.sh):
// every read and file-mapping view of an archive must lie in what is stored.
//
//   node web/tools/check-trim.mjs REACT_DIR BASE_DIR [TRACE...]
//
// REACT_DIR holds mbr.exe and the ReACT archives, BASE_DIR data00.p-data03.p and
// MBOP.mpg (extract.sh's output/react and output/mb, or an installed game).
// Prints sizes and counts only; no entry names.

import { openSync, readSync, closeSync, statSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { MANIFEST, BASE_DIR, entryKey } from '../lib/manifest.js';
import { decodePTable, pEntryCount, pTableBytes, checkPTable } from '../lib/pfile.js';
import { trimPlan, OffsetMap } from '../lib/ptrim.js';

const [reactDir, baseDir, ...traces] = process.argv.slice(2);
if (!reactDir || !baseDir) {
  console.error('usage: node web/tools/check-trim.mjs REACT_DIR BASE_DIR [TRACE...]');
  process.exit(2);
}

function readAt(path, off, len) {
  const fd = openSync(path, 'r');
  try {
    const b = Buffer.alloc(len);
    const n = readSync(fd, b, 0, len, off);
    return new Uint8Array(b.buffer, b.byteOffset, n);
  } finally { closeSync(fd); }
}

const archives = [];
let total = 0;
let stored = 0;
for (const e of MANIFEST) {
  const path = join(e.dir === BASE_DIR ? baseDir : reactDir, e.name);
  const size = statSync(path).size;
  total += size;
  if (e.kind !== 'p') { stored += size; continue; }
  const count = pEntryCount(readAt(path, 0, 8));
  const table = decodePTable(readAt(path, 0, pTableBytes(count)));
  const check = checkPTable(table, size);
  if (!check.ok) { console.error(`${e.name}: table check failed: ${check.errors.join('; ')}`); process.exit(1); }
  archives.push({ key: entryKey(e), name: e.name, lookup: e.lookup, table, size, path });
}
const plan = trimPlan(archives);

const fmt = (n) => n.toLocaleString('en-US');
console.log(`${'archive'.padEnd(9)} ${'size'.padStart(13)} ${'readable entries'.padStart(17)} ${'readable bytes'.padStart(15)} ${'stored'.padStart(13)} segments`);
for (const a of archives) {
  const p = plan.get(a.key);
  const st = p ? p.storedSize : a.size;
  stored += st;
  console.log(`${a.name.padEnd(9)} ${fmt(a.size).padStart(13)} ${(p ? `${p.readable}/${p.entries}` : 'whole').padStart(17)} ${(p ? fmt(p.readableBytes) : '').padStart(15)} ${fmt(st).padStart(13)} ${p && p.segments ? p.segments.length : 'whole'}`);
}
console.log(`import set ${fmt(total)} bytes, stored ${fmt(stored)} bytes (${(100 * stored / total).toFixed(1)} %)`);

if (traces.length) {
  const maps = new Map(archives.map((a) => [a.name.toLowerCase(), new OffsetMap(plan.get(a.key) ? plan.get(a.key).segments : null, a.size)]));
  let reads = 0;
  let bad = 0;
  for (const t of traces) {
    for (const line of readFileSync(t, 'latin1').split('\n')) {
      const f = line.split('\t');
      if (f[1] !== 'read' && f[1] !== 'view') continue;
      const map = maps.get(f[2].split('\\').pop().toLowerCase());
      if (!map) continue;
      const off = Number(f[3]);
      const n = Number(f[4]);
      if (!n) continue;
      reads++;
      if (!map.covers(off, off + n)) {
        if (bad++ < 10) console.log(`NOT STORED: ${t}: ${line}`);
      }
    }
  }
  console.log(`${traces.length} trace(s): ${fmt(reads)} archive reads and views, ${bad} not covered by the stored copies`);
  if (bad) process.exit(1);
}
