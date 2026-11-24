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
 * The mixer (main thread) pushes frames it has mixed up to the guest clock; SDL's audio
 * thread drains them. Single producer, single consumer, two monotonic counters. The FIFO
 * starts with `target` seconds of silence; the callback steers its depth back to that
 * target by resampling its input by at most 0.5 % (the device clock and the host's
 * monotonic clock drift apart by some parts per million), and after a stall of the main
 * thread it drops whatever exceeds the target by more than 150 ms so latency stays bounded.
 * None of this reaches guest state. */
#include <stdatomic.h>

#define AFIFO (1u << 16)                 /* frames (1.49 s at 44.1 kHz) */
static int16_t afifo[AFIFO * 2];
static _Atomic uint64_t afifo_w, afifo_r;
static SDL_AudioDeviceID adev;
static int arate;
static double atarget, alevel = -1, aphase;
static HostAudioStats ast;

static void audio_cb(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    int16_t *out = (int16_t *)(void *)stream;
    int n = len / 4;
    uint64_t w = atomic_load_explicit(&afifo_w, memory_order_acquire);
    uint64_t r = atomic_load_explicit(&afifo_r, memory_order_relaxed);
    double tf = atarget * arate;
    uint64_t avail = w - r;
    if ((double)avail > tf + 0.150 * arate) { /* after a stall: back to the target */
        uint64_t drop = avail - (uint64_t)tf;
        r += drop;
        avail -= drop;
        ast.frames_dropped += drop;
        alevel = (double)avail;
    }
    double depth = (double)avail / arate;
    if (ast.callbacks == 0 || depth < ast.fifo_min) ast.fifo_min = depth;
    if (depth > ast.fifo_max) ast.fifo_max = depth;
    ast.fifo_sum += depth;
    ast.callbacks++;
    alevel = alevel < 0 ? (double)avail : alevel * 0.995 + (double)avail * 0.005;
    double ratio = 1.0 + 0.05 * (alevel - tf) / arate; /* 20 ms too deep: 0.1 % faster */
    if (ratio > 1.005) ratio = 1.005;
    if (ratio < 0.995) ratio = 0.995;
    if (ast.ratio_min == 0 || ratio < ast.ratio_min) ast.ratio_min = ratio;
    if (ratio > ast.ratio_max) ast.ratio_max = ratio;
    int i = 0, short_ = 0;
    for (; i < n; i++) {
        uint64_t k = (uint64_t)aphase;
        if (r + k + 1 >= w) { short_ = 1; break; }
        double f = aphase - (double)k;
        const int16_t *a = &afifo[((r + k) % AFIFO) * 2], *b = &afifo[((r + k + 1) % AFIFO) * 2];
        out[2 * i] = (int16_t)lrint(a[0] + (b[0] - a[0]) * f);
        out[2 * i + 1] = (int16_t)lrint(a[1] + (b[1] - a[1]) * f);
        aphase += ratio;
    }
    uint64_t used = (uint64_t)aphase;
    if (used > w - r) used = w - r;
    r += used;
    aphase -= (double)used;
    if (short_) {
        memset(out + 2 * i, 0, (size_t)(n - i) * 4);
        ast.underruns++;
        ast.frames_silence += (unsigned long long)(n - i);
        aphase = 0;
    }
    ast.frames_out += (unsigned long long)n;
    atomic_store_explicit(&afifo_r, r, memory_order_release);
}

int host_audio_open(int rate, double target)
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
    adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!adev) {
        fprintf(stderr, "SDL_OpenAudioDevice: %s\n", SDL_GetError());
        return -1;
    }
    arate = rate;
    atarget = target;
    uint64_t pre = (uint64_t)(target * rate);
    memset(afifo, 0, pre * 4);
    atomic_store(&afifo_w, pre);
    atomic_store(&afifo_r, 0);
    ast.open = 1;
    ast.target = target;
    ast.device_buffer = (double)have.samples / have.freq;
    SDL_PauseAudioDevice(adev, 0);
    return 0;
}

void host_audio_push(const int16_t *lr, int frames)
{
    if (!adev) return;
    uint64_t w = atomic_load_explicit(&afifo_w, memory_order_relaxed);
    uint64_t r = atomic_load_explicit(&afifo_r, memory_order_acquire);
    uint64_t room = AFIFO - 1 - (w - r);
    if ((uint64_t)frames > room) { /* the device is not draining (stopped or stalled): keep the newest */
        ast.frames_dropped += (uint64_t)frames - room;
        lr += 2 * ((uint64_t)frames - room);
        frames = (int)room;
    }
    for (int i = 0; i < frames; i++) {
        afifo[((w + (uint64_t)i) % AFIFO) * 2] = lr[2 * i];
        afifo[((w + (uint64_t)i) % AFIFO) * 2 + 1] = lr[2 * i + 1];
    }
    atomic_store_explicit(&afifo_w, w + (uint64_t)frames, memory_order_release);
}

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
