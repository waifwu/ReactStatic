// Browser tests against real OPFS with synthetic fixtures. Open
// tests/browser/index.html from the static server (any browser), or run
// `node web/tests/run-browser.mjs` to drive Chrome/Firefox/Safari and collect
// the reports. Query: ?bench=0 skips the measurements; ?only=name runs one test.
// Every test uses its own OPFS root ("mbtest-..."), removed at the end; a real
// import under "mbr" is never touched.

import { entryKey, fmtBytes } from '../../lib/manifest.js';
import { planImport, startImport, startDeepVerify, quickVerify, clearData, removeExtras, storageInfo, candidatesFromDirectoryHandle } from '../../lib/import-client.js';
import { getRoot, getDir, writeWholeFile } from '../../lib/opfs.js';
import { mountGameFs } from '../../lib/vfs.js';
import { readZip } from '../../lib/zip.js';
import { detectFeatures } from '../../lib/features.js';
import { makeTestSet } from '../fixtures/test-set.js';
import { makeTrimSet, planOf, storedCopy } from '../fixtures/trim-set.js';
import { corrupt, fakeBytes, sampleP } from '../fixtures/gen-p.js';
import { sha256Hex } from '../../lib/sha256.js';
import { benchReads } from './bench-reads.js';

const q = new URLSearchParams(location.search);
const BENCH = q.get('bench') !== '0';
const ONLY = q.get('only');
const RUN = Math.random().toString(36).slice(2, 8);
const roots = [];
const newRoot = (tag) => { const r = `mbtest-${tag}-${RUN}`; roots.push(r); return r; };

const results = [];
const out = document.getElementById('out');
function log(line) { out.textContent += line + '\n'; }

class Fail extends Error {}
function assert(cond, msg) { if (!cond) throw new Fail(msg); }
function eq(a, b, msg) { if (JSON.stringify(a) !== JSON.stringify(b)) throw new Fail(`${msg}: expected ${JSON.stringify(b)}, got ${JSON.stringify(a)}`); }

function progress(msg) {
  fetch('/__report', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ progress: msg }) }).catch(() => {});
}

async function t(name, fn) {
  if (ONLY && name !== ONLY) return;
  progress(`start ${name}`);
  const t0 = performance.now();
  try {
    const info = await fn();
    results.push({ name, ok: true, ms: Math.round(performance.now() - t0), info });
    log(`ok   ${name} (${Math.round(performance.now() - t0)} ms)`);
  } catch (e) {
    results.push({ name, ok: false, ms: Math.round(performance.now() - t0), error: `${e.name}: ${e.message}\n${e.stack || ''}` });
    log(`FAIL ${name}: ${e.message}`);
  }
}

const candidatesOf = (set, tweak = (f) => f) =>
  set.files.map((f) => tweak({ name: f.name, size: f.bytes.length, path: `${f.dir}/${f.name}`, ref: new File([f.bytes], f.name) }));

async function importAll(root, manifest, candidates, opts = {}) {
  const plan = await planImport(candidates, { root, manifest });
  const files = {};
  const run = startImport(plan, { root, ...opts, onFile: (k, r) => { files[k] = r; }, onProgress: opts.onProgress });
  if (opts.onStart) opts.onStart(run);
  const res = await run.promise;
  return { plan, res, files };
}

function workerCall(w, msg) {
  return new Promise((resolve, reject) => {
    w.onmessage = (ev) => (ev.data.ok ? resolve(ev.data.result) : reject(new Error(ev.data.error)));
    w.onerror = (e) => reject(new Error(e.message || 'worker error'));
    w.postMessage(msg);
  });
}

async function main() {
  const set = makeTestSet({ scale: 40 });
  const M = set.manifest;
  const rootA = newRoot('a');

  await t('features', async () => detectFeatures());

  await t('import synthetic set', async () => {
    const { plan, res, files } = await importAll(rootA, M, candidatesOf(set));
    eq(plan.copy.length, 16, 'files to copy');
    assert(!res.error && !res.cancelled, `worker: ${res.error && res.error.message}`);
    for (const e of M) eq(files[entryKey(e)].status, 'ok', entryKey(e));
    const v = await quickVerify({ root: rootA, manifest: M });
    assert(v.complete, 'quickVerify complete');
    eq(v.extra, [], 'extras');
    return { stats: files['ReACT/01.p'].stats };
  });

  await t('resume skips verified files', async () => {
    const plan = await planImport(candidatesOf(set), { root: rootA, manifest: M });
    eq([plan.copy.length, plan.skip.length], [0, 16], 'copy/skip');
  });

  await t('vfs async mode on OPFS', async () => {
    const fs = await mountGameFs({ root: rootA, manifest: M, blockSize: 4096, cacheBytes: 64 * 1024, autoFlushMs: null });
    for (const f of set.files) {
      const got = await fs.readAt(`C:\\${f.dir}\\${f.name}`, 7, f.bytes.length);
      assert(got.length === f.bytes.length - 7 && got.every((b, i) => b === f.bytes[i + 7]), `bytes of ${f.name}`);
    }
    fs.writeFile('cfg.cfg', new Uint8Array([1, 2, 3]));
    fs.writeFile('replay\\vs00_0.rpd', fakeBytes(5000, 3));
    await fs.flush();
    const method = fs.info.userWriteMethod;
    const zip = fs.exportUserZip();
    await fs.unmount();
    const fs2 = await mountGameFs({ root: rootA, manifest: M, autoFlushMs: null });
    eq(Array.from(await fs2.readAt('CFG.CFG', 0, 10)), [1, 2, 3], 'cfg after remount');
    eq(fs2.list('replay\\*.RPD').map((e) => e.name), ['vs00_0.rpd'], 'replay listing');
    fs2.unlink('cfg.cfg');
    await fs2.importUserZip(zip);
    eq(Array.from(await fs2.readAt('cfg.cfg', 0, 10)), [1, 2, 3], 'cfg after zip import');
    await fs2.unmount();
    const entries = await readZip(zip);
    eq(entries.map((e) => e.path), ['ReACT/', 'ReACT/cfg.cfg', 'ReACT/replay/', 'ReACT/replay/vs00_0.rpd'], 'zip paths');
    // imported files untouched
    const v = await quickVerify({ root: rootA, manifest: M });
    assert(v.complete, 'still complete');
    return { userWriteMethod: method };
  });

  await t('writeWholeFile writes exactly a subarray view (Safari regression)', async () => {
    const dir = await getDir(await getRoot(rootA), ['user'], { create: true });
    const big = new Uint8Array(4096); big.set([7, 8, 9], 100);
    const method = await writeWholeFile(dir, 'view.bin', big.subarray(100, 103));
    const f = await (await dir.getFileHandle('view.bin')).getFile();
    eq(Array.from(new Uint8Array(await f.arrayBuffer())), [7, 8, 9], `stored bytes (${method})`);
    await dir.removeEntry('view.bin');
    return { method };
  });

  await t('vfs sync mode in a Worker', async () => {
    const w = new Worker(new URL('./vfs-worker.js', import.meta.url), { type: 'module' });
    try {
      const r = await workerCall(w, { cmd: 'check', root: rootA, manifest: M, scale: 40 });
      eq(r.problems, [], 'read problems');
      eq(r.listed, ['vs00_0.rpd', 'vs42_0.rpd'], 'replay listing');
      eq(r.back, [4, 2], 'replay read back');
      return r.info;
    } finally { w.terminate(); }
  });

  await t('locks: what a mounted sync-mode host blocks', async () => {
    const w = new Worker(new URL('./vfs-worker.js', import.meta.url), { type: 'module' });
    const obs = {};
    try {
      obs.mount = (await workerCall(w, { cmd: 'hold', root: rootA, manifest: M })).info;
      try { const v = await quickVerify({ root: rootA, manifest: M }); obs.quickVerifyWhileMounted = v.complete ? 'works' : 'incomplete'; }
      catch (e) { obs.quickVerifyWhileMounted = `${e.name}: ${e.message}`; }
      try {
        const fs = await mountGameFs({ root: rootA, manifest: M, autoFlushMs: null });
        const b = await fs.readAt('00.p', 0, 16);
        obs.asyncMountWhileMounted = b.length === 16 ? 'works' : 'short read';
        await fs.unmount();
      } catch (e) { obs.asyncMountWhileMounted = `${e.name}: ${e.message}`; }
      const w2 = new Worker(new URL('./vfs-worker.js', import.meta.url), { type: 'module' });
      try { await workerCall(w2, { cmd: 'hold', root: rootA, manifest: M }); obs.secondSyncMount = 'works'; await workerCall(w2, { cmd: 'release' }); }
      catch (e) { obs.secondSyncMount = e.message.split('\n')[0]; }
      finally { w2.terminate(); }
      const dv = startDeepVerify({ root: rootA, manifest: M });
      const r = await dv.promise;
      const errs = [...r.results.values()].filter((x) => x.status === 'error');
      obs.deepVerifyWhileMounted = errs.length ? `${errs.length} files: ${errs[0].problems[0].found}` : 'works';
      await workerCall(w, { cmd: 'release' });
    } finally { w.terminate(); }
    return obs;
  });

  await t('deep verify passes, then catches a changed stored byte', async () => {
    const r = await startDeepVerify({ root: rootA, manifest: M }).promise;
    for (const [k, v] of r.results) eq(v.status, 'ok', `deep ${k}`);
    // tamper with stored 04.p (same size)
    const f = set.files.find((x) => x.name === '04.p');
    const bad = f.bytes.slice(); bad[bad.length - 1] ^= 1;
    const dir = await getDir(await getRoot(rootA), ['game', 'ReACT']);
    await writeWholeFile(dir, '04.p', bad);
    const r2 = await startDeepVerify({ root: rootA, manifest: M }).promise;
    const v = r2.results.get('ReACT/04.p');
    eq(v.status, 'error', 'tampered status');
    assert(v.problems.some((p) => p.check === 'stored copy'), 'stored copy problem reported');
    await writeWholeFile(dir, '04.p', f.bytes);
  });

  await t('extra files are reported and removable', async () => {
    const dir = await getDir(await getRoot(rootA), ['game', 'ReACT']);
    await writeWholeFile(dir, 'stray.bin', new Uint8Array(3));
    const v = await quickVerify({ root: rootA, manifest: M });
    eq(v.extra, ['ReACT/stray.bin'], 'extra');
    assert(v.complete, 'extras do not make the import incomplete');
    await removeExtras(v.extra, { root: rootA });
    eq((await quickVerify({ root: rootA, manifest: M })).extra, [], 'after removal');
  });

  await t('page: import through the window.mbImport hook', async () => {
    const root = newRoot('page');
    const frame = document.createElement('iframe');
    frame.src = new URL('../../index.html', location.href).href;
    frame.style.cssText = 'width:900px;height:600px';
    document.body.append(frame);
    await new Promise((r) => frame.addEventListener('load', r, { once: true }));
    const win = frame.contentWindow;
    for (let i = 0; i < 200 && win.document.documentElement.dataset.ready !== '1'; i++) await new Promise((r) => setTimeout(r, 50));
    assert(win.mbImport, 'hook present');
    await win.mbImport.configure({ manifest: M, root });
    const files = set.files.map((f) => new win.File([f.bytes], f.name));
    // add the disc exe as a decoy of the wrong size
    files.push(new win.File([new Uint8Array(548864)], 'MBR.EXE'));
    await win.mbImport.addCandidates(files);
    eq(win.mbImport.plan.copy.length, 16, 'plan');
    eq(win.mbImport.plan.rejected.length, 1, 'decoy rejected');
    const res = await win.mbImport.runImport();
    assert(!res.error, `import error ${res.error && res.error.message}`);
    const rows = win.mbImport.rows;
    for (const e of M) eq(rows[entryKey(e)].status, 'ok', `row ${entryKey(e)}`);
    const table = win.document.querySelectorAll('#files tbody tr').length;
    eq(table, 16, 'rows rendered');
    const msg = win.document.getElementById('message').textContent;
    assert(/All files are imported/.test(msg), `message: ${msg}`);
    frame.remove();
  });

  await t('import from directory handles (the showDirectoryPicker path)', async () => {
    // A real FileSystemDirectoryHandle: the synthetic set written into OPFS in
    // the layout extract.sh produces (react/, mb/, plus unrelated files).
    const srcName = newRoot('src');
    const src = await getRoot(srcName);
    for (const f of set.files) {
      const sub = await getDir(src, [f.dir === 'ReACT' ? 'react' : 'mb', ...(f.name === 'MBOP.mpg' ? ['movie'] : [])], { create: true });
      await writeWholeFile(sub, f.name.toUpperCase() === 'MBR.EXE' ? 'MBR.EXE' : f.name, f.bytes);
    }
    await writeWholeFile(await getDir(src, ['react'], { create: true }), 'Readme.txt', new Uint8Array(10));
    await getDir(src, ['react', 'replay'], { create: true });
    // library path
    const cands = await candidatesFromDirectoryHandle(src);
    eq(cands.length, 17, 'candidates found recursively');
    const root = newRoot('fromhandle');
    const { plan, files } = await importAll(root, M, cands);
    eq([plan.copy.length, plan.ignored], [16, 1], 'plan');
    for (const e of M) eq(files[entryKey(e)].status, 'ok', entryKey(e));
    // page path: the hook takes the directory handle itself
    const root2 = newRoot('pagehandle');
    const frame = document.createElement('iframe');
    frame.src = new URL('../../index.html', location.href).href;
    document.body.append(frame);
    await new Promise((r) => frame.addEventListener('load', r, { once: true }));
    const win = frame.contentWindow;
    for (let i = 0; i < 200 && win.document.documentElement.dataset.ready !== '1'; i++) await new Promise((r) => setTimeout(r, 50));
    await win.mbImport.configure({ manifest: M, root: root2 });
    await win.mbImport.addCandidates([await getDir(src, ['react']), await getDir(src, ['mb'])]);
    eq(win.mbImport.plan.copy.length, 16, 'page plan from handles');
    const res = await win.mbImport.runImport();
    assert(!res.error, `page import error ${res.error && res.error.message}`);
    for (const e of M) eq(win.mbImport.rows[entryKey(e)].status, 'ok', `page row ${entryKey(e)}`);
    frame.remove();
  });

  await t('corrupt, wrong and mismatching files', async () => {
    const root = newRoot('bad');
    const by = Object.fromEntries(set.files.map((f) => [f.name, f.bytes]));
    const replaced = {
      '02.p': corrupt.overlap(by['02.p']), // same length, broken table
      'mbr.exe': fakeBytes(by['mbr.exe'].length, 999), // same length, other exe
      '03.p': sampleP(8, { seed: 4242, bodySize: (k) => (by['03.p'].length - 8 - 8 * 0x44 - 28) / 8 + k }), // valid, other content, same size
    };
    assert(replaced['03.p'].length === by['03.p'].length, `fixture: 03.p length ${replaced['03.p'].length} vs ${by['03.p'].length}`);
    const cands = candidatesOf(set, (c) => (replaced[c.name] ? { ...c, ref: new File([replaced[c.name]], c.name) } : c))
      .filter((c) => c.name !== 'data02.p');
    cands.push({ name: '01.P', size: 5, path: 'elsewhere/01.P', ref: new File([new Uint8Array(5)], '01.P') });
    const { plan, files } = await importAll(root, M, cands);
    eq(plan.missing.map((m) => m.key), ['MeltyBlood/data02.p'], 'missing');
    assert(plan.rejected.some((r) => r.path === 'elsewhere/01.P' && /wrong size/.test(r.reason)), 'wrong-size candidate reported');
    eq(files['ReACT/02.p'].status, 'error', '02.p');
    assert(files['ReACT/02.p'].problems.some((p) => p.check === 'archive table'), '02.p table problem');
    eq(files['ReACT/mbr.exe'].status, 'error', 'exe');
    assert(files['ReACT/mbr.exe'].problems.some((p) => p.check === 'sha256' && p.expected === M[0].sha256), 'exe hash problem with expected value');
    eq(files['ReACT/03.p'].status, 'warning', '03.p');
    const v = await quickVerify({ root, manifest: M });
    const st = Object.fromEntries(v.files.map((f) => [f.key, f.status]));
    eq([st['ReACT/02.p'], st['ReACT/mbr.exe'], st['ReACT/03.p'], st['MeltyBlood/data02.p']], ['missing', 'missing', 'warning', 'missing'], 'stored statuses');
    // failed files leave nothing behind
    const dir = await getDir(await getRoot(root), ['game', 'ReACT']);
    const names = []; for await (const [n] of dir.entries()) names.push(n);
    assert(!names.includes('02.p') && !names.includes('mbr.exe'), `failed copies removed: ${names}`);
    return { exeProblem: files['ReACT/mbr.exe'].problems[0], tableProblem: files['ReACT/02.p'].problems[0] };
  });

  await t('trimmed import: archives stored without what the game cannot read', async () => {
    const ts = makeTrimSet();
    const TM = ts.manifest;
    const tplan = planOf(ts);
    const root = newRoot('trim');
    const { plan, res, files } = await importAll(root, TM, candidatesOf(ts));
    assert(!res.error && !res.cancelled, `worker: ${res.error && res.error.message}`);
    const expectStored = TM.reduce((s, e) => s + tplan.get(entryKey(e)).storedSize, 0);
    eq(plan.storeBytes, expectStored, 'planned stored bytes');
    assert(plan.storeBytes < plan.copyBytes, 'trimming stores less');
    for (const e of TM) {
      const r = files[entryKey(e)];
      eq(r.status, 'ok', `${e.name} status`);
      eq([r.size, r.storedSize, r.trimmed], [e.size, tplan.get(entryKey(e)).storedSize, !!tplan.get(entryKey(e)).segments], `${e.name} sizes`);
      const stored = await (await (await getDir(await getRoot(root), ['game', e.dir])).getFileHandle(e.name)).getFile();
      eq(stored.size, tplan.get(entryKey(e)).storedSize, `${e.name} stored size in OPFS`);
    }
    const v = await quickVerify({ root, manifest: TM });
    assert(v.complete, `quickVerify: ${JSON.stringify(v.files.map((f) => [f.key, f.status, f.problems]))}`);
    eq(v.storedBytes, expectStored, 'quickVerify stored bytes');
    // Reads through the file layer equal the source wherever the game can read.
    const fs = await mountGameFs({ root, manifest: TM, blockSize: 4096, cacheBytes: 32 * 1024, autoFlushMs: null });
    for (const [i, e] of TM.entries()) {
      const src = ts.files[i].bytes;
      eq(fs.size(`C:\\${e.dir}\\${e.name}`), src.length, `${e.name} size seen`);
      for (const [a, b] of tplan.get(entryKey(e)).ranges) {
        const got = await fs.readAt(`C:\\${e.dir}\\${e.name}`, a, b - a);
        assert(got.length === b - a && got.every((x, k) => x === src[a + k]), `${e.name} bytes ${a}-${b}`);
      }
    }
    eq(fs.info.gapReads, 0, 'reads of dropped bytes');
    await fs.unmount();
    // The re-hash checks the stored bytes against their own hash.
    const r = await startDeepVerify({ root, manifest: TM }).promise;
    for (const [k, x] of r.results) eq(x.status, 'ok', `deep ${k}`);
    const a2 = TM.find((e) => e.name === 'A2.p');
    const d = await getDir(await getRoot(root), ['game', a2.dir]);
    const storedA2 = new Uint8Array(await (await (await d.getFileHandle('A2.p')).getFile()).arrayBuffer());
    const bad = storedA2.slice(); bad[bad.length - 1] ^= 1;
    await writeWholeFile(d, 'A2.p', bad);
    const r2 = await startDeepVerify({ root, manifest: TM }).promise;
    eq(r2.results.get(entryKey(a2)).status, 'error', 'tampered trimmed copy');
    await writeWholeFile(d, 'A2.p', storedA2);
    // Another A1.p (without X.BIN) makes A2.p's dropped x.bin readable: flagged, and the mount refuses.
    const poor = makeTrimSet({ variant: 'poorA1' });
    const PM = [poor.manifest[0], ...TM.slice(1)];
    const pr = await importAll(root, PM, [candidatesOf(poor)[0]]);
    eq(pr.files['ReACT/A1.p'].status, 'ok', 'poorer A1 imported');
    const v2 = await quickVerify({ root, manifest: PM });
    const fa2 = v2.files.find((f) => f.key === 'ReACT/A2.p');
    eq(fa2.status, 'error', 'A2 flagged');
    assert(fa2.problems.some((p) => p.check === 'trimmed copy'), `A2 problem: ${JSON.stringify(fa2.problems)}`);
    let refused = null;
    try { await mountGameFs({ root, manifest: PM, autoFlushMs: null }); } catch (e) { refused = e.code; }
    eq(refused, 'ENOENT', 'mount refused');
    // Importing A2.p again fixes it: it is planned against the A1.p stored now.
    const pr2 = await importAll(root, PM, candidatesOf(ts).filter((c) => c.name === 'A2.p'));
    eq(pr2.files['ReACT/A2.p'].status, 'ok', 'A2 re-imported');
    assert((await quickVerify({ root, manifest: PM })).complete, 'complete again');
    return { stored: expectStored, whole: plan.copyBytes };
  });

  await t('trimmed import with small chunks: kept ranges that straddle chunk boundaries', async () => {
    const ts = makeTrimSet();
    const TM = ts.manifest;
    const tplan = planOf(ts);
    const root = newRoot('trimchunk');
    const { res, files } = await importAll(root, TM, candidatesOf(ts), { chunkSize: 997 });
    assert(!res.error && !res.cancelled, `worker: ${res.error && res.error.message}`);
    for (const [i, e] of TM.entries()) {
      eq(files[entryKey(e)].status, 'ok', `${e.name} status`);
      const want = storedCopy(ts, i, tplan);
      const got = new Uint8Array(await (await (await (await getDir(await getRoot(root), ['game', e.dir])).getFileHandle(e.name)).getFile()).arrayBuffer());
      assert(got.length === want.stored.length && got.every((b, k) => b === want.stored[k]), `${e.name}: stored bytes`);
      if (want.record.segments) eq(files[entryKey(e)].trimmed, true, `${e.name} trimmed`);
    }
    const r = await startDeepVerify({ root, manifest: TM }).promise;
    for (const [k, x] of r.results) eq(x.status, 'ok', `deep ${k}`);
  });

  await t('trimming one file at a time: an archive imported before the ones it depends on keeps more', async () => {
    const ts = makeTrimSet();
    const TM = ts.manifest;
    const root = newRoot('trim1');
    const order = ['A2.p', 'A1.p', 'B1.p', 'M2.p', 'M1.p', 'N.p'];
    for (const n of order) {
      const r = await importAll(root, TM, candidatesOf(ts).filter((c) => c.name === n));
      eq(r.files[`${TM.find((e) => e.name === n).dir}/${n}`].status, 'ok', `${n} imported`);
    }
    const v = await quickVerify({ root, manifest: TM });
    assert(v.complete, 'complete');
    const full = planOf(ts);
    const best = TM.reduce((s, e) => s + full.get(entryKey(e)).storedSize, 0);
    assert(v.storedBytes > best, `stored ${v.storedBytes} should exceed the best case ${best} (A2 and M2 kept extra)`);
    const fs = await mountGameFs({ root, manifest: TM, autoFlushMs: null });
    eq(fs.info.gapReads, 0, 'gap reads');
    await fs.unmount();
    return { stored: v.storedBytes, best };
  });

  // a set with one large archive, for cancel / kill / throughput
  const bigBytes = BENCH ? 256 << 20 : 48 << 20;
  const big = makeTestSet({ scale: 1, bigName: '01.p', bigBytes });
  const bigEntry = big.manifest.find((e) => e.name === '01.p');
  const bigFile = big.files.find((f) => f.name === '01.p');
  const bigOnly = [bigEntry];
  const bigCand = [{ name: '01.p', size: bigFile.bytes.length, path: 'big/01.p', ref: new File([bigFile.bytes], '01.p') }];

  await t('cancel mid-file removes the partial copy; resume imports it', async () => {
    const root = newRoot('cancel');
    let cancelledAt = 0;
    const { res, files } = await importAll(root, bigOnly, bigCand, {
      chunkSize: 1 << 20,
      onProgress: (m) => { if (!cancelledAt && m.fileDone > 4 << 20) { cancelledAt = m.fileDone; run.cancel(); } },
      onStart: (r) => { run = r; },
    });
    var run;
    assert(res.cancelled, 'reported cancelled');
    assert(!files['ReACT/01.p'] || files['ReACT/01.p'].status !== 'ok', 'not ok');
    const v = await quickVerify({ root, manifest: bigOnly });
    eq(v.files[0].status, 'missing', 'absent after cancel');
    eq(v.files[0].problems, [], 'no partial file left');
    const again = await importAll(root, bigOnly, bigCand);
    eq(again.files['ReACT/01.p'].status, 'ok', 'resumed');
    return { cancelledAtMiB: +(cancelledAt / 1048576).toFixed(1) };
  });

  await t('worker killed mid-copy: partial file never counts', async () => {
    const root = newRoot('kill');
    const w = new Worker(new URL('../../lib/import-worker.js', import.meta.url), { type: 'module' });
    const plan = await planImport(bigCand, { root, manifest: bigOnly });
    let killed = false;
    await new Promise((resolve) => {
      startImport(plan, {
        root, worker: w, chunkSize: 1 << 20,
        onProgress: (m) => { if (!killed && m.fileDone > 8 << 20) { killed = true; w.terminate(); resolve(); } },
      });
      setTimeout(resolve, 60000);
    });
    assert(killed, 'killed during copy');
    const v = await quickVerify({ root, manifest: bigOnly });
    eq(v.files[0].status, 'missing', 'status after kill');
    assert(/incomplete copy/.test(v.files[0].problems[0].found), `problem: ${JSON.stringify(v.files[0].problems)}`);
    const fs = await mountGameFs({ root, manifest: bigOnly, requireComplete: false, autoFlushMs: null });
    assert(!fs.exists('01.p'), 'VFS hides the partial file');
    await fs.unmount();
    // the terminated worker's lock must be gone; retry briefly if the browser releases it late
    let again;
    for (let i = 0; i < 20; i++) {
      again = await importAll(root, bigOnly, bigCand);
      if (again.files['ReACT/01.p'] && again.files['ReACT/01.p'].status === 'ok') break;
      await new Promise((r) => setTimeout(r, 250));
    }
    eq(again.files['ReACT/01.p'].status, 'ok', 're-import after kill');
    return { partialBytes: v.files[0].problems[0].found };
  });

  if (BENCH) {
    await t('bench: import throughput', async () => {
      const out = {};
      for (const chunk of [1 << 20, 4 << 20, 8 << 20, 16 << 20]) {
        const root = newRoot(`tp${chunk >> 20}`);
        const t0 = performance.now();
        const { files } = await importAll(root, bigOnly, bigCand, { chunkSize: chunk });
        const secs = (performance.now() - t0) / 1000;
        const r = files['ReACT/01.p'];
        eq(r.status, 'ok', 'status');
        out[`${chunk >> 20}MiB`] = { mibps: +(bigBytes / 1048576 / secs).toFixed(0), readMs: Math.round(r.stats.readMs), hashMs: Math.round(r.stats.hashMs), writeMs: Math.round(r.stats.writeMs) };
        await clearData('all', { root });
      }
      return { bytes: bigBytes, byChunk: out };
    });

    const benchRoot = newRoot('bench');
    await t('bench: prepare read file', async () => {
      const { files } = await importAll(benchRoot, bigOnly, bigCand);
      eq(files['ReACT/01.p'].status, 'ok', 'status');
    });

    await t('bench: read latency, async mode (main thread)', async () => {
      const out = [];
      for (const blockSize of [64 << 10, 256 << 10, 1 << 20, 4 << 20]) {
        const fs = await mountGameFs({ root: benchRoot, manifest: bigOnly, requireComplete: false, blockSize, cacheBytes: 64 << 20, autoFlushMs: null });
        out.push({ blockSize, ...(await benchReads(fs, '01.p', bigEntry.size)) });
        await fs.unmount();
      }
      const fs = await mountGameFs({ root: benchRoot, manifest: bigOnly, requireComplete: false, cacheBytes: 0, autoFlushMs: null });
      out.push({ blockSize: 0, ...(await benchReads(fs, '01.p', bigEntry.size)) });
      await fs.unmount();
      return out;
    });

    await t('bench: read latency, sync mode (Worker)', async () => {
      const w = new Worker(new URL('./vfs-worker.js', import.meta.url), { type: 'module' });
      try {
        return await workerCall(w, { cmd: 'bench', root: benchRoot, manifest: bigOnly, path: '01.p', size: bigEntry.size, blockSizes: [64 << 10, 256 << 10, 1 << 20, 4 << 20], cacheBytes: 64 << 20 });
      } finally { w.terminate(); }
    });
  }

  await t('storage estimate and persist() do not throw', async () => {
    const s = await storageInfo();
    let persist = null;
    try {
      // Firefox answers persist() only after a permission prompt; headless never answers it.
      persist = await Promise.race([navigator.storage.persist(), new Promise((r) => setTimeout(() => r('no answer within 3 s (permission prompt)'), 3000))]);
    } catch (e) { persist = `${e.name}`; }
    return { usage: fmtBytes(s.usage), quota: fmtBytes(s.quota), persistedBefore: s.persisted, persistResult: persist };
  });

  await t('clear removes every test root', async () => {
    for (const r of roots) await clearData('all', { root: r });
    const top = await navigator.storage.getDirectory();
    const left = [];
    for await (const [n] of top.entries()) if (n.endsWith(RUN)) left.push(n);
    eq(left, [], 'roots left');
  });
}

const t0 = performance.now();
main().catch((e) => results.push({ name: 'runner', ok: false, error: String(e && e.stack || e) })).finally(async () => {
  const report = {
    userAgent: navigator.userAgent, run: RUN, seconds: +((performance.now() - t0) / 1000).toFixed(1),
    passed: results.filter((r) => r.ok).length, failed: results.filter((r) => !r.ok).length, results,
  };
  window.__report = report;
  log(`\n${report.passed} passed, ${report.failed} failed in ${report.seconds} s`);
  document.title = report.failed ? 'FAILED' : 'PASSED';
  try { await fetch('/__report', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(report) }); } catch {}
});
