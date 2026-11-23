// Read-latency benchmark shared by the main-thread (async) and Worker (sync)
// measurements. Access patterns modelled on what the game does with archives
// (plan §2.6): read an entry front to back in modest chunks; scattered small
// reads (headers, lookups); repeated small reads in a hot region.
//
// Browsers coarsen performance.now() without cross-origin isolation (to
// 0.1 ms or 1 ms), so per-read percentiles are only indicative; the mean
// (total time / reads) is the reliable figure.

function pct(arr, p) {
  const s = [...arr].sort((a, b) => a - b);
  return s[Math.min(s.length - 1, Math.floor((p / 100) * s.length))];
}

async function run(n, posOf, buf, read) {
  const times = [];
  const t0 = performance.now();
  for (let i = 0; i < n; i++) {
    const t = performance.now();
    await read(buf, posOf(i));
    times.push(performance.now() - t);
  }
  const total = performance.now() - t0;
  return { reads: n, meanus: (total / n) * 1000, p50us: pct(times, 50) * 1000, p99us: pct(times, 99) * 1000, mbps: (n * buf.length) / 1048576 / (total / 1000) };
}

/** fs: mounted GameFs; path: a large imported file of `size` bytes. */
export async function benchReads(fs, path, size, { sync = false } = {}) {
  const fd = fs.open(path);
  const read = sync ? (buf, pos) => fs.readSync(fd, buf, pos) : (buf, pos) => fs.read(fd, buf, pos);
  const lcg = (seed) => { let x = seed; return () => (x = (x * 1103515245 + 12345) >>> 0); };
  const res = {};
  const span = Math.min(size, 48 << 20);
  res.seq64k = await run(Math.floor(span / 65536), (i) => i * 65536, new Uint8Array(65536), read);
  const r1 = lcg(12345);
  res.rand4k = await run(400, () => r1() % (size - 4096), new Uint8Array(4096), read);
  const r2 = lcg(999);
  res.hot4k = await run(2000, () => (r2() % ((2 << 20) - 4096)) + (8 << 20), new Uint8Array(4096), read);
  fs.close(fd);
  res.stats = fs.cache ? { ...fs.cache.stats } : null;
  return res;
}
