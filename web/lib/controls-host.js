// The game page's side of the controls (one call from play.js: attachControls).
//
// - Hands the controls configuration (lib/controls-model.js, localStorage) to the runtime as
//   text, at start and whenever the controls page changes it; the runtime takes it at the next
//   frame boundary (hle_input.c, js_controls_take).
// - Applies controller button assignments made while the game runs: the runtime writes them
//   into the game's memory at a frame boundary, as the original launcher did before start-up,
//   and this page rewrites cfg.cfg in its own copy of the user area, so the file and the game
//   agree whichever saves last (lib/cfgcfg.js).
// - Answers the controls page, which asks whether a game is running before it writes cfg.cfg.
// - Adds a "Controls" button that opens the controls page over the game; game input is
//   suspended while it is open.
// - Test aid: a run configuration's `pads` timeline replaces the Gamepad API.

import { CHANNEL, STORAGE_KEY, load, pageRuntimeText } from './controls-model.js';
import * as cfgcfg from './cfgcfg.js';

export function attachControls(host, { fs, guestDir, unattended, runCfg = {} }) {
  host.padcfgQueue = [];
  const cfgPath = `${guestDir}\\cfg.cfg`;

  // configuration text for the runtime; Esc pauses instead of quitting the game (PAGE_PAUSE)
  const push = () => { try { host.controlsText = pageRuntimeText(load()); } catch (e) { console.warn('[controls]', e); } };
  if (typeof runCfg.controls === 'string') host.controlsText = runCfg.controls;
  else if (!unattended) push();
  if (!unattended) {
    window.addEventListener('storage', (e) => { if (e.key === STORAGE_KEY) push(); });
  }

  // injected gamepad states (tests): the state stamped F is what the latch of frame F reads;
  // the runtime latches before it reports the frame, so the frame being latched is frames + 1
  if (Array.isArray(runCfg.pads)) {
    const timeline = runCfg.pads.slice().sort((a, b) => a.frame - b.frame);
    host.getGamepads = () => {
      const now = (host.frames | 0) + 1;
      let cur = [];
      for (const t of timeline) { if (t.frame <= now) cur = t.pads || []; else break; }
      return cur.map((p, i) => p && {
        id: p.id || `injected pad ${i}`, index: i, connected: p.connected !== false, mapping: p.mapping ?? 'standard',
        buttons: (p.buttons || []).map((v) => (typeof v === 'number' ? { value: v, pressed: v > 0.5 } : v)),
        axes: p.axes || [],
      });
    };
  }

  // live button assignments at given frames (tests): [{ frame, player, slots, menu, macros }]
  if (Array.isArray(runCfg.padcfg)) {
    const due = runCfg.padcfg.slice().sort((a, b) => a.frame - b.frame);
    const onFrame = host.onFrame;
    host.onFrame = (frame, ...rest) => {
      while (due.length && due[0].frame <= frame) applyPadcfg({ players: [due.shift()] });
      onFrame(frame, ...rest);
    };
  }

  // the controls page, over the game
  let overlay = null;
  const realGamepads = host.getGamepads;
  const suspend = (on) => {
    host.getGamepads = on ? () => [] : realGamepads;
    if (on) window.dispatchEvent(new Event('blur')); // the keyboard handler releases every key on blur
  };
  const open = () => {
    if (overlay) return;
    overlay = document.createElement('dialog');
    overlay.className = 'controls-overlay';
    overlay.style.cssText = 'padding:0;border:0;max-width:none;width:min(980px,96vw);height:min(760px,92vh);background:transparent';
    const frame = document.createElement('iframe');
    frame.src = new URL('../controls.html?embedded=1', import.meta.url).href;
    frame.style.cssText = 'width:100%;height:100%;border:0;border-radius:8px;background:#111';
    overlay.append(frame);
    document.body.append(overlay);
    overlay.addEventListener('close', () => { overlay.remove(); overlay = null; suspend(false); $canvas()?.focus(); });
    suspend(true);
    overlay.showModal();
    frame.addEventListener('load', () => frame.contentWindow.focus());
  };
  const $canvas = () => document.getElementById('canvas');
  if (!unattended) {
    const bar = document.getElementById('bar');
    if (bar) {
      const b = document.createElement('button');
      b.type = 'button';
      b.id = 'controls-button';
      b.textContent = 'Controls';
      b.title = 'Keyboard and controller assignments';
      b.addEventListener('click', open);
      bar.append(b);
    }
  }

  // messages from the controls page (standalone tab or the overlay)
  let bc = null;
  try { bc = new BroadcastChannel(CHANNEL); } catch { bc = null; }
  if (bc && !unattended) {
    bc.onmessage = (ev) => {
      const m = ev.data || {};
      if (m.type === 'ping') bc.postMessage({ type: 'running', reply: m.id });
      else if (m.type === 'config') push();
      else if (m.type === 'close' && overlay) overlay.close();
      else if (m.type === 'padcfg') {
        let ok = false, error = null;
        try { ok = applyPadcfg(m); } catch (e) { error = e.message; }
        bc.postMessage({ type: 'padcfg-done', reply: m.id, ok, error });
      }
    };
  }

  // m: { players: [{ player (0-based), slots[10], menu[2], macros }] }
  function applyPadcfg(m) {
    let file = null;
    try { file = fs.readAt(cfgPath, 0, fs.size(cfgPath)); } catch { file = null; }
    const write = (bytes) => fs.writeFile(cfgPath, bytes);
    const apply = (bytes) => {
      const d = cfgcfg.decode(bytes);
      if (!d.ok) throw new Error('cfg.cfg does not pass its own checks; not changed');
      for (const p of m.players) {
        const base = 0x9e2fd0 - cfgcfg.GUEST_BASE + 10 * p.player;
        for (let i = 0; i < 10; i++) d.plain[base + i] = p.slots[i];
        d.plain[0x9e2ff8 - cfgcfg.GUEST_BASE + 2 * p.player] = p.menu[0];
        d.plain[0x9e2ff9 - cfgcfg.GUEST_BASE + 2 * p.player] = p.menu[1];
        const mo = 0xa46174 - cfgcfg.GUEST_BASE + p.player;
        d.plain[mo] = (d.plain[mo] & ~7) | (p.macros & 7);
      }
      write(cfgcfg.encode(d.plain, d.seed));
    };
    for (const p of m.players) host.padcfgQueue.push(p);
    if (file && typeof file.then === 'function') file.then(apply).catch((e) => console.warn('[controls] cfg.cfg', e));
    else if (file) apply(file);
    return true;
  }

  return { open };
}
