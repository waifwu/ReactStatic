#!/usr/bin/env node
// `.p` table lister (plan Appendix B), diagnostics only. Prints offset, size
// and name of every entry of a local archive to the terminal. The output
// describes the archive's contents: do not commit it.
//
//   node web/tools/plist.mjs path/to/00.p

import { open, stat } from 'node:fs/promises';
import { checkPArchive } from '../lib/pfile.js';

const path = process.argv[2];
if (!path) { console.error('usage: plist.mjs <file.p>'); process.exit(2); }
const size = (await stat(path)).size;
const fh = await open(path);
const res = await checkPArchive(async (o, l) => { const b = new Uint8Array(l); const { bytesRead } = await fh.read(b, 0, l, o); return b.subarray(0, bytesRead); }, size, { names: true });
await fh.close();
if (res.table) for (const e of res.table.entries) console.log(`0x${e.offset.toString(16).padStart(8, '0')} ${String(e.size).padStart(10)} ${e.name}`);
console.error(`${res.count} entries, flags ${res.flags}; self-check ${res.ok ? 'ok' : 'FAILED: ' + res.errors.join('; ')}`);
process.exit(res.ok ? 0 : 1);
