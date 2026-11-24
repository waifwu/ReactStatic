#!/usr/bin/env node
// Check lib/gamecfg.js against config files the original game wrote.
//
//   node web/tools/check-settings-files.mjs RUNS_DIR
//
// RUNS_DIR holds one folder per run of the original under Wine (or of the port), each with
// the app.cfg and cfg.cfg it wrote, named after the launcher choices made in it (the cases
// below; see recompiler/PROGRESS-settings.md for the probe settings that make them). For
// every folder it checks that cfg.cfg decrypts with a valid checksum and encrypts back to
// the same bytes with its seed, that app.cfg parses and builds back to the same bytes, and,
// for the named cases, that the app.cfg the settings page builds for the same choices is
// byte-identical to the game's. For "base" (a first start) it also checks that the page's
// first-start cfg.cfg, written with the game's seed, is byte-identical to the game's.
// The files are your own game's data: nothing here is copied anywhere.

import { readFileSync, readdirSync, existsSync } from 'node:fs';
import { join } from 'node:path';
import {
  parseAppCfg, buildAppCfg, decodeCfgCfg, encodeCfgCfg, firstStartCfgBody, readCfgFields, DIALOG_DEFAULT_TEXTURES,
} from '../lib/gamecfg.js';

const ALL32 = { common: 32, bg1: 32, bg2: 32, character: 32, effect: 32, effect2: 32 };
const ALL16 = { common: 16, bg1: 16, bg2: 16, character: 16, effect: 16, effect2: 16 };
// run name -> [choices on the settings page, the app.cfg it starts from ('first' or a run)]
const CASES = {
  base: [{}, 'first'],
  win32: [{ colorDepth: 32 }, 'first'],
  keep32: [{}, 'win32'],
  det32: [{ textures: ALL32 }, 'first'],
  det16: [{ textures: ALL16 }, 'first'],
  evasion: [{ evasion: true }, 'first'],
  detdefault: [{ textures: DIALOG_DEFAULT_TEXTURES }, 'first'],
  speed90: [{}, 'first'], // game speed is not in app.cfg
  speed90_next: [{}, 'speed90'],
  speed0: [{}, 'first'],
  speed5000: [{}, 'first'],
};

const dir = process.argv[2];
if (!dir) { console.error('usage: check-settings-files.mjs RUNS_DIR'); process.exit(2); }
const hex = (b) => Buffer.from(b).toString('hex');
let failures = 0;
const check = (ok, what) => { if (!ok) failures++; console.log(`  ${ok ? 'ok  ' : 'FAIL'} ${what}`); };
const read = (run, name) => {
  const p = join(dir, run, name);
  return existsSync(p) ? new Uint8Array(readFileSync(p)) : null;
};

for (const run of readdirSync(dir).sort()) {
  const app = read(run, 'app.cfg'), cfg = read(run, 'cfg.cfg');
  if (!app && !cfg) continue;
  console.log(run);
  if (cfg) {
    const d = decodeCfgCfg(cfg);
    check(d.ok, `cfg.cfg checksums (seed 0x${d.seed.toString(16)})`);
    check(hex(encodeCfgCfg(d.plain, d.seed)) === hex(cfg), 'cfg.cfg re-encrypted with its seed is byte-identical');
    const f = readCfgFields(d.plain);
    console.log(`       game speed saved ${f.gameSpeedLastSaved}, 32-bit textures ${f.textures32Supported ? 'yes' : 'no'}`);
    if (run === 'base') check(hex(encodeCfgCfg(firstStartCfgBody(), d.seed)) === hex(cfg), "the page's first-start cfg.cfg is byte-identical to the game's");
  }
  if (app) {
    const s = parseAppCfg(app);
    check(hex(buildAppCfg(s, s.raw)) === hex(app), 'app.cfg parsed and built back is byte-identical');
    const c = CASES[run];
    if (c) {
      const startRaw = c[1] === 'first' ? undefined : parseAppCfg(read(c[1], 'app.cfg')).raw;
      const built = buildAppCfg({ screenMode: 'windowed', ...c[0] }, startRaw);
      check(hex(built) === hex(app), `the page's app.cfg for ${JSON.stringify(c[0])} is byte-identical to the game's`);
    }
  }
}
console.log(failures ? `${failures} check(s) failed` : 'all checks passed');
process.exit(failures ? 1 : 0);
