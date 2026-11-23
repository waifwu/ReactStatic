/* Cooperative guest threads (hle_thread.c). */
#pragma once
#include <stdint.h>
#include <stdio.h>

int thr_create(uint32_t entry, uint32_t param, uint32_t stack_size); /* returns the thread index (> 0) */
void thr_exit(uint32_t code);                 /* ExitThread / return from the entry; does not return */
void thr_sleep(uint32_t ms);                  /* Sleep: other threads run meanwhile */
uint32_t thr_wait(int target, uint32_t ms);   /* wait for a thread to finish: 0 or WAIT_TIMEOUT (0x102) */
void thr_yield(void);                         /* let ready threads run (frame limiter, Sleep(0)) */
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
