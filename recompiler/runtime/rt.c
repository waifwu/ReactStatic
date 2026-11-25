/* Runtime core: guest memory, image loading, dispatch, traps, x87 helpers, main(). */
#define _DARWIN_C_SOURCE
#include "rt.h"
#include "hle.h"
#include "layout.h"
#include "png.h"
#include "hle_thread.h"

#include <errno.h>
#include <fenv.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

CPU cpu;
#if !defined(RT_GUEST_IDENTITY)
uint8_t *g_mem;
#endif

/* ------------------------------------------------------------------ memory */
#if defined(__EMSCRIPTEN__)
/* wasm: the guest space is linear memory [0, GUEST_TOP) itself. The link places
 * Emscripten's static data, C stack and malloc heap above GUEST_TOP (-sGLOBAL_BASE), and
 * linear memory starts zeroed, so there is nothing to map: only check that the link did
 * what the layout needs, because a host object below GUEST_TOP would be overwritten by
 * the guest without any fault. */
#include <emscripten/heap.h>
#include <emscripten/stack.h>
extern char __global_base, __data_end, __heap_base;

void guest_commit(uint32_t lo, uint32_t hi) { (void)lo; (void)hi; }

static void mem_init(void)
{
    uintptr_t gb = (uintptr_t)&__global_base, st_lo = emscripten_stack_get_end(), st_hi = emscripten_stack_get_base();
    uintptr_t hb = (uintptr_t)&__heap_base, size = emscripten_get_heap_size();
    static int probe_static;
    int probe_stack;
    void *probe_heap = malloc(16);
    if (gb < GUEST_TOP || st_lo < GUEST_TOP || hb < GUEST_TOP || (uintptr_t)&probe_static < GUEST_TOP ||
        (uintptr_t)&probe_stack < GUEST_TOP || (uintptr_t)probe_heap < GUEST_TOP || size <= GUEST_TOP) {
        fprintf(stderr, "wasm memory layout: global base %08lx, stack %08lx-%08lx, heap base %08lx, memory %08lx:\n"
                "host data must lie above the guest space (GUEST_TOP %08x); link with -sGLOBAL_BASE\n",
                (unsigned long)gb, (unsigned long)st_lo, (unsigned long)st_hi, (unsigned long)hb, (unsigned long)size,
                GUEST_TOP);
        exit(1);
    }
    free(probe_heap);
    fprintf(stderr, "wasm memory: guest 0-%08x, host data %08lx-%08lx, stack %08lx-%08lx, heap from %08lx, size %lu MB\n",
            GUEST_TOP, (unsigned long)gb, (unsigned long)(uintptr_t)&__data_end, (unsigned long)st_lo,
            (unsigned long)st_hi, (unsigned long)hb, (unsigned long)(size >> 20));
    memset(GPTR(HLE_THUNK_BASE), 0xCC, HLE_THUNK_HI - HLE_THUNK_BASE);
}

static void protect_text(uint32_t lo, uint32_t hi) { (void)lo; (void)hi; }
#else
/* Host pages are 16 KB on Apple silicon: widen to whole host pages. */
static void commit(uint32_t lo, uint32_t hi, int prot)
{
    uint64_t pg = (uint64_t)getpagesize();
    uint64_t l = lo & ~(pg - 1), h = ((uint64_t)hi + pg - 1) & ~(pg - 1);
    if (mprotect(g_mem + l, (size_t)(h - l), prot) != 0) {
        fprintf(stderr, "mprotect %08x-%08x failed: %s\n", lo, hi, strerror(errno));
        exit(1);
    }
}

void guest_commit(uint32_t lo, uint32_t hi) { commit(lo, hi, PROT_READ | PROT_WRITE); }

static void mem_init(void)
{
    void *p = mmap(NULL, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) {
        perror("mmap 4 GB guest reservation");
        exit(1);
    }
    g_mem = p;
    commit(GUEST_STACK_LO, GUEST_STACK_HI, PROT_READ | PROT_WRITE);
    commit(TEB_ADDR, PEB_ADDR + 0x1000, PROT_READ | PROT_WRITE);
    commit(HLE_DATA_LO, HLE_THUNK_HI, PROT_READ | PROT_WRITE);
    memset(g_mem + HLE_THUNK_BASE, 0xCC, HLE_THUNK_HI - HLE_THUNK_BASE);
    commit(IMAGE_LO, IMAGE_HI, PROT_READ | PROT_WRITE);
    commit(GUEST_HEAP_LO, GUEST_HEAP_HI, PROT_READ | PROT_WRITE);
}

/* .text is never written by the game (no VirtualProtect import); make writes fault.
 * Only host pages wholly inside .text, so the IAT page in .rdata stays writable. */
static void protect_text(uint32_t lo, uint32_t hi)
{
    uint32_t pg = (uint32_t)getpagesize();
    uint32_t l = (lo + pg - 1) & ~(pg - 1), h = hi & ~(pg - 1);
    if (h > l && mprotect(g_mem + l, h - l, PROT_READ) != 0) perror("mprotect .text");
}
#endif

void guest_memmove(uint32_t dst, uint32_t src, uint32_t n) { memmove(GPTR(dst), GPTR(src), n); }
void guest_memset(uint32_t dst, uint32_t v, uint32_t n) { memset(GPTR(dst), (int)(v & 0xFF), n); }

/* ------------------------------------------------------------------ SHA-256 */
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_hex(const uint8_t *data, size_t len, char out[65])
{
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t total = ((len + 9 + 63) / 64) * 64;
    for (size_t off = 0; off < total; off += 64) {
        uint8_t blk[64];
        for (int i = 0; i < 64; i++) {
            size_t p = off + i;
            uint8_t b = 0;
            if (p < len) b = data[p];
            else if (p == len) b = 0x80;
            else if (p >= total - 8) b = (uint8_t)(((uint64_t)len * 8) >> (8 * (total - 1 - p)));
            blk[i] = b;
        }
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)blk[4 * i] << 24 | blk[4 * i + 1] << 16 | blk[4 * i + 2] << 8 | blk[4 * i + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
            uint32_t t2 = (ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    for (int i = 0; i < 8; i++) sprintf(out + 8 * i, "%08x", h[i]);
}

/* ------------------------------------------------------------------ PE image */
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void load_image(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s: %s\n(set MBR_EXE or MBR_GAME_DIR)\n", path, strerror(errno));
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { perror("read exe"); exit(1); }
    fclose(f);
    char hex[65];
    sha256_hex(buf, (size_t)n, hex);
    if (strcmp(hex, g_gen_exe_sha256) != 0) {
        fprintf(stderr, "exe SHA-256 %s does not match the generated code (%s)\n", hex, g_gen_exe_sha256);
        exit(1);
    }
    uint32_t pe = le32(buf + 0x3C);
    uint16_t nsec = le16(buf + pe + 6), optsz = le16(buf + pe + 20);
    uint32_t opt = pe + 24;
    uint32_t base = le32(buf + opt + 28), size = le32(buf + opt + 56), hdrs = le32(buf + opt + 60);
    if (base != IMAGE_LO || base + size != IMAGE_HI) {
        fprintf(stderr, "unexpected image range %08x+%08x\n", base, size);
        exit(1);
    }
    memcpy(GPTR(base), buf, hdrs);
    uint32_t text_lo = 0, text_hi = 0;
    for (int i = 0; i < nsec; i++) {
        const uint8_t *s = buf + opt + optsz + 40 * i;
        uint32_t vsize = le32(s + 8), va = le32(s + 12), rsize = le32(s + 16), roff = le32(s + 20), ch = le32(s + 36);
        uint32_t cnt = rsize < vsize || vsize == 0 ? rsize : vsize;
        memcpy(GPTR(base + va), buf + roff, cnt);
        if (ch & 0x20000000) { text_lo = base + va; text_hi = base + va + vsize; }
    }
    free(buf);
    if (text_lo) protect_text(text_lo, text_hi);
}

/* ------------------------------------------------------------------ dispatch */
/* Every call_indirect / jump_indirect looks its target up here (vtables, function pointers):
 * a direct-mapped cache of the targets seen so far in front of the binary search. Only found
 * targets are cached, so an unknown target still traps exactly as before. */
#define FIND_CACHE_SLOTS 4096
static struct { uint32_t addr; const GuestFunc *f; } find_cache[FIND_CACHE_SLOTS];

static const GuestFunc *find_func(uint32_t a)
{
    uint32_t h = (a * 2654435761u) >> 20; /* 12 bits */
    if (find_cache[h].f && find_cache[h].addr == a) return find_cache[h].f;
    size_t lo = 0, hi = g_guest_func_count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_guest_funcs[mid].addr < a) lo = mid + 1;
        else hi = mid;
    }
    if (lo < g_guest_func_count && g_guest_funcs[lo].addr == a) {
        find_cache[h].addr = a;
        find_cache[h].f = &g_guest_funcs[lo];
        return &g_guest_funcs[lo];
    }
    return NULL;
}

static unsigned long n_traps;

static void unknown_target(uint32_t t, uint32_t site, const char *kind)
{
    n_traps++;
    hle_log("TRAP unknown %s target %08x from %08x (in function %08x)\n", kind, t, site, cpu.cur_fn);
    if (!getenv("MBR_TRAP_CONTINUE")) hle_stop("unknown indirect target");
    /* continue: behave as if the target returned 0 immediately */
    cpu.r[R_EAX] = 0;
    cpu.ret_addr = rd32(cpu.r[R_ESP]);
    cpu.r[R_ESP] += 4;
}

void call_indirect(uint32_t t, uint32_t site)
{
    if (t >= HLE_THUNK_BASE && t < HLE_THUNK_HI) {
        hle_call_thunk(t);
        return;
    }
    const GuestFunc *f = find_func(t);
    if (RT_LIKELY(f != NULL)) {
        f->fn();
        return;
    }
    unknown_target(t, site, "call");
}

void jump_indirect(uint32_t t, uint32_t site)
{
    if (t >= HLE_THUNK_BASE && t < HLE_THUNK_HI) {
        hle_call_thunk(t);
        return;
    }
    const GuestFunc *f = find_func(t);
    if (f) {
        f->fn();
        return;
    }
    unknown_target(t, site, "jump");
}

/* ------------------------------------------------------------------ traps */
#if defined(RT_TRACE) || defined(RT_COVERAGE)
static uint32_t trace_ring[64];
static unsigned trace_pos;
static uint8_t entered[(IMAGE_HI - IMAGE_LO) / 8];
static unsigned n_entered;
void rt_trace_fn(uint32_t a)
{
    trace_ring[trace_pos++ & 63] = a;
    uint32_t i = a - IMAGE_LO;
    if (!(entered[i >> 3] & (1u << (i & 7)))) { entered[i >> 3] |= (uint8_t)(1u << (i & 7)); n_entered++; }
}
unsigned rt_functions_entered(void) { return n_entered; }
#else
unsigned rt_functions_entered(void) { return 0; }
#endif

static void dump_trace(void)
{
#if defined(RT_TRACE) || defined(RT_COVERAGE)
    fprintf(stderr, "last guest functions entered (oldest first):");
    for (unsigned i = 0; i < 64; i++) {
        uint32_t a = trace_ring[(trace_pos + i) & 63];
        if (a) fprintf(stderr, " %06x", a);
    }
    fprintf(stderr, "\n");
#endif
    fprintf(stderr, "regs: eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n",
            cpu.r[0], cpu.r[1], cpu.r[2], cpu.r[3], cpu.r[4], cpu.r[5], cpu.r[6], cpu.r[7]);
}

void ret_mismatch(uint32_t expected, uint32_t site)
{
    hle_log("TRAP return mismatch after call at %08x: expected return to %08x, callee returned to %08x (last function %08x)\n",
            site, expected, cpu.ret_addr, cpu.cur_fn);
    dump_trace();
    hle_stop("return address mismatch");
}

void unimplemented(uint32_t site, const char *what)
{
    hle_log("TRAP unimplemented instruction at %08x: %s\n", site, what);
    dump_trace();
    hle_stop("unimplemented instruction");
}

void fell_off(uint32_t a)
{
    hle_log("TRAP control reached %08x, which was not decoded as part of this function (%08x)\n", a, cpu.cur_fn);
    dump_trace();
    hle_stop("fell off decoded code");
}

void trap_int(uint32_t site, int n)
{
    hle_log("TRAP interrupt %d at %08x\n", n, site);
    dump_trace();
    hle_stop("interrupt");
}

void divide_error(uint32_t site)
{
    hle_log("TRAP divide error at %08x\n", site);
    dump_trace();
    hle_stop("divide error");
}

void noreturn_returned(uint32_t site)
{
    hle_log("TRAP call at %08x to a no-return function returned\n", site);
    dump_trace();
    hle_stop("no-return function returned");
}

#if !defined(__EMSCRIPTEN__)
static void on_fault(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    uintptr_t fa = (uintptr_t)si->si_addr;
    if (fa >= (uintptr_t)g_mem && fa < (uintptr_t)g_mem + (1ull << 32))
        fprintf(stderr, "\nFAULT (signal %d): guest address %08x, in guest function %08x\n", sig,
                (uint32_t)(fa - (uintptr_t)g_mem), cpu.cur_fn);
    else
        fprintf(stderr, "\nFAULT (signal %d): host address %p, last guest function %08x\n", sig, si->si_addr, cpu.cur_fn);
    dump_trace();
    hle_flush_log();
    _exit(3);
}
#endif

/* ------------------------------------------------------------------ CPU misc */
void hle_cpuid(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    /* What the game reads (all CPUID uses are the information routines at 0x416e90-0x416f48;
     * none selects a code path):
     *  - leaf 0: vendor "GenuineIntel" (reference Debug.txt);
     *  - leaf 1: EAX family 6 model 12 stepping 0 (Debug.txt); EDX bit 4 (TSC) gates the
     *    clock measurement 0x4172f0 ("CPU Clock: 1.00x GHz" on the reference's system page);
     *  - leaf 0x80000000 / 0x80000001: when extended leaves exist (as on the Rosetta/Wine
     *    reference), 0x416f10 takes the feature list from 0x80000001.EDX. An x86-64 Intel
     *    CPU reports SYSCALL (11), NX (20) and LM (29) there; the game's name table
     *    (0x47af28) is off by one from bit 4 and has empty names for 20 and 29, so this
     *    prints exactly the reference's single line "Memory Type Range Registers". */
    uint32_t leaf = *a;
    if (leaf == 0) {
        *a = 1;
        *b = 0x756e6547; /* "Genu" */
        *d = 0x49656e69; /* "ineI" */
        *c = 0x6c65746e; /* "ntel" */
    } else if (leaf == 1) {
        *a = 0x000006C0;
        *b = 0;
        *c = 0;
        *d = (1u << 0) | (1u << 4); /* FPU, TSC */
    } else if (leaf == 0x80000000u) {
        *a = 0x80000001u;
        *b = *c = *d = 0;
    } else if (leaf == 0x80000001u) {
        *a = *b = *c = 0;
        *d = (1u << 11) | (1u << 20) | (1u << 29); /* SYSCALL, NX, LM */
    } else {
        *a = *b = *c = *d = 0;
    }
}

uint64_t hle_rdtsc(void)
{
    return (uint64_t)(hle_clock() * 1e9); /* 1 GHz on the guest clock (hle_thread.c) */
}

/* ------------------------------------------------------------------ x87 helpers */
void fldcw_set(uint16_t v)
{
    cpu.fcw = (uint16_t)(v | 0x0040u); /* reserved bit 6 reads back as 1 on x87 (the reference logs 027f) */
    cpu.fprec_single = ((v >> 8) & 3) == 0;
}

void fpu_init(void)
{
    fldcw_set(0x037F);
    cpu.fsw = 0;
    cpu.ftop = 0;
    memset(cpu.fpr, 0, sizeof cpu.fpr);
}

static double round_rc(double v, int rc)
{
    switch (rc) {
    case 0: return nearbyint(v); /* host default is round-to-nearest-even */
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}

float fround_f32(double v) { return (float)v; }
double fround_int(double v) { return round_rc(v, (cpu.fcw >> 10) & 3); }

uint32_t fist16(double v, int trunc_)
{
    double r = round_rc(v, trunc_ ? 3 : (cpu.fcw >> 10) & 3);
    if (!(r >= -32768.0 && r <= 32767.0)) { cpu.fsw |= 1; return 0x8000; }
    return (uint16_t)(int16_t)r;
}

uint32_t fist32(double v, int trunc_)
{
    double r = round_rc(v, trunc_ ? 3 : (cpu.fcw >> 10) & 3);
    if (!(r >= -2147483648.0 && r <= 2147483647.0)) { cpu.fsw |= 1; return 0x80000000u; }
    return (uint32_t)(int32_t)r;
}

uint64_t fist64(double v, int trunc_)
{
    double r = round_rc(v, trunc_ ? 3 : (cpu.fcw >> 10) & 3);
    if (!(r >= -9223372036854775808.0 && r < 9223372036854775808.0)) { cpu.fsw |= 1; return 0x8000000000000000ull; }
    return (uint64_t)(int64_t)r;
}

void fxam_set(void)
{
    double v = ST(0);
    uint16_t c;
    int sign = signbit(v) ? 0x0200 : 0;
    if (isnan(v)) c = 0x0100;
    else if (isinf(v)) c = 0x0500;
    else if (v == 0) c = 0x4000;
    else if (fpclassify(v) == FP_SUBNORMAL) c = 0x4400;
    else c = 0x0400;
    cpu.fsw = (uint16_t)((cpu.fsw & ~0x4700u) | c | sign);
}

/* 80-bit extended <-> double */
double rdf80(uint32_t a)
{
    uint64_t m = rd64(a);
    uint16_t se = rd16(a + 8);
    int sign = se >> 15, e = se & 0x7FFF;
    double v;
    if (e == 0 && m == 0) v = 0.0;
    else if (e == 0x7FFF) v = (m << 1) ? NAN : INFINITY;
    else v = ldexp((double)m, e - 16383 - 63);
    return sign ? -v : v;
}

void wrf80(uint32_t a, double v)
{
    uint64_t m = 0;
    uint16_t se = signbit(v) ? 0x8000 : 0;
    if (isnan(v)) { m = 0xC000000000000000ull; se |= 0x7FFF; }
    else if (isinf(v)) { m = 0x8000000000000000ull; se |= 0x7FFF; }
    else if (v != 0) {
        int e;
        double fr = frexp(fabs(v), &e); /* fabs(v) = fr * 2^e, fr in [0.5,1) */
        m = (uint64_t)ldexp(fr, 64);
        se |= (uint16_t)(e - 1 + 16383);
    }
    wr64(a, m);
    wr16(a + 8, se);
}

void fpu_save(uint32_t a)
{
    uint16_t tw = 0;
    for (int i = 0; i < 8; i++) tw |= (uint16_t)((cpu.fpr[i] == 0 ? 1 : 0) << (2 * i));
    wr32(a, cpu.fcw | 0xFFFF0000u);
    wr32(a + 4, fsw_get() | 0xFFFF0000u);
    wr32(a + 8, tw | 0xFFFF0000u);
    for (int i = 12; i < 28; i += 4) wr32(a + i, 0);
    for (int i = 0; i < 8; i++) wrf80(a + 28 + 10 * i, ST(i));
}

void fpu_restore(uint32_t a)
{
    fldcw_set((uint16_t)rd32(a));
    uint16_t sw = (uint16_t)rd32(a + 4);
    cpu.ftop = (sw >> 11) & 7;
    cpu.fsw = sw & ~0x3800u;
    for (int i = 0; i < 8; i++) ST(i) = rdf80(a + 28 + 10 * i);
}

/* ------------------------------------------------------------------ main */
int main(int argc, char **argv)
{
#if defined(__EMSCRIPTEN__)
    (void)argc; (void)argv; /* a stray guest access traps in the engine (out of bounds) or goes unnoticed */
#else
    if (argc > 1 && strcmp(argv[1], "--imgdiff") == 0) return imgdiff_main(argc, argv);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
#endif

    hle_config_init();
    mem_init();
    load_image(hle_config()->exe_path);
    hle_init();
    hle_frame_init();

    /* TEB/PEB: only the fields start-up code reads */
    wr32(TEB_ADDR + 0x00, 0xFFFFFFFFu);      /* SEH chain end */
    wr32(TEB_ADDR + 0x04, GUEST_STACK_HI);   /* stack base */
    wr32(TEB_ADDR + 0x08, GUEST_STACK_LO);   /* stack limit */
    wr32(TEB_ADDR + 0x18, TEB_ADDR);         /* self */
    wr32(TEB_ADDR + 0x20, 0x20);             /* process id */
    wr32(TEB_ADDR + 0x24, 0x24);             /* thread id (Wine's main thread was 0024) */
    wr32(TEB_ADDR + 0x30, PEB_ADDR);
    wr32(PEB_ADDR + 0x08, IMAGE_LO);         /* image base */
    cpu.fs_base = TEB_ADDR;

    fpu_init();
    fldcw_set(0x027F); /* initial control word of a Windows process (53-bit, round to nearest) */
    cpu.df = 0;
    cpu.eflags_hi = 0x200; /* IF */
    cpu.r[R_ESP] = hle_config()->initial_esp;
    cpu.r[R_ESP] -= 4;
    wr32(cpu.r[R_ESP], EXIT_RET_MAGIC);
    hle_log("start: entry %08x, esp %08x\n", g_gen_entry, cpu.r[R_ESP]);
    call_indirect(g_gen_entry, 0);
    hle_log("entry point returned (eax=%08x)\n", cpu.r[R_EAX]);
    hle_stop("entry point returned");
}

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
/* The page starts the game with this export (through WebAssembly.promising in the JSPI
 * build), not with Emscripten's callMain: main never returns, it ends in exit(). */
EMSCRIPTEN_KEEPALIVE void mbr_main(void) { main(0, NULL); }
#endif

unsigned long rt_trap_count(void) { return n_traps; }

#if defined(RT_WATCH)
void rt_watch_check(uint32_t a)
{
    static uint32_t last, prev_fn;
    static int init;
    static int ready; /* set by the first call after start-up */
    if (!ready) { ready = cpu.r[R_ESP] != 0; if (!ready) return; }
    uint32_t v = rd32(RT_WATCH);
    if (!init || v != last) {
        extern unsigned hle_frame_number(void);
        fprintf(stderr, "watch %08x: %08x -> %08x between entering %08x and entering %08x (frame %u, fs %08x)\n",
                (uint32_t)RT_WATCH, last, v, prev_fn, a, hle_frame_number(), cpu.fs_base);
        last = v;
        init = 1;
    }
    prev_fn = a;
}
#endif
