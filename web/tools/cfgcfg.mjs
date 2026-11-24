#!/usr/bin/env node
// Read or change the controller button assignment in the game's cfg.cfg (lib/cfgcfg.js), for
// the native build, where there is no controls page.
//
//   node web/tools/cfgcfg.mjs show FILE
//   node web/tools/cfgcfg.mjs set FILE PLAYER FUNCTION=BUTTON ... [-o OUT]
//   node web/tools/cfgcfg.mjs reset FILE PLAYER [-o OUT]
//
// PLAYER is 1 or 2; FUNCTION is A B C D PAUSE A+D A+B A+B+C; BUTTON is 1..10 (the controller's
// first ten buttons; with SDL game controllers and in browsers: 1 south, 2 east, 3 west,
// 4 north, 5 LB, 6 RB, 7 LT, 8 RT, 9 back, 10 start). FILE is rewritten in place unless -o is
// given. Never edit cfg.cfg by hand: a file that fails the game's checks is reset and the game
// exits.
import { readFileSync, writeFileSync } from 'node:fs';
import * as c from '../lib/cfgcfg.js';

const [cmd, file, ...rest] = process.argv.slice(2);
const oi = rest.indexOf('-o');
const out = oi >= 0 ? rest.splice(oi, 2)[1] : file;
if (!cmd || !file) { console.error('usage: cfgcfg.mjs show|set|reset FILE [PLAYER] [FUNCTION=BUTTON ...] [-o OUT]'); process.exit(2); }
const d = c.decode(readFileSync(file));
if (!d.ok) { console.error(`${file}: the stored checks do not match; not touching it`); process.exit(1); }
const show = () => {
  for (const p of [0, 1]) {
    const g = c.getPadConfig(d.plain, p);
    const parts = c.FUNCTIONS.map((x) => `${x.name}=${g.slots[x.f] + 1}`);
    const off = ['A+D', 'A+B', 'A+B+C'].filter((_, i) => g.macrosOff[i]);
    console.log(`player ${p + 1}: ${parts.join(' ')}${off.length ? `  (not used: ${off.join(' ')})` : ''}`);
  }
};
if (cmd === 'show') { show(); process.exit(0); }
const p = Number(rest.shift()) - 1;
if (!(p === 0 || p === 1)) { console.error('PLAYER must be 1 or 2'); process.exit(2); }
if (cmd === 'reset') c.resetPadConfig(d.plain, p);
else if (cmd === 'set') {
  for (const a of rest) {
    const [name, b] = a.split('=');
    const fn = c.FUNCTIONS.find((x) => x.name === name.toUpperCase());
    const button = Number(b) - 1;
    if (!fn || !(button >= 0 && button < c.GAME_BUTTONS)) { console.error(`bad assignment ${a}`); process.exit(2); }
    c.assignButton(d.plain, p, fn.f, button);
  }
} else { console.error(`unknown command ${cmd}`); process.exit(2); }
writeFileSync(out, c.encode(d.plain, d.seed));
show();
