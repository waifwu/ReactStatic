// Node tests for the pure modules: node --test web/tests/node/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';

import { Sha256, sha256Hex } from '../../lib/sha256.js';
import { decodePTable, checkPTable, checkPArchive, pEntryCount, pMaxCount, P_KEY } from '../../lib/pfile.js';
import { MANIFEST, MANIFEST_TOTAL_BYTES, matchCandidates, verifyEntry, diffStored, entryKey } from '../../lib/manifest.js';
import { normalizeWinPath, resolveWinPath, matchWildcard, splitPattern } from '../../lib/paths.js';
import { BlockCache, blockSpan, blockBounds } from '../../lib/blockcache.js';
import { writeZip, readZip, safeZipPath, crc32, ZipError } from '../../lib/zip.js';
import { buildP, sampleP, corrupt, fakeBytes } from '../fixtures/gen-p.js';

// ------------------------------------------------------------ SHA-256

test('sha256 matches node:crypto for many lengths and chunkings', () => {
  for (const len of [0, 1, 55, 56, 63, 64, 65, 119, 120, 127, 128, 1000, 4097]) {
    const data = fakeBytes(len, len + 1);
    const ref = createHash('sha256').update(data).digest('hex');
    assert.equal(sha256Hex(data), ref, `len ${len}`);
    for (const step of [1, 3, 63, 64, 65, 500]) {
      const h = new Sha256();
      for (let i = 0; i < len; i += step) h.update(data.subarray(i, i + step));
      assert.equal(h.hex(), ref, `len ${len} step ${step}`);
    }
  }
});

test('sha256 known vector "abc"', () => {
  assert.equal(sha256Hex(new TextEncoder().encode('abc')), 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad');
});

test('sha256 rejects update after digest', () => {
  const h = new Sha256(); h.hex();
  assert.throws(() => h.update(new Uint8Array(1)));
});

// ------------------------------------------------------------ .p decoder

test('.p round trip: names, offsets, sizes', () => {
  const entries = [
    { name: 'a.txt', data: fakeBytes(10, 1) },
    { name: 'dir\\b.wav', data: fakeBytes(0, 2) },
    { name: 'C'.repeat(58), data: fakeBytes(300, 3) },
  ];
  const p = buildP(entries, { flags: 1 });
  const t = decodePTable(p);
  assert.equal(t.flags, 1);
  assert.equal(t.count, 3);
  assert.deepEqual(t.entries.map((e) => e.name), entries.map((e) => e.name));
  assert.equal(t.entries[0].offset, 8 + 3 * 0x44);
  assert.deepEqual(t.entries.map((e) => e.size), [10, 0, 300]);
  const c = checkPTable(t, p.length);
  assert.equal(c.ok, true, c.errors.join());
  assert.equal(c.sumSizes + c.tableEnd, p.length);
  assert.equal(c.contiguous, true);
});

test('.p count decoding is unsigned', () => {
  const h = new Uint8Array(8);
  new DataView(h.buffer).setUint32(4, (0xffffffff ^ P_KEY) >>> 0, true);
  assert.equal(pEntryCount(h), 0xffffffff);
  assert.equal(pMaxCount(8 + 0x44 * 3), 3);
  assert.equal(pMaxCount(3), 0);
});

const readerFor = (bytes) => (o, l) => bytes.subarray(o, o + l);

test('.p self-check passes on valid synthetic archives', async () => {
  for (const n of [1, 2, 17, 200]) {
    const p = sampleP(n, { seed: n });
    const r = await checkPArchive(readerFor(p), p.length);
    assert.equal(r.ok, true, `${n}: ${r.errors}`);
    assert.equal(r.count, n);
  }
});

test('.p self-check catches each corruption', async () => {
  const good = sampleP(6);
  const expect = {
    truncated: /past|outside|ends at/,
    trailing: /ends at .* file size/,
    badCount: /holds at most/,
    countPlusOne: /outside|order|gaps|ends at/,
    overlap: /gaps or overlap|order/,
    gap: /gaps|ends at/,
    intoTable: /outside the data area/,
    headerOnly: /holds at most|empty|ends at/,
    tiny: /shorter than the 8-byte header/,
    empty: /empty/,
  };
  for (const [name, fn] of Object.entries(corrupt)) {
    const bad = fn(good);
    const r = await checkPArchive(readerFor(bad), bad.length);
    assert.equal(r.ok, false, `${name} should fail`);
    assert.match(r.errors.join(' | '), expect[name], `${name}: ${r.errors}`);
  }
});

test('.p decodeP rejects a table larger than the bytes given', () => {
  const p = sampleP(4);
  assert.throws(() => decodePTable(p.subarray(0, 20)), /table needs/);
});

// ------------------------------------------------------------ manifest

test('manifest totals match plan §1.2', () => {
  assert.equal(MANIFEST.length, 16);
  assert.equal(MANIFEST_TOTAL_BYTES, 2052671639 + 585728); // 15 data files + mbr.exe
  const exe = MANIFEST.find((e) => e.name === 'mbr.exe');
  assert.equal(exe.size, 585728);
  assert.equal(exe.sha256, '2dbfbf2fc32042cce18208c77373e716eebaca7dd487337f773972116691a9aa');
  assert.equal(exe.hashPolicy, 'required');
  assert.ok(MANIFEST.filter((e) => e.kind === 'p').every((e) => e.hashPolicy === 'advisory'));
  assert.equal(MANIFEST.filter((e) => e.kind === 'p').length, 14);
  assert.equal(new Set(MANIFEST.map((e) => e.name.toLowerCase())).size, 16);
});

test('matchCandidates: case-insensitive, prefers manifest size, reports others', () => {
  const c = (name, size, path) => ({ name, size, path, ref: path });
  const { matches, ignored } = matchCandidates(MANIFEST, [
    c('MBR.EXE', 548864, 'disc/MBR.EXE'),
    c('mbr.exe', 585728, 'patch/mbr.exe'),
    c('00.P', 112813273, 'react/00.P'),
    c('01.p', 5, 'react/01.p'),
    c('readme.txt', 10, 'react/readme.txt'),
    c('05.p', 711140, 'react/05.p'),
    c('05.p', 711140, 'patch/05.p'),
  ]);
  assert.equal(ignored, 1);
  const by = Object.fromEntries(matches.map((m) => [m.entry.name, m]));
  assert.equal(by['mbr.exe'].candidate.path, 'patch/mbr.exe');
  assert.match(by['mbr.exe'].rejected[0].reason, /expected 585,728 B, found 548,864 B.*disc exe/);
  assert.equal(by['00.p'].candidate.path, 'react/00.P');
  assert.equal(by['01.p'].candidate, null);
  assert.match(by['01.p'].rejected[0].reason, /wrong size: expected 371,600,936 B .* found 5 B/);
  assert.equal(by['05.p'].candidate.path, 'react/05.p');
  assert.match(by['05.p'].rejected[0].reason, /duplicate/);
  assert.equal(by['02.p'].candidate, null);
  assert.equal(by['02.p'].rejected.length, 0);
});

test('verifyEntry: exe hash is an error, archive hash a warning', () => {
  const exe = MANIFEST.find((e) => e.name === 'mbr.exe');
  assert.equal(verifyEntry(exe, { size: exe.size, sha256: exe.sha256 }).status, 'ok');
  const bad = verifyEntry(exe, { size: exe.size, sha256: '00'.repeat(32) });
  assert.equal(bad.status, 'error');
  assert.equal(bad.problems[0].check, 'sha256');
  assert.equal(bad.problems[0].expected, exe.sha256);
  const p = MANIFEST.find((e) => e.name === '00.p');
  const okP = { ok: true, errors: [], count: 843 };
  assert.equal(verifyEntry(p, { size: p.size, sha256: p.sha256, pcheck: okP }).status, 'ok');
  assert.equal(verifyEntry(p, { size: p.size, sha256: 'x', pcheck: okP }).status, 'warning');
  assert.equal(verifyEntry(p, { size: p.size, sha256: p.sha256, pcheck: { ok: true, errors: [], count: 5 } }).status, 'warning');
  const wrongSize = verifyEntry(p, { size: 1, pcheck: okP });
  assert.equal(wrongSize.status, 'error');
  assert.match(wrongSize.problems[0].expected, /112,813,273/);
  assert.equal(verifyEntry(p, { size: p.size, pcheck: { ok: false, errors: ['last entry ends at 1'], count: 1 } }).status, 'error');
  assert.equal(verifyEntry(p, { size: p.size }).status, 'error'); // table not checked
});

test('diffStored: missing, extra, present (case-insensitive)', () => {
  const stored = [
    { dir: 'ReACT', name: 'MBR.exe', size: 1 },
    { dir: 'ReACT', name: 'junk.bin', size: 2 },
    { dir: 'MeltyBlood', name: 'data00.p', size: 3 },
  ];
  const d = diffStored(MANIFEST, stored);
  assert.deepEqual(d.present.map((p) => entryKey(p.entry)), ['ReACT/mbr.exe', 'MeltyBlood/data00.p']);
  assert.deepEqual(d.extra.map((x) => x.name), ['junk.bin']);
  assert.equal(d.missing.length, 14);
});

// ------------------------------------------------------------ paths

test('normalizeWinPath: relative, absolute, dots, slashes', () => {
  const n = (p, cwd) => { const r = normalizeWinPath(p, cwd); return `${r.drive}:\\${r.parts.join('\\')}`; };
  assert.equal(n('.\\cfg.cfg'), 'C:\\ReACT\\cfg.cfg');
  assert.equal(n('replay/vs00_0.rpd'), 'C:\\ReACT\\replay\\vs00_0.rpd');
  assert.equal(n('C:/MeltyBlood//data00.p'), 'C:\\MeltyBlood\\data00.p');
  assert.equal(n('..\\MeltyBlood\\.\\MBOP.mpg'), 'C:\\MeltyBlood\\MBOP.mpg');
  assert.equal(n('\\ReACT\\00.p'), 'C:\\ReACT\\00.p');
  assert.equal(n('..\\..\\..\\x'), 'C:\\x');
  assert.equal(n('c:cfg.cfg'), 'C:\\ReACT\\cfg.cfg');
  assert.equal(n('D:foo'), 'D:\\foo');
  assert.equal(n('cfg.cfg. '), 'C:\\ReACT\\cfg.cfg');
  assert.throws(() => normalizeWinPath('\\\\server\\share'), /UNC/);
  assert.throws(() => normalizeWinPath('a*b'), /invalid/);
  assert.throws(() => normalizeWinPath(''), /empty/);
  assert.doesNotThrow(() => normalizeWinPath('replay\\*.RPD', undefined, { allowWildcards: true }));
});

test('resolveWinPath: mounts, case folding, outside', () => {
  const r = resolveWinPath('c:\\react\\REPLAY\\Vs00_0.RPD');
  assert.equal(r.mount.dir, 'ReACT');
  assert.deepEqual(r.rel, ['REPLAY', 'Vs00_0.RPD']);
  assert.equal(r.key, 'react/replay/vs00_0.rpd');
  assert.equal(resolveWinPath('C:\\MELTYBLOOD\\Data00.P').key, 'meltyblood/data00.p');
  assert.equal(resolveWinPath('C:\\ReACT').key, 'react');
  assert.equal(resolveWinPath('C:\\Windows\\x.dll'), null);
  assert.equal(resolveWinPath('C:\\ReACTX\\a'), null);
  const custom = resolveWinPath('D:\\Games\\MB\\data01.p', { mounts: [{ path: 'D:\\Games\\MB', dir: 'MeltyBlood' }], cwd: 'D:\\Games\\MB' });
  assert.equal(custom.key, 'meltyblood/data01.p');
});

test('matchWildcard: FindFirstFile semantics', () => {
  assert.ok(matchWildcard('*.RPD', 'vs00_0.rpd'));
  assert.ok(matchWildcard('*.rpd', '_1.RPD'));
  assert.ok(!matchWildcard('*.RPD', 'vs00_0.rpdx'));
  assert.ok(matchWildcard('*', 'anything'));
  assert.ok(matchWildcard('*.*', 'noext'));
  assert.ok(matchWildcard('vs??_?.rpd', 'VS12_3.RPD'));
  assert.ok(!matchWildcard('vs??_?.rpd', 'VS1_3.RPD'));
  assert.ok(matchWildcard('*.', 'noext'));
  assert.ok(!matchWildcard('*.', 'has.ext'));
  assert.ok(matchWildcard('a*b*c', 'aXXbYYc'));
  assert.ok(!matchWildcard('a*b*c', 'aXXbYY'));
  assert.ok(matchWildcard('cfg.*', 'cfg'));
});

test('splitPattern', () => {
  assert.deepEqual(splitPattern('.\\replay\\*.RPD'), { dir: '.\\replay', pattern: '*.RPD' });
  assert.deepEqual(splitPattern('*.cfg'), { dir: '.', pattern: '*.cfg' });
  assert.deepEqual(splitPattern('C:*.p'), { dir: 'C:', pattern: '*.p' });
});

// ------------------------------------------------------------ block cache

test('blockSpan and blockBounds arithmetic', () => {
  const B = 1024;
  assert.deepEqual(blockSpan(0, 1, 5000, B), { first: 0, last: 0, start: 0, end: 1 });
  assert.deepEqual(blockSpan(1023, 2, 5000, B), { first: 0, last: 1, start: 1023, end: 1025 });
  assert.deepEqual(blockSpan(4000, 5000, 5000, B), { first: 3, last: 4, start: 4000, end: 5000 });
  assert.equal(blockSpan(5000, 10, 5000, B), null);
  assert.equal(blockSpan(9000, 10, 5000, B), null);
  assert.equal(blockSpan(10, 0, 5000, B), null);
  assert.deepEqual(blockBounds(4, 5000, B), { start: 4096, end: 5000 });
  assert.throws(() => blockSpan(-1, 1, 10, B));
});

test('BlockCache: copyOut across blocks, LRU eviction, bypass', () => {
  const B = 16;
  const file = fakeBytes(100, 3);
  const c = new BlockCache({ blockSize: B, maxBytes: 4 * B });
  const fill = (span) => { for (const i of c.missing(1, span)) { const b = blockBounds(i, file.length, B); c.put(1, i, file.slice(b.start, b.end)); } };
  const span = blockSpan(10, 30, file.length, B);
  assert.deepEqual(c.missing(1, span), [0, 1, 2]);
  fill(span);
  const dst = new Uint8Array(30);
  assert.equal(c.copyOut(1, span, dst), 30);
  assert.deepEqual(dst, file.subarray(10, 40));
  // EOF: last block is short
  const tail = blockSpan(90, 50, file.length, B);
  fill(tail);
  const t = new Uint8Array(50);
  assert.equal(c.copyOut(1, tail, t), 10);
  assert.deepEqual(t.subarray(0, 10), file.subarray(90));
  // capacity 4 blocks: blocks 0,1,2,5,6 inserted -> oldest (0) evicted
  assert.equal(c.map.size, 4);
  assert.equal(c.stats.evictions, 1);
  assert.deepEqual(c.missing(1, blockSpan(0, 1, 100, B)), [0]);
  // a read spanning more than half the cache bypasses it
  assert.equal(c.shouldBypass(blockSpan(0, 3 * B, 100, B)), true);
  assert.equal(c.shouldBypass(blockSpan(0, 2 * B, 100, B)), false);
  assert.throws(() => new BlockCache({ blockSize: 1000 }), /power of two/);
});

test('BlockCache: filling a partly cached span never evicts blocks of that span', () => {
  // Regression: found reading the real archives. Block 11 cached but least
  // recently used, blocks 12..18 missing, cache full: filling 12..18 evicted 11.
  const B = 16;
  const file = fakeBytes(64 * B, 5);
  const c = new BlockCache({ blockSize: B, maxBytes: 16 * B });
  const fill = (span) => { for (const i of c.missing(1, span)) { const b = blockBounds(i, file.length, B); c.put(1, i, file.slice(b.start, b.end)); } };
  fill(blockSpan(11 * B, 1, file.length, B)); // block 11 first: oldest
  for (let i = 30; i < 45; i++) fill(blockSpan(i * B, 1, file.length, B)); // cache now full, 11 at the LRU end
  const span = blockSpan(11 * B, 8 * B, file.length, B); // blocks 11..18
  fill(span);
  const dst = new Uint8Array(8 * B);
  assert.equal(c.copyOut(1, span, dst), 8 * B);
  assert.deepEqual(dst, file.subarray(11 * B, 19 * B));
});

// ------------------------------------------------------------ zip

test('zip round trip (stored) and CRC', async () => {
  assert.equal(crc32(new TextEncoder().encode('123456789')), 0xcbf43926);
  const files = [
    { path: 'ReACT/', data: null },
    { path: 'ReACT/replay/', data: null },
    { path: 'ReACT/cfg.cfg', data: fakeBytes(5000, 1) },
    { path: 'ReACT/replay/vs00_0.rpd', data: fakeBytes(300, 2) },
    { path: 'ReACT/empty.txt', data: new Uint8Array(0) },
  ];
  const z = writeZip(files);
  const back = await readZip(z);
  assert.deepEqual(back.map((e) => e.path), files.map((f) => f.path));
  assert.deepEqual(back[2].data, files[2].data);
  assert.deepEqual(back[4].data, new Uint8Array(0));
  const broken = z.slice(); broken[200] ^= 0xff; // flip a byte inside cfg.cfg data (starts at 122)
  await assert.rejects(readZip(broken), /CRC/);
  await assert.rejects(readZip(new Uint8Array(100)), /not a zip/);
});

test('zip reader rejects unsafe paths', () => {
  for (const bad of ['../x', '/abs', 'C:/x', 'a\\b', 'a/../b', 'a//b', './a']) assert.throws(() => safeZipPath(bad), ZipError, bad);
  assert.equal(safeZipPath('ReACT/replay/'), 'ReACT/replay/');
});

test('zip reader handles deflate entries with data descriptors (zip -fd style)', async () => {
  const { execFileSync } = await import('node:child_process');
  const { mkdtempSync, writeFileSync, readFileSync, mkdirSync } = await import('node:fs');
  const { join } = await import('node:path');
  const { tmpdir } = await import('node:os');
  const d = mkdtempSync(join(tmpdir(), 'mbzip-'));
  mkdirSync(join(d, 'ReACT/replay'), { recursive: true });
  const text = new TextEncoder().encode('x'.repeat(20000));
  writeFileSync(join(d, 'ReACT/replay/vs01_0.rpd'), text);
  let made = false;
  try {
    // -fd: force data descriptors; streaming input (-) also forces them
    execFileSync('sh', ['-c', `cd "${d}" && zip -q -r -fd out.zip ReACT`]);
    made = true;
  } catch { /* zip(1) not installed: skip */ }
  if (!made) return;
  const entries = await readZip(new Uint8Array(readFileSync(join(d, 'out.zip'))));
  const f = entries.find((e) => e.path === 'ReACT/replay/vs01_0.rpd');
  assert.deepEqual(f.data, text);
});

test('zip written by writeZip passes unzip -t', async () => {
  const { execFileSync } = await import('node:child_process');
  const { mkdtempSync, writeFileSync } = await import('node:fs');
  const { join } = await import('node:path');
  const { tmpdir } = await import('node:os');
  const d = mkdtempSync(join(tmpdir(), 'mbzip-'));
  const z = writeZip([{ path: 'ReACT/', data: null }, { path: 'ReACT/cfg.cfg', data: fakeBytes(1000, 4) }]);
  writeFileSync(join(d, 'x.zip'), z);
  let out;
  try { out = execFileSync('unzip', ['-t', join(d, 'x.zip')]).toString(); } catch (e) { if (e.code === 'ENOENT') return; throw e; }
  assert.match(out, /No errors detected/);
});
