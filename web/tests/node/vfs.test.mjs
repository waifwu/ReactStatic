// Node tests for lib/vfs.js against the in-memory OPFS fake.
// The same behaviours are exercised on real OPFS in tests/browser.
import { test } from 'node:test';
import assert from 'node:assert/strict';

import { mountGameFs, VfsError, NeedsAsync } from '../../lib/vfs.js';
import { entryKey } from '../../lib/manifest.js';
import { writeZip } from '../../lib/zip.js';
import { FakeDirHandle, putFile, readFakeFile } from '../fixtures/fake-opfs.js';
import { makeTestSet } from '../fixtures/test-set.js';

async function makeRoot({ omit = [], partial = [], sharedReadOnly = false } = {}) {
  const root = new FakeDirHandle('mbr', { sharedReadOnly });
  const set = makeTestSet({ scale: 40 });
  const files = {};
  for (const [i, f] of set.files.entries()) {
    const e = set.manifest[i];
    if (omit.includes(f.name)) continue;
    await putFile(root, ['game', f.dir, f.name], f.bytes);
    if (!partial.includes(f.name)) files[entryKey(e)] = { size: f.bytes.length, sha256: e.sha256, status: 'ok' };
  }
  await putFile(root, ['import-state.json'], new TextEncoder().encode(JSON.stringify({ version: 1, files })));
  return { root, set };
}

const bytesOf = (set, name) => set.files.find((f) => f.name === name).bytes;

for (const mode of ['async', 'sync']) {
  test(`${mode}: reads across blocks, at EOF, past EOF, and larger than the cache`, async () => {
    const { root, set } = await makeRoot();
    const fs = await mountGameFs({ rootHandle: root, mode, manifest: set.manifest, blockSize: 256, cacheBytes: 2048, autoFlushMs: null });
    const p01 = bytesOf(set, '01.p');
    assert.ok(p01.length > 4096, 'fixture must exceed the cache');
    assert.deepEqual(await fs.readAt('C:\\ReACT\\01.P', 250, 20), p01.subarray(250, 270));
    assert.deepEqual(await fs.readAt('01.p', p01.length - 5, 100), p01.subarray(p01.length - 5));
    assert.equal((await fs.readAt('01.p', p01.length + 10, 4)).length, 0);
    assert.deepEqual(await fs.readAt('.\\01.p', 0, p01.length), p01); // bypass path
    assert.ok(fs.cache.stats.bypass >= 1);
    const fd = fs.open('c:/meltyblood/DATA00.P');
    const buf = new Uint8Array(1000);
    const d00 = bytesOf(set, 'data00.p');
    assert.equal(await fs.read(fd, buf, 7), 1000);
    assert.deepEqual(buf, d00.subarray(7, 1007));
    // second read of the same range is a cache hit and works synchronously in both modes
    const hits = fs.cache.stats.hits;
    const buf2 = new Uint8Array(1000);
    assert.equal(fs.readSync(fd, buf2, 7), 1000);
    assert.deepEqual(buf2, buf);
    assert.equal(fs.cache.stats.hits, hits + 1);
    if (mode === 'async') {
      assert.throws(() => fs.readSync(fd, new Uint8Array(10), d00.length - 10), NeedsAsync);
      await fs.prefetch('C:\\MeltyBlood\\data00.p', d00.length - 10, 10);
      const t = new Uint8Array(10);
      assert.equal(fs.readSync(fd, t, d00.length - 10), 10);
      assert.deepEqual(t, d00.subarray(d00.length - 10));
    }
    fs.close(fd);
    assert.throws(() => fs.close(fd), (e) => e.code === 'EBADF' && e.win32 === 6);
    await fs.unmount();
  });

  test(`${mode}: stat, size, exists, list with wildcards and case-insensitivity`, async () => {
    const { root, set } = await makeRoot();
    const fs = await mountGameFs({ rootHandle: root, mode, manifest: set.manifest, autoFlushMs: null });
    assert.equal(fs.size('C:\\REACT\\MBR.EXE'), bytesOf(set, 'mbr.exe').length);
    assert.ok(fs.exists('..\\MeltyBlood\\MBOP.MPG'));
    assert.ok(!fs.exists('nothere.p'));
    assert.throws(() => fs.size('nothere.p'), (e) => e.code === 'ENOENT' && e.win32 === 2);
    assert.equal(fs.stat('C:\\ReACT').isDir, true);
    assert.equal(fs.stat('replay').isDir, true); // pre-created (plan §2.6)
    assert.equal(fs.stat('replay').area, 'user');
    const ps = fs.list('C:\\ReACT\\*.P').map((e) => e.name);
    assert.deepEqual(ps, ['00.p', '00ft.p', '01.p', '02.p', '03.p', '04.p', '05.p', '06.p', '07.p', '10.p']);
    assert.ok(fs.list('C:\\ReACT').some((e) => e.name === 'replay' && e.isDir));
    assert.deepEqual(fs.list('C:\\MeltyBlood', 'data0?.p').map((e) => e.name), ['data00.p', 'data01.p', 'data02.p', 'data03.p']);
    assert.throws(() => fs.list('C:\\ReACT\\nope\\*.rpd'), (e) => e.code === 'ENOTDIR' && e.win32 === 3);
    assert.throws(() => fs.stat('C:\\Windows\\system32'), (e) => e.code === 'ENOTDIR');
    await fs.unmount();
  });

  test(`${mode}: user area writes, replays, persistence, imported files untouched`, async () => {
    const { root, set } = await makeRoot();
    let fs = await mountGameFs({ rootHandle: root, mode, manifest: set.manifest, autoFlushMs: null });
    // the game writes vs00_0.rpd, then lists *.RPD
    const fd = fs.open('.\\replay\\vs00_0.rpd', { write: true, create: true, truncate: true });
    assert.equal(fs.writeSync(fd, new Uint8Array([1, 2, 3]), 0), 3);
    assert.equal(fs.writeSync(fd, new Uint8Array([9]), 6), 1); // gap is zero-filled
    fs.close(fd);
    assert.deepEqual(await fs.readAt('replay\\VS00_0.RPD', 0, 100), new Uint8Array([1, 2, 3, 0, 0, 0, 9]));
    assert.deepEqual(fs.list('.\\replay\\*.RPD').map((e) => [e.name, e.size, e.area]), [['vs00_0.rpd', 7, 'user']]);
    fs.writeFile('cfg.cfg', new Uint8Array([7, 7]));
    fs.writeFile('replay\\_1.rpd', new Uint8Array([5]));
    fs.rename('replay\\_1.rpd', 'replay\\vs01_0.rpd');
    assert.ok(!fs.exists('replay\\_1.rpd'));
    fs.unlink('cfg.cfg');
    fs.writeFile('cfg.cfg', new Uint8Array([8]));
    // CREATE_NEW on an existing file
    assert.throws(() => fs.open('cfg.cfg', { write: true, create: true, exclusive: true }), (e) => e.code === 'EEXIST');
    // missing parent folder
    assert.throws(() => fs.open('nofolder\\x.txt', { write: true, create: true }), (e) => e.code === 'ENOTDIR');
    // imported files: open for write allowed, writes refused, never modified
    const g = fs.open('00.p', { write: true });
    assert.throws(() => fs.writeSync(g, new Uint8Array([0]), 0), (e) => e.code === 'EACCES' && e.win32 === 5);
    assert.throws(() => fs.truncate(g, 0), (e) => e.code === 'EACCES');
    fs.close(g);
    assert.throws(() => fs.open('00.p', { write: true, create: true, truncate: true }), (e) => e.code === 'EACCES');
    assert.throws(() => fs.unlink('mbr.exe'), (e) => e.code === 'EACCES');
    assert.throws(() => fs.rename('cfg.cfg', 'mbr.exe', { replace: true }), (e) => e.code === 'EACCES');
    // read-only fd refuses writes
    const ro = fs.open('cfg.cfg');
    assert.throws(() => fs.writeSync(ro, new Uint8Array([1]), 0), (e) => e.code === 'EACCES');
    fs.close(ro);
    await fs.unmount();
    // persisted to OPFS user/, game/ unchanged
    assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', 'replay', 'vs00_0.rpd']), new Uint8Array([1, 2, 3, 0, 0, 0, 9]));
    assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', 'cfg.cfg']), new Uint8Array([8]));
    await assert.rejects(readFakeFile(root, ['user', 'ReACT', 'replay', '_1.rpd']));
    assert.deepEqual(await readFakeFile(root, ['game', 'ReACT', '00.p']), bytesOf(set, '00.p'));
    // remount: user files come back
    fs = await mountGameFs({ rootHandle: root, mode, manifest: set.manifest, autoFlushMs: null });
    assert.deepEqual(await fs.readAt('replay\\vs01_0.rpd', 0, 10), new Uint8Array([5]));
    assert.deepEqual(fs.list('replay\\*.rpd').map((e) => e.name), ['vs00_0.rpd', 'vs01_0.rpd']);
    await fs.unmount();
  });

  test(`${mode}: zip export and import of the user area`, async () => {
    const { root, set } = await makeRoot();
    const fs = await mountGameFs({ rootHandle: root, mode, manifest: set.manifest, autoFlushMs: null });
    fs.writeFile('cfg.cfg', new Uint8Array([1, 2]));
    fs.writeFile('replay\\vs05_1.rpd', new Uint8Array([3]));
    const zip = fs.exportUserZip();
    fs.unlink('cfg.cfg');
    const got = await fs.importUserZip(zip, { replace: true });
    assert.deepEqual(got.sort(), ['ReACT/cfg.cfg', 'ReACT/replay/vs05_1.rpd']);
    assert.deepEqual(await fs.readAt('cfg.cfg', 0, 9), new Uint8Array([1, 2]));
    // entries outside the mounts are rejected as a whole
    const bad = writeZip([{ path: 'Windows/evil.dll', data: new Uint8Array([1]) }, { path: 'ReACT/ok.txt', data: new Uint8Array([1]) }]);
    await assert.rejects(fs.importUserZip(bad), /outside/);
    assert.ok(!fs.exists('ok.txt'));
    const shadow = writeZip([{ path: 'ReACT/00.p', data: new Uint8Array([1]) }]);
    await assert.rejects(fs.importUserZip(shadow), /imported file/);
    // case-folded mount folder name is accepted and mapped to the mount's case
    await fs.importUserZip(writeZip([{ path: 'react/replay/VS09_0.RPD', data: new Uint8Array([4]) }]));
    assert.deepEqual(fs.list('replay\\*.rpd').map((e) => e.name), ['vs05_1.rpd', 'VS09_0.RPD']);
    await fs.unmount();
    assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', 'replay', 'VS09_0.RPD']), new Uint8Array([4]));
  });
}

test('read-ahead: sequential reads take the next blocks in the same fetch; random reads do not; contents unchanged', async () => {
  const { root, set } = await makeRoot();
  const p01 = bytesOf(set, '01.p');
  const run = async (readAhead, offsets, size) => {
    const fs = await mountGameFs({ rootHandle: root, mode: 'async', manifest: set.manifest, blockSize: 256, cacheBytes: 4096, readAhead, autoFlushMs: null });
    let slices = 0;
    for (const g of fs.game.values()) { const f = g.file; const s0 = f.slice.bind(f); f.slice = (...a) => { slices++; return s0(...a); }; }
    for (const o of offsets) assert.deepEqual(await fs.readAt('01.p', o, size), p01.subarray(o, o + size));
    const stats = { ...fs.cache.stats, slices };
    await fs.unmount();
    return stats;
  };
  const seq = Array.from({ length: 40 }, (_, i) => i * 100); // 0..3900 in 100-byte steps: 16 blocks of 256
  const off = await run(0, seq, 100), on = await run(1024, seq, 100);
  assert.ok(on.readAhead > 0, 'no read-ahead on sequential reads');
  assert.ok(on.slices < off.slices, `read-ahead did not save fetches (${on.slices} vs ${off.slices})`);
  const random = [3000, 200, 2600, 900, 3500, 50];
  const r = await run(1024, random, 100);
  assert.equal(r.readAhead || 0, 0, 'read-ahead on reads that do not follow on');
});

test('read-ahead never evicts the blocks a read is copying out (tiny cache)', async () => {
  const { root, set } = await makeRoot();
  const p01 = bytesOf(set, '01.p');
  // 4 blocks of 256: a read of up to 2 blocks is cached (shouldBypass above 2), read-ahead capped at 1
  const fs = await mountGameFs({ rootHandle: root, mode: 'async', manifest: set.manifest, blockSize: 256, cacheBytes: 1024, readAhead: 4096, autoFlushMs: null });
  assert.equal(fs.readAheadBlocks, 1);
  let pos = 10;
  for (let i = 0; i < 60 && pos < p01.length; i++) {
    const n = 100 + ((i * 137) % 400); // 100..499 bytes: one or two blocks
    assert.deepEqual(await fs.readAt('01.p', pos, n), p01.subarray(pos, pos + n));
    pos += n;
  }
  assert.ok(fs.cache.stats.readAhead > 0);
  await fs.unmount();
});

test('a file without a completion record is invisible; requireComplete reports it', async () => {
  const { root, set } = await makeRoot({ partial: ['02.p'] });
  await assert.rejects(mountGameFs({ rootHandle: root, manifest: set.manifest }), (e) => e instanceof VfsError && /ReACT\/02\.p/.test(e.message));
  const fs = await mountGameFs({ rootHandle: root, manifest: set.manifest, requireComplete: false, autoFlushMs: null });
  assert.ok(!fs.exists('02.p'));
  assert.ok(fs.exists('03.p'));
  await fs.unmount();
});

test('a record whose size differs from the stored file is ignored', async () => {
  const { root, set } = await makeRoot();
  await putFile(root, ['game', 'ReACT', '04.p'], new Uint8Array(10)); // shorter than its record
  const fs = await mountGameFs({ rootHandle: root, manifest: set.manifest, requireComplete: false, autoFlushMs: null });
  assert.ok(!fs.exists('04.p'));
  await fs.unmount();
});

test('sync mode: exclusive handles block a second mount; shared read-only handles do not', async () => {
  {
    const { root, set } = await makeRoot();
    const a = await mountGameFs({ rootHandle: root, mode: 'sync', manifest: set.manifest, autoFlushMs: null });
    assert.equal(a.info.sharedReaders, false);
    await assert.rejects(mountGameFs({ rootHandle: root, mode: 'sync', manifest: set.manifest }), (e) => e.code === 'EBUSY');
    await a.unmount();
    const b = await mountGameFs({ rootHandle: root, mode: 'sync', manifest: set.manifest, autoFlushMs: null });
    await b.unmount();
  }
  {
    const { root, set } = await makeRoot({ sharedReadOnly: true });
    const a = await mountGameFs({ rootHandle: root, mode: 'sync', manifest: set.manifest, autoFlushMs: null });
    assert.equal(a.info.sharedReaders, true);
    const b = await mountGameFs({ rootHandle: root, mode: 'sync', manifest: set.manifest, autoFlushMs: null });
    await a.unmount();
    await b.unmount();
  }
});

test('auto flush writes behind without an explicit flush', async () => {
  const { root, set } = await makeRoot();
  const fs = await mountGameFs({ rootHandle: root, manifest: set.manifest, autoFlushMs: 5 });
  fs.writeFile('app.cfg', new Uint8Array([42]));
  await new Promise((r) => setTimeout(r, 50));
  await fs.flush();
  assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', 'app.cfg']), new Uint8Array([42]));
  await fs.unmount();
});

test('randomized reads match the source in both modes (small blocks, full cache)', async () => {
  // Found on the real archives: partly cached spans in a full cache. 5,000
  // random reads of 0-9 blocks each, checked byte for byte.
  const { fakeBytes } = await import('../fixtures/gen-p.js');
  for (const mode of ['async', 'sync']) {
    const root = new FakeDirHandle('mbr');
    const big = fakeBytes(400 * 1024, 3);
    await putFile(root, ['game', 'ReACT', 'big.p'], big);
    await putFile(root, ['import-state.json'], new TextEncoder().encode(JSON.stringify({ version: 1, files: { 'ReACT/big.p': { size: big.length } } })));
    const fs = await mountGameFs({ rootHandle: root, mode, requireComplete: false, blockSize: 1024, cacheBytes: 64 * 1024, autoFlushMs: null });
    const fd = fs.open('big.p');
    let x = 1;
    for (let i = 0; i < 5000; i++) {
      x = (x * 1103515245 + 12345) >>> 0;
      const len = (x >>> 3) % (9 * 1024);
      const pos = x % (big.length + 2048);
      const b = new Uint8Array(len);
      const n = await fs.read(fd, b, pos);
      const want = big.subarray(Math.min(pos, big.length), Math.min(pos + len, big.length));
      assert.equal(n, want.length, `${mode} read ${i} length`);
      assert.deepEqual(b.subarray(0, n), want, `${mode} read ${i} bytes`);
    }
    assert.ok(fs.cache.stats.evictions > 0 && fs.cache.stats.hits > 0);
    await fs.unmount();
  }
});

test('a failed flush loses nothing and later flushes still work', async () => {
  const { root, set } = await makeRoot();
  const fs = await mountGameFs({ rootHandle: root, manifest: set.manifest, autoFlushMs: null });
  fs.writeFile('cfg.cfg', new Uint8Array([1]));
  await fs.flush();
  // lock user/ReACT/cfg.cfg exclusively, as another tab or worker would
  const userReact = await (await root.getDirectoryHandle('user')).getDirectoryHandle('ReACT');
  const lock = await (await userReact.getFileHandle('cfg.cfg')).createSyncAccessHandle();
  fs.writeFile('cfg.cfg', new Uint8Array([2]));
  fs.writeFile('app.cfg', new Uint8Array([3]));
  fs.writeFile('replay\\vs01_0.rpd', new Uint8Array([4]));
  await assert.rejects(fs.flush(), /locked/);
  lock.close();
  fs.writeFile('_ex.cfg', new Uint8Array([5]));
  await fs.flush(); // must not stay rejected, and must write everything still pending
  assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', 'cfg.cfg']), new Uint8Array([2]));
  assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', 'app.cfg']), new Uint8Array([3]));
  assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', 'replay', 'vs01_0.rpd']), new Uint8Array([4]));
  assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', '_ex.cfg']), new Uint8Array([5]));
  // a failed deletion is retried too
  const lock2 = await (await userReact.getFileHandle('app.cfg')).createSyncAccessHandle();
  fs.unlink('app.cfg');
  await assert.rejects(fs.flush());
  lock2.close();
  await fs.flush();
  await assert.rejects(readFakeFile(root, ['user', 'ReACT', 'app.cfg']));
  await fs.unmount();
});

test('unmount releases handles even when the final flush fails', async () => {
  const { root, set } = await makeRoot();
  const fs = await mountGameFs({ rootHandle: root, mode: 'sync', manifest: set.manifest, autoFlushMs: null });
  fs.writeFile('cfg.cfg', new Uint8Array([1]));
  await fs.flush();
  const userReact = await (await root.getDirectoryHandle('user')).getDirectoryHandle('ReACT');
  const lock = await (await userReact.getFileHandle('cfg.cfg')).createSyncAccessHandle();
  fs.writeFile('cfg.cfg', new Uint8Array([2]));
  await assert.rejects(fs.unmount());
  lock.close();
  const again = await mountGameFs({ rootHandle: root, mode: 'sync', manifest: set.manifest, autoFlushMs: null }); // would be EBUSY if handles leaked
  await again.unmount();
});

test('a failed automatic flush retries by itself', async () => {
  const { root, set } = await makeRoot();
  const fs = await mountGameFs({ rootHandle: root, manifest: set.manifest, autoFlushMs: 5 });
  fs.writeFile('cfg.cfg', new Uint8Array([1]));
  await fs.flush();
  const userReact = await (await root.getDirectoryHandle('user')).getDirectoryHandle('ReACT');
  const lock = await (await userReact.getFileHandle('cfg.cfg')).createSyncAccessHandle();
  fs.writeFile('cfg.cfg', new Uint8Array([9]));
  await new Promise((r) => setTimeout(r, 60));
  assert.match(fs.info.warnings.join(), /flush failed/);
  lock.close();
  await new Promise((r) => setTimeout(r, 2300)); // retry after max(2 s, 8 x autoFlushMs)
  assert.deepEqual(await readFakeFile(root, ['user', 'ReACT', 'cfg.cfg']), new Uint8Array([9]));
  await fs.unmount();
});
