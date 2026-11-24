/* Host layer on SDL2: one window with a GL context, keyboard as DirectInput
 * scancodes, monotonic clock. Everything runs on the main thread (guest fibers
 * switch stacks but never threads), which macOS requires for window events. */
#include "host.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

static HostConfig hc;
static SDL_Window *win;
static SDL_GLContext ctx;
static uint8_t keys[256];
static int quit_req;

const HostConfig *host_config(void) { return &hc; }

static int env_int(const char *n, int def)
{
    const char *v = getenv(n);
    return v && *v ? atoi(v) : def;
}

int host_init(int w, int h)
{
    hc.headless = env_int("MBR_HEADLESS", 0);
    hc.scale = env_int("MBR_SCALE", 1);
    if (hc.scale < 1) hc.scale = 1;
    hc.pace = env_int("MBR_PACE", hc.headless ? 0 : 1);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return -1;
    }
#ifdef __EMSCRIPTEN__
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#else
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
#endif
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_ALLOW_HIGHDPI | (hc.headless ? SDL_WINDOW_HIDDEN : SDL_WINDOW_SHOWN);
    win = SDL_CreateWindow("mbr_native", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w * hc.scale, h * hc.scale, flags);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return -1;
    }
    ctx = SDL_GL_CreateContext(win);
    if (!ctx) {
        fprintf(stderr, "SDL_GL_CreateContext: %s\n", SDL_GetError());
        return -1;
    }
    SDL_GL_MakeCurrent(win, ctx);
    SDL_GL_SetSwapInterval(0); /* pacing is the frame limiter's job */
    return 0;
}

void host_swap(void) { SDL_GL_SwapWindow(win); }

void *host_sdl_window(void) { return win; }

void host_drawable_size(int *w, int *h) { SDL_GL_GetDrawableSize(win, w, h); }

/* SDL scancode -> DirectInput scancode (DIK_*) */
static int dik_of(SDL_Scancode s)
{
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) {
        static const uint8_t az[26] = { 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C };
        return az[s - SDL_SCANCODE_A];
    }
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_0) return 0x02 + (s - SDL_SCANCODE_1);
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F10) return 0x3B + (s - SDL_SCANCODE_F1);
    switch (s) {
    case SDL_SCANCODE_RETURN: return 0x1C;
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_BACKSPACE: return 0x0E;
    case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_MINUS: return 0x0C;
    case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34;
    case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_F11: return 0x57;
    case SDL_SCANCODE_F12: return 0x58;
    case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_RCTRL: return 0x9D;
    case SDL_SCANCODE_LALT: return 0x38;
    case SDL_SCANCODE_RALT: return 0xB8;
    case SDL_SCANCODE_UP: return 0xC8;
    case SDL_SCANCODE_DOWN: return 0xD0;
    case SDL_SCANCODE_LEFT: return 0xCB;
    case SDL_SCANCODE_RIGHT: return 0xCD;
    case SDL_SCANCODE_HOME: return 0xC7;
    case SDL_SCANCODE_END: return 0xCF;
    case SDL_SCANCODE_PAGEUP: return 0xC9;
    case SDL_SCANCODE_PAGEDOWN: return 0xD1;
    case SDL_SCANCODE_INSERT: return 0xD2;
    case SDL_SCANCODE_DELETE: return 0xD3;
    case SDL_SCANCODE_KP_0: return 0x52;
    case SDL_SCANCODE_KP_1: return 0x4F;
    case SDL_SCANCODE_KP_2: return 0x50;
    case SDL_SCANCODE_KP_3: return 0x51;
    case SDL_SCANCODE_KP_4: return 0x4B;
    case SDL_SCANCODE_KP_5: return 0x4C;
    case SDL_SCANCODE_KP_6: return 0x4D;
    case SDL_SCANCODE_KP_7: return 0x47;
    case SDL_SCANCODE_KP_8: return 0x48;
    case SDL_SCANCODE_KP_9: return 0x49;
    case SDL_SCANCODE_KP_ENTER: return 0x9C;
    default: return -1;
    }
}

void host_poll(void)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (host_display_event(&e, keys)) continue; /* fullscreen toggle, focus (host_display.c) */
        switch (e.type) {
        case SDL_QUIT: quit_req = 1; break;
        case SDL_KEYDOWN:
        case SDL_KEYUP: {
            if (hc.headless) break; /* unattended runs take input from the script only */
            int k = dik_of(e.key.keysym.scancode);
            if (k >= 0) keys[k] = e.type == SDL_KEYDOWN;
            break;
        }
        default: break;
        }
    }
}

int host_quit_requested(void) { return quit_req; }
const uint8_t *host_keys(void) { return keys; }

double host_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void host_sleep(double s)
{
    if (s <= 0) return;
    struct timespec ts = { (time_t)s, (long)((s - (double)(time_t)s) * 1e9) };
    nanosleep(&ts, NULL);
}

/* ------------------------------------------------------------------ audio output
 * host.h. A ring of AFIFO frames indexed by absolute position. The mixer (main thread)
 * writes committed and speculative frames; SDL's audio thread reads from position `rd`.
 * The device starts `latency` behind the first committed position and is steered back to
 * that lag by resampling its input by at most 0.5 %, except while the committed position
 * stands still (a main-thread stall), when it just plays on into the speculation. If it
 * runs past everything written it plays silence and keeps going in time, so a long stall
 * leaves a gap instead of a growing delay. */
#include <stdatomic.h>

#define AFIFO (1u << 16)                 /* frames (1.49 s at 44.1 kHz) */
#define AGUARD 256                       /* frames the device may already have taken beyond rd */
static int16_t afifo[AFIFO * 2];
static _Atomic int64_t a_rd = -1, a_wend, a_commit;
static SDL_AudioDeviceID adev;
static int arate;
static double alat, aphase, aopen_t, acommit_t;
static int64_t acommit_seen = -1;
static HostAudioStats ast;

static void audio_cb(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    int16_t *out = (int16_t *)(void *)stream;
    int n = len / 4;
    int64_t c = atomic_load_explicit(&a_commit, memory_order_acquire);
    int64_t w = atomic_load_explicit(&a_wend, memory_order_acquire);
    int64_t r = atomic_load_explicit(&a_rd, memory_order_relaxed);
    double now = host_now();
    if (r < 0) { /* first callback: start `latency` behind the committed position */
        r = c - (int64_t)(alat * arate);
        aphase = 0;
    }
    if (c != acommit_seen) { acommit_seen = c; acommit_t = now; }
    int stalled = now - acommit_t > 0.030; /* the main thread has not committed for a while */
    double lag = (double)(c - r) / arate;
    if (ast.callbacks == 0 || lag < ast.lag_min) ast.lag_min = lag;
    if (lag > ast.lag_max) ast.lag_max = lag;
    ast.lag_sum += lag;
    double ahead = (double)(w - r) / arate;
    if (ast.callbacks == 0 || ahead < ast.ahead_min) ast.ahead_min = ahead;
    ast.callbacks++;
    double ratio = 1.0;
    if (!stalled) {
        if (lag - alat > 0.150) { /* far behind after a stall: jump back to the target lag */
            int64_t skip = c - (int64_t)(alat * arate) - r;
            ast.frames_late += (unsigned long long)skip;
            r += skip;
            lag = alat;
        } else if (lag < alat - 0.150) { /* ahead of the mix (a fast device clock): wait for it */
            memset(out, 0, (size_t)len);
            ast.frames_held += (unsigned long long)n;
            ast.frames_out += (unsigned long long)n;
            return;
        }
        ratio = 1.0 + 0.05 * (lag - alat); /* 20 ms too far behind: 0.1 % faster */
        if (ratio > 1.005) ratio = 1.005;
        if (ratio < 0.995) ratio = 0.995;
    }
    if (ast.ratio_min == 0 || ratio < ast.ratio_min) ast.ratio_min = ratio;
    if (ratio > ast.ratio_max) ast.ratio_max = ratio;
    int missing = 0;
    for (int i = 0; i < n; i++) {
        int64_t k = r + (int64_t)aphase;
        double f = aphase - (double)(int64_t)aphase;
        if (k + 1 >= w) {
            out[2 * i] = out[2 * i + 1] = 0;
            missing++;
        } else {
            const int16_t *a = &afifo[(uint64_t)k % AFIFO * 2], *b = &afifo[(uint64_t)(k + 1) % AFIFO * 2];
            out[2 * i] = (int16_t)lrint(a[0] + (b[0] - a[0]) * f);
            out[2 * i + 1] = (int16_t)lrint(a[1] + (b[1] - a[1]) * f);
        }
        aphase += ratio;
    }
    r += (int64_t)aphase;
    aphase -= (double)(int64_t)aphase;
    if (missing) {
        if (ast.n_underrun_at < 32) ast.underrun_at[ast.n_underrun_at++] = now - aopen_t;
        ast.underruns++;
        ast.frames_silence += (unsigned long long)missing;
    }
    ast.frames_out += (unsigned long long)n;
    atomic_store_explicit(&a_rd, r, memory_order_release);
}

int host_audio_open(int rate, double latency)
{
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "SDL audio: %s\n", SDL_GetError());
        return -1;
    }
    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof want);
    want.freq = rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 256;
    want.callback = audio_cb;
    arate = rate;
    alat = latency > 0 ? latency : 0.030;
    adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!adev) {
        fprintf(stderr, "SDL_OpenAudioDevice: %s\n", SDL_GetError());
        return -1;
    }
    ast.open = 1;
    aopen_t = host_now();
    ast.latency = alat;
    ast.device_buffer = (double)have.samples / have.freq;
    SDL_PauseAudioDevice(adev, 0);
    return 0;
}

void host_audio_write(int64_t at, const int16_t *lr, int frames)
{
    if (!adev) return;
    int64_t r = atomic_load_explicit(&a_rd, memory_order_acquire);
    int64_t lo = r < 0 ? 0 : r + AGUARD; /* the device may already hold frames up to here */
    if (at < lo) {
        int64_t d = lo - at;
        if (d >= frames) return;
        lr += 2 * d;
        frames -= (int)d;
        at = lo;
    }
    if (r >= 0 && at + frames > r + (int64_t)AFIFO - AGUARD) frames = (int)(r + (int64_t)AFIFO - AGUARD - at);
    for (int i = 0; i < frames; i++) {
        afifo[(uint64_t)(at + i) % AFIFO * 2] = lr[2 * i];
        afifo[(uint64_t)(at + i) % AFIFO * 2 + 1] = lr[2 * i + 1];
    }
    if (frames > 0 && at + frames > atomic_load_explicit(&a_wend, memory_order_relaxed))
        atomic_store_explicit(&a_wend, at + frames, memory_order_release);
}

void host_audio_commit(int64_t committed) { atomic_store_explicit(&a_commit, committed, memory_order_release); }

void host_audio_stats(HostAudioStats *s) { *s = ast; }

void host_audio_close(void)
{
    if (adev) SDL_CloseAudioDevice(adev);
    adev = 0;
}

void host_shutdown(void)
{
    if (ctx) SDL_GL_DeleteContext(ctx);
    if (win) SDL_DestroyWindow(win);
    SDL_Quit();
    ctx = NULL;
    win = NULL;
}
