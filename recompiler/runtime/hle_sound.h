/* DirectSound 8 HLE and its mixer (hle_dsound.c), and the hooks the scheduler, the frame
 * limiter and KERNEL32 need from it. See PROGRESS-audio.md for the design.
 *
 * Two cursors. Everything the game can observe (play cursors, GetStatus, notification
 * events, the stop event) follows the *sound clock* (hle_sound_clock in hle_thread.c): real
 * time in paced runs, and in unpaced runs the virtual clock without its per-query creep, so
 * it moves only with presented frames and scheduler jumps. The mixer renders 44,100 Hz
 * stereo up to the sound clock on the main thread. The host's audio device (SDL natively,
 * an AudioWorklet in the browser) only drains a FIFO of samples already mixed, so it never
 * touches guest state, and nothing the game sees depends on the host's audio timing. */
#pragma once
#include <stdint.h>
#include <stdio.h>

#define SND_RATE 44100

int snd_enabled(void);         /* MBR_SOUND, resolved: DirectSound is emulated */
int snd_active(void);          /* a DirectSound object exists and the mixer runs */
void snd_advance(void);        /* mix up to the sound clock; fires notifications */
double snd_next_wake(void);    /* sound-clock time of the next notification crossing, or -1 */
void snd_pump(void);           /* advance, and bring the speculative mix beyond it up to date: called
                                * where the main thread is about to wait (hle_dsound.c "speculation") */
void snd_frame(unsigned frame);/* once per presented frame */
void snd_report(FILE *f);      /* end-of-run counters */
void snd_shutdown(void);       /* finish the capture file */
/* An extra source the mixer adds in (the opening movie's sound, hle_dshow.c): add n stereo
 * frames, 16-bit scale, into acc for the output frames starting at sound-clock time t.
 * It must be a pure function of t (it is called again for the speculative mix). */
typedef void (*SndExtraSource)(int32_t *acc, double t, int n);
void snd_set_extra_source(SndExtraSource fn);

/* KERNEL32 side (hle_kernel32.c) */
void hle_event_set(uint32_t handle);           /* signal an event (DirectSound notifications) */
void hle_event_reset(uint32_t handle);
int snd_hold_buffer(uint32_t obj);             /* a Play before the buffer's next write starts with that write */
void hle_fast_buffer_stopped(uint32_t obj);    /* hle_fast.c: Stop on a sound buffer */
uint32_t hle_arena_alloc(uint32_t bytes);      /* zeroed guest memory for sound buffers and file views */
void hle_arena_free(uint32_t p);
void hle_arena_report(FILE *f);
