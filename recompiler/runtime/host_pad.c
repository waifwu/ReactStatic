/* Physical game controllers (host_pad.h): SDL2 natively, the Gamepad API in the browser.
 * Called by hle_input.c at the frame boundary only, never by the game's own polls, so one
 * frame sees one snapshot. */
#include "host_pad.h"
#include <stdio.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>

/* Copies up to `max` gamepads into the HostPad array at `p` (layout in host_pad.h: 312 bytes
 * each). The page may replace the source (Module.mbr.getGamepads): run configurations inject
 * frame-stamped states that way, and the controls panel suspends game input with it. */
EM_JS(int, js_pads_read, (HostPad *p, int max, int size), {
    const m = Module.mbr || {};
    let list = [];
    try {
        if (typeof m.getGamepads === 'function') list = m.getGamepads() || [];
        else if (typeof navigator !== 'undefined' && navigator.getGamepads) list = navigator.getGamepads() || [];
    } catch (e) { list = []; }
    const n = Math.min(max, list.length);
    for (let i = 0; i < max; i++) {
        const base = p + i * size, i32 = base >> 2;
        HEAP32[i32] = 0;
        const g = i < n ? list[i] : null;
        if (!g || g.connected === false) continue;
        const nb = Math.min(32, g.buttons ? g.buttons.length : 0), na = Math.min(16, g.axes ? g.axes.length : 0);
        HEAP32[i32 + 0] = 1;
        HEAP32[i32 + 1] = g.mapping === 'standard' ? 1 : 0;
        HEAP32[i32 + 2] = nb;
        HEAP32[i32 + 3] = na;
        HEAP32[i32 + 4] = -1;
        // the id's hash and bytes, worked out once per pad and id rather than every frame
        const id = String(g.id || "");
        const ids = Module.mbrPadIds || (Module.mbrPadIds = new Map());
        const key = (g.index | 0) + ":" + id;
        let e = ids.get(key);
        if (!e) {
            let h = (g.index | 0) * 31;
            for (let k = 0; k < id.length; k++) h = (Math.imul(h, 33) + id.charCodeAt(k)) | 0;
            e = { h, bytes: new TextEncoder().encode(id.slice(0, 90)) };
            ids.set(key, e);
        }
        HEAP32[i32 + 5] = e.h;
        for (let b = 0; b < 32; b++) {
            const v = b < nb ? g.buttons[b] : null;
            HEAPF32[i32 + 6 + b] = !v ? 0 : typeof v === 'number' ? v : (v.pressed && !(v.value > 0) ? 1 : +v.value || 0);
        }
        for (let a = 0; a < 16; a++) HEAPF32[i32 + 38 + a] = a < na ? (+g.axes[a] || 0) : 0;
        HEAPU8.fill(0, base + 216, base + 312);
        HEAPU8.set(e.bytes.subarray(0, 95), base + 216);
    }
    return max;
});

int host_pads_read(HostPad *pads, int max)
{
    _Static_assert(sizeof(HostPad) == 312, "HostPad layout is shared with JavaScript");
    return js_pads_read(pads, max, (int)sizeof(HostPad));
}

#else
#include <SDL.h>
#include "host.h"

static struct {
    SDL_JoystickID inst;    /* -1: free */
    SDL_GameController *gc;
    SDL_Joystick *js;
    int serial;
} open_pads[HOST_PAD_MAX];
static int sdl_ready = -1, last_count = -1, serial_next = 1;
static unsigned scans;

static void pads_init(void)
{
    sdl_ready = 0;
    if (!host_config()) { sdl_ready = -1; return; } /* the window (and SDL) comes later */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0");
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) return;
    for (int i = 0; i < HOST_PAD_MAX; i++) open_pads[i].inst = -1;
    sdl_ready = 1;
}

static void pads_scan(void)
{
    for (int s = 0; s < HOST_PAD_MAX; s++) {
        if (open_pads[s].inst < 0) continue;
        SDL_Joystick *j = open_pads[s].gc ? SDL_GameControllerGetJoystick(open_pads[s].gc) : open_pads[s].js;
        if (j && SDL_JoystickGetAttached(j)) continue;
        if (open_pads[s].gc) SDL_GameControllerClose(open_pads[s].gc);
        if (open_pads[s].js) SDL_JoystickClose(open_pads[s].js);
        memset(&open_pads[s], 0, sizeof open_pads[s]);
        open_pads[s].inst = -1;
    }
    int n = SDL_NumJoysticks();
    if (n == last_count && scans++ % 60) return;
    last_count = n;
    for (int d = 0; d < n; d++) {
        SDL_JoystickID inst = SDL_JoystickGetDeviceInstanceID(d);
        int known = 0, free_slot = -1;
        for (int s = 0; s < HOST_PAD_MAX; s++) {
            if (open_pads[s].inst == inst) known = 1;
            if (open_pads[s].inst < 0 && free_slot < 0) free_slot = s;
        }
        if (known || free_slot < 0) continue;
        if (SDL_IsGameController(d)) open_pads[free_slot].gc = SDL_GameControllerOpen(d);
        else open_pads[free_slot].js = SDL_JoystickOpen(d);
        if (!open_pads[free_slot].gc && !open_pads[free_slot].js) continue;
        open_pads[free_slot].inst = inst;
        open_pads[free_slot].serial = serial_next++;
    }
}

static float axis_f(int v) { return v < 0 ? (float)v / 32768.0f : (float)v / 32767.0f; }

int host_pads_read(HostPad *pads, int max)
{
    if (max > HOST_PAD_MAX) max = HOST_PAD_MAX;
    memset(pads, 0, sizeof *pads * (size_t)max);
    if (sdl_ready < 0) pads_init();
    if (sdl_ready <= 0) return max;
    SDL_GameControllerUpdate(); /* also updates plain joysticks */
    pads_scan();
    for (int s = 0; s < max; s++) {
        HostPad *p = &pads[s];
        if (open_pads[s].inst < 0) continue;
        p->connected = 1;
        p->serial = open_pads[s].serial;
        p->hat = -1;
        SDL_GameController *gc = open_pads[s].gc;
        if (gc) {
            static const SDL_GameControllerButton order[17] = {
                SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y,
                SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
                SDL_CONTROLLER_BUTTON_INVALID, SDL_CONTROLLER_BUTTON_INVALID, /* triggers are axes in SDL */
                SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_START,
                SDL_CONTROLLER_BUTTON_LEFTSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK,
                SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN,
                SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_GUIDE,
            };
            p->standard = 1;
            p->nbuttons = 17;
            p->naxes = 4;
            for (int b = 0; b < 17; b++)
                if (order[b] != SDL_CONTROLLER_BUTTON_INVALID) p->buttons[b] = SDL_GameControllerGetButton(gc, order[b]) ? 1.0f : 0.0f;
            p->buttons[6] = axis_f(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT));
            p->buttons[7] = axis_f(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT));
            p->axes[0] = axis_f(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX));
            p->axes[1] = axis_f(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY));
            p->axes[2] = axis_f(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTX));
            p->axes[3] = axis_f(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTY));
            const char *name = SDL_GameControllerName(gc);
            snprintf(p->id, sizeof p->id, "%s", name ? name : "game controller");
        } else {
            SDL_Joystick *j = open_pads[s].js;
            int nb = SDL_JoystickNumButtons(j), na = SDL_JoystickNumAxes(j);
            p->nbuttons = nb > HOST_PAD_BUTTONS ? HOST_PAD_BUTTONS : nb;
            p->naxes = na > HOST_PAD_AXES ? HOST_PAD_AXES : na;
            for (int b = 0; b < p->nbuttons; b++) p->buttons[b] = SDL_JoystickGetButton(j, b) ? 1.0f : 0.0f;
            for (int a = 0; a < p->naxes; a++) p->axes[a] = axis_f(SDL_JoystickGetAxis(j, a));
            if (SDL_JoystickNumHats(j) > 0) p->hat = SDL_JoystickGetHat(j, 0);
            const char *name = SDL_JoystickName(j);
            snprintf(p->id, sizeof p->id, "%s", name ? name : "joystick");
        }
    }
    return max;
}
#endif
