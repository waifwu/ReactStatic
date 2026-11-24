// Node tests for trimmed archive storage: lib/ptrim.js, and lib/vfs.js reading
// trimmed copies (in-memory OPFS fake). The import worker's side runs on real
// OPFS in tests/browser.
import { test } from 'node:test';
import assert from 'node:assert/strict';

import { readableEntries, keepRanges, trimPlan, OffsetMap, coverageProblems, mergeRanges, VIEW_ALIGN } from '../../lib/ptrim.js';
import { mountGameFs } from '../../lib/vfs.js';
import { entryKey } from '../../lib/manifest.js';
import { FakeDirHandle, putFile } from '../fixtures/fake-opfs.js';
import { makeTrimSet, tableOf, planOf, storedCopy } from '../fixtures/trim-set.js';

const names = (set, name, idx) => [...idx].map((i) => tableOf(set.files.find((f) => f.name === name).bytes).entries[i].name).sort();
const archivesOf = (set, drop = []) => set.manifest.map((e, i) => ({
  key: entryKey(e), lookup: e.lookup, size: e.size, table: drop.includes(e.name) ? null : tableOf(set.files[i].bytes),
}));

test('readable entries follow the search order, case-insensitively, with the zero-size and music rules', () => {
  const set = makeTrimSet();
  const r = readableEntries(archivesOf(set));
  const get = (n) => names(set, n, r.get(entryKey(set.manifest.find((e) => e.name === n))));
  assert.deepEqual(get('A1.p'), ['X.BIN', 'Y.BIN', 'ZERO.BIN']);
  assert.deepEqual(get('A2.p'), ['W.BIN', 'ZERO.BIN']); // x.bin hidden; DIR\V.BIN never requested
  assert.deepEqual(get('B1.p'), ['Q.BIN']);
  assert.deepEqual(get('M1.p'), ['01.MP3', '02.MP3']);
  assert.deepEqual(get('M2.p'), ['03.MP3']);
  assert.deepEqual(get('N.p'), []);
});

test('an archive that is not available counts as empty: later archives keep more', () => {
  const set = makeTrimSet();
  const r = readableEntries(archivesOf(set, ['A1.p']));
  assert.equal(r.has(entryKey(set.manifest[0])), false);
  assert.deepEqual(names(set, 'A2.p', r.get(entryKey(set.manifest[1]))), ['W.BIN', 'ZERO.BIN', 'x.bin']);
  assert.deepEqual(names(set, 'B1.p', r.get(entryKey(set.manifest[2]))), ['Q.BIN', 'Y.BIN']);
});

test('kept ranges: table, readable entries, and the 64 KB lead-in of music entries', () => {
  const set = makeTrimSet();
  const plan = planOf(set);
  const m1 = set.manifest[3];
  const t = tableOf(set.files[3].bytes);
  const p = plan.get(entryKey(m1));
  const mp3 = t.entries[1];
  assert.ok(mp3.offset > VIEW_ALIGN, 'fixture: 01.MP3 must start past 64 KB');
  // [0, table end) and [64 KB, end of 02.MP3): the lead-in joins the two music entries.
  assert.deepEqual(p.ranges, [[0, 8 + 3 * 0x44], [VIEW_ALIGN, m1.size]]);
  const map = new OffsetMap(p.segments, m1.size);
  assert.ok(map.covers(Math.floor(mp3.offset / VIEW_ALIGN) * VIEW_ALIGN, mp3.offset + mp3.size), 'the music view is stored');
  // data03-style archive: only the table
  assert.deepEqual(plan.get(entryKey(set.manifest[5])).ranges, [[0, 8 + 2 * 0x44]]);
  // an archive that keeps everything is stored whole
  assert.equal(plan.get(entryKey(set.manifest[0])).segments, null);
  assert.deepEqual(keepRanges({ lookup: { table: 'main' }, table: t, size: m1.size }, new Set()), [[0, 8 + 3 * 0x44]]);
  assert.deepEqual(mergeRanges([[5, 9], [0, 3], [3, 4], [8, 12], [20, 20]]), [[0, 4], [5, 12]]);
});

test('OffsetMap maps virtual ranges onto the stored copy', () => {
  const m = new OffsetMap([[0, 10], [20, 5], [40, 10]], 60);
  assert.equal(m.storedSize, 25);
  assert.deepEqual(m.span(5, 45), { s0: 5, s1: 20, pieces: [{ v0: 5, v1: 10, s0: 5 }, { v0: 20, v1: 25, s0: 10 }, { v0: 40, v1: 45, s0: 15 }] });
  assert.deepEqual(m.span(12, 18), { s0: 0, s1: 0, pieces: [] });
  assert.deepEqual(m.span(55, 70).pieces, []);
  assert.ok(m.covers(20, 25) && m.covers(41, 50) && !m.covers(9, 21) && !m.covers(50, 51));
  assert.ok(new OffsetMap(null, 7).covers(0, 7));
  assert.throws(() => new OffsetMap([[0, 10], [5, 10]], 60), RangeError);
  assert.throws(() => new OffsetMap([[50, 20]], 60), RangeError);
});

test('coverage problems: a copy trimmed against a richer archive than the one stored now', () => {
  const rich = makeTrimSet();
  const poor = makeTrimSet({ variant: 'poorA1' });
  const stored = new Map(rich.manifest.map((e, i) => [entryKey(e), storedCopy(rich, i).record.segments || null]));
  assert.deepEqual(coverageProblems(planOf(rich), stored), []);
  // A1.p replaced by a copy without X.BIN: A2.p's x.bin is readable now but was not stored.
  const now = planOf({ manifest: [poor.manifest[0], ...rich.manifest.slice(1)], files: [poor.files[0], ...rich.files.slice(1)] });
  const bad = coverageProblems(now, stored);
  assert.deepEqual(bad.map((b) => b.key), [entryKey(rich.manifest[1])]);
});

async function trimmedRoot(set, { files = set.files.map((f, i) => i) } = {}) {
  const root = new FakeDirHandle('mbr');
  const plan = planOf(set);
  const records = {};
  for (const i of files) {
    const { stored, record } = storedCopy(set, i, plan);
    await putFile(root, ['game', set.files[i].dir, set.files[i].name], stored);
    records[entryKey(set.manifest[i])] = record;
  }
  await putFile(root, ['import-state.json'], new TextEncoder().encode(JSON.stringify({ version: 1, files: records })));
  return root;
}

for (const mode of ['async', 'sync']) {
  test(`${mode}: trimmed copies read exactly like the originals wherever the game can read`, async () => {
    const set = makeTrimSet();
    const plan = planOf(set);
    const root = await trimmedRoot(set);
    const fs = await mountGameFs({ rootHandle: root, mode, manifest: set.manifest, blockSize: 4096, cacheBytes: mode === 'async' ? 16384 : 0, autoFlushMs: null });
    assert.equal(fs.info.trimmed, 5); // A2, B1, M1, M2 and N (table only) are trimmed; A1 keeps everything and is whole
    for (const [i, e] of set.manifest.entries()) {
      const src = set.files[i].bytes;
      const path = `C:\\${e.dir}\\${e.name}`;
      assert.equal(fs.size(path), src.length, `${e.name}: the game sees the original size`);
      for (const [s, end] of plan.get(entryKey(e)).ranges) {
        assert.deepEqual(await fs.readAt(path, s, end - s), src.subarray(s, end), `${e.name} [${s}, ${end})`);
        // small reads at both ends and in the middle, through the cache
        for (const at of [s, Math.floor((s + end) / 2), Math.max(s, end - 7)]) {
          const n = Math.min(7, end - at);
          assert.deepEqual(await fs.readAt(path, at, n), src.subarray(at, at + n));
        }
      }
    }
    assert.equal(fs.info.gapReads, 0);
    // A dropped entry (A2's x.bin) reads as zeros and is reported.
    const a2 = tableOf(set.files[1].bytes).entries[0];
    const got = await fs.readAt('C:\\ReACT\\A2.p', a2.offset, 16);
    assert.deepEqual(got, new Uint8Array(16));
    assert.equal(fs.info.gapReads, 1);
    assert.deepEqual(fs.info.gapReadList[0], { file: 'react/a2.p', offset: a2.offset, length: 16 });
    await fs.unmount();
  });
}

test('mount refuses copies trimmed against a different archive searched before them', async () => {
  const rich = makeTrimSet();
  const poor = makeTrimSet({ variant: 'poorA1' });
  const root = await trimmedRoot(rich);
  // Replace A1.p with the poorer copy, stored whole, as a later import would.
  await putFile(root, ['game', 'ReACT', 'A1.p'], poor.files[0].bytes);
  const state = { version: 1, files: {} };
  const plan = planOf(rich);
  rich.manifest.forEach((e, i) => { state.files[entryKey(e)] = storedCopy(rich, i, plan).record; });
  state.files[entryKey(rich.manifest[0])] = { size: poor.files[0].bytes.length, storedSize: poor.files[0].bytes.length, sha256: poor.manifest[0].sha256, status: 'ok' };
  await putFile(root, ['import-state.json'], new TextEncoder().encode(JSON.stringify(state)));
  const manifest = [poor.manifest[0], ...rich.manifest.slice(1)];
  await assert.rejects(mountGameFs({ rootHandle: root, manifest, autoFlushMs: null }), (e) => e.code === 'ENOENT' && /A2\.p/.test(e.message));
});

test('a record whose segments do not match the stored size hides the file', async () => {
  const set = makeTrimSet();
  const root = await trimmedRoot(set);
  const plan = planOf(set);
  const state = { version: 1, files: {} };
  set.manifest.forEach((e, i) => { state.files[entryKey(e)] = storedCopy(set, i, plan).record; });
  const k = entryKey(set.manifest[1]);
  state.files[k] = { ...state.files[k], segments: [[0, 10]] };
  await putFile(root, ['import-state.json'], new TextEncoder().encode(JSON.stringify(state)));
  await assert.rejects(mountGameFs({ rootHandle: root, manifest: set.manifest, autoFlushMs: null }), (e) => e.code === 'ENOENT' && /A2\.p/.test(e.message));
});

test('trimPlan totals', () => {
  const set = makeTrimSet();
  const plan = trimPlan(archivesOf(set));
  const total = [...plan.values()].reduce((s, p) => s + p.storedSize, 0);
  const whole = set.manifest.reduce((s, e) => s + e.size, 0);
  assert.ok(total < whole);
  for (const p of plan.values()) assert.equal(p.storedSize, p.ranges.reduce((s, [a, b]) => s + b - a, 0));
});
