// Import page UI. All logic lives in lib/; this file wires it to the DOM.
//
// Test hook: window.mbImport exposes the same functions the buttons use, so
// browser tests can import File objects without a native folder picker:
//   await mbImport.addCandidates(items)   // File[], file or directory handles, or {name,size,path,ref}[]
//   await mbImport.runImport()            // resolves with the worker result
//   await mbImport.refresh()              // re-check storage, returns quickVerify()
// Options (manifest, OPFS root) can be overridden before use with
// mbImport.configure({ manifest, root }).

import { MANIFEST, entryKey, fmtBytes } from './lib/manifest.js';
import {
  candidatesFromDirectoryHandle, candidatesFromFileList, candidatesFromDrop, quickVerify, planImport,
  startImport, startDeepVerify, storageInfo, requestPersistence, clearData, removeExtras,
} from './lib/import-client.js';
import { DEFAULT_ROOT, getRoot, getDir, getFileIfExists, describeStorageError } from './lib/opfs.js';
import { detectFeatures, unsupportedReason } from './lib/features.js';
import { checkPArchive } from './lib/pfile.js';
import { mountGameFs } from './lib/vfs.js';

const $ = (id) => document.getElementById(id);
const cfg = { manifest: MANIFEST, root: DEFAULT_ROOT };
let candidates = [];
let rows = new Map(); // key -> { status, detail }
let lastVerify = null;
let lastPlan = null;
let running = null; // { cancel }

// ------------------------------------------------------------ rendering

function setMessage(text, kind = '') {
  const m = $('message');
  m.hidden = !text;
  m.textContent = text || '';
  m.className = `banner ${kind}`;
}

const STATUS_TEXT = { ok: 'Imported', warning: 'Imported (warning)', error: 'Problem', missing: 'Not imported', copy: 'Will copy', skip: 'Already imported', busy: 'Copying…' };

function problemText(problems) {
  return (problems || []).map((p) => `${p.check}: expected ${p.expected}, found ${p.found}`).join('; ');
}

function render() {
  const tb = $('files').querySelector('tbody');
  tb.textContent = '';
  for (const e of cfg.manifest) {
    const key = entryKey(e);
    const r = rows.get(key) || { status: 'missing', detail: '' };
    const tr = document.createElement('tr');
    tr.dataset.key = key;
    const td = (text, cls) => { const c = document.createElement('td'); c.textContent = text; if (cls) c.className = cls; tr.append(c); return c; };
    td(key);
    td(e.size.toLocaleString('en-US'), 'num');
    td(STATUS_TEXT[r.status] || r.status, `st ${r.status}`);
    td(r.detail || '', 'details');
    tb.append(tr);
  }
  const extras = lastVerify ? lastVerify.extra : [];
  $('extras').hidden = extras.length === 0;
  $('extras-list').textContent = extras.join(', ');
  const rej = $('rejected');
  rej.textContent = '';
  for (const r of (lastPlan ? lastPlan.rejected : [])) {
    const li = document.createElement('li');
    li.textContent = `${r.path}: ${r.reason}`;
    rej.append(li);
  }
  $('import').disabled = !!running || !lastPlan || lastPlan.copy.length === 0;
  $('cancel').disabled = !running;
  for (const id of ['verify', 'deep-verify', 'clear-game', 'clear-all', 'pick-clear', 'extras-remove']) $(id).disabled = !!running;
}

function rowsFromVerify(v) {
  rows = new Map();
  for (const f of v.files) {
    let detail = problemText(f.problems);
    if (!detail && f.record) {
      detail = `SHA-256 ${f.record.sha256.slice(0, 16)}…` + (f.record.pcheck ? `, ${f.record.pcheck.count} archive entries` : '');
      // A trimmed copy: only what the game can read is stored (lib/ptrim.js).
      if (f.record.segments) detail += `; stored ${f.record.storedSize.toLocaleString('en-US')} B (${f.record.readable} entries the game can read)`;
    }
    rows.set(f.key, { status: f.status, detail });
  }
}

function applyPlan(plan) {
  for (const c of plan.copy) rows.set(c.key, { status: 'copy', detail: `from ${c.candidate.path}` });
  for (const m of plan.missing) {
    const prev = rows.get(m.key);
    if (prev && (prev.status === 'error')) continue;
    const rejected = plan.rejected.filter((r) => r.key === m.key);
    rows.set(m.key, { status: 'missing', detail: rejected.length ? 'no file with the right size was picked (see notes below)' : candidates.length ? 'not found in the picked folders' : '' });
  }
}

async function refresh() {
  try {
    lastVerify = await quickVerify(cfg);
    rowsFromVerify(lastVerify);
    lastPlan = candidates.length ? await planImport(candidates, cfg) : null;
    if (lastPlan) applyPlan(lastPlan);
    updatePickSummary();
    render();
    if (lastVerify.complete) setMessage('All files are imported and checked.', 'ok');
    await refreshStorage();
    await fillLister();
    return lastVerify;
  } catch (e) {
    setMessage(describeStorageError(e), 'error');
    throw e;
  }
}

function updatePickSummary() {
  if (!candidates.length) { $('pick-summary').textContent = 'No folders picked yet.'; return; }
  const p = lastPlan;
  const parts = [`${candidates.length} files picked`];
  if (p) {
    parts.push(`${p.copy.length} to copy (${fmtBytes(p.copyBytes)}${p.storeBytes < p.copyBytes ? `; ${fmtBytes(p.storeBytes)} will be stored` : ''})`);
    if (p.skip.length) parts.push(`${p.skip.length} already imported`);
    if (p.missing.length) parts.push(`${p.missing.length} still missing`);
    if (p.ignored) parts.push(`${p.ignored} other files ignored`);
  }
  $('pick-summary').textContent = parts.join(' · ');
}

async function refreshStorage() {
  const s = await storageInfo();
  $('s-usage').textContent = s.usage == null ? 'unknown' : fmtBytes(s.usage);
  $('s-quota').textContent = s.quota == null ? 'unknown' : fmtBytes(s.quota);
  $('s-persist').textContent = s.persisted == null ? 'not supported' : s.persisted ? 'yes (the browser will not evict it)' : 'no (the browser may evict it under storage pressure)';
  $('persist').hidden = !s.canPersist || s.persisted === true;
  return s;
}

// ------------------------------------------------------------ picking

async function addCandidates(list) {
  // Accepts File objects, FileSystemFileHandle / FileSystemDirectoryHandle
  // (what showDirectoryPicker and getAsFileSystemHandle return), or ready
  // { name, size, path, ref } candidates. Duck-typed so objects from another
  // frame (tests) work too.
  const norm = [];
  for (const x of Array.from(list)) {
    if (x && x.kind === 'directory') norm.push(...(await candidatesFromDirectoryHandle(x)));
    else if (x && x.kind === 'file' && typeof x.getFile === 'function') norm.push({ name: x.name, size: (await x.getFile()).size, path: x.name, ref: x });
    else if (x && typeof x.slice === 'function' && typeof x.size === 'number' && 'name' in x) norm.push({ name: x.name, size: x.size, path: x.webkitRelativePath || x.name, ref: x });
    else norm.push(x);
  }
  const seen = new Set(candidates.map((c) => c.path + '\0' + c.size));
  for (const c of norm) if (!seen.has(c.path + '\0' + c.size)) candidates.push(c);
  return refresh();
}

async function pickWithDirectoryPicker() {
  let dir;
  try { dir = await window.showDirectoryPicker({ id: 'mbr-import', mode: 'read' }); }
  catch (e) { if (e.name === 'AbortError') return; throw e; }
  setMessage('Reading folder…');
  try { await addCandidates(await candidatesFromDirectoryHandle(dir)); setMessage(''); }
  catch (e) { setMessage(e.message, 'error'); }
}

// ------------------------------------------------------------ import

async function runImport({ chunkSize } = {}) {
  if (running) throw new Error('already running');
  const plan = await planImport(candidates, cfg);
  lastPlan = plan;
  if (!plan.copy.length) { setMessage('Nothing to copy.'); return { cancelled: false, results: new Map() }; }
  const s = await storageInfo();
  if (s.quota != null && s.usage != null && s.quota - s.usage < plan.storeBytes) {
    setMessage(`Warning: the browser reports ${fmtBytes(s.quota - s.usage)} free for this site but ${fmtBytes(plan.storeBytes)} is needed. The import may stop with a storage error.`, 'error');
  } else setMessage('');
  if (s.canPersist && !s.persisted) requestPersistence().then(refreshStorage).catch(() => {});
  $('progress').hidden = false;
  const t0 = performance.now();
  const run = startImport(plan, {
    root: cfg.root, chunkSize,
    onProgress: (m) => {
      rows.set(m.key, { status: 'busy', detail: `${(m.fileDone / 1048576).toFixed(0)} / ${(m.fileTotal / 1048576).toFixed(0)} MiB` });
      $('p-file').textContent = `${m.key}: ${fmtBytes(m.fileDone)} of ${fmtBytes(m.fileTotal)}`;
      $('p-file-bar').value = m.fileTotal ? m.fileDone / m.fileTotal : 1;
      $('p-all').textContent = `${fmtBytes(m.bytesDone)} of ${fmtBytes(m.bytesTotal)} · ${m.mbps.toFixed(0)} MiB/s`;
      $('p-all-bar').value = m.bytesTotal ? m.bytesDone / m.bytesTotal : 1;
      const tr = document.querySelector(`tr[data-key="${CSS.escape(m.key)}"]`);
      if (tr) { tr.children[2].textContent = STATUS_TEXT.busy; tr.children[2].className = 'st busy'; tr.children[3].textContent = rows.get(m.key).detail; }
    },
    onFile: (key, r) => { rows.set(key, { status: r.status, detail: problemText(r.problems) }); render(); },
  });
  running = run;
  render();
  const res = await run.promise;
  running = null;
  res.seconds = (performance.now() - t0) / 1000;
  await refresh();
  if (res.error) setMessage(`Import stopped: ${res.error.message}`, 'error');
  else if (res.cancelled) setMessage('Import cancelled. Files that finished are kept; the interrupted one was removed and will be copied again next time.');
  else if (lastVerify && lastVerify.complete) setMessage(`All files are imported and checked (${res.seconds.toFixed(1)} s; ${fmtBytes(lastVerify.storedBytes)} stored).`, 'ok');
  else {
    const bad = [...res.results.entries()].filter(([, r]) => r.status === 'error');
    setMessage(bad.length ? `Import finished with problems: ${bad.map(([k, r]) => `${k} (${problemText(r.problems)})`).join('; ')}` : 'Import finished; some files are still missing (see the table).', 'error');
  }
  return res;
}

async function runDeepVerify() {
  $('progress').hidden = false;
  const run = startDeepVerify({
    ...cfg,
    onProgress: (m) => {
      $('p-file').textContent = `${m.key}: ${fmtBytes(m.fileDone)} of ${fmtBytes(m.fileTotal)}`;
      $('p-file-bar').value = m.fileTotal ? m.fileDone / m.fileTotal : 1;
      $('p-all').textContent = `${fmtBytes(m.bytesDone)} of ${fmtBytes(m.bytesTotal)} · ${m.mbps.toFixed(0)} MiB/s`;
      $('p-all-bar').value = m.bytesTotal ? m.bytesDone / m.bytesTotal : 1;
    },
    onFile: (key, r) => { if (r.status !== 'missing') rows.set(key, { status: r.status, detail: problemText(r.problems) || `re-hashed: ${r.sha256.slice(0, 16)}…` }); render(); },
  });
  running = run;
  render();
  const res = await run.promise;
  running = null;
  render();
  const bad = [...res.results.values()].filter((r) => r.status === 'error').length;
  setMessage(res.error ? `Check stopped: ${res.error.message}` : bad ? `${bad} stored files failed the re-hash.` : 'Every stored file re-hashed and matches.', res.error || bad ? 'error' : 'ok');
  return res;
}

// ------------------------------------------------------------ user area, clearing, lister

function confirmDialog(text, okLabel) {
  const d = $('confirm');
  $('confirm-text').textContent = text;
  $('confirm-ok').textContent = okLabel;
  d.returnValue = '';
  d.showModal();
  return new Promise((res) => d.addEventListener('close', () => res(d.returnValue === 'ok'), { once: true }));
}

async function withUserFs(fn) {
  const fs = await mountGameFs({ root: cfg.root, manifest: cfg.manifest, requireComplete: false, autoFlushMs: null, cacheBytes: 0 });
  try { return await fn(fs); } finally { await fs.unmount(); }
}

async function exportUser() {
  const zip = await withUserFs(async (fs) => fs.exportUserZip());
  const a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([zip], { type: 'application/zip' }));
  a.download = `meltyblood-react-saves-${new Date().toISOString().slice(0, 10)}.zip`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 10000);
}

async function importUser(file) {
  try {
    const n = await withUserFs(async (fs) => fs.importUserZip(new Uint8Array(await file.arrayBuffer())));
    setMessage(`Restored ${n.length} files from ${file.name}.`, 'ok');
  } catch (e) { setMessage(`Could not restore ${file.name}: ${e.message}`, 'error'); }
}

async function fillLister() {
  const sel = $('lister-file');
  const keep = sel.value;
  sel.textContent = '';
  for (const f of (lastVerify ? lastVerify.files : [])) {
    if (f.entry.kind !== 'p' || !f.record) continue;
    const o = document.createElement('option');
    o.value = f.key; o.textContent = f.key;
    sel.append(o);
  }
  if (keep) sel.value = keep;
  $('lister-go').disabled = sel.options.length === 0;
}

async function listArchive(key) {
  const [dirName, name] = key.split('/');
  const root = await getRoot(cfg.root);
  const dir = await getDir(root, ['game', dirName]);
  const h = dir && (await getFileIfExists(dir, name));
  if (!h) return 'not imported';
  const file = await h.getFile();
  const r = await checkPArchive(async (o, l) => new Uint8Array(await file.slice(o, o + l).arrayBuffer()), file.size, { names: true });
  const lines = [`${r.count} entries, flags ${r.flags}, self-check ${r.ok ? 'ok' : 'FAILED: ' + r.errors.join('; ')}`];
  if (r.table) for (const e of r.table.entries) lines.push(`0x${e.offset.toString(16).padStart(8, '0')} ${String(e.size).padStart(10)} ${e.name}`);
  return lines.join('\n');
}

// ------------------------------------------------------------ wiring

async function init() {
  const features = await detectFeatures();
  const fl = $('features');
  for (const [k, v] of Object.entries(features)) {
    const dt = document.createElement('dt'); dt.textContent = k;
    const dd = document.createElement('dd'); dd.textContent = typeof v === 'boolean' ? (v ? 'yes' : 'no') : String(v);
    fl.append(dt, dd);
  }
  const why = unsupportedReason(features);
  if (why) { $('unsupported').textContent = why; $('unsupported').hidden = false; }
  // Folder pickers: the native directory picker where it exists, else the
  // webkitdirectory input (Firefox, Safari). Drag and drop works everywhere.
  $('pick-dir').hidden = !features.showDirectoryPicker;
  $('pick-input-label').hidden = features.showDirectoryPicker;
  $('pick-dir').addEventListener('click', () => pickWithDirectoryPicker().catch((e) => setMessage(e.message, 'error')));
  $('pick-input').addEventListener('change', (ev) => { addCandidates(candidatesFromFileList(ev.target.files)); ev.target.value = ''; });
  $('pick-clear').addEventListener('click', () => { candidates = []; lastPlan = null; refresh(); });
  const drop = $('drop');
  drop.addEventListener('dragover', (ev) => { ev.preventDefault(); drop.classList.add('over'); });
  drop.addEventListener('dragleave', () => drop.classList.remove('over'));
  drop.addEventListener('drop', (ev) => {
    ev.preventDefault();
    drop.classList.remove('over');
    const p = candidatesFromDrop(ev.dataTransfer); // must run synchronously inside the event
    setMessage('Reading dropped folders…');
    p.then((c) => { setMessage(''); return addCandidates(c); }).catch((e) => setMessage(e.message, 'error'));
  });
  $('import').addEventListener('click', () => runImport().catch((e) => setMessage(describeStorageError(e), 'error')));
  $('cancel').addEventListener('click', () => running && running.cancel());
  $('verify').addEventListener('click', () => refresh());
  $('deep-verify').addEventListener('click', () => runDeepVerify());
  $('persist').addEventListener('click', async () => {
    const ok = await requestPersistence();
    await refreshStorage();
    if (!ok) setMessage('The browser declined persistent storage. Firefox asks with a prompt; Chrome and Safari decide from how you use the site (bookmarking or installing it helps). Your data is still stored, but could be evicted when the disk is nearly full.');
  });
  $('extras-remove').addEventListener('click', async () => { await removeExtras(lastVerify.extra, cfg); await refresh(); });
  $('user-export').addEventListener('click', () => exportUser().catch((e) => setMessage(e.message, 'error')));
  $('user-import').addEventListener('change', (ev) => { const f = ev.target.files[0]; ev.target.value = ''; if (f) importUser(f); });
  $('clear-game').addEventListener('click', async () => {
    if (!(await confirmDialog('Delete the imported game files from this browser? Your saves, configs and replays are kept. You will need to import the files again to play.', 'Delete game files'))) return;
    try { await clearData('game', cfg); setMessage('Imported game files deleted.'); } catch (e) { setMessage(e.message, 'error'); }
    await refresh();
  });
  $('clear-all').addEventListener('click', async () => {
    if (!(await confirmDialog('Delete everything this page stored: the imported game files and your saves, configs and replays? Export your saves first if you want to keep them. This cannot be undone.', 'Delete everything'))) return;
    try { await clearData('all', cfg); setMessage('All stored data deleted.'); } catch (e) { setMessage(e.message, 'error'); }
    await refresh();
  });
  $('lister-go').addEventListener('click', async () => { $('lister-out').textContent = 'Reading…'; $('lister-out').textContent = await listArchive($('lister-file').value); });
  window.addEventListener('beforeunload', (ev) => { if (running) { ev.preventDefault(); ev.returnValue = ''; } });
  if (!why) await refresh();
  else render();
  document.documentElement.dataset.ready = '1';
}

window.mbImport = {
  configure(o) { Object.assign(cfg, o); candidates = []; lastPlan = null; return refresh(); },
  addCandidates, runImport, runDeepVerify, refresh,
  cancel: () => running && running.cancel(),
  get rows() { return Object.fromEntries(rows); },
  get plan() { return lastPlan; },
  clearData: (what) => clearData(what, cfg),
};

init().catch((e) => setMessage(describeStorageError(e), 'error'));
