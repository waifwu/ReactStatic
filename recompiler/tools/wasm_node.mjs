#!/usr/bin/env node
// Runs the Node variant of the wasm build (make wasm-node): the recompiled game as
// WebAssembly with the native file backend, reading the game folder directly. There is no
// canvas, so it is only good up to the first frame; its use is to check that the generated
// C behaves the same as wasm as it does natively, without any browser in the way:
//
//   MBR_GAME_DIR=... MBR_DRIVE_C=... MBR_STOP_AT=DirectDrawCreateEx MBR_LOG=out/run/wasm-hle.log \
//       node recompiler/tools/wasm_node.mjs [out/web/mbr-jspi-node.mjs]
//
// MBR_* variables are passed through to the runtime (recompiler/README.md).

import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { installJspi } from '../../web/lib/jspi.js';

const build = resolve(process.argv[2] || 'out/web/mbr-jspi-node.mjs');
const { default: createMbr } = await import(pathToFileURL(build).href);
let stop = null;
const failed = (e) => { if (!(e && e.name === 'ExitStatus')) { console.error(e); process.exitCode = 135; } };
const arg = {
  mbr: {
    stats: {},
    onFrame() {},
    onCanvas() {},
    onStop(why, ok, calls, traps, unimplemented) { stop = { why, ok, calls, traps, unimplemented }; },
  },
  preRun: [(M) => { for (const [k, v] of Object.entries(process.env)) if (k.startsWith('MBR_')) M.ENV[k] = v; }],
  onExit: (code) => { process.exitCode = code; },
  mbrFiberFailed: failed,
};
if (!/asyncify/.test(build)) installJspi(arg, readFileSync(build.replace(/\.mjs$/, '.wasm')));
const Module = await createMbr(arg);
try {
  const r = Module._mbr_main();
  if (r && typeof r.then === 'function') await r.catch(failed);
} catch (e) {
  failed(e);
}
if (stop) console.error(`wasm stop: ${stop.why} (HLE calls ${stop.calls}, traps ${stop.traps}, unimplemented ${stop.unimplemented})`);
