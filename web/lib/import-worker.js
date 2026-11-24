// Import worker: copies picked files into OPFS with synchronous access handles,
// hashing and checking them on the way, off the main thread.
//
// Messages in:
//   { type: 'import', root, chunkSize?, jobs: [{ entry, file }], manifest?, trim? }
//       entry = manifest entry, file = File; manifest = every manifest entry (for the
//       archives' lookup roles); trim: false stores every file whole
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
//
// Trimming (lib/ptrim.js): an archive with a lookup role is stored without the
// entries the game can never read. The whole source is still read and hashed (its
// SHA-256 is checked against the manifest as before); only the kept ranges are
// written, back to back. The record then has `size` (the original size, which the
// game sees), `storedSize`, `segments` and `storedSha256` (of the stored bytes, for
// the re-hash). Before copying, every archive's table is read, from the picked
// files or from stored copies, because what an archive may drop depends on the
// archives searched before it; an archive that is neither counts as empty.

import { Sha256 } from './sha256.js';
import { checkPArchive, readCheckedTable } from './pfile.js';
import { trimPlan } from './ptrim.js';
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

async function runImport({ root: rootName, jobs, chunkSize = DEFAULT_CHUNK, manifest, trim = true }) {
  const root = await getRoot(rootName);
  const bytesTotal = jobs.reduce((s, j) => s + j.file.size, 0);
  const progress = makeProgress(bytesTotal);
  const plan = trim ? await planTrims(root, jobs, manifest || jobs.map((j) => j.entry)) : new Map();
  for (const { entry, file } of jobs) {
    if (cancelled) throw new Cancelled();
    const result = await importOne(root, entry, file, chunkSize, progress, plan.get(entryKey(entry)) || null);
    self.postMessage({ type: 'file', key: entryKey(entry), result });
    progress.finishFile(file.size);
    if (result.cancelled) throw new Cancelled();
    if (result.fatal) throw Object.assign(new Error(result.fatal.message), { name: result.fatal.name });
  }
}

const fileReader = (file) => async (o, l) => new Uint8Array(await file.slice(o, o + l).arrayBuffer());

/** What to store of each archive (lib/ptrim.js trimPlan), from every table we can read now. */
async function planTrims(root, jobs, manifest) {
  const roles = manifest.filter((e) => e.kind === 'p' && e.lookup);
  if (!roles.length) return new Map();
  const state = await readState(root);
  const archives = [];
  for (const e of roles) {
    const key = entryKey(e);
    const job = jobs.find((j) => entryKey(j.entry) === key);
    let table = null;
    let size = e.size;
    try {
      if (job) {
        size = job.file.size;
        table = await readCheckedTable(fileReader(job.file), size);
      } else if (state.files[key]) {
        // A stored copy keeps the header and table at their original offsets.
        size = state.files[key].size;
        const dir = await getDir(root, [GAME_DIR, e.dir]);
        const fh = dir && (await getFileIfExists(dir, e.name));
        if (fh) table = await readCheckedTable(fileReader(await fh.getFile()), size);
      }
    } catch { table = null; }
    archives.push({ key, lookup: e.lookup, table, size });
  }
  return trimPlan(archives);
}

async function setRecord(root, key, record) {
  const state = await readState(root);
  if (record) state.files[key] = record; else delete state.files[key];
  await writeState(root, state);
}

async function importOne(root, entry, file, chunkSize, progress, trim) {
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
    // Kept ranges [virtual start, length] and where each starts in the stored copy.
    const segs = trim && trim.segments ? trim.segments : null;
    const segStored = [];
    if (segs) { let s = 0; for (const [, len] of segs) { segStored.push(s); s += len; } }
    const storedHash = segs ? new Sha256() : null;
    let seg = 0;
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
      if (!segs) writeAll(ah, buf, pos);
      else {
        // Write the parts of [pos, next) that are kept, in order.
        while (seg < segs.length && segs[seg][0] + segs[seg][1] <= pos) seg++;
        for (let k = seg; k < segs.length && segs[k][0] < next; k++) {
          const a = Math.max(pos, segs[k][0]);
          const b = Math.min(next, segs[k][0] + segs[k][1]);
          if (b <= a) continue;
          const piece = buf.subarray(a - pos, b - pos);
          writeAll(ah, piece, segStored[k] + (a - segs[k][0]));
          storedHash.update(piece);
        }
      }
      stats.writeMs += performance.now() - t;
      pos = next;
      progress.report(key, pos, size);
    }
    let t = performance.now();
    ah.flush();
    stats.writeMs += performance.now() - t;
    const storedSize = ah.getSize();
    const expectStored = segs ? trim.storedSize : size;
    if (storedSize !== expectStored) {
      throw Object.assign(new Error(`stored ${storedSize} bytes, expected ${expectStored} (disk or quota full?)`), { name: 'QuotaExceededError' });
    }
    let pcheck;
    if (entry.kind === 'p') {
      // The header and table are stored at their original offsets, so the check runs
      // on the stored copy against the original size, trimmed or not.
      pcheck = await checkPArchive((off, len) => {
        const b = new Uint8Array(len);
        const n = ah.read(b, { at: off });
        return b.subarray(0, n);
      }, size);
    }
    ah.close();
    ah = null;
    const sha256 = hash.hex();
    const verdict = verifyEntry(entry, { size, sha256, pcheck });
    stats.totalMs = performance.now() - t0;
    progress.report(key, size, size, true);
    const trimInfo = segs ? { segments: segs, storedSha256: storedHash.hex(), readable: trim.readable, entries: trim.entries, readableBytes: trim.readableBytes } : {};
    const result = { ...verdict, size, storedSize, sha256, pcheck: pcheck && summarizeP(pcheck), stats, trimmed: !!segs };
    if (verdict.status !== 'error') {
      // 2. Only now does the file count as present.
      await setRecord(root, key, {
        size, storedSize, sha256, ...trimInfo, status: verdict.status, problems: verdict.problems,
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

function writeAll(ah, buf, at) {
  const n = ah.write(buf, { at });
  if (n !== buf.length) {
    const e = new Error(`short write at ${at}: ${n} of ${buf.length} bytes (disk or quota full?)`);
    e.name = 'QuotaExceededError';
    throw e;
  }
}

function summarizeP(pc) {
  return { ok: pc.ok, count: pc.count, flags: pc.flags, errors: pc.errors };
}

async function runDeepVerify({ root: rootName, entries, chunkSize = DEFAULT_CHUNK }) {
  const root = await getRoot(rootName, { create: false });
  const state = await readState(root);
  const storedOf = (e) => { const r = state.files[entryKey(e)]; return r ? (r.storedSize ?? r.size) : 0; };
  const bytesTotal = entries.reduce((s, e) => s + storedOf(e), 0);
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
      // A trimmed copy: the game sees rec.size bytes; the stored bytes have their own hash.
      const trimmed = !!rec.segments;
      const virtualSize = trimmed ? rec.size : size;
      let pcheck;
      if (entry.kind === 'p') {
        pcheck = await checkPArchive((off, len) => { const b = new Uint8Array(len); const n = ah.read(b, { at: off }); return b.subarray(0, n); }, virtualSize);
      }
      const sha256 = hash.hex();
      const verdict = verifyEntry(entry, { size: virtualSize, sha256: trimmed ? rec.sha256 : sha256, pcheck });
      const expectStored = trimmed ? rec.storedSha256 : rec.sha256;
      if (trimmed && size !== rec.storedSize) {
        verdict.problems.push({ check: 'stored size', expected: String(rec.storedSize), found: String(size), severity: 'error' });
        verdict.status = 'error';
      }
      if (sha256 !== expectStored) {
        verdict.problems.push({ check: 'stored copy', expected: expectStored, found: sha256, severity: 'error' });
        verdict.status = 'error';
      }
      self.postMessage({ type: 'file', key, result: { ...verdict, size: virtualSize, storedSize: size, sha256: trimmed ? rec.sha256 : sha256, pcheck: pcheck && summarizeP(pcheck), trimmed } });
    } catch (e) {
      if (e instanceof Cancelled) throw e;
      self.postMessage({ type: 'file', key, result: { status: 'error', problems: [{ check: 'read', expected: 'readable', found: describeStorageError(e), severity: 'error' }] } });
    } finally {
      if (ah) try { ah.close(); } catch {}
      progress.finishFile(storedOf(entry));
    }
  }
}
