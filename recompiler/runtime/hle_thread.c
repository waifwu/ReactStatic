/* Guest threads as cooperative fibers (BROWSER_PORT_PLAN.md §2.5, §4.4).
 *
 * Every guest call is a host C call, so each guest thread needs its own host stack
 * as well as its own guest stack, CPU state (registers, x87), TEB (fs:[0] SEH chain)
 * and last-error value. Exactly one fiber runs at a time; switches happen only at
 * Sleep, WaitForSingleObject/WaitForMultipleObjects, ExitThread, thread exit and the
 * frame limiter, so execution is deterministic for a given sequence of wake-ups. In
 * real-time runs a background thread is also given back to the main thread when its time
 * slice is up ("time slices" below); unattended runs on the virtual clock are not.
 *
 * The switch itself has three backends behind fiber_prepare/fiber_switch (below):
 *   native          ucontext (makecontext/swapcontext), one mmap'd host stack per fiber;
 *   wasm, JSPI      each fiber is a call of the promising export mbr_fiber_entry, and a
 *                   switch parks the running wasm stack in a suspending import;
 *   wasm, Asyncify  emscripten_fiber_t (-DMBR_ASYNCIFY).
 * The scheduler above them is the same code in all three, so the order in which fibers
 * run is the same in all three. */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "hle.h"
#include "hle_launcher.h"
#include "hle_thread.h"
#include "hle_sound.h"
#include "host.h"
#include "layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_THREADS 16
#define THREAD_EXIT_MAGIC 0x003FFFD0u  /* return address of a thread entry (never executed) */

#if !defined(__EMSCRIPTEN__)
#include <sys/mman.h>
#include <ucontext.h>
#define HOST_STACK (8u << 20)          /* generated code nests deeply; 8 MB, committed lazily by the OS */
typedef struct { ucontext_t uc; void *host_stack; } Fiber;
#elif defined(MBR_ASYNCIFY)
#include <emscripten.h>
#include <emscripten/fiber.h>
/* Asyncify keeps a wasm call stack alive by unwinding it into a buffer (the "asyncify
 * stack": saved locals of every frame) and rewinding it later; the C shadow stack is a
 * separate region per fiber. Sizes: MBR_FIBER_ASTACK / MBR_FIBER_CSTACK at build time. */
#ifndef MBR_FIBER_CSTACK
#define MBR_FIBER_CSTACK (512u << 10)
#endif
#ifndef MBR_FIBER_ASTACK
#define MBR_FIBER_ASTACK (1u << 20)
#endif
typedef struct { emscripten_fiber_t f; void *cstack, *astack; int inited; } Fiber;
#else
#include <emscripten.h>
#include <emscripten/stack.h>
#include "host_async.h"
/* JSPI: the engine keeps each suspended wasm stack itself. Only the C shadow stack in
 * linear memory is ours to give each fiber, and its pointer is swapped by hand. */
#ifndef MBR_FIBER_CSTACK
#define MBR_FIBER_CSTACK (512u << 10)
#endif
typedef struct { void *cstack; uintptr_t sp; int fresh; } Fiber;
#endif

enum { T_FREE, T_READY, T_SLEEP, T_WAIT, T_DONE, T_WAITN };

typedef struct Thr {
    int state;
    CPU cpu;
    uint32_t last_error;
    Fiber fb;
    uint32_t gstack, gstack_size, teb;
    uint32_t entry, param;
    double wake;                    /* T_SLEEP / timed T_WAIT: deadline (host seconds), <0 = none */
    int wait_thr;                   /* T_WAIT: thread waited for */
    int wait_result;
    uint32_t exit_code;
    unsigned long switches_in;
    uint32_t gen;                   /* bumped when the slot is reused, so stale handles see a finished thread */
    int prio;                       /* SetThreadPriority */
    double due;                     /* a raised thread's sleeps in real time: when the last one should have ended (0: none) */
    int wn, wall;                   /* T_WAITN: handles waited for, all or any */
    uint32_t wh[64];
    ThrWaitTest wtest;
} Thr;

static Thr thr[MAX_THREADS] = { [0] = { .state = T_READY } }; /* fiber 0 is the main thread */
static int hurried; /* thr_hurry (defined with the time slices) */
static int n_thr = 1, cur;          /* thread 0 is the main thread */
static unsigned long n_switches;

int thr_current(void) { return cur; }

/* ------------------------------------------------------------------ guest clock
 * Paced runs (a visible window): real monotonic time. Unpaced runs (MBR_PACE=0, the
 * default with MBR_HEADLESS=1): a virtual clock that advances 1/60 s per presented
 * frame, jumps to the next wake-up when every fiber is blocked, and creeps 1 us per
 * query so busy-waits on the clock still end. Unattended runs then see the same
 * timing per frame as a paced run (loader fibers make the same progress per frame),
 * and they repeat exactly. */
static int clock_virtual = -1;
static double vclock, rclock0, vframe;
static double creep_total, creep_frame; /* per-query creep not absorbed by a frame snap (sound clock) */

static void clock_init(void)
{
    if (clock_virtual >= 0) return;
    const char *p = getenv("MBR_PACE"), *h = getenv("MBR_HEADLESS");
    int headless = h && atoi(h), pace = p ? atoi(p) : !headless;
    clock_virtual = !pace;
    rclock0 = host_now();
}

static double clock_peek(void)
{
    clock_init();
    return clock_virtual ? vclock : host_now() - rclock0;
}

double hle_clock(void)
{
    clock_init();
    if (!clock_virtual) {
        double t = host_now() - rclock0;
#if defined(__EMSCRIPTEN__)
        /* Browsers coarsen performance.now() (5 us to 1 ms steps), so without this two
         * queries in a row return the same time, and the game divides by time differences.
         * Each query is at least 100 ns after the previous one, which is also about what a
         * query costs, so a polling loop still tracks real time. This alone does not keep
         * two QueryPerformanceCounter readings apart (the tick conversion truncates; see
         * k_QueryPerformanceCounter, which does), and the refresh-rate measurement that
         * used to stop on it now waits between its readings (thr_wait_vblank). */
        static double last;
        if (t < last + 1e-7) t = last + 1e-7;
        last = t;
#endif
        return t;
    }
    vclock += 1e-6;
    creep_frame += 1e-6;
    return vclock;
}

double hle_sound_clock(void)
{
    clock_init();
    return clock_virtual ? vclock - creep_total - creep_frame : host_now() - rclock0;
}

int hle_clock_is_virtual(void)
{
    clock_init();
    return clock_virtual;
}

void hle_clock_frame(void)
{
    clock_init();
    if (!clock_virtual) return;
    vframe += 1.0 / hle_game_rate(); /* 1/60 s unless the launcher's game speed was changed */
    if (vclock < vframe) {
        vclock = vframe; /* the snap absorbs this frame's creep */
    } else {
        vframe = vclock; /* the frame took longer than 1/60 s of guest time (sleeps): restart from here */
        creep_total += creep_frame;
    }
    creep_frame = 0;
}

static void clock_wait_until(double t)
{
    if (clock_virtual) {
        if (vclock < t) vclock = t;
    } else if (!snd_active()) {
        host_sleep(t - clock_peek());
    } else {
        snd_pump(); /* the sound ahead of the mix, as it is now, before the first wait */
        for (;;) { /* keep the host audio FIFO fed while every fiber waits */
            double left = t - clock_peek();
            if (left <= 0) break;
            host_sleep(left < 0.004 ? left : 0.004);
            snd_pump();
        }
    }
}

/* ------------------------------------------------------------------ fiber backends */
static void trampoline(void);

#if !defined(__EMSCRIPTEN__)
static void fiber_prepare(int i)
{
    Thr *t = &thr[i];
    if (!t->fb.host_stack) {
        t->fb.host_stack = mmap(NULL, HOST_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (t->fb.host_stack == MAP_FAILED) hle_stop("cannot map a host stack for a guest thread");
    }
    if (getcontext(&t->fb.uc) != 0) hle_stop("getcontext failed");
    t->fb.uc.uc_stack.ss_sp = t->fb.host_stack;
    t->fb.uc.uc_stack.ss_size = HOST_STACK;
    t->fb.uc.uc_link = NULL;
    makecontext(&t->fb.uc, trampoline, 0);
}

static void fiber_switch(int from, int to, int final)
{
    (void)final;
    if (swapcontext(&thr[from].fb.uc, &thr[to].fb.uc) != 0) {
        perror("swapcontext");
        exit(1);
    }
}

#elif defined(MBR_ASYNCIFY)
static void fiber_entry(void *arg)
{
    (void)arg;
    trampoline();
}

static void fiber_prepare(int i)
{
    Thr *t = &thr[i];
    if (!t->fb.cstack) {
        t->fb.cstack = malloc(MBR_FIBER_CSTACK);
        t->fb.astack = malloc(MBR_FIBER_ASTACK);
        if (!t->fb.cstack || !t->fb.astack) hle_stop("cannot allocate stacks for a guest thread");
    }
    emscripten_fiber_init(&t->fb.f, fiber_entry, NULL, t->fb.cstack, MBR_FIBER_CSTACK, t->fb.astack, MBR_FIBER_ASTACK);
    t->fb.inited = 1;
}

static void fiber_switch(int from, int to, int final)
{
    (void)final;
    if (!thr[0].fb.inited) { /* the main thread's fiber is the stack we started on */
        thr[0].fb.astack = malloc(MBR_FIBER_ASTACK);
        emscripten_fiber_init_from_current_context(&thr[0].fb.f, thr[0].fb.astack, MBR_FIBER_ASTACK);
        thr[0].fb.inited = 1;
    }
    emscripten_fiber_swap(&thr[from].fb.f, &thr[to].fb.f);
}

#else /* JSPI */
/* Park the running wasm stack (fiber `from`) and continue fiber `to`: start it with a call
 * of the promising export if it is fresh, else settle the promise it is parked on. Both
 * happen in a microtask, after this stack has been suspended, so every fiber is entered
 * from the event loop and never nested inside another one. A finished fiber (`final`)
 * parks on a promise nobody holds, which lets the engine drop its stack. */
MBR_ASYNC_JS(void, js_fiber_switch, (int from, int to, int fresh, int final, uintptr_t stack_top, uintptr_t stack_end), {
    const F = Module.mbrFibers || (Module.mbrFibers = { resume: [], switches: 0 });
    F.switches++;
    const parked = new Promise((resolve) => { if (!final) F.resume[from] = resolve; });
    queueMicrotask(() => {
        if (fresh) {
            try {
                Promise.resolve(Module._mbr_fiber_entry(to, stack_top, stack_end)).catch((e) => Module.mbrFiberFailed(e));
            } catch (e) {
                Module.mbrFiberFailed(e);
            }
        } else {
            const r = F.resume[to];
            F.resume[to] = null;
            r();
        }
    });
    await parked;
});
void mbr_set_sp(void *sp); /* wasm_stack.S */

static __attribute__((noinline)) void fiber_body(void) { trampoline(); }

/* Entry of a fresh fiber, called from JavaScript through WebAssembly.promising. It runs on
 * a new wasm stack but with the previous fiber's shadow stack pointer still in place, so
 * it must not use the shadow stack itself before switching to its own (no locals whose
 * address is taken: only the two calls). */
EMSCRIPTEN_KEEPALIVE void mbr_fiber_entry(int i, void *stack_top, void *stack_end)
{
    (void)i;
    emscripten_stack_set_limits(stack_top, stack_end);
    mbr_set_sp(stack_top);
    fiber_body();
}

static void fiber_prepare(int i)
{
    Thr *t = &thr[i];
    if (!t->fb.cstack) {
        t->fb.cstack = malloc(MBR_FIBER_CSTACK);
        if (!t->fb.cstack) hle_stop("cannot allocate a C stack for a guest thread");
    }
    t->fb.fresh = 1;
}

static void fiber_switch(int from, int to, int final)
{
    Thr *a = &thr[from], *b = &thr[to];
    int fresh = b->fb.fresh;
    b->fb.fresh = 0;
    uintptr_t top = ((uintptr_t)b->fb.cstack + MBR_FIBER_CSTACK) & ~(uintptr_t)15;
    uintptr_t base = emscripten_stack_get_base(), end = emscripten_stack_get_end();
    a->fb.sp = emscripten_stack_get_current();
    js_fiber_switch(from, to, fresh, final, top, (uintptr_t)b->fb.cstack);
    /* resumed: whoever ran meanwhile left its own shadow stack pointer behind */
    emscripten_stack_set_limits((void *)base, (void *)end);
    mbr_set_sp((void *)a->fb.sp);
}
#endif

/* ------------------------------------------------------------------ time slices
 * The game loads a battle in a thread of its own (0x414cf0: archives read and unpacked,
 * a few hundred surfaces created and filled) while the main thread animates the loading
 * screen. On Windows the two run at the same time. As fibers that only switch where the
 * loader itself sleeps, each of the loader's steps ran in one piece inside one frame of the
 * main thread: frames of 25-130 ms, a loading screen that stood still, and in the browser
 * every download the loader waited for stopped the picture as well.
 *
 * So in real-time runs a background thread of normal priority runs in slices. The frame
 * limiter hands over with the time the frame has left (thr_yield_until), and at the end of
 * a system call after that time (hle_invoke -> thr_preempt_point; the clock is read every
 * 8th call) the thread hands back to the main thread, if that can run. To the game this is
 * a preemption between two of the loader's system calls, which Windows does all the time;
 * the main thread still runs whole frames between its own yields, and nothing in the HLE
 * keeps state from one call of the loader's to the next that a frame could disturb (a
 * locked surface is the loader's own memory until it is drawn). Threads of raised priority
 * (the sound streams) are short and never cut.
 *
 * Not on the virtual clock: unattended runs keep their exact timeline (the loader makes
 * the same progress per frame as before) and so stay comparable with the reference.
 * MBR_THREAD_SLICE=0 turns the slices off. MBR_THREAD_SLICE_CALLS=N is for tests: on either
 * clock, hand back after every N system calls instead of by time, which exercises every
 * interleaving the slices can produce, repeatably. MBR_THREAD_GAPS=1 measures the longest
 * stretch a background thread ran between two system calls (the least a slice can be). */
#define SLICE_DEFAULT 0.004         /* a hand-over that names no time (Sleep, a wait) */
int thr_preempt_armed;
static int slice_mode = -1;         /* 0 off, 1 by time (real clock), 2 by calls (MBR_THREAD_SLICE_CALLS) */
static double slice_end;            /* host time at which the running background thread hands back */
static double slice_next = -1;      /* thr_yield_until's time for the next hand-over; < 0: none given */
static unsigned slice_calls, slice_calls_left, slice_tick;
static unsigned long n_preempt;
static int gaps_on;
static double gap_last, gap_max;
static uint32_t gap_fn;

static void slice_init(void)
{
    if (slice_mode >= 0) return;
    clock_init();
    const char *s = getenv("MBR_THREAD_SLICE"), *n = getenv("MBR_THREAD_SLICE_CALLS"), *g = getenv("MBR_THREAD_GAPS");
    slice_calls = n ? (unsigned)atoi(n) : 0;
    gaps_on = g && atoi(g);
    if (s && !atoi(s)) slice_mode = 0;
    else if (slice_calls) slice_mode = 2;
    else slice_mode = !clock_virtual;
}

int thr_slicing(void)
{
    slice_init();
    return slice_mode == 1;
}

int thr_slices_on(void)
{
    slice_init();
    return slice_mode > 0;
}

int thr_in_background(void)
{
    slice_init();
    return slice_mode == 1 && cur != 0;
}

static void switch_to(int n, int final)
{
    if (n == cur) return;
    Thr *a = &thr[cur], *b = &thr[n];
    int from = cur;
    a->cpu = cpu;
    a->last_error = g_last_error;
    cur = n;
    cpu = b->cpu;
    g_last_error = b->last_error;
    b->switches_in++;
    n_switches++;
    slice_init();
    if (from == 0) { /* the main thread hands over: a new slice */
        slice_end = slice_next >= 0 ? slice_next : slice_mode == 1 ? host_now() + SLICE_DEFAULT : 0;
        slice_next = -1;
        slice_calls_left = slice_calls;
    }
    thr_preempt_armed = n != 0 && (slice_mode > 0 || gaps_on);
    gap_last = 0;
    fiber_switch(from, n, final);
}

static int runnable(int i, double now)
{
    Thr *t = &thr[i];
    switch (t->state) {
    case T_READY: return 1;
    case T_SLEEP:
        if (now >= t->wake) { t->state = T_READY; return 1; }
        return 0;
    case T_WAIT:
        if (thr[t->wait_thr].state == T_DONE) { t->wait_result = 0; t->state = T_READY; return 1; }
        if (t->wake >= 0 && now >= t->wake) { t->wait_result = 0x102; t->state = T_READY; return 1; } /* WAIT_TIMEOUT */
        return 0;
    case T_WAITN: {
        int r = -1;
        if (t->wall) {
            int k;
            for (k = 0; k < t->wn && t->wtest(t->wh[k], 0); k++) {}
            if (k == t->wn) {
                for (k = 0; k < t->wn; k++) t->wtest(t->wh[k], 1);
                r = 0;
            }
        } else {
            for (int k = 0; k < t->wn && r < 0; k++)
                if (t->wtest(t->wh[k], 1)) r = k;
        }
        if (r < 0 && t->wake >= 0 && now >= t->wake) r = 0x102;
        if (r < 0) return 0;
        t->wait_result = r;
        t->state = T_READY;
        return 1;
    }
    default: return 0;
    }
}

/* the next runnable fiber after the current one (round robin), raised priorities first;
 * with no raised thread (every sound-off run) this is the plain round robin */
static int pick(double now, int include_cur)
{
    int last = include_cur ? n_thr : n_thr - 1;
    for (int k = 1; k <= last; k++) {
        int i = (cur + k) % n_thr;
        if (thr[i].prio > 0 && runnable(i, now)) return i;
    }
    for (int k = 1; k <= last; k++) {
        int i = (cur + k) % n_thr;
        if (runnable(i, now)) return i;
    }
    return -1;
}

/* Run something else if possible; returns once the current thread may continue. */
static void schedule_ex(int final)
{
    for (;;) {
        snd_advance(); /* notifications up to now */
        double now = clock_peek();
        int i = pick(now, 1);
        if (i >= 0) {
            switch_to(i, final);
            return;
        }
        double next = -1;
        int waitn = 0;
        for (i = 0; i < n_thr; i++) {
            if ((thr[i].state == T_SLEEP || thr[i].state == T_WAIT || thr[i].state == T_WAITN) && thr[i].wake >= 0 &&
                (next < 0 || thr[i].wake < next))
                next = thr[i].wake;
            if (thr[i].state == T_WAITN) waitn = 1;
        }
        if (waitn) { /* a fiber waits on events: DirectSound signals them when a cursor passes */
            double w = snd_next_wake();
            if (w >= 0) {
                w += clock_peek() - hle_sound_clock(); /* sound clock -> scheduler clock */
                if (next < 0 || w < next) next = w;
            }
        }
        if (next < 0) {
            hle_log("TRAP every guest thread is blocked with no timeout (current thread %d in function %08x)\n", cur,
                    cpu.cur_fn);
            hle_stop("deadlock: all guest threads blocked");
        }
        clock_wait_until(next);
    }
}

static void schedule(void) { schedule_ex(0); }

void thr_yield(void)
{
    if (n_thr == 1) return;
    snd_advance();
    int i = pick(clock_peek(), 0);
    if (i >= 0) switch_to(i, 0);
}

void thr_yield_until(double host_time)
{
    if (n_thr == 1) return;
    slice_next = host_time;
    thr_yield();
    slice_next = -1;
}

void thr_yield_raised(void)
{
    if (n_thr == 1) return;
    snd_advance();
    double now = clock_peek();
    for (int k = 1; k < n_thr; k++) {
        int i = (cur + k) % n_thr;
        if (thr[i].prio > 0 && runnable(i, now)) { switch_to(i, 0); return; }
    }
}

/* The end of a system call made by a background thread (see "time slices"). */
void thr_preempt_point(void)
{
    if (cur == 0) return;
    if (gaps_on) {
        double now = host_now();
        if (gap_last > 0 && now - gap_last > gap_max) { gap_max = now - gap_last; gap_fn = cpu.cur_fn; }
        gap_last = now;
    }
    if (thr[cur].prio > 0) return;
    if (slice_mode == 2) {
        if (slice_calls_left > 1) { slice_calls_left--; return; }
        slice_calls_left = slice_calls;
    } else if (slice_mode == 1) {
        if (++slice_tick & 7) return;
        if (host_now() < slice_end) return;
    } else {
        return;
    }
    if (!runnable(0, clock_peek())) return; /* the main thread sleeps or waits for this one: go on */
    n_preempt++;
    switch_to(0, 0);
    gap_last = 0;
}

/* The same question inside one long system call (a large read, hle_file_web.c), where the
 * clock is read every time. */
void thr_hurry(int thread) { hurried = thread; }

void thr_slice_check(void)
{
    if (cur == 0 || slice_mode != 1 || (thr[cur].prio > 0 && cur != hurried)) return; /* hurried: 0 = none (never the main thread) */
    if (host_now() < slice_end) return;
    if (!runnable(0, clock_peek())) return;
    n_preempt++;
    switch_to(0, 0);
    gap_last = 0;
}

static void trampoline(void)
{
    Thr *t = &thr[cur];
    hle_log("thread %d started at %08x (param %08x)\n", cur, t->entry, t->param);
    call_indirect(t->entry, 0);
    thr_exit(cpu.r[R_EAX]);
}

int thr_create(uint32_t entry, uint32_t param, uint32_t stack_size)
{
    int i;
    for (i = 1; i < n_thr; i++)
        if (thr[i].state == T_FREE || thr[i].state == T_DONE) break;
    if (i == MAX_THREADS) hle_stop("too many guest threads");
    if (i == n_thr) n_thr++;
    Thr *t = &thr[i];
    if (t->state == T_DONE && t->gstack) hle_heap_free(t->gstack);
    Fiber old_fb = t->fb;           /* host stacks are kept and reused with the slot */
    uint32_t old_gen = t->gen;
    memset(t, 0, sizeof *t);
    t->fb = old_fb;
    t->gen = old_gen + 1;
    t->gstack_size = stack_size ? (stack_size + 0xFFFFu) & ~0xFFFFu : 0x100000u;
    t->gstack = hle_heap_alloc(t->gstack_size, 1);
    if (!t->gstack) hle_stop("guest heap exhausted (thread stack)");
    if (!t->teb) t->teb = hle_alloc(0x40);
    uint32_t top = t->gstack + t->gstack_size;
    wr32(t->teb + 0x00, 0xFFFFFFFFu);
    wr32(t->teb + 0x04, top);
    wr32(t->teb + 0x08, t->gstack);
    wr32(t->teb + 0x18, t->teb);
    wr32(t->teb + 0x20, 0x20);
    wr32(t->teb + 0x24, 0x100u + (uint32_t)i * 4u);
    wr32(t->teb + 0x30, PEB_ADDR);
    t->entry = entry;
    t->param = param;
    /* fresh CPU: Windows starts threads with the default x87 control word */
    memset(&t->cpu, 0, sizeof t->cpu);
    t->cpu.fcw = 0x027F;
    t->cpu.fprec_single = 0;
    t->cpu.eflags_hi = 0x200;
    t->cpu.fs_base = t->teb;
    uint32_t esp = top - 16;
    esp -= 4; wr32(esp, param);
    esp -= 4; wr32(esp, THREAD_EXIT_MAGIC);
    t->cpu.r[R_ESP] = esp;
    fiber_prepare(i);
    t->state = T_READY;
    hle_log("  thread %d created: entry %08x param %08x guest stack %08x-%08x\n", i, entry, param, t->gstack, top);
    return i;
}

void thr_exit(uint32_t code)
{
    Thr *t = &thr[cur];
    if (cur == 0) hle_stop("ExitThread on the main thread");
    t->exit_code = code;
    t->state = T_DONE;
    hle_log("thread %d exited with %u\n", cur, code);
    schedule_ex(1); /* never comes back: nothing switches to a finished thread */
    hle_stop("finished thread resumed");
}

/* The main thread is waiting, without a time limit, for the running thread to end. The game
 * does that to its music stream whenever the music changes (0x41b3c0, at the start of every
 * battle load among others), and the stream only looks at its stop event between refills. A
 * refill decodes 64 MP3 frames with a Sleep(4) after each, so about one time in three the
 * stream is in the middle of one, and the main thread, the picture with it, stood still for
 * the sleeps that were left: up to a quarter of a second, 130 ms in the benchmark match.
 * Those sleeps are the stream being polite to a main thread that is, just then, waiting for
 * nothing else. So in real-time runs a joined thread's sleeps do not wait (JOIN_SLEEPS of
 * them at most per join, in case a thread polls for something only time brings). */
#define JOIN_SLEEPS 256
static int join_sleeps;
static unsigned long n_abandoned;

static int joined_by_main(void)
{
    /* in the MBR_THREAD_SLICE_CALLS test as well, so that unattended checks cover it */
    return cur != 0 && slice_mode > 0 && thr[0].state == T_WAIT && thr[0].wait_thr == cur && thr[0].wake < 0;
}

/* a wait of the runtime's own (for a download, hle_file_web.c): time has to pass, so never skipped */
void thr_pause(uint32_t ms)
{
    if (n_thr == 1) {
        clock_wait_until(clock_peek() + ms / 1000.0);
        return;
    }
    Thr *t = &thr[cur];
    t->state = T_SLEEP;
    t->wake = clock_peek() + ms / 1000.0;
    schedule();
    t->state = T_READY;
}

/* A background thread sleeps for less than its slice has left. The game's loaders do that all
 * the time: the unpacker (0x42d5f0) sleeps 1 ms before an entry and after every 80th block,
 * so the portrait loader of character select (0x4039e0) sleeps about five times per picture,
 * 25 times per character. As a fiber each of those sleeps gave the rest of the frame back to
 * a main thread that had nothing left to do in it, so a picture took 6 frames where Windows
 * takes a few ms, and a character's portrait appeared 25 frames (0.4 s) late.
 *
 * So in real-time runs such a sleep is taken out of the slice instead of ending it: the
 * thread goes on at once, and its slice ends that much earlier (a thread that sleeps in a
 * loop still hands back after a slice's worth of sleeps). Only while the main thread is the
 * one waiting for the slice to end; a sleep that does not fit, a raised thread's, and every
 * sleep on the virtual clock wait as before.
 *
 * And only short sleeps (SLICE_SLEEP_MAX_MS): those are a loader being polite. A longer one
 * is a thread keeping time, and going on at once would run it fast. The BGM fade-out thread
 * (0x453e60) lowers the volume one step per Sleep(14); a slice at 60 fps is 14.67 ms in the
 * browser and 15.17 ms natively, so its first sleep of a slice fitted, two steps ran back
 * to back and a fade took half its time (a third at game speed 30). The other sleeps of
 * background threads at normal priority are the portrait loader's own 5, 15 and 20 ms. */
#define SLICE_SLEEP_MAX_MS 4u
static unsigned long n_slice_sleeps, n_slice_long;

static int sleep_in_slice(uint32_t ms)
{
    if (cur == 0 || slice_mode != 1 || thr[cur].prio > 0 || thr[0].state != T_READY) return 0;
    const double d = ms / 1000.0;
    if (host_now() + d >= slice_end) return 0;
    if (ms > SLICE_SLEEP_MAX_MS) { n_slice_long++; return 0; }
    slice_end -= d;
    n_slice_sleeps++;
    return 1;
}

/* A raised thread's sleeps keep to their own times. The music streamer (0x41b3c0, the only
 * raised thread) refills half of its buffer, 1.67 s of music, when the cursor leaves it: 64 MP3
 * frames with a Sleep(4) after each, a quarter of a second on Windows. As a fiber it wakes
 * only where the main thread hands over, once a frame as a rule, so every one of those
 * sleeps lasted a frame and a refill 64 frames: 1.07 s at 60 frames a second, with 0.59 s to
 * spare, and never in time below 38 frames a second (measured at a forced 30: 2,183 stale
 * blocks in 47 s of Story mode's music in Chrome). The cursor then came round to a half
 * that still held the music of 3.3 s before, and played it again.
 *
 * So in real-time runs each of its sleeps ends when it would have had the one before ended
 * on time (`due`), not `ms` after the thread happened to get its turn: a sleep whose time has
 * already come does not wait, and the thread decodes the frames it is behind by in the turn
 * it has. It is never more than RAISED_BACKLOG behind by this count (a frame's worth: four
 * MP3 frames, at most a few ms of a turn), and a wait for anything else starts the count
 * again, so the wait between two refills is never made up for. */
#define RAISED_BACKLOG (1.0 / 60.0)
static unsigned long n_due_sleeps;

static int sleep_when_due(uint32_t ms)
{
    Thr *t = &thr[cur];
    if (cur == 0 || slice_mode != 1 || t->prio <= 0) return 0;
    const double now = clock_peek();
    double due = (t->due > 0 ? t->due : now) + ms / 1000.0;
    if (due < now - RAISED_BACKLOG) due = now - RAISED_BACKLOG;
    t->due = due;
    if (due <= now) { n_due_sleeps++; return 1; }
    t->state = T_SLEEP;
    t->wake = due;
    schedule();
    t->state = T_READY;
    return 1;
}

void thr_sleep(uint32_t ms)
{
    if (ms && cur != 0 && cur == hurried) {
        thr_slice_check();
        return;
    }
    if (ms && sleep_in_slice(ms)) return;
    if (n_thr > 1 && ms && joined_by_main() && join_sleeps < JOIN_SLEEPS) {
        join_sleeps++;
        thr_yield(); /* any other thread that is ready */
        return;
    }
    if (ms && sleep_when_due(ms)) return;
    thr_pause(ms);
}

/* IDirectDraw::WaitForVerticalBlank. On the real-time clock: block until the next 1/60 s
 * boundary of the guest clock, as on a 60 Hz display, while other threads run. The game
 * measures the refresh rate at start-up with two of these and a QueryPerformanceCounter
 * after each (0x40d4f0, twice per start-up, never per frame). The readings were microseconds
 * apart and are now a wait apart: 60 Hz natively, 46-78 Hz in a browser (its timers wake a
 * few ms late); the game only prints it ("Monitor Frequency"). On the virtual clock this
 * still returns at once, so unattended runs keep their timeline. */
void thr_wait_vblank(void)
{
    clock_init();
    if (clock_virtual) return;
    double t = (floor(clock_peek() * 60.0) + 1.0) / 60.0;
    if (n_thr == 1) {
        while (clock_peek() < t) clock_wait_until(t); /* a browser timer takes whole ms and may fire early */
        return;
    }
    Thr *th = &thr[cur];
    th->state = T_SLEEP;
    th->wake = t;
    schedule(); /* returns once the clock has reached the wake-up time */
    th->state = T_READY;
}

uint32_t thr_wait_objects(int n, const uint32_t *h, int all, uint32_t timeout_ms, ThrWaitTest test)
{
    if (n < 1 || n > 64) return 0xFFFFFFFFu;
    Thr *t = &thr[cur];
    t->wn = n;
    t->wall = all;
    t->wtest = test;
    memcpy(t->wh, h, sizeof(uint32_t) * (size_t)n);
    t->wake = timeout_ms == 0xFFFFFFFFu ? -1 : clock_peek() + timeout_ms / 1000.0;
    t->state = T_WAITN;
    t->due = 0; /* sleep_when_due: the sleeps after this wait count from their own start */
    snd_advance();
    if (!runnable(cur, clock_peek())) { /* not satisfied at once: let the others run */
        if (timeout_ms == 0) {
            t->wait_result = 0x102;
        } else {
            schedule();
        }
    }
    t->state = T_READY;
    return (uint32_t)t->wait_result;
}

void thr_set_priority(int target, int prio)
{
    if (target >= 0 && target < n_thr) thr[target].prio = prio;
    hle_log("  thread %d priority %d\n", target, prio);
}

uint32_t thr_wait(int target, uint32_t timeout_ms)
{
    if (target <= 0 || target >= n_thr) return 0xFFFFFFFFu;
    if (thr[target].state == T_DONE || thr[target].state == T_FREE) return 0;
    if (timeout_ms == 0) return 0x102;
    Thr *t = &thr[cur];
    if (cur == 0) join_sleeps = 0;
    /* A thread whose remaining work nobody needs once it is joined (hle_fast.c: the music
     * stream in the middle of a refill, when the game stops the music) ends here instead:
     * it is parked in a Sleep or at the end of a time slice, between two MP3 frames, and is
     * simply never resumed. Its slot, stacks and guest stack are reused as after any exit. */
    if (cur == 0 && slice_mode > 0 && timeout_ms == 0xFFFFFFFFu &&
        (thr[target].state == T_SLEEP || thr[target].state == T_READY) &&
        hle_fast_abandon(thr[target].entry, thr[target].param)) {
        thr[target].exit_code = 0x63;
        thr[target].state = T_DONE;
        if (hurried == target) hurried = 0;
        n_abandoned++;
        hle_log("thread %d abandoned in its sleep: the main thread waits for it to end\n", target);
        return 0;
    }
    t->state = T_WAIT;
    t->due = 0;
    t->wait_thr = target;
    t->wake = timeout_ms == 0xFFFFFFFFu ? -1 : clock_peek() + timeout_ms / 1000.0;
    schedule();
    t->state = T_READY;
    return (uint32_t)t->wait_result;
}

/* for the watchdog and the end-of-run report: what each fiber is doing */
void thr_dump_states(FILE *f)
{
    static const char *st[] = { "free", "ready", "sleeping", "waiting", "finished", "waiting for objects" };
    double now = clock_peek();
    for (int i = 0; i < n_thr; i++) {
        const CPU *c = i == cur ? &cpu : &thr[i].cpu;
        fprintf(f, "    fiber %d%s: %s, last guest function %08x, esp %08x", i, i == cur ? " (running)" : "", st[thr[i].state],
                c->cur_fn, c->r[R_ESP]);
        if (thr[i].state == T_SLEEP || ((thr[i].state == T_WAIT || thr[i].state == T_WAITN) && thr[i].wake >= 0))
            fprintf(f, ", wakes in %.3f s", thr[i].wake - now);
        if (thr[i].state == T_WAIT) fprintf(f, ", waiting for fiber %d", thr[i].wait_thr);
        if (thr[i].state == T_WAITN) {
            fprintf(f, ", waiting for %s of", thr[i].wall ? "all" : "any");
            for (int k = 0; k < thr[i].wn; k++) fprintf(f, " %08x", thr[i].wh[k]);
        }
        /* return addresses on the guest stack, to place the wait */
        fprintf(f, "\n      stack:");
        for (int k = 0, n = 0; k < 64 && n < 8; k++) {
            uint32_t v = rd32(c->r[R_ESP] + 4u * (uint32_t)k);
            if (v >= 0x401000u && v < 0x473000u) { fprintf(f, " %08x", v); n++; }
        }
        fprintf(f, "\n");
    }
}

uint32_t thr_gen(int target) { return target > 0 && target < n_thr ? thr[target].gen : 0; }

int thr_done(int target) { return target > 0 && target < n_thr && thr[target].state == T_DONE; }
uint32_t thr_exit_code(int target) { return thr[target].exit_code; }

void thr_report(FILE *f)
{
    if (n_thr == 1) return;
    thr_dump_states(f);
    fprintf(f, "  guest threads: %d created, %lu switches", n_thr - 1, n_switches);
    if (slice_mode > 0) fprintf(f, ", %lu at the end of a time slice (%s)", n_preempt, slice_mode == 1 ? "by time" : "by calls");
    if (n_abandoned) fprintf(f, ", %lu joined threads ended in their sleep", n_abandoned);
    if (n_slice_sleeps) fprintf(f, ", %lu sleeps taken out of a slice", n_slice_sleeps);
    if (n_slice_long) fprintf(f, " (%lu longer ones that fitted waited)", n_slice_long);
    if (n_due_sleeps) fprintf(f, ", %lu sleeps of a raised thread already due", n_due_sleeps);
    fprintf(f, "\n");
    if (gaps_on) fprintf(f, "    longest stretch of a background thread between system calls: %.1f ms (in %08x)\n", gap_max * 1e3, gap_fn);
    static const char *st[] = { "free", "ready", "sleeping", "waiting", "finished", "waiting for objects" };
    for (int i = 1; i < n_thr; i++)
        fprintf(f, "    thread %d entry %08x: %s, ran %lu times\n", i, thr[i].entry, st[thr[i].state], thr[i].switches_in);
}
