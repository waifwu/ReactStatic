#!/usr/bin/env node
// Turn a run-browser.mjs --out report into the Markdown tables used in PROGRESS.md.
//   node web/tests/summarize-report.mjs report.json
import { readFileSync } from 'node:fs';

const reports = JSON.parse(readFileSync(process.argv[2], 'utf8'));
const f = (x, d = 0) => (x == null ? '–' : Number(x).toFixed(d));
for (const [browser, r] of Object.entries(reports)) {
  if (r.timeout) { console.log(`## ${browser}: timed out\n`); continue; }
  console.log(`## ${browser}: ${r.passed} passed, ${r.failed} failed (${r.seconds} s)\n${r.userAgent}\n`);
  const get = (name) => r.results.find((t) => t.name === name);
  const feat = get('features');
  if (feat && feat.info) {
    const keys = ['showDirectoryPicker', 'webkitdirectory', 'dropEntries', 'dropHandles', 'mainThreadCreateWritable', 'workerSyncAccessHandle', 'syncHandleReadOnlyShared', 'storagePersist', 'decompressDeflateRaw', 'shiftJisDecoder', 'jspi'];
    console.log(keys.map((k) => `${k}=${feat.info[k]}`).join(', ') + '\n');
  }
  for (const name of ['vfs async mode on OPFS', 'vfs sync mode in a Worker', 'locks: what a mounted sync-mode host blocks', 'storage estimate and persist() do not throw']) {
    const t = get(name);
    if (t) console.log(`- ${name}: ${t.ok ? 'ok' : 'FAIL'} ${JSON.stringify(t.info || t.error)}`);
  }
  const tp = get('bench: import throughput');
  if (tp && tp.info) {
    console.log(`\nImport of a ${tp.info.bytes / 1048576} MiB file (copy + SHA-256 + table check):\n\n| chunk | MiB/s | read ms | hash ms | write ms |\n|---|---|---|---|---|`);
    for (const [c, v] of Object.entries(tp.info.byChunk)) console.log(`| ${c} | ${v.mibps} | ${v.readMs} | ${v.hashMs} | ${v.writeMs} |`);
  }
  for (const [label, name] of [['async (main thread)', 'bench: read latency, async mode (main thread)'], ['sync (Worker)', 'bench: read latency, sync mode (Worker)']]) {
    const t = get(name);
    if (!t || !t.info) continue;
    console.log(`\nReads, ${label}, 64 MiB cache:\n\n| block | seq 64 KiB MiB/s | seq mean µs | rand 4 KiB mean µs (cold) | hot 4 KiB mean µs |\n|---|---|---|---|---|`);
    for (const row of t.info) {
      const bs = row.blockSize ? `${row.blockSize >> 10} KiB` : 'no cache';
      console.log(`| ${bs} | ${f(row.seq64k.mbps)} | ${f(row.seq64k.meanus, 1)} | ${f(row.rand4k.meanus, 1)} | ${f(row.hot4k.meanus, 1)} |`);
    }
  }
  const fails = r.results.filter((t) => !t.ok);
  for (const t of fails) console.log(`\nFAIL ${t.name}: ${t.error.split('\n')[0]}`);
  console.log('');
}
