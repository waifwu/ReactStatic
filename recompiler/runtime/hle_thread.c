/* Guest threads as cooperative fibers (BROWSER_PORT_PLAN.md §2.5, §4.4).
 *
 * Every guest call is a host C call, so each guest thread needs its own host stack
 * as well as its own guest stack, CPU state (registers, x87), TEB (fs:[0] SEH chain)
 * and last-error value. Exactly one fiber runs at a time; switches happen only at
 * Sleep, WaitForSingleObject/WaitForMultipleObjects, ExitThread, thread exit and the
 * frame limiter, so execution is deterministic for a given sequence of wake-ups.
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
#include "hle_thread.h"
#include "host.h"
#include "layout.h"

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

enum { T_FREE, T_READY, T_SLEEP, T_WAIT, T_DONE };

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
} Thr;

static Thr thr[MAX_THREADS] = { [0] = { .state = T_READY } }; /* fiber 0 is the main thread */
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
        /* Browsers coarsen performance.now() (5 us to 1 ms steps), and the game divides by
         * clock differences: its refresh-rate measurement at start-up (two
         * WaitForVerticalBlank + QueryPerformanceCounter pairs, 0x40d4f0) got the same time
         * twice and died in a divide error. So no two queries return the same time: each is
         * at least 100 ns (one QueryPerformanceCounter tick) after the previous one, which
         * is also about what a query costs, so a polling loop still tracks real time. */
        static double last;
        if (t < last + 1e-7) t = last + 1e-7;
        last = t;
#endif
        return t;
    }
    vclock += 1e-6;
    return vclock;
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
    vframe += 1.0 / 60.0;
    if (vclock < vframe) vclock = vframe;
    else vframe = vclock; /* the frame took longer than 1/60 s of guest time (sleeps): restart from here */
}

static void clock_wait_until(double t)
{
    if (clock_virtual) {
        if (vclock < t) vclock = t;
    } else {
        host_sleep(t - clock_peek());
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
    default: return 0;
    }
}

/* Run something else if possible; returns once the current thread may continue. */
static void schedule_ex(int final)
{
    for (;;) {
        double now = clock_peek();
        for (int k = 1; k <= n_thr; k++) {
            int i = (cur + k) % n_thr;
            if (runnable(i, now)) {
                switch_to(i, final);
                return;
            }
        }
        double next = -1;
        for (int i = 0; i < n_thr; i++)
            if ((thr[i].state == T_SLEEP || thr[i].state == T_WAIT) && thr[i].wake >= 0 && (next < 0 || thr[i].wake < next))
                next = thr[i].wake;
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
    double now = clock_peek();
    for (int k = 1; k < n_thr; k++) {
        int i = (cur + k) % n_thr;
        if (runnable(i, now)) {
            switch_to(i, 0);
            return;
        }
    }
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

void thr_sleep(uint32_t ms)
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

uint32_t thr_wait(int target, uint32_t timeout_ms)
{
    if (target <= 0 || target >= n_thr) return 0xFFFFFFFFu;
    if (thr[target].state == T_DONE || thr[target].state == T_FREE) return 0;
    if (timeout_ms == 0) return 0x102;
    Thr *t = &thr[cur];
    t->state = T_WAIT;
    t->wait_thr = target;
    t->wake = timeout_ms == 0xFFFFFFFFu ? -1 : clock_peek() + timeout_ms / 1000.0;
    schedule();
    t->state = T_READY;
    return (uint32_t)t->wait_result;
}

/* for the watchdog and the end-of-run report: what each fiber is doing */
void thr_dump_states(FILE *f)
{
    static const char *st[] = { "free", "ready", "sleeping", "waiting", "finished" };
    double now = clock_peek();
    for (int i = 0; i < n_thr; i++) {
        const CPU *c = i == cur ? &cpu : &thr[i].cpu;
        fprintf(f, "    fiber %d%s: %s, last guest function %08x, esp %08x", i, i == cur ? " (running)" : "", st[thr[i].state],
                c->cur_fn, c->r[R_ESP]);
        if (thr[i].state == T_SLEEP || (thr[i].state == T_WAIT && thr[i].wake >= 0))
            fprintf(f, ", wakes in %.3f s", thr[i].wake - now);
        if (thr[i].state == T_WAIT) fprintf(f, ", waiting for fiber %d", thr[i].wait_thr);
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
    fprintf(f, "  guest threads: %d created, %lu switches\n", n_thr - 1, n_switches);
    static const char *st[] = { "free", "ready", "sleeping", "waiting", "finished" };
    for (int i = 1; i < n_thr; i++)
        fprintf(f, "    thread %d entry %08x: %s, ran %lu times\n", i, thr[i].entry, st[thr[i].state], thr[i].switches_in);
}
