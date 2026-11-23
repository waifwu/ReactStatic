// Browser test helper: runs lib/vfs.js in 'sync' mode inside a dedicated
// Worker (the plan §4.4 fallback host model) and reports back.
import { mountGameFs } from '../../lib/vfs.js';
import { makeTestSet } from '../fixtures/test-set.js';
import { benchReads } from './bench-reads.js';

self.onmessage = async (ev) => {
  const m = ev.data;
  try {
    if (m.cmd === 'check') self.postMessage({ ok: true, result: await check(m) });
    else if (m.cmd === 'bench') self.postMessage({ ok: true, result: await bench(m) });
    else if (m.cmd === 'hold') {
      // Mount and keep the handles open until told to release (lock tests).
      self.fs = await mountGameFs({ root: m.root, mode: 'sync', manifest: m.manifest, autoFlushMs: null });
      self.postMessage({ ok: true, result: { info: self.fs.info } });
    } else if (m.cmd === 'release') {
      await self.fs.unmount();
      self.postMessage({ ok: true, result: {} });
    }
  } catch (e) {
    self.postMessage({ ok: false, error: `${e.name}: ${e.message}\n${e.stack}` });
  }
};

async function check({ root, manifest, scale }) {
  const set = makeTestSet({ scale });
  const fs = await mountGameFs({ root, mode: 'sync', manifest, blockSize: 4096, cacheBytes: 64 * 1024, autoFlushMs: null });
  const problems = [];
  for (const f of set.files) {
    const path = `C:\\${f.dir}\\${f.name.toUpperCase()}`;
    const whole = fs.readAtSync(path, 0, f.bytes.length + 10);
    if (whole.length !== f.bytes.length || whole.some((b, i) => b !== f.bytes[i])) problems.push(`whole read differs: ${path}`);
    const off = Math.floor(f.bytes.length / 3);
    const part = fs.readAtSync(path, off, 5000);
    const want = f.bytes.subarray(off, off + 5000);
    if (part.length !== want.length || part.some((b, i) => b !== want[i])) problems.push(`range read differs: ${path}`);
  }
  const fd = fs.open('replay\\vs42_0.rpd', { write: true, create: true, truncate: true });
  fs.writeSync(fd, new Uint8Array([4, 2]), 0);
  fs.close(fd);
  await fs.flush();
  const listed = fs.list('replay\\*.RPD').map((e) => e.name);
  const info = { ...fs.info, stats: { ...fs.cache.stats } };
  await fs.unmount();
  // remount and read the replay back
  const fs2 = await mountGameFs({ root, mode: 'sync', manifest, autoFlushMs: null });
  const back = Array.from(fs2.readAtSync('C:\\ReACT\\replay\\VS42_0.RPD', 0, 10));
  await fs2.unmount();
  return { problems, listed, back, info };
}

async function bench({ root, manifest, path, size, blockSizes, cacheBytes }) {
  const out = [];
  for (const blockSize of blockSizes) {
    const fs = await mountGameFs({ root, mode: 'sync', manifest, requireComplete: false, blockSize, cacheBytes, autoFlushMs: null });
    out.push({ blockSize, ...(await benchReads(fs, path, size, { sync: true })) });
    await fs.unmount();
  }
  // no cache at all: every read goes to the sync access handle
  const fs = await mountGameFs({ root, mode: 'sync', manifest, requireComplete: false, cacheBytes: 0, autoFlushMs: null });
  out.push({ blockSize: 0, ...(await benchReads(fs, path, size, { sync: true })) });
  await fs.unmount();
  return out;
}
