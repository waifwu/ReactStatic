/* Host platform layer: window, GL context, keyboard, clock.
 *   host_sdl.c  native macOS, SDL2 (the installed SDL2 / sdl2-compat);
 *   host_web.c  browser: a <canvas> with a WebGL2 context, DOM keyboard events,
 *               performance.now(), and waits that suspend the wasm stack. */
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

/* Audio output (hle_sound.h): interleaved stereo int16 frames at SND_RATE, written at
 * absolute positions (output frame 0 = DirectSoundCreate8). The mixer, on the main thread,
 * commits frames up to the guest's sound clock and also writes a speculative stretch beyond
 * it; the device plays about `latency` behind the committed position, so committed frames
 * normally replace speculative ones before they are heard, and during a main-thread stall the
 * device plays the speculation instead of silence. Writes behind what the device has already
 * taken are dropped. The device side may resample by a fraction of a percent to follow the
 * drift between its clock and the guest clock; none of this reaches guest state. */
typedef struct HostAudioStats {
    int open;                         /* the device is running */
    double latency;                   /* target lag of the device behind the committed position, seconds */
    double device_buffer;             /* the device's own buffer, seconds */
    unsigned long callbacks, underruns;/* device callbacks; those that ran out of written frames */
    unsigned long long frames_out, frames_silence, frames_late, frames_held; /* late: skipped after a stall; held: silence while ahead of the mix */
    double lag_min, lag_max, lag_sum; /* committed position minus device position, seconds (sum / callbacks = mean) */
    double ahead_min;                 /* least written audio ahead of the device, seconds */
    double ratio_min, ratio_max;      /* drift resampling ratio range */
    double underrun_at[32];           /* when the first underruns happened, seconds since the device opened */
    int n_underrun_at;
} HostAudioStats;
int host_audio_open(int rate, double latency_seconds); /* 0 on success */
void host_audio_write(int64_t at, const int16_t *lr, int frames);
void host_audio_commit(int64_t committed);  /* frames before this position are final */
void host_audio_stats(HostAudioStats *s);
void host_audio_close(void);

/* Display (host_display.c): host fullscreen, and where a frame goes in the window.
 * The game's own full-screen setting (DirectDraw exclusive mode) only changes what the guest
 * sees; the host is told, and natively follows it with a desktop-fullscreen window. */
void host_display_game_mode(int exclusive, int w, int h, int bpp);
void host_present_rect(int src_w, int src_h, int dst_w, int dst_h, int *x, int *y, int *w, int *h, int *linear); /* linear: 0 nearest, 1 bilinear, 2 sharp bilinear */
#if !defined(__EMSCRIPTEN__)
int host_display_event(const void *sdl_event, uint8_t *keys); /* 1: the event was the host's (Alt+Enter) */
void *host_sdl_window(void);
#endif

#if defined(__EMSCRIPTEN__)
/* Browser only. All three suspend the calling wasm stack and return later. */
void host_frame_wait(void);         /* until the next 60 Hz frame boundary, on a display refresh */
void host_breathe(void);            /* unpaced runs: give the event loop a turn every ~100 ms */
void host_frame_mark(unsigned frame, int presented, double shown); /* frame-time log and progress for the page; shown: host_now() when the browser could first take it, 0 = now */
void host_canvas_capture(unsigned frame);            /* test aid: PNG of the canvas itself, after a present */
#endif
