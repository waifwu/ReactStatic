// Fullscreen for the game page (recompiler/PROGRESS-fullscreen.md, web/README.md "Fullscreen").
//
// The stage element (the canvas and its messages) goes fullscreen through the Fullscreen API.
// A page may only do that during a user gesture, so it happens on the button, on Alt+Enter,
// or, when the game itself is set to full screen (its launcher setting, app.cfg), on the
// first click or key press after the game takes DirectDraw exclusive mode. The game never
// learns whether the page is fullscreen: its state does not depend on it.
//
// The canvas keeps its 640x480 drawing buffer; CSS scales it, aspect-correct, sharp
// (image-rendering: pixelated) or smooth, and with integer=1 only by whole multiples of the
// device's pixels. The pointer is hidden after 2 s without movement over the stage.
//
// Escape: in Chromium the page asks for Keyboard Lock on Escape while fullscreen, so a short
// press reaches the game, where the page makes it Pause (lib/controls-model.js, PAGE_PAUSE: the
// original quits on Esc), and holding Escape leaves fullscreen (the browser says so). Elsewhere
// Escape leaves fullscreen at once and the game does not get it. Every change of fullscreen
// releases all keys, so none stays held.
//
// URL parameters read here:
//   integer=1            scale by whole multiples only (windowed "fit" layout and fullscreen)
//   smooth=1             bilinear scaling (also read by play.js)
//   fullscreen=off       never enter fullscreen by itself when the game is set to full screen
//   escape=browser       no Keyboard Lock: Escape leaves fullscreen at once

const W = 640, H = 480;

function fsElement() { return document.fullscreenElement || document.webkitFullscreenElement || null; }

export function fullscreenAvailable(el = document.documentElement) {
  return !!(el.requestFullscreen || el.webkitRequestFullscreen) && document.fullscreenEnabled !== false;
}

// Size of the canvas in CSS pixels to fit availW x availH, aspect-correct; with `integer`,
// a whole multiple of 640x480 in device pixels when at least 1x fits.
export function fitSize(availW, availH, { integer = false, dpr = window.devicePixelRatio || 1 } = {}) {
  if (integer) {
    const k = Math.floor(Math.min(availW * dpr / W, availH * dpr / H));
    if (k >= 1) return { w: W * k / dpr, h: H * k / dpr, k };
  }
  const w = Math.min(availW, availH * W / H);
  return { w, h: w * H / W, k: 0 };
}

export function setupFullscreen({ stage, canvas, button, relayout, params = new URLSearchParams(location.search), auto = true }) {
  const integer = params.get('integer') === '1';
  const smooth = params.get('smooth') === '1';
  const follow = auto && params.get('fullscreen') !== 'off';
  const lockEscape = params.get('escape') !== 'browser';
  const state = { game: null, autoTried: false, autoEntered: false, locked: false };

  const style = document.createElement('style');
  style.textContent = `
    .mbr-fs:fullscreen { background: #000; padding: 0; margin: 0; gap: 0;
      display: flex; flex-direction: column; justify-content: center; align-items: center; width: 100vw; height: 100vh; }
    .mbr-fs:-webkit-full-screen { background: #000; padding: 0; margin: 0; gap: 0;
      display: flex; flex-direction: column; justify-content: center; align-items: center; width: 100vw; height: 100vh; }
    .mbr-fs:fullscreen #message:not(.error) { display: none; }
    .mbr-fs.mbr-idle, .mbr-fs.mbr-idle canvas { cursor: none; }
    #fullscreen.suggest { border-color: currentColor; font-weight: 600; }`;
  document.head.append(style);
  stage.classList.add('mbr-fs');

  const releaseKeys = () => window.dispatchEvent(new Event('blur')); // host_web.c clears its key table on blur

  function layout() {
    if (fsElement() === stage) {
      const { w, h } = fitSize(stage.clientWidth || window.innerWidth, stage.clientHeight || window.innerHeight, { integer });
      canvas.style.width = `${w}px`;
      canvas.style.height = `${h}px`;
    } else {
      relayout();
      if (integer && (params.get('scale') || 'fit') === 'fit') {
        const cur = parseFloat(canvas.style.width) || W;
        const { w, h, k } = fitSize(cur, cur * H / W, { integer });
        if (k) { canvas.style.width = `${w}px`; canvas.style.height = `${h}px`; }
      }
    }
    canvas.style.imageRendering = smooth ? 'auto' : 'pixelated';
  }

  async function enter() {
    if (fsElement()) return;
    try {
      if (stage.requestFullscreen) await stage.requestFullscreen({ navigationUI: 'hide' });
      else if (stage.webkitRequestFullscreen) stage.webkitRequestFullscreen();
    } catch (e) {
      console.warn(`[fullscreen] ${e.message}`);
    }
  }
  async function exit() {
    if (!fsElement()) return;
    try {
      if (document.exitFullscreen) await document.exitFullscreen();
      else if (document.webkitExitFullscreen) document.webkitExitFullscreen();
    } catch (e) { console.warn(`[fullscreen] ${e.message}`); }
  }
  const toggle = () => (fsElement() ? exit() : enter());

  function updateButton() {
    if (!button) return;
    const on = !!fsElement();
    button.hidden = !fullscreenAvailable(stage);
    button.textContent = on ? 'Leave full screen (Alt+Enter)' : 'Full screen (Alt+Enter)';
    button.classList.toggle('suggest', !on && !!(state.game && state.game.exclusive));
    button.title = state.game && state.game.exclusive
      ? `The game is set to full screen (${state.game.w}x${state.game.h}, ${state.game.bpp}-bit)`
      : 'Show the game on the whole screen';
  }

  async function onChange() {
    const on = fsElement() === stage;
    releaseKeys();
    if (on && lockEscape && navigator.keyboard && navigator.keyboard.lock) {
      try { await navigator.keyboard.lock(['Escape']); state.locked = true; } catch { state.locked = false; }
    } else if (!on && state.locked) {
      navigator.keyboard.unlock();
      state.locked = false;
    }
    if (!on) state.autoEntered = false;
    layout();
    updateButton();
  }

  // Alt+Enter, before host_web.c's listener (which ignores Alt combinations anyway)
  const onKey = (e) => {
    if ((e.code === 'Enter' || e.code === 'NumpadEnter') && e.altKey && !e.ctrlKey && !e.metaKey) {
      e.preventDefault();
      e.stopImmediatePropagation();
      if (e.type === 'keydown' && !e.repeat) toggle();
    }
  };
  window.addEventListener('keydown', onKey, true);
  window.addEventListener('keyup', onKey, true);

  // the game is set to full screen: enter on the first gesture (once; leaving it is respected)
  const onGesture = (e) => {
    if (!follow || state.autoTried || !state.game || !state.game.exclusive || fsElement()) return;
    if (e.type === 'keydown' && (e.code === 'Escape' || e.altKey || e.ctrlKey || e.metaKey)) return;
    if (button && e.target === button) return; // the button does it itself
    state.autoTried = true;
    state.autoEntered = true;
    enter();
  };
  window.addEventListener('pointerdown', onGesture, true);
  window.addEventListener('keydown', onGesture, true);

  // the pointer: hidden after 2 s without movement over the stage
  let idleTimer = 0;
  const wake = () => {
    stage.classList.remove('mbr-idle');
    clearTimeout(idleTimer);
    idleTimer = setTimeout(() => stage.classList.add('mbr-idle'), 2000);
  };
  stage.addEventListener('pointermove', wake);
  stage.addEventListener('pointerdown', wake);
  wake();

  if (button) button.addEventListener('click', () => toggle());
  document.addEventListener('fullscreenchange', onChange);
  document.addEventListener('webkitfullscreenchange', onChange);
  window.addEventListener('resize', layout);
  layout();
  updateButton();

  return {
    // from the wasm (runtime/host_display.c): the game took or left exclusive full-screen mode
    gameMode(exclusive, w, h, bpp) {
      state.game = { exclusive, w, h, bpp };
      if (!exclusive && state.autoEntered) exit();
      updateButton();
    },
    enter, exit, toggle, layout,
    get active() { return fsElement() === stage; },
    get gameState() { return state.game; },
  };
}
