/* Guest threads as cooperative fibers (BROWSER_PORT_PLAN.md §2.5, §4.4).
 *
 * Every guest call is a host C call, so each guest thread needs its own host stack
 * as well as its own guest stack, CPU state (registers, x87), TEB (fs:[0] SEH chain)
 * and last-error value. Exactly one fiber runs at a time; switches happen only at
 * Sleep, WaitForSingleObject/WaitForMultipleObjects, ExitThread, thread exit and the
 * frame limiter, so execution is deterministic for a given sequence of wake-ups.
 *
 * Native build: ucontext (makecontext/swapcontext). The Emscripten build will use
 * emscripten_fiber_t behind the same three calls (fiber_init/fiber_switch/start). */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "hle.h"
#include "hle_thread.h"
#include "host.h"
#include "layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>

#define MAX_THREADS 16
#define HOST_STACK (8u << 20)          /* generated code nests deeply; 8 MB, committed lazily by the OS */
#define THREAD_EXIT_MAGIC 0x003FFFD0u  /* return address of a thread entry (never executed) */

enum { T_FREE, T_READY, T_SLEEP, T_WAIT, T_DONE };

typedef struct Thr {
    int state;
    CPU cpu;
    uint32_t last_error;
    ucontext_t uc;
    void *host_stack;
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
    if (!clock_virtual) return host_now() - rclock0;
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

static void switch_to(int n)
{
    if (n == cur) return;
    Thr *a = &thr[cur], *b = &thr[n];
    a->cpu = cpu;
    a->last_error = g_last_error;
    cur = n;
    cpu = b->cpu;
    g_last_error = b->last_error;
    b->switches_in++;
    n_switches++;
    if (swapcontext(&a->uc, &b->uc) != 0) {
        perror("swapcontext");
        exit(1);
    }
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
static void schedule(void)
{
    for (;;) {
        double now = clock_peek();
        for (int k = 1; k <= n_thr; k++) {
            int i = (cur + k) % n_thr;
            if (runnable(i, now)) {
                switch_to(i);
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

void thr_yield(void)
{
    if (n_thr == 1) return;
    double now = clock_peek();
    for (int k = 1; k < n_thr; k++) {
        int i = (cur + k) % n_thr;
        if (runnable(i, now)) {
            switch_to(i);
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
    void *old_host = t->host_stack;
    uint32_t old_gen = t->gen;
    memset(t, 0, sizeof *t);
    t->host_stack = old_host;
    t->gen = old_gen + 1;
    if (!t->host_stack) {
        t->host_stack = mmap(NULL, HOST_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (t->host_stack == MAP_FAILED) hle_stop("cannot map a host stack for a guest thread");
    }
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
    if (getcontext(&t->uc) != 0) hle_stop("getcontext failed");
    t->uc.uc_stack.ss_sp = t->host_stack;
    t->uc.uc_stack.ss_size = HOST_STACK;
    t->uc.uc_link = NULL;
    makecontext(&t->uc, trampoline, 0);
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
    schedule(); /* never comes back: nothing switches to a finished thread */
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
