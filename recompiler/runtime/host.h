/* Host platform layer: window, GL context, keyboard, clock. SDL2 API (native macOS
 * through the installed SDL2 / sdl2-compat; Emscripten ships an SDL2 port too). */
#pragma once
#include <stdint.h>

typedef struct HostConfig {
    int headless;      /* MBR_HEADLESS=1: hidden window (GL still renders; dumps work) */
    int scale;         /* MBR_SCALE: window size = 640x480 * scale (default 1) */
    int pace;          /* 0: run unpaced (MBR_PACE=0, default when headless) */
} HostConfig;

int host_init(int w, int h);        /* creates the window and GL context; 0 on success */
const HostConfig *host_config(void);
void host_swap(void);
void host_poll(void);               /* pump host events: keyboard state, close requests */
int host_quit_requested(void);      /* window closed (sticky) */
const uint8_t *host_keys(void);     /* 256 entries indexed by DirectInput scancode (DIK_*), 1 = down */
void host_drawable_size(int *w, int *h);
double host_now(void);              /* seconds, monotonic */
void host_sleep(double seconds);
void host_shutdown(void);
