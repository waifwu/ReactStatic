// Probes OPFS features that exist only in Workers (see lib/features.js).
(async () => {
  const out = { workerSyncAccessHandle: false, syncHandleReadOnlyShared: null };
  try {
    const top = await navigator.storage.getDirectory();
    const d = await top.getDirectoryHandle('mbr-feature-probe', { create: true });
    const h = await d.getFileHandle('probe', { create: true });
    if (typeof h.createSyncAccessHandle !== 'function') { self.postMessage(out); return; }
    const a = await h.createSyncAccessHandle();
    const n = a.write(new Uint8Array([1, 2, 3]), { at: 0 });
    a.flush();
    out.workerSyncAccessHandle = n === 3 && a.getSize() === 3;
    a.close();
    // Two read-only handles at once: Chrome's `mode` option. Browsers without
    // it ignore the option and the second open fails on the exclusive lock.
    let r1 = null, r2 = null;
    try {
      r1 = await h.createSyncAccessHandle({ mode: 'read-only' });
      r2 = await h.createSyncAccessHandle({ mode: 'read-only' });
      out.syncHandleReadOnlyShared = true;
    } catch (e) {
      out.syncHandleReadOnlyShared = false;
      out.readOnlyError = e.name;
    } finally {
      if (r1) r1.close();
      if (r2) r2.close();
    }
  } catch (e) {
    out.workerError = `${e.name}: ${e.message}`;
  }
  self.postMessage(out);
})();
