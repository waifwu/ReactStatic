/* Browser host layer (host.h): one <canvas id="canvas"> with a WebGL2 context, keyboard
 * as DirectInput scancodes from KeyboardEvent.code, performance.now() as the clock.
 *
 * Everything runs on the page's main thread. The game's code never returns to the event
 * loop by itself, so the three waits below (frame, sleep, breathe) suspend the wasm stack
 * with JSPI or Asyncify (EM_ASYNC_JS covers both) and resume it from a browser callback.
 * Event handlers never call into wasm: they only write the key table in linear memory. */
#include "host.h"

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
EM_JS(void, js_host_ready, (int unused), { Module.mbr.heap = HEAPU8; });
static int HEAPU8_dummy(void) { return 0; }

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
    emscripten_set_canvas_element_size("#canvas", canvas_w, canvas_h);
    ctx = emscripten_webgl_create_context("#canvas", &a);
    if (ctx <= 0) {
        fprintf(stderr, "cannot create a WebGL2 context on #canvas (error %d)\n", (int)ctx);
        return -1;
    }
    emscripten_webgl_make_context_current(ctx);
    js_host_ready(HEAPU8_dummy());
    js_host_keyboard(hc.headless ? NULL : keys, &quit_req);
    return 0;
}

void host_swap(void) {}             /* the browser shows the canvas when the wasm stack is next suspended */
void host_poll(void) {}             /* DOM events arrive while suspended and write `keys` directly */
int host_quit_requested(void) { return quit_req; }
const uint8_t *host_keys(void) { return keys; }
void host_drawable_size(int *w, int *h) { *w = canvas_w; *h = canvas_h; }
double host_now(void) { return emscripten_get_now() * 1e-3; }
void host_shutdown(void) {}

MBR_ASYNC_JS(void, js_host_sleep, (double ms), {
    await new Promise((resolve) => setTimeout(resolve, ms));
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
 * refreshes). A stall of more than 250 ms restarts the cadence instead of catching up.
 * rAF does not fire in a hidden tab, so the game pauses there. */
MBR_ASYNC_JS(void, js_host_frame_wait, (void), {
    const P = Module.mbrPace || (Module.mbrPace = { last: 0 });
    const period = 1000 / 60;
    await new Promise((resolve) => {
        const tick = (ts) => {
            const target = P.last + period;
            if (P.last === 0 || ts - target > 250) { P.last = ts; resolve(); return; }
            if (ts < target - 1) { requestAnimationFrame(tick); return; }
            P.last = ts - target < 1 ? ts : target;
            resolve();
        };
        requestAnimationFrame(tick);
    });
});

void host_frame_wait(void) { js_host_frame_wait(); }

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

EM_JS(void, js_host_frame_mark, (unsigned frame, int presented), {
    Module.mbr.onFrame(frame, presented, performance.now());
});

void host_frame_mark(unsigned frame, int presented) { js_host_frame_mark(frame, presented); }

EM_JS(void, js_host_canvas_capture, (unsigned frame), {
    Module.mbr.onCanvas(frame, Module.canvas || document.querySelector('#canvas'));
});

void host_canvas_capture(unsigned frame) { js_host_canvas_capture(frame); }
