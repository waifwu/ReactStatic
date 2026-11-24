// A small invented file set for trimmed storage (lib/ptrim.js): archives with
// lookup roles whose entry names overlap the way the real ones do. Nothing here
// comes from the game. Runs in Node and in browsers.

import { buildP, fakeBytes } from './gen-p.js';
import { decodePTable, pEntryCount, pTableBytes } from '../../lib/pfile.js';
import { sha256Hex } from '../../lib/sha256.js';
import { trimPlan } from '../../lib/ptrim.js';
import { REACT_DIR, BASE_DIR } from '../../lib/manifest.js';

const ent = (name, size, seed) => ({ name, data: fakeBytes(size, seed) });

/**
 * Returns { manifest, files: [{ dir, name, bytes }] }. What each archive's entries
 * are for (the expected outcome is in the names' comments):
 *   A1.p  main slot 1   X.BIN, Y.BIN, a zero-size ZERO.BIN
 *   A2.p  main slot 2   x.bin (hidden by A1's X.BIN, case-insensitive), ZERO.BIN (kept:
 *                       a zero-size entry hides nothing), W.BIN, DIR\V.BIN (never
 *                       requested: requests are cut at the last backslash)
 *   B1.p  main slot 11  Y.BIN (hidden), Q.BIN
 *   M1.p  bgm slot 2    PAD (not NN.MP3: never asked for, but partly kept as the lead-in
 *                       of 01.MP3, which starts past 64 KB), 01.MP3, 02.MP3
 *   M2.p  bgm slot 4    01.MP3 (hidden), 03.MP3, 00 (not NN.MP3)
 *   N.p   none          two entries; only the table is kept
 * `variant: 'poorA1'` builds A1.p without X.BIN, to test copies trimmed against
 * another A1.
 */
export function makeTrimSet({ variant = null } = {}) {
  const archives = [
    { dir: REACT_DIR, name: 'A1.p', lookup: { table: 'main', slot: 1 }, entries: variant === 'poorA1'
      ? [ent('Y.BIN', 2000, 2), ent('ZERO.BIN', 0, 3)]
      : [ent('X.BIN', 1000, 1), ent('Y.BIN', 2000, 2), ent('ZERO.BIN', 0, 3)] },
    { dir: REACT_DIR, name: 'A2.p', lookup: { table: 'main', slot: 2 }, entries: [ent('x.bin', 3000, 4), ent('ZERO.BIN', 500, 5), ent('W.BIN', 1200, 6), ent('DIR\\V.BIN', 800, 7)] },
    { dir: BASE_DIR, name: 'B1.p', lookup: { table: 'main', slot: 11 }, entries: [ent('Y.BIN', 2500, 8), ent('Q.BIN', 900, 9)] },
    { dir: REACT_DIR, name: 'M1.p', lookup: { table: 'bgm', slot: 2 }, flags: 1, entries: [ent('PAD', 70000, 10), ent('01.MP3', 5000, 11), ent('02.MP3', 4000, 12)] },
    { dir: BASE_DIR, name: 'M2.p', lookup: { table: 'bgm', slot: 4 }, flags: 1, entries: [ent('01.MP3', 6000, 13), ent('03.MP3', 3000, 14), ent('00', 700, 15)] },
    { dir: BASE_DIR, name: 'N.p', lookup: { table: 'none' }, entries: [ent('Z1', 4000, 16), ent('Z2', 1000, 17)] },
  ];
  const files = archives.map((a) => ({ dir: a.dir, name: a.name, bytes: buildP(a.entries, { flags: a.flags || 0 }) }));
  const manifest = archives.map((a, i) => Object.freeze({
    dir: a.dir, name: a.name, size: files[i].bytes.length, sha256: sha256Hex(files[i].bytes),
    kind: 'p', entries: a.entries.length, flags: a.flags || 0, lookup: a.lookup, hashPolicy: 'advisory',
  }));
  return { manifest, files };
}

export function tableOf(bytes) {
  return decodePTable(bytes.subarray(0, pTableBytes(pEntryCount(bytes.subarray(0, 8)))));
}

/** The trim plan for a set, from its own bytes (what the import worker computes). */
export function planOf(set) {
  return trimPlan(set.manifest.map((e, i) => ({ key: `${e.dir}/${e.name}`, lookup: e.lookup, table: tableOf(set.files[i].bytes), size: e.size })));
}

/** The stored copy and completion record the import worker writes for one file of the set. */
export function storedCopy(set, i, plan = planOf(set)) {
  const e = set.manifest[i];
  const bytes = set.files[i].bytes;
  const p = plan.get(`${e.dir}/${e.name}`);
  if (!p || !p.segments) return { stored: bytes, record: { size: bytes.length, storedSize: bytes.length, sha256: e.sha256, status: 'ok' } };
  const stored = new Uint8Array(p.storedSize);
  let at = 0;
  for (const [v, len] of p.segments) { stored.set(bytes.subarray(v, v + len), at); at += len; }
  return {
    stored,
    record: { size: bytes.length, storedSize: stored.length, sha256: e.sha256, storedSha256: sha256Hex(stored), segments: p.segments, status: 'ok' },
  };
}
