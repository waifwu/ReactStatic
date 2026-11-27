/* Cooperative guest threads (hle_thread.c). */
#pragma once
#include <stdint.h>
#include <stdio.h>

int thr_create(uint32_t entry, uint32_t param, uint32_t stack_size); /* returns the thread index (> 0) */
void thr_exit(uint32_t code);                 /* ExitThread / return from the entry; does not return */
void thr_sleep(uint32_t ms);                  /* Sleep: other threads run meanwhile */
void thr_pause(uint32_t ms);                  /* the same for a wait of the runtime's own: never cut short */
uint32_t thr_wait(int target, uint32_t ms);   /* wait for a thread to finish: 0 or WAIT_TIMEOUT (0x102) */
/* Wait for kernel objects (events; WaitForMultipleObjects). test(h, 0) says whether h is
 * signalled; test(h, 1) is called once for each handle the wait takes (an auto-reset event
 * resets). Returns WaitFor*'s value: the index (any), 0 (all) or WAIT_TIMEOUT. */
typedef int (*ThrWaitTest)(uint32_t h, int consume);
uint32_t thr_wait_objects(int n, const uint32_t *h, int all, uint32_t timeout_ms, ThrWaitTest test);
void thr_set_priority(int target, int prio);  /* SetThreadPriority: raised threads run first at each switch */
void thr_yield(void);                         /* let ready threads run (frame limiter, Sleep(0)) */
/* Time slices for background threads (hle_thread.c "time slices"). thr_slicing(): the
 * real-time slices are on (paced runs, unless MBR_THREAD_SLICE=0). thr_yield_until(t): as
 * thr_yield, and a background thread that takes over hands back to the main thread at the
 * first system call after host time t. thr_yield_raised(): only threads of raised priority.
 * thr_in_background(): the caller is a background thread that slices apply to (it may wait
 * with thr_sleep instead of stopping the whole game). */
int thr_slicing(void);
int thr_slices_on(void);                      /* by time or by calls (the MBR_THREAD_SLICE_CALLS test) */
void thr_yield_until(double host_time);
void thr_yield_raised(void);
int thr_in_background(void);
extern int thr_preempt_armed;                 /* a background thread runs with slices on */
void thr_preempt_point(void);                 /* end of every system call while thr_preempt_armed */
void thr_slice_check(void);                   /* inside a long system call: hand back now if the slice is up */
/* thr_hurry(t): until thr_hurry(0), thread t's sleeps do not wait: each only hands back to
 * the main thread when the time slice is up, whatever t's priority (hle_fast.c: the music
 * stream decoding the first half of a new track) */
void thr_hurry(int thread);
void thr_wait_vblank(void);                   /* WaitForVerticalBlank: real-time clock, until the next 1/60 s */
int thr_current(void);
int thr_done(int target);
uint32_t thr_gen(int target);                 /* slot generation (see Thr.gen) */
uint32_t thr_exit_code(int target);
void thr_report(FILE *f);
void thr_dump_states(FILE *f);

/* guest clock (seconds since start): real time when paced, virtual when unpaced */
double hle_clock(void);
int hle_clock_is_virtual(void);
void hle_clock_frame(void);   /* the frame limiter presented a frame */
/* sound clock (hle_sound.h): real time when paced; unpaced, the virtual clock without the
 * 1 us that every query adds, so it moves only with presented frames and scheduler jumps */
double hle_sound_clock(void);
