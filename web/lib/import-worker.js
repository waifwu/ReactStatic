// Import worker: copies picked files into OPFS with synchronous access handles,
// hashing and checking them on the way, off the main thread.
//
// Messages in:
//   { type: 'import', root, chunkSize?, jobs: [{ entry, file }] }   entry = manifest entry, file = File
//   { type: 'deep-verify', root, entries: [entry] }                  re-hash what is stored
//   { type: 'cancel' }
// Messages out:
//   { type: 'progress', key, fileDone, fileTotal, bytesDone, bytesTotal, mbps }
//   { type: 'file', key, result }        result = { status, problems, size, sha256, pcheck, stats }
//   { type: 'done', cancelled, error? }
//
// Presence rule: a file counts as imported only when import-state.json has a
// record for it. The record is deleted before the file is opened for writing
// and written only after the copy is flushed, closed and verified, so a
// half-written file (crash, tab closed, cancel) never counts.

import { Sha256 } from './sha256.js';
import { checkPArchive } from './pfile.js';
import { verifyEntry, entryKey, GAME_DIR } from './manifest.js';
import { getRoot, getDir, readState, writeState, removeIfExists, getFileIfExists, describeStorageError, openSyncRead } from './opfs.js';

const DEFAULT_CHUNK = 8 << 20;
let cancelled = false;
let busy = false;

class Cancelled extends Error { constructor() { super('cancelled'); this.name = 'Cancelled'; } }

self.onmessage = async (ev) => {
  const msg = ev.data;
  if (msg.type === 'cancel') { cancelled = true; return; }
  if (busy) { self.postMessage({ type: 'done', error: { name: 'Busy', message: 'an import or verify is already running' } }); return; }
  busy = true;
  cancelled = false;
  try {
    if (msg.type === 'import') await runImport(msg);
    else if (msg.type === 'deep-verify') await runDeepVerify(msg);
    self.postMessage({ type: 'done', cancelled });
  } catch (e) {
    self.postMessage({ type: 'done', cancelled: e instanceof Cancelled, error: e instanceof Cancelled ? undefined : { name: e.name, message: describeStorageError(e) } });
  } finally {
    busy = false;
  }
};

function makeProgress(bytesTotal) {
  let bytesBefore = 0;
  let last = 0;
  const t0 = performance.now();
  return {
    report(key, fileDone, fileTotal, force = false) {
      const now = performance.now();
      if (!force && now - last < 100) return;
      last = now;
      const bytesDone = bytesBefore + fileDone;
      const secs = (now - t0) / 1000;
      self.postMessage({ type: 'progress', key, fileDone, fileTotal, bytesDone, bytesTotal, mbps: secs > 0 ? bytesDone / 1048576 / secs : 0 });
    },
    finishFile(size) { bytesBefore += size; },
  };
}

async function runImport({ root: rootName, jobs, chunkSize = DEFAULT_CHUNK }) {
  const root = await getRoot(rootName);
  const bytesTotal = jobs.reduce((s, j) => s + j.file.size, 0);
  const progress = makeProgress(bytesTotal);
  for (const { entry, file } of jobs) {
    if (cancelled) throw new Cancelled();
    const result = await importOne(root, entry, file, chunkSize, progress);
    self.postMessage({ type: 'file', key: entryKey(entry), result });
    progress.finishFile(file.size);
    if (result.cancelled) throw new Cancelled();
    if (result.fatal) throw Object.assign(new Error(result.fatal.message), { name: result.fatal.name });
  }
}

async function setRecord(root, key, record) {
  const state = await readState(root);
  if (record) state.files[key] = record; else delete state.files[key];
  await writeState(root, state);
}

async function importOne(root, entry, file, chunkSize, progress) {
  const key = entryKey(entry);
  const stats = { readMs: 0, hashMs: 0, writeMs: 0, totalMs: 0 };
  const t0 = performance.now();
  // 1. Invalidate any earlier record before touching the data.
  await setRecord(root, key, null);
  const dir = await getDir(root, [GAME_DIR, entry.dir], { create: true });
  let ah = null;
  let keep = false;
  try {
    const fh = await dir.getFileHandle(entry.name, { create: true });
    ah = await fh.createSyncAccessHandle();
    ah.truncate(0);
    const hash = new Sha256();
    const size = file.size;
    let pos = 0;
    // Overlap the next read with hashing and writing the current chunk.
    let pending = size > 0 ? file.slice(0, Math.min(chunkSize, size)).arrayBuffer() : null;
    while (pos < size) {
      if (cancelled) return { cancelled: true, status: 'error', problems: [] };
      let t = performance.now();
      const buf = new Uint8Array(await pending);
      stats.readMs += performance.now() - t;
      const next = pos + buf.length;
      pending = next < size ? file.slice(next, Math.min(next + chunkSize, size)).arrayBuffer() : null;
      if (buf.length === 0) throw new Error(`source file ${entry.name} ended early at ${pos} of ${size} bytes`);
      t = performance.now();
      hash.update(buf);
      stats.hashMs += performance.now() - t;
      t = performance.now();
      const n = ah.write(buf, { at: pos });
      stats.writeMs += performance.now() - t;
      if (n !== buf.length) {
        const e = new Error(`short write at ${pos}: ${n} of ${buf.length} bytes (disk or quota full?)`);
        e.name = 'QuotaExceededError';
        throw e;
      }
      pos = next;
      progress.report(key, pos, size);
    }
    let t = performance.now();
    ah.flush();
    stats.writeMs += performance.now() - t;
    const storedSize = ah.getSize();
    let pcheck;
    if (entry.kind === 'p') {
      pcheck = await checkPArchive((off, len) => {
        const b = new Uint8Array(len);
        const n = ah.read(b, { at: off });
        return b.subarray(0, n);
      }, storedSize);
    }
    ah.close();
    ah = null;
    const sha256 = hash.hex();
    const verdict = verifyEntry(entry, { size: storedSize, sha256, pcheck });
    stats.totalMs = performance.now() - t0;
    progress.report(key, size, size, true);
    const result = { ...verdict, size: storedSize, sha256, pcheck: pcheck && summarizeP(pcheck), stats };
    if (verdict.status !== 'error') {
      // 2. Only now does the file count as present.
      await setRecord(root, key, {
        size: storedSize, sha256, status: verdict.status, problems: verdict.problems,
        pcheck: result.pcheck, importedAt: new Date().toISOString(), source: file.name,
      });
      keep = true;
    }
    return result;
  } catch (e) {
    const fatal = e.name === 'QuotaExceededError' || e.name === 'NoModificationAllowedError' || e.name === 'NotAllowedError';
    return {
      status: 'error',
      problems: [{ check: 'copy', expected: 'file copied', found: describeStorageError(e), severity: 'error' }],
      fatal: fatal ? { name: e.name, message: describeStorageError(e) } : undefined,
      stats,
    };
  } finally {
    if (ah) try { ah.close(); } catch {}
    if (!keep) {
      // Free the space of a failed or partial copy. The missing record already makes it absent.
      try { await removeIfExists(dir, entry.name); } catch {}
    }
  }
}

function summarizeP(pc) {
  return { ok: pc.ok, count: pc.count, flags: pc.flags, errors: pc.errors };
}

async function runDeepVerify({ root: rootName, entries, chunkSize = DEFAULT_CHUNK }) {
  const root = await getRoot(rootName, { create: false });
  const state = await readState(root);
  const bytesTotal = entries.reduce((s, e) => s + (state.files[entryKey(e)] ? e.size : 0), 0);
  const progress = makeProgress(bytesTotal);
  for (const entry of entries) {
    if (cancelled) throw new Cancelled();
    const key = entryKey(entry);
    const rec = state.files[key];
    if (!rec) { self.postMessage({ type: 'file', key, result: { status: 'missing', problems: [] } }); continue; }
    const dir = await getDir(root, [GAME_DIR, entry.dir]);
    const fh = dir && (await getFileIfExists(dir, entry.name));
    if (!fh) {
      self.postMessage({ type: 'file', key, result: { status: 'error', problems: [{ check: 'present', expected: 'stored file', found: 'record exists but the file is gone', severity: 'error' }] } });
      continue;
    }
    let ah = null;
    try {
      ah = await openSyncRead(fh);
      const size = ah.getSize();
      const hash = new Sha256();
      const buf = new Uint8Array(chunkSize);
      for (let pos = 0; pos < size;) {
        if (cancelled) throw new Cancelled();
        const n = ah.read(buf, { at: pos });
        if (n <= 0) break;
        hash.update(buf.subarray(0, n));
        pos += n;
        progress.report(key, pos, size);
      }
      let pcheck;
      if (entry.kind === 'p') {
        pcheck = await checkPArchive((off, len) => { const b = new Uint8Array(len); const n = ah.read(b, { at: off }); return b.subarray(0, n); }, size);
      }
      const sha256 = hash.hex();
      const verdict = verifyEntry(entry, { size, sha256, pcheck });
      if (sha256 !== rec.sha256) {
        verdict.problems.push({ check: 'stored copy', expected: rec.sha256, found: sha256, severity: 'error' });
        verdict.status = 'error';
      }
      self.postMessage({ type: 'file', key, result: { ...verdict, size, sha256, pcheck: pcheck && summarizeP(pcheck) } });
    } catch (e) {
      if (e instanceof Cancelled) throw e;
      self.postMessage({ type: 'file', key, result: { status: 'error', problems: [{ check: 'read', expected: 'readable', found: describeStorageError(e), severity: 'error' }] } });
    } finally {
      if (ah) try { ah.close(); } catch {}
      progress.finishFile(entry.size);
    }
  }
}
