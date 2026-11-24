// Main-thread side of the import: collect candidate files from the three
// pickers, plan the import against the manifest, drive the worker, verify what
// is stored, report storage, clear data. No DOM code here; the page (app.js)
// and the browser tests both call these functions.

import { MANIFEST, matchCandidates, verifyEntry, diffStored, entryKey, GAME_DIR } from './manifest.js';
import { checkPArchive, readCheckedTable } from './pfile.js';
import { trimPlan, coverageProblems } from './ptrim.js';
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

// ---------------------------------------------------------------- trimming

const fileReader = (file) => async (o, l) => new Uint8Array(await file.slice(o, o + l).arrayBuffer());

/**
 * lib/ptrim.js trimPlan for the archives with a lookup role. sources: Map(key ->
 * { file, size }) where `size` is the size the game sees (a trimmed stored copy
 * still holds its header and table at the original offsets). Archives without a
 * source count as empty.
 */
async function planFor(manifest, sources) {
  const archives = [];
  for (const e of manifest) {
    if (e.kind !== 'p' || !e.lookup) continue;
    const src = sources.get(entryKey(e));
    let table = null;
    if (src) try { table = await readCheckedTable(fileReader(src.file), src.size); } catch { table = null; }
    archives.push({ key: entryKey(e), lookup: e.lookup, table, size: src ? src.size : e.size });
  }
  return trimPlan(archives);
}

// ---------------------------------------------------------------- status

/**
 * What is stored, judged against the manifest without re-hashing: completion
 * record present and not failed, stored size equal to the record and the
 * manifest, (for .p files) the table self-check re-run on the stored copy, and
 * for trimmed copies that they still hold everything the game can read given the
 * other archives stored now (lib/ptrim.js coverageProblems).
 * Returns { files: [{ entry, key, status: 'ok'|'warning'|'error'|'missing', problems, record }],
 *           extra: [path], complete, storedBytes }.
 */
export async function quickVerify({ root: rootName = DEFAULT_ROOT, manifest = MANIFEST } = {}) {
  const root = await getRoot(rootName);
  const state = await readState(root);
  const game = await getDir(root, [GAME_DIR]);
  const stored = game ? (await listTree(game)).map((s) => ({ dir: s.parts.join('/'), name: s.name, size: s.size, handle: s.handle })) : [];
  const { present, extra } = diffStored(manifest, stored);
  const byKey = new Map(present.map((p) => [entryKey(p.entry), p.stored]));
  const files = [];
  const sources = new Map();
  let storedBytes = 0;
  for (const entry of manifest) {
    const key = entryKey(entry);
    const rec = state.files[key];
    const s = byKey.get(key);
    if (s) storedBytes += s.size;
    if (!rec) {
      files.push({ entry, key, status: 'missing', problems: s ? [{ check: 'present', expected: 'completed import', found: `incomplete copy (${s.size} bytes, no completion record)`, severity: 'error' }] : [], record: null });
      continue;
    }
    if (!s) {
      files.push({ entry, key, status: 'error', problems: [{ check: 'present', expected: 'stored file', found: 'completion record exists but the file is gone', severity: 'error' }], record: rec });
      continue;
    }
    // A trimmed copy (rec.segments) is shorter than the file the game sees (rec.size).
    const vsize = rec.segments ? rec.size : s.size;
    const expectStored = rec.storedSize ?? rec.size;
    let pcheck;
    if (entry.kind === 'p') {
      const file = await s.handle.getFile();
      pcheck = await checkPArchive(fileReader(file), vsize);
      if (expectStored === s.size) sources.set(key, { file, size: vsize });
    }
    const v = verifyEntry(entry, { size: vsize, sha256: rec.sha256, pcheck });
    if (expectStored !== s.size) {
      v.problems.push({ check: 'stored size', expected: String(expectStored), found: String(s.size), severity: 'error' });
      v.status = 'error';
    }
    files.push({ entry, key, status: v.status, problems: v.problems, record: rec });
  }
  // Trimmed copies must hold every entry the game can read with the archives stored now.
  const roles = manifest.filter((e) => e.kind === 'p' && e.lookup);
  if (roles.length && roles.every((e) => sources.has(entryKey(e)))) {
    const plan = await planFor(manifest, sources);
    const segs = new Map(files.filter((f) => f.record && f.record.segments).map((f) => [f.key, f.record.segments]));
    for (const { key, missing } of coverageProblems(plan, segs)) {
      const f = files.find((x) => x.key === key);
      f.problems.push({ check: 'trimmed copy', expected: 'every entry the game can read', found: `bytes ${missing[0]}-${missing[1]} were left out because an archive searched before it, as imported then, had those names; import this file again`, severity: 'error' });
      f.status = 'error';
    }
  }
  const extraPaths = extra.map((x) => `${x.dir}/${x.name}`);
  return { files, extra: extraPaths, complete: files.every((f) => f.status === 'ok' || f.status === 'warning'), storedBytes };
}

// ---------------------------------------------------------------- import

/**
 * Plan: which manifest entries to copy from which candidate, which are already
 * done (skipped), which are missing or wrong. Pure apart from reading state and the
 * archive tables. copyBytes is what will be read, storeBytes what will be stored
 * (smaller when archives are trimmed; trim: false stores every file whole).
 */
export async function planImport(candidates, { root = DEFAULT_ROOT, manifest = MANIFEST, force = false, trim = true } = {}) {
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
  plan.manifest = manifest;
  plan.trim = trim;
  plan.storeBytes = plan.copyBytes;
  if (trim && plan.copy.some((c) => c.entry.lookup)) {
    // Same inputs as the worker will use: the picked files, else the stored copies.
    const sources = new Map();
    for (const c of plan.copy) sources.set(c.key, { file: await toFile(c.candidate.ref), size: c.entry.size });
    for (const f of status.files) {
      if (sources.has(f.key) || !f.record || (f.status !== 'ok' && f.status !== 'warning')) continue;
      const dir = await getDir(await getRoot(root), [GAME_DIR, f.entry.dir]);
      const fh = dir && (await dir.getFileHandle(f.entry.name).catch(() => null));
      if (fh) sources.set(f.key, { file: await fh.getFile(), size: f.record.size });
    }
    const tp = await planFor(manifest, sources);
    plan.storeBytes = plan.copy.reduce((s, c) => s + (tp.has(c.key) ? tp.get(c.key).storedSize : c.entry.size), 0);
  }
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
      w.postMessage({ type: 'import', root, jobs, chunkSize, manifest: plan.manifest && plan.manifest.map((e) => ({ ...e })), trim: plan.trim !== false });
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
