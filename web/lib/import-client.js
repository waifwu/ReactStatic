// Main-thread side of the import: collect candidate files from the three
// pickers, plan the import against the manifest, drive the worker, verify what
// is stored, report storage, clear data. No DOM code here; the page (app.js)
// and the browser tests both call these functions.

import { MANIFEST, matchCandidates, verifyEntry, diffStored, entryKey, GAME_DIR } from './manifest.js';
import { checkPArchive } from './pfile.js';
import { DEFAULT_ROOT, getRoot, getDir, readState, listTree, removeIfExists, describeStorageError } from './opfs.js';

// ---------------------------------------------------------------- candidates
// A candidate is { name, size, path, ref } where ref is a File or a
// FileSystemFileHandle (resolved to a File just before the import).

const MAX_WALK = 20000;

/** Recursively collect files under a FileSystemDirectoryHandle (showDirectoryPicker or a dropped handle). */
export async function candidatesFromDirectoryHandle(dirHandle, prefix = dirHandle.name, out = [], budget = { n: MAX_WALK }) {
  for await (const [name, h] of dirHandle.entries()) {
    if (--budget.n < 0) throw new Error(`more than ${MAX_WALK} entries under the picked folder; pick the extracted game folders instead`);
    const path = `${prefix}/${name}`;
    if (h.kind === 'directory') await candidatesFromDirectoryHandle(h, path, out, budget);
    else out.push({ name, size: (await h.getFile()).size, path, ref: h });
  }
  return out;
}

/** From <input type=file webkitdirectory multiple> (or plain multiple). */
export function candidatesFromFileList(files) {
  return Array.from(files, (f) => ({ name: f.name, size: f.size, path: f.webkitRelativePath || f.name, ref: f }));
}

/**
 * From a drop event. Must be called synchronously inside the drop handler:
 * DataTransfer items are only readable during the event. Returns a promise.
 * Uses webkitGetAsEntry (all three browsers); directories are read with
 * readEntries() in a loop, because Chrome returns at most 100 entries per call.
 */
export function candidatesFromDrop(dataTransfer) {
  const entries = [];
  const looseFiles = [];
  for (const item of Array.from(dataTransfer.items || [])) {
    if (item.kind !== 'file') continue;
    const entry = item.webkitGetAsEntry ? item.webkitGetAsEntry() : null;
    if (entry) entries.push(entry);
    else { const f = item.getAsFile(); if (f) looseFiles.push(f); }
  }
  return (async () => {
    const out = candidatesFromFileList(looseFiles);
    const budget = { n: MAX_WALK };
    for (const e of entries) await walkEntry(e, e.name, out, budget);
    return out;
  })();
}

function walkEntry(entry, path, out, budget) {
  if (--budget.n < 0) return Promise.reject(new Error(`more than ${MAX_WALK} entries dropped`));
  if (entry.isFile) {
    return new Promise((res, rej) => entry.file((f) => { out.push({ name: f.name, size: f.size, path, ref: f }); res(); }, rej));
  }
  const reader = entry.createReader();
  return (async () => {
    for (;;) {
      const batch = await new Promise((res, rej) => reader.readEntries(res, rej));
      if (batch.length === 0) break;
      for (const child of batch) await walkEntry(child, `${path}/${child.name}`, out, budget);
    }
  })();
}

async function toFile(ref) {
  return typeof ref.getFile === 'function' ? ref.getFile() : ref;
}

// ---------------------------------------------------------------- status

/**
 * What is stored, judged against the manifest without re-hashing: completion
 * record present and not failed, stored size equal to the record and the
 * manifest, and (for .p files) the table self-check re-run on the stored copy.
 * Returns { files: [{ entry, key, status: 'ok'|'warning'|'error'|'missing', problems, record }], extra: [path], complete }.
 */
export async function quickVerify({ root: rootName = DEFAULT_ROOT, manifest = MANIFEST } = {}) {
  const root = await getRoot(rootName);
  const state = await readState(root);
  const game = await getDir(root, [GAME_DIR]);
  const stored = game ? (await listTree(game)).map((s) => ({ dir: s.parts.join('/'), name: s.name, size: s.size, handle: s.handle })) : [];
  const { present, extra } = diffStored(manifest, stored);
  const byKey = new Map(present.map((p) => [entryKey(p.entry), p.stored]));
  const files = [];
  for (const entry of manifest) {
    const key = entryKey(entry);
    const rec = state.files[key];
    const s = byKey.get(key);
    if (!rec) {
      files.push({ entry, key, status: 'missing', problems: s ? [{ check: 'present', expected: 'completed import', found: `incomplete copy (${s.size} bytes, no completion record)`, severity: 'error' }] : [], record: null });
      continue;
    }
    if (!s) {
      files.push({ entry, key, status: 'error', problems: [{ check: 'present', expected: 'stored file', found: 'completion record exists but the file is gone', severity: 'error' }], record: rec });
      continue;
    }
    let pcheck;
    if (entry.kind === 'p') {
      const file = await s.handle.getFile();
      pcheck = await checkPArchive(async (o, l) => new Uint8Array(await file.slice(o, o + l).arrayBuffer()), file.size);
    }
    const v = verifyEntry(entry, { size: s.size, sha256: rec.sha256, pcheck });
    if (rec.size !== s.size) {
      v.problems.push({ check: 'stored size', expected: String(rec.size), found: String(s.size), severity: 'error' });
      v.status = 'error';
    }
    files.push({ entry, key, status: v.status, problems: v.problems, record: rec });
  }
  const extraPaths = extra.map((x) => `${x.dir}/${x.name}`);
  return { files, extra: extraPaths, complete: files.every((f) => f.status === 'ok' || f.status === 'warning') };
}

// ---------------------------------------------------------------- import

/**
 * Plan: which manifest entries to copy from which candidate, which are already
 * done (skipped), which are missing or wrong. Pure apart from reading state.
 */
export async function planImport(candidates, { root = DEFAULT_ROOT, manifest = MANIFEST, force = false } = {}) {
  const { matches, ignored } = matchCandidates(manifest, candidates);
  const status = await quickVerify({ root, manifest });
  const done = new Map(status.files.filter((f) => f.status === 'ok' || f.status === 'warning').map((f) => [f.key, f]));
  const plan = { copy: [], skip: [], missing: [], rejected: [], ignored, extra: status.extra };
  for (const m of matches) {
    const key = entryKey(m.entry);
    for (const r of m.rejected) plan.rejected.push({ key, path: r.candidate.path, reason: r.reason });
    if (!force && done.has(key)) plan.skip.push({ key, entry: m.entry });
    else if (m.candidate) plan.copy.push({ key, entry: m.entry, candidate: m.candidate });
    else plan.missing.push({ key, entry: m.entry });
  }
  plan.copyBytes = plan.copy.reduce((s, c) => s + c.entry.size, 0);
  return plan;
}

/**
 * Run an import plan in the worker. Callbacks: onProgress(msg), onFile(key, result).
 * Returns { cancelled, error?, results: Map<key,result> } and exposes
 * .cancel() on the returned controller (see startImport).
 */
export function startImport(plan, { root = DEFAULT_ROOT, chunkSize, onProgress, onFile, worker } = {}) {
  const w = worker || new Worker(new URL('./import-worker.js', import.meta.url), { type: 'module' });
  const results = new Map();
  const promise = (async () => {
    const jobs = [];
    for (const c of plan.copy) jobs.push({ entry: { ...c.entry }, file: await toFile(c.candidate.ref) });
    return new Promise((resolve) => {
      w.onmessage = (ev) => {
        const m = ev.data;
        if (m.type === 'progress') onProgress && onProgress(m);
        else if (m.type === 'file') { results.set(m.key, m.result); onFile && onFile(m.key, m.result); }
        else if (m.type === 'done') {
          if (!worker) w.terminate();
          resolve({ cancelled: !!m.cancelled, error: m.error, results });
        }
      };
      w.onerror = (e) => { if (!worker) w.terminate(); resolve({ cancelled: false, error: { name: 'WorkerError', message: e.message || 'import worker failed to start' }, results }); };
      w.postMessage({ type: 'import', root, jobs, chunkSize });
    });
  })();
  return { promise, cancel: () => w.postMessage({ type: 'cancel' }), worker: w };
}

/** Re-hash every stored file in the worker (about 180 MB/s of CPU per core). */
export function startDeepVerify({ root = DEFAULT_ROOT, manifest = MANIFEST, onProgress, onFile } = {}) {
  const w = new Worker(new URL('./import-worker.js', import.meta.url), { type: 'module' });
  const results = new Map();
  const promise = new Promise((resolve) => {
    w.onmessage = (ev) => {
      const m = ev.data;
      if (m.type === 'progress') onProgress && onProgress(m);
      else if (m.type === 'file') { results.set(m.key, m.result); onFile && onFile(m.key, m.result); }
      else if (m.type === 'done') { w.terminate(); resolve({ cancelled: !!m.cancelled, error: m.error, results }); }
    };
    w.postMessage({ type: 'deep-verify', root, entries: manifest.map((e) => ({ ...e })) });
  });
  return { promise, cancel: () => w.postMessage({ type: 'cancel' }) };
}

// ---------------------------------------------------------------- storage

export async function storageInfo() {
  const s = navigator.storage;
  const info = { usage: null, quota: null, persisted: null, canPersist: !!(s && s.persist) };
  if (s && s.estimate) { const e = await s.estimate(); info.usage = e.usage; info.quota = e.quota; }
  if (s && s.persisted) info.persisted = await s.persisted();
  return info;
}

export async function requestPersistence() {
  if (!navigator.storage || !navigator.storage.persist) return null;
  return navigator.storage.persist();
}

/** Remove imported data. what: 'game' | 'user' | 'all'. */
export async function clearData(what = 'all', { root: rootName = DEFAULT_ROOT } = {}) {
  const top = await navigator.storage.getDirectory();
  try {
    if (what === 'all') { await removeIfExists(top, rootName, { recursive: true }); return; }
    const root = await getRoot(rootName);
    if (what === 'game') {
      await removeIfExists(root, 'import-state.json');
      await removeIfExists(root, GAME_DIR, { recursive: true });
    } else if (what === 'user') {
      await removeIfExists(root, 'user', { recursive: true });
    }
  } catch (e) {
    throw Object.assign(new Error(describeStorageError(e)), { name: e.name });
  }
}

/** Delete stored game files that are not in the manifest. */
export async function removeExtras(paths, { root: rootName = DEFAULT_ROOT } = {}) {
  const root = await getRoot(rootName);
  for (const p of paths) {
    const parts = p.split('/');
    const name = parts.pop();
    const dir = await getDir(root, [GAME_DIR, ...parts]);
    if (dir) await removeIfExists(dir, name);
  }
}
