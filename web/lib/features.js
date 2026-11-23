// Feature detection for the import page and the browser tests. Reports what
// this browser actually does rather than what it is assumed to do.

export async function detectFeatures() {
  const f = {
    secureContext: globalThis.isSecureContext === true,
    opfs: !!(navigator.storage && navigator.storage.getDirectory),
    showDirectoryPicker: typeof globalThis.showDirectoryPicker === 'function',
    webkitdirectory: 'webkitdirectory' in document.createElement('input'),
    dropEntries: typeof DataTransferItem !== 'undefined' && 'webkitGetAsEntry' in DataTransferItem.prototype,
    dropHandles: typeof DataTransferItem !== 'undefined' && 'getAsFileSystemHandle' in DataTransferItem.prototype,
    storageEstimate: !!(navigator.storage && navigator.storage.estimate),
    storagePersist: !!(navigator.storage && navigator.storage.persist),
    decompressDeflateRaw: (() => { try { new DecompressionStream('deflate-raw'); return true; } catch { return false; } })(),
    shiftJisDecoder: (() => { try { new TextDecoder('shift_jis'); return true; } catch { return false; } })(),
    jspi: typeof WebAssembly !== 'undefined' && typeof WebAssembly.Suspending === 'function',
    sharedArrayBuffer: typeof SharedArrayBuffer === 'function' && globalThis.crossOriginIsolated === true,
    mainThreadCreateWritable: null,
    workerSyncAccessHandle: null,
    syncHandleReadOnlyShared: null,
    userAgent: navigator.userAgent,
  };
  if (f.opfs) {
    try {
      const top = await navigator.storage.getDirectory();
      const d = await top.getDirectoryHandle('mbr-feature-probe', { create: true });
      const h = await d.getFileHandle('probe', { create: true });
      f.mainThreadCreateWritable = typeof h.createWritable === 'function';
      const r = await probeInWorker();
      Object.assign(f, r);
      await top.removeEntry('mbr-feature-probe', { recursive: true });
    } catch (e) {
      f.opfsError = `${e.name}: ${e.message}`;
    }
  }
  return f;
}

function probeInWorker() {
  return new Promise((resolve) => {
    const w = new Worker(new URL('./feature-worker.js', import.meta.url), { type: 'module' });
    const t = setTimeout(() => { w.terminate(); resolve({ workerSyncAccessHandle: false, workerError: 'timeout' }); }, 10000);
    w.onmessage = (ev) => { clearTimeout(t); w.terminate(); resolve(ev.data); };
    w.onerror = (e) => { clearTimeout(t); w.terminate(); resolve({ workerSyncAccessHandle: false, workerError: e.message }); };
  });
}

/** Can this browser run the import at all? Returns null or a message. */
export function unsupportedReason(f) {
  if (!f.secureContext) return 'This page must be opened over https:// or from http://localhost (browser storage needs a secure context).';
  if (!f.opfs) return 'This browser has no Origin Private File System. Use a current Chrome, Edge, Firefox or Safari.';
  if (f.opfsError) return `Browser storage is not available here (${f.opfsError}). Private windows often block it; use a normal window.`;
  if (f.workerSyncAccessHandle === false) return `This browser cannot write large files from a worker (${f.workerError || 'no createSyncAccessHandle'}). Update it to a current version.`;
  return null;
}
