/* Host side of the display (host.h): fullscreen and the placement of each frame.
 *
 * Two layers (recompiler/PROGRESS-fullscreen.md):
 *   - the game's own full-screen setting is DirectDraw exclusive mode with a 640x480 display
 *     mode (hle_ddraw.c). It changes the guest's view only; the guest state never depends on
 *     what the host does with its window;
 *   - host fullscreen shows the frame on the whole screen, aspect-correct, with sharp or
 *     smooth scaling and optionally whole multiples only.
 * Natively the window follows the game's setting (desktop fullscreen, no display-mode change)
 * and Alt+Enter toggles it at any time. In the browser a page may only go fullscreen on a user
 * gesture, so the game's setting is passed to the page (Module.mbr.onDisplayMode), and
 * web/lib/fullscreen.js does the rest. There the canvas keeps a 640x480 drawing buffer that
 * CSS scales, except with sharp scaling or upscale (MBR_SMOOTH=2 or 3), where the page sizes
 * the buffer to the canvas's device pixels and the frame is scaled here (gfx_present).
 *
 *   MBR_HOST_FULLSCREEN  native: 1 (default) follow the game's setting, 0 never on its own,
 *                        2 start fullscreen whatever the game's setting. Alt+Enter always works.
 *   MBR_INTEGER_SCALE    1: scale by whole multiples only (black borders), when the window is
 *                        at least the frame's size
 *   MBR_SMOOTH           0 (default): nearest; 1: bilinear; 2: sharp bilinear (even blocks of
 *                        pixels at any scale, only their edges mixed); 3: upscale (sharpened
 *                        Catmull-Rom: smooth curves, crisp edges); both in gfx_present
 * Unattended runs (MBR_HEADLESS=1) never go fullscreen. */
#include "host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int opt_integer = -1, opt_smooth, opt_follow;

static int env_int(const char *n, int def)
{
    const char *v = getenv(n);
    return v && *v ? atoi(v) : def;
}

static void opts(void)
{
    if (opt_integer >= 0) return;
    opt_integer = env_int("MBR_INTEGER_SCALE", 0);
    opt_smooth = env_int("MBR_SMOOTH", 0);
    opt_follow = env_int("MBR_HEADLESS", 0) ? 0 : env_int("MBR_HOST_FULLSCREEN", 1);
}

#if !defined(__EMSCRIPTEN__)
#include <SDL.h>

static int game_exclusive, want = -1, is_fs;

static void set_fullscreen(int on)
{
    SDL_Window *w = host_sdl_window();
    if (!w || on == is_fs) return;
    if (SDL_SetWindowFullscreen(w, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) != 0) return;
    is_fs = on;
    SDL_ShowCursor(on ? SDL_DISABLE : SDL_ENABLE); /* the original hides it too (ShowCursor(0) after Direct3D init) */
    int dw, dh, x, y, pw, ph, lin;
    SDL_GL_GetDrawableSize(w, &dw, &dh);
    host_present_rect(640, 480, dw, dh, &x, &y, &pw, &ph, &lin);
    fprintf(stderr, "host: fullscreen %s (drawable %dx%d, a 640x480 frame at %d,%d %dx%d, %s)\n", on ? "on" : "off", dw, dh,
            x, y, pw, ph, lin == 3 ? "upscale" : lin == 2 ? "sharp bilinear" : lin ? "bilinear" : "nearest");
}

void host_display_game_mode(int exclusive, int w, int h, int bpp)
{
    (void)w; (void)h; (void)bpp;
    opts();
    if (exclusive == game_exclusive) return;
    game_exclusive = exclusive;
    if (opt_follow != 1) return;
    if (host_sdl_window()) set_fullscreen(exclusive);
    else want = exclusive; /* the window does not exist yet: applied at the first present */
}

int host_display_event(const void *ev, uint8_t *keys)
{
    const SDL_Event *e = ev;
    opts();
    if ((e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) && (e->key.keysym.scancode == SDL_SCANCODE_RETURN ||
        e->key.keysym.scancode == SDL_SCANCODE_KP_ENTER) && (e->key.keysym.mod & KMOD_ALT)) {
        if (e->type == SDL_KEYDOWN && !e->key.repeat && !env_int("MBR_HEADLESS", 0)) set_fullscreen(!is_fs);
        return 1; /* Alt+Enter is the host's: Enter does not reach the game */
    }
    if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_FOCUS_LOST)
        memset(keys, 0, 256); /* keys held while focus left would otherwise stay down */
    return 0;
}
#else
#include <emscripten.h>

EM_JS(void, js_display_mode, (int exclusive, int w, int h, int bpp), {
    const m = Module.mbr;
    if (m && m.onDisplayMode) m.onDisplayMode(!!exclusive, w, h, bpp);
});

void host_display_game_mode(int exclusive, int w, int h, int bpp) { js_display_mode(exclusive, w, h, bpp); }
#endif

void host_present_rect(int sw, int sh, int dw, int dh, int *x, int *y, int *w, int *h, int *linear)
{
    opts();
#if !defined(__EMSCRIPTEN__)
    if (want < 0 && opt_follow == 2 && !is_fs) want = 1, opt_follow = 1;
    if (want >= 0) {
        int on = want;
        want = -1;
        set_fullscreen(on);
    }
#endif
    int k = dw / sw < dh / sh ? dw / sw : dh / sh;
    if (opt_integer && k >= 1) {
        *w = sw * k;
        *h = sh * k;
    } else { /* aspect-fit */
        *w = dw;
        *h = dw * sh / sw;
        if (*h > dh) { *h = dh; *w = dh * sw / sh; }
    }
    *x = (dw - *w) / 2;
    *y = (dh - *h) / 2;
    *linear = opt_smooth; /* 0 nearest, 1 bilinear, 2 sharp bilinear, 3 upscale */
}
