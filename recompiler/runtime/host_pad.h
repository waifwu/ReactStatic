/* Physical game controllers, read by the host once per frame (host_pad.c):
 *   native   SDL2 game controllers (SDL's mapping database: standard layout) and plain SDL
 *            joysticks (raw buttons, axes and hat);
 *   browser  the Gamepad API (navigator.getGamepads(), or Module.mbr.getGamepads when the page
 *            injects states for tests or suspends game input).
 * The snapshot is raw; hle_input.c turns it into what the game sees. */
#pragma once
#include <stdint.h>

#define HOST_PAD_MAX 4
#define HOST_PAD_BUTTONS 32
#define HOST_PAD_AXES 16

/* "standard" means the W3C standard gamepad layout: buttons 0 south, 1 east, 2 west, 3 north,
 * 4/5 shoulders, 6/7 triggers, 8 back/select, 9 start, 10/11 stick clicks, 12..15 d-pad up,
 * down, left, right, 16 home; axes 0/1 left stick, 2/3 right stick, +y = down.
 * The layout of this struct is shared with JavaScript (host_pad.c, EM_JS): six int32, then
 * floats, then the id; keep them in step. */
typedef struct HostPad {
    int32_t connected;      /* 0: no device at this index */
    int32_t standard;       /* buttons and axes follow the standard layout */
    int32_t nbuttons, naxes;
    int32_t hat;            /* -1: none; else bits 1 up, 2 right, 4 down, 8 left (SDL hat 0) */
    int32_t serial;         /* changes when another device takes this index */
    float buttons[HOST_PAD_BUTTONS]; /* 0..1 */
    float axes[HOST_PAD_AXES];       /* -1..1 (a browser "hat axis" rests outside, about 3.29) */
    char id[96];
} HostPad;

/* Fill pads[0..max) with the current state; returns how many indices were examined. */
int host_pads_read(HostPad *pads, int max);
