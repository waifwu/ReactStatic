/* Browser host layer (host.h): one <canvas id="canvas"> with a WebGL2 context, keyboard
 * as DirectInput scancodes from KeyboardEvent.code, performance.now() as the clock.
 *
 * Everything runs on the page's main thread. The game's code never returns to the event
 * loop by itself, so the three waits below (frame, sleep, breathe) suspend the wasm stack
 * with JSPI or Asyncify (EM_ASYNC_JS covers both) and resume it from a browser callback.
 * Event handlers never call into wasm: they only write the key table in linear memory. */
#include "host.h"
#include "hle_launcher.h"

#include <emscripten.h>
#include "host_async.h"
#include <emscripten/html5.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HostConfig hc;
static EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx;
static uint8_t keys[256];
static uint8_t quit_req;
static int canvas_w, canvas_h;

const HostConfig *host_config(void) { return &hc; }

static int env_int(const char *n, int def)
{
    const char *v = getenv(n);
    return v && *v ? atoi(v) : def;
}

/* KeyboardEvent.code -> DIK_*. `code` names the physical key, like a scancode, so the
 * game's default keys sit where they do on a PC keyboard whatever the layout. */
EM_JS(void, js_host_keyboard, (uint8_t *keys, uint8_t *quit), {
    const dik = {
        Escape: 0x01, Digit1: 0x02, Digit2: 0x03, Digit3: 0x04, Digit4: 0x05, Digit5: 0x06, Digit6: 0x07, Digit7: 0x08,
        Digit8: 0x09, Digit9: 0x0A, Digit0: 0x0B, Minus: 0x0C, Equal: 0x0D, Backspace: 0x0E, Tab: 0x0F,
        KeyQ: 0x10, KeyW: 0x11, KeyE: 0x12, KeyR: 0x13, KeyT: 0x14, KeyY: 0x15, KeyU: 0x16, KeyI: 0x17, KeyO: 0x18,
        KeyP: 0x19, BracketLeft: 0x1A, BracketRight: 0x1B, Enter: 0x1C, ControlLeft: 0x1D,
        KeyA: 0x1E, KeyS: 0x1F, KeyD: 0x20, KeyF: 0x21, KeyG: 0x22, KeyH: 0x23, KeyJ: 0x24, KeyK: 0x25, KeyL: 0x26,
        Semicolon: 0x27, Quote: 0x28, Backquote: 0x29, ShiftLeft: 0x2A, Backslash: 0x2B,
        KeyZ: 0x2C, KeyX: 0x2D, KeyC: 0x2E, KeyV: 0x2F, KeyB: 0x30, KeyN: 0x31, KeyM: 0x32, Comma: 0x33, Period: 0x34,
        Slash: 0x35, ShiftRight: 0x36, AltLeft: 0x38, Space: 0x39,
        F1: 0x3B, F2: 0x3C, F3: 0x3D, F4: 0x3E, F5: 0x3F, F6: 0x40, F7: 0x41, F8: 0x42, F9: 0x43, F10: 0x44,
        Numpad7: 0x47, Numpad8: 0x48, Numpad9: 0x49, Numpad4: 0x4B, Numpad5: 0x4C, Numpad6: 0x4D,
        Numpad1: 0x4F, Numpad2: 0x50, Numpad3: 0x51, Numpad0: 0x52, F11: 0x57, F12: 0x58,
        NumpadEnter: 0x9C, ControlRight: 0x9D, AltRight: 0xB8, Home: 0xC7, ArrowUp: 0xC8, PageUp: 0xC9,
        ArrowLeft: 0xCB, ArrowRight: 0xCD, End: 0xCF, ArrowDown: 0xD0, PageDown: 0xD1, Insert: 0xD2, Delete: 0xD3
    };
    const host = Module.mbr;
    if (!keys) return; /* unattended runs take input from the script only */
    const onKey = (down) => (e) => {
        const k = dik[e.code];
        if (k === undefined || e.metaKey) return;
        /* browser shortcuts keep working: F5, F11, F12 and anything with Ctrl or Alt held */
        const browserKey = e.code === 'F5' || e.code === 'F11' || e.code === 'F12' || ((e.ctrlKey || e.altKey) && !/^(Control|Alt)/.test(e.code));
        if (browserKey && down) return;
        HEAPU8[keys + k] = down ? 1 : 0;
        if (!browserKey) e.preventDefault();
    };
    const release = () => HEAPU8.fill(0, keys, keys + 256);
    const target = host.keyTarget || window;
    const down = onKey(true), up = onKey(false);
    target.addEventListener('keydown', down);
    target.addEventListener('keyup', up);
    window.addEventListener('blur', release);
    host.requestQuit = () => { HEAPU8[quit] = 1; };
    host.removeKeyboard = () => {
        target.removeEventListener('keydown', down);
        target.removeEventListener('keyup', up);
        window.removeEventListener('blur', release);
    };
});

/* the page reads the wasm memory for its statistics; hand it over without relying on
 * which views this Emscripten version exports on Module */
EM_JS(void, js_host_ready, (void), { Module.mbr.heap = HEAPU8; });

/* MBR_LOW_LATENCY=1 (the page's "low latency" option): ask for a canvas that is shown without
 * waiting for the page's own compositing (`desynchronized`, a hint: where the browser has no
 * such path it is ignored, and where it has one the picture may tear). Emscripten's context
 * attributes have no field for it, so the canvas's getContext adds it to whatever is asked.
 * What the browser granted is logged and left for the page in Module.mbr.lowLatency. */
EM_JS(void, js_canvas_low_latency, (void), {
    const c = Module.canvas || document.querySelector('#canvas');
    if (!c) return;
    const get = c.getContext;
    c.getContext = function (type, attrs) {
        return get.call(this, type, Object.assign({}, attrs, { desynchronized: true }));
    };
});
EM_JS(int, js_canvas_low_latency_granted, (void), {
    const gl = GL.currentContext && GL.currentContext.GLctx;
    const a = gl && gl.getContextAttributes && gl.getContextAttributes();
    const granted = !!(a && a.desynchronized);
    if (Module.mbr) Module.mbr.lowLatency = { asked: true, granted };
    return granted ? 1 : 0;
});

int host_init(int w, int h)
{
    hc.headless = env_int("MBR_HEADLESS", 0);
    hc.scale = env_int("MBR_SCALE", 1);
    if (hc.scale < 1) hc.scale = 1;
    hc.pace = env_int("MBR_PACE", hc.headless ? 0 : 1);
    EmscriptenWebGLContextAttributes a;
    emscripten_webgl_init_context_attributes(&a);
    a.majorVersion = 2;
    a.minorVersion = 0;
    a.alpha = 0;
    a.depth = 0;
    a.stencil = 0;
    a.antialias = 0;             /* present is a blit into the canvas; a multisampled canvas would refuse it */
    a.premultipliedAlpha = 0;
    a.preserveDrawingBuffer = 0;
    a.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;
    a.enableExtensionsByDefault = 0;
    canvas_w = w * hc.scale;
    canvas_h = h * hc.scale;
    /* With sharp scaling or upscale (MBR_SMOOTH=2 or 3) the page sizes the drawing buffer to
     * the canvas's device pixels (web/lib/fullscreen.js) and gfx_present scales the frame into it. */
    if (env_int("MBR_SMOOTH", 0) < 2) emscripten_set_canvas_element_size("#canvas", canvas_w, canvas_h);
    const int low_latency = env_int("MBR_LOW_LATENCY", 0);
    if (low_latency) js_canvas_low_latency();
    ctx = emscripten_webgl_create_context("#canvas", &a);
    if (ctx <= 0) {
        fprintf(stderr, "cannot create a WebGL2 context on #canvas (error %d)\n", (int)ctx);
        return -1;
    }
    emscripten_webgl_make_context_current(ctx);
    if (low_latency)
        fprintf(stderr, "low-latency canvas (MBR_LOW_LATENCY): %s\n",
                js_canvas_low_latency_granted() ? "granted by this browser" : "asked for, not granted by this browser");
    js_host_ready();
    js_host_keyboard(hc.headless ? NULL : keys, &quit_req);
    return 0;
}

void host_swap(void) {}             /* the browser shows the canvas when the wasm stack is next suspended */
void host_poll(void) {}             /* DOM events arrive while suspended and write `keys` directly */
int host_quit_requested(void) { return quit_req; }
const uint8_t *host_keys(void) { return keys; }
void host_drawable_size(int *w, int *h)
{
    /* the drawing buffer as it is now: the page may resize it at any time (sharp scaling) */
    if (emscripten_get_canvas_element_size("#canvas", w, h) != EMSCRIPTEN_RESULT_SUCCESS || *w <= 0 || *h <= 0) {
        *w = canvas_w;
        *h = canvas_h;
    }
}
double host_now(void) { return emscripten_get_now() * 1e-3; }
void host_shutdown(void) {}

/* A real-time wait while every fiber waits (hle_thread.c clock_wait_until: a guest Sleep or
 * timed wait; with sound on, in pieces of at most 4 ms that keep the mix fed). setTimeout is
 * held to at least 4 ms once timers nest five deep (HTML), which a run of short waits always
 * reaches, and it truncates its delay to whole milliseconds. Measured in Story Mode's scene
 * loads: 11-12 waits of under 1 ms each took 23-28 ms in all instead of about 10, a lost frame
 * per load. A wait under 4 ms therefore takes turns of the event loop through a MessageChannel
 * (not clamped; input, sound and rendering still run between turns) until its time is up. */
MBR_ASYNC_JS(void, js_host_sleep, (double ms), {
    if (ms >= 4) {
        await new Promise((resolve) => setTimeout(resolve, ms));
        return;
    }
    const end = performance.now() + ms;
    const ch = Module.mbrYieldChannel || (Module.mbrYieldChannel = new MessageChannel());
    do {
        await new Promise((resolve) => {
            ch.port1.onmessage = () => resolve();
            ch.port2.postMessage(0);
        });
    } while (performance.now() < end);
});

void host_sleep(double s)
{
    if (s > 0) js_host_sleep(s * 1e3);
}

/* Frame pacing. The game's tick is 1/60 s whatever the display does, and a frame should
 * reach the screen on a display refresh, so the wait ends in a requestAnimationFrame
 * callback: the first one at or after the 60 Hz deadline (1 ms early counts). When that
 * refresh is within 1 ms of the deadline the deadline snaps to it, which locks the game
 * to a 60 Hz display (or every second refresh at 120 Hz) with no beat; otherwise the
 * deadline keeps its own cadence (a 144 Hz display then shows frames after 3, 2, 3, ...
 * refreshes; a 90 Hz one after 2, 1, 2, ...).
 *
 * A frame that comes a whole period late (a hitch: a long frame, a collection, a busy tab)
 * restarts the cadence from that refresh instead of keeping its deadline. Keeping it left a
 * debt that a display faster than the game then paid off: at 120 Hz every refresh was at or
 * past the next deadline until the debt was gone, so after a 100 ms hitch the game ran a
 * dozen frames at twice its speed (a 60 Hz display cannot pay, and only carried the debt).
 * Within one period the deadline is kept: that is the cadence above, where a refresh is up to
 * one refresh interval past the deadline as a matter of course. The test is a period less the
 * same 1 ms as above, since a refresh that is one period late is so give or take its jitter.
 * rAF does not fire in a hidden tab, so the game pauses there. */
MBR_ASYNC_JS(void, js_host_frame_wait, (double period), {
    const P = Module.mbrPace || (Module.mbrPace = { last: 0, restarts: 0 });
    // A game speed above 60 (launcher, "Detailed configuration") can ask for more frames than
    // the display refreshes: while behind its own cadence, a frame then only yields a turn of
    // the event loop and does not wait for a refresh. At 60 this path is never taken.
    const fast = period < 1000 / 60 - 0.5; // being behind is how this mode runs: no restart within 250 ms
    if (fast && P.last !== 0) {
        const now = performance.now();
        if (now >= P.last + period && now - (P.last + period) <= 250) {
            P.last += period;
            await new Promise((resolve) => {
                const ch = Module.mbrYieldChannel || (Module.mbrYieldChannel = new MessageChannel());
                ch.port1.onmessage = () => resolve();
                ch.port2.postMessage(0);
            });
            return;
        }
    }
    await new Promise((resolve) => {
        const tick = (ts) => {
            const target = P.last + period, late = ts - target;
            if (P.last === 0 || late > 250 || (!fast && late >= period - 1)) {
                if (P.last !== 0) P.restarts++;
                P.last = ts;
                resolve();
                return;
            }
            if (late < -1) { requestAnimationFrame(tick); return; }
            P.last = late < 1 ? ts : target;
            resolve();
        };
        requestAnimationFrame(tick);
    });
});

/* the period follows the launcher's game speed (hle_launcher.h; 1/60 s unless changed) */
void host_frame_wait(void) { js_host_frame_wait(1000.0 / hle_game_rate()); }

/* A turn of the event loop without the 4 ms clamp of nested setTimeout(0) and without
 * requestAnimationFrame, which stops in a hidden or covered tab. */
MBR_ASYNC_JS(void, js_host_yield, (void), {
    await new Promise((resolve) => {
        const ch = Module.mbrYieldChannel || (Module.mbrYieldChannel = new MessageChannel());
        ch.port1.onmessage = () => resolve();
        ch.port2.postMessage(0);
    });
});

void host_breathe(void)
{
    static double last;
    double now = emscripten_get_now();
    if (now - last < 100.0) return;
    js_host_yield();
    last = emscripten_get_now();
}

/* shown: when the browser could first take the frame, host_now() seconds; 0 = now (it is
 * presented where it is reported). A paced frame is presented and handed to the browser before
 * its wait and reported after it (hle_frame.c); the page's latency readout wants the first. */
EM_JS(void, js_host_frame_mark, (unsigned frame, int presented, double shown), {
    const t = performance.now();
    Module.mbr.onFrame(frame, presented, t, shown > 0 ? shown * 1000 : t);
});

void host_frame_mark(unsigned frame, int presented, double shown) { js_host_frame_mark(frame, presented, shown); }

EM_JS(void, js_host_canvas_capture, (unsigned frame), {
    Module.mbr.onCanvas(frame, Module.canvas || document.querySelector('#canvas'));
});

void host_canvas_capture(unsigned frame) { js_host_canvas_capture(frame); }

/* ------------------------------------------------------------------ audio output (host.h)
 * The page's audio module (web/lib/audio.js) posts the frames to an AudioWorklet. Without a
 * page host (wasm-node) there is no output. */
EM_JS(int, js_audio_open, (int rate, double latency), {
    const m = Module.mbr;
    return m && m.audio ? m.audio.open(rate, latency) : -1;
});
EM_JS(void, js_audio_write, (double at, const int16_t *p, int frames), {
    Module.mbr.audio.write(at, HEAP16.subarray(p >> 1, (p >> 1) + 2 * frames));
});
EM_JS(void, js_audio_commit, (double at), { Module.mbr.audio.commitTo(at); });
EM_JS(double, js_audio_stat, (int k), {
    const a = Module.mbr && Module.mbr.audio;
    const s = a && a.stats;
    if (!a) return 0;
    switch (k) {
    case 0: return a.state === 'on' ? 1 : 0;
    case 1: return a.latency;
    case 2: return a.ctx ? (a.ctx.baseLatency || 0) + (a.ctx.outputLatency || 0) : 0;
    }
    if (!s) return 0;
    switch (k) {
    case 3: return s.quanta;
    case 4: return s.underruns;
    case 5: return s.quanta * 128;
    case 6: return s.silence;
    case 7: return s.late;
    case 8: return isFinite(s.lagMin) ? s.lagMin : 0;
    case 9: return isFinite(s.lagMax) ? s.lagMax : 0;
    case 10: return s.lagSum;
    case 11: return isFinite(s.aheadMin) ? s.aheadMin : 0;
    case 12: return isFinite(s.ratioMin) ? s.ratioMin : 0;
    case 13: return isFinite(s.ratioMax) ? s.ratioMax : 0;
    case 14: return s.held || 0;
    }
    return 0;
});

static int audio_open;

int host_audio_open(int rate, double latency)
{
    audio_open = js_audio_open(rate, latency) == 0;
    return audio_open ? 0 : -1;
}

void host_audio_write(int64_t at, const int16_t *lr, int frames)
{
    if (audio_open && frames > 0) js_audio_write((double)at, lr, frames);
}

void host_audio_commit(int64_t committed)
{
    if (audio_open) js_audio_commit((double)committed);
}

void host_audio_stats(HostAudioStats *s)
{
    memset(s, 0, sizeof *s);
    s->open = (int)js_audio_stat(0);
    s->latency = js_audio_stat(1);
    s->device_buffer = js_audio_stat(2);
    s->callbacks = (unsigned long)js_audio_stat(3);
    s->underruns = (unsigned long)js_audio_stat(4);
    s->frames_out = (unsigned long long)js_audio_stat(5);
    s->frames_silence = (unsigned long long)js_audio_stat(6);
    s->frames_late = (unsigned long long)js_audio_stat(7);
    s->lag_min = js_audio_stat(8);
    s->lag_max = js_audio_stat(9);
    s->lag_sum = js_audio_stat(10);
    s->ahead_min = js_audio_stat(11);
    s->ratio_min = js_audio_stat(12);
    s->ratio_max = js_audio_stat(13);
    s->frames_held = (unsigned long long)js_audio_stat(14);
}

void host_audio_close(void) {}
