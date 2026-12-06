/* Three of the game's own routines, written again by hand (rt.h RT_IS_OVERRIDE).
 *
 * At the cut from the VS screen to the loading screen the main thread unpacks the loading
 * screen's pictures and starts the next music track in one frame. A profile of that frame
 * (MBR_PROFILE) found three quarters of it in two loops: the MP3 decoder's synthesis window
 * with its float-to-integer helper, and the archive's byte-pair unpacker. Compiling the lifted
 * C harder changes nothing (-O3 was tried): the time is in how the original code is shaped.
 * The window keeps its running sum on the x87 stack, which the lifted code holds in memory
 * behind a rotating index, and calls _ftol (two control-word loads around a store) for every
 * sample; the unpacker keeps its counters in stack slots it stores and reloads for every byte.
 *
 * The versions here compute the same values with the sums and counters in locals. "The same"
 * is meant bit for bit, for everything the lifted code leaves behind: results, registers, the
 * FPU, and the guest stack below the caller, dead values included, so a run with them cannot
 * be told from a run without them (frame dumps, memory hashes and sound captures stay equal).
 * One thing here is meant to be heard, and is the exception to that: the music's frames that
 * decode to nothing ("frames the decoder leaves out" below).
 *
 * The unpacker also remembers what it unpacked ("unpacked entries, remembered" below).
 *
 *   MBR_HLE_FAST=0   run the lifted code instead
 *   MBR_HLE_CHECK=1  run both on every call and compare what they leave behind: the registers
 *                    and FPU state, the routine's stack frame, and what it wrote (the 32
 *                    samples; the unpacked bytes). The lifted result is the one kept, and the
 *                    stop summary counts the calls and the differences. The unpacker is
 *                    compared only where it does not sleep (the main thread's calls);
 *                    MBR_HLE_CHECK=2 takes the sleeps out so that every call is compared.
 */
#include "hle.h"
#include "layout.h"
#include "hle_gfx.h"
#include "hle_sound.h"
#include "hle_thread.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void f_468810(void); /* _ftol */
void f_467540(void); /* synthesis window: 32 samples, 16-bit, every other slot (stereo) */
void f_42d5f0(void); /* byte-pair unpacker */
/* 0x41ada0, the music stream's refill, is not rewritten: two of its calls are put off, and the
 * buffer it decodes into is cleared first (below) */

static int fast_on = -1, check_on, in_lifted;
static size_t memo_cap = (size_t)64 << 20; /* MBR_UNPACK_CACHE_MB */
static unsigned long n_checked[3], n_wrong[3];

static void fast_init(void)
{
    const char *f = getenv("MBR_HLE_FAST"), *c = getenv("MBR_HLE_CHECK");
    const char *m = getenv("MBR_UNPACK_CACHE_MB");
    if (m) memo_cap = (size_t)strtoul(m, NULL, 10) << 20;
    fast_on = !(f && !atoi(f));
    check_on = c ? atoi(c) : 0;
}

/* ------------------------------------------------------------------ _ftol (0x468810)
 * push ebp; fnstcw; fldcw with rounding = chop; fistp qword; fldcw back; result in edx:eax. */
static inline uint64_t chop64(double v)
{
    double r = trunc(v);
    if (!(r >= -9223372036854775808.0 && r < 9223372036854775808.0)) { cpu.fsw |= 1; return 0x8000000000000000ull; }
    return (uint64_t)(int64_t)r;
}

/* what one call of _ftol leaves in memory below `esp` (the stack pointer at its entry) */
static inline void ftol_frame(uint32_t esp, uint32_t ebp, uint16_t cw, uint64_t q)
{
    wr32(esp - 4, ebp);
    wr16(esp - 6, cw);
    wr16(esp - 8, (uint16_t)(cw | 0x0C00u));
    wr64(esp - 16, q);
}

static void fast_ftol(void)
{
    uint32_t esp = cpu.r[R_ESP];
    uint16_t cw = cpu.fcw;
    uint64_t q = chop64(ST(0));
    ftol_frame(esp, cpu.r[R_EBP], cw, q);
    fldcw_set(cw);
    fpop();
    cpu.r[R_EAX] = (uint32_t)q;
    cpu.r[R_EDX] = (uint32_t)(q >> 32);
    cpu.ret_addr = rd32(esp);
    cpu.r[R_ESP] = esp + 4;
}

/* ------------------------------------------------------------------ synthesis window (0x467540)
 * void window(float *v, int offset, short *out): 16 samples of 8 tap pairs (add, subtract),
 * one of 8 taps, 15 of 8 tap pairs (add, add) with the coefficients read backwards; v is a
 * ring of 512 floats. Each sample starts from the constant at 0x4732c8, is truncated by _ftol
 * and clamped to 16 bits, and goes to every second 16-bit slot. The two argument slots serve
 * as the loop counter and the output pointer, and are left that way.
 *
 * Arithmetic as the lifted code does it (rt.h FPREC): products and sums in double, each
 * rounded to float first when the x87 precision control is 24 bits. */
#define WIN_C 0x4732c8u
#define WIN_COEF 0x4872e0u
#define WIN_COEF_BACK 0x4876dcu

static inline uint32_t clamp16(uint64_t q)
{
    int32_t e = (int32_t)(uint32_t)q;
    return e > 0x7fff ? 0x7fffu : e < -0x8000 ? 0xffff8000u : (uint32_t)e;
}

static inline __attribute__((always_inline)) void window_body(const int single)
{
#define P(x) (single ? (double)(float)(x) : (x))
#define F(a) ((double)rdf32(a))
    const uint32_t esp0 = cpu.r[R_ESP];
    const uint32_t v = rd32(esp0 + 4);
    uint32_t out = rd32(esp0 + 12);
    const uint16_t cw = cpu.fcw;
    const double c = F(WIN_C);
    uint32_t edi = rd32(esp0 + 8) + 0x10u, esi = (edi + 0x20u) & 0x1ffu, ebx = WIN_COEF;
    double acc = 0, t = 0;
    uint64_t q = 0;
    for (int n = 16; n; n--) {
        acc = c;
        for (int k = 8; k; k--) {
            t = P(F(v + edi * 4) * F(ebx));
            ebx += 4; edi += 0x40; esi += 0x40; edi &= 0x1ff;
            acc = P(acc + t);
            t = P(F(v + esi * 4 - 0x100u) * F(ebx));
            ebx += 4; esi &= 0x1ff;
            acc = P(acc - t);
        }
        edi++; esi--;
        q = chop64(acc);
        wr16(out, clamp16(q));
        out += 4;
    }
    acc = c;
    for (int k = 8; k; k--) {
        t = P(F(v + esi * 4) * F(ebx));
        esi += 0x40; ebx += 4; esi &= 0x1ff;
        acc = P(acc + t);
    }
    q = chop64(acc);
    wr16(out, clamp16(q));
    out += 4;
    ebx = WIN_COEF_BACK;
    for (int n = 15; n; n--) {
        acc = c;
        edi--; esi++;
        for (int k = 8; k; k--) {
            t = P(F(v + edi * 4) * F(ebx));
            ebx -= 4; edi += 0x40; esi += 0x40; edi &= 0x1ff;
            acc = P(acc + t);
            t = P(F(v + esi * 4 - 0x100u) * F(ebx));
            ebx -= 4; esi &= 0x1ff;
            acc = P(acc + t);
        }
        q = chop64(acc);
        wr16(out, clamp16(q));
        out += 4;
    }
    /* what is left behind: the saved registers, the two argument slots, the frame of the last
     * _ftol call, the two x87 registers the sums went through, and the scratch registers */
    wr32(esp0 - 4, cpu.r[R_EBX]);
    wr32(esp0 - 8, cpu.r[R_EBP]);
    wr32(esp0 - 12, cpu.r[R_ESI]);
    wr32(esp0 - 16, cpu.r[R_EDI]);
    wr32(esp0 + 8, 0);
    wr32(esp0 + 12, out);
    wr32(esp0 - 20, 0x467674u);
    ftol_frame(esp0 - 20, v, cw, q);
    fldcw_set(cw);
    cpu.fpr[(cpu.ftop - 1) & 7u] = acc;
    cpu.fpr[(cpu.ftop - 2) & 7u] = t;
    cpu.r[R_EAX] = 0;
    cpu.r[R_ECX] = out;
    cpu.r[R_EDX] = (uint32_t)(q >> 32);
    cpu.cur_fn = 0x468810u;
    cpu.ret_addr = rd32(esp0);
    cpu.r[R_ESP] = esp0 + 4;
#undef P
#undef F
}

static void fast_window(void)
{
    if (cpu.fprec_single) window_body(1);
    else window_body(0);
}

/* ------------------------------------------------------------------ byte-pair unpacker (0x42d5f0)
 * void unpack(uint8_t *dst, const Entry *src, int size, int sleep_ms): Philip Gage's byte
 * pair expansion over blocks, each a pair table (run-length coded) and a 16-bit count of
 * coded bytes; the data starts 0x44 bytes into the entry, after its name. With sleep_ms the
 * routine sleeps before the first block and after every 80th (a loader thread being polite).
 *
 * A transcription of the lifted code, instruction for instruction, with the three counters
 * it keeps in its frame (blocks since the last sleep, coded bytes left, bytes written) in
 * locals; the pair tables and the expansion stack stay in the frame, at the same addresses,
 * so an overflowing stack runs into the tables exactly as it does in the original. */
#define SLEEP_SLOT 0x4730f4u

static void unpack_sleep(uint32_t *esp, uint32_t ms, uint32_t ret, uint32_t r[8])
{
    *esp -= 4; wr32(*esp, ms);
    *esp -= 4; wr32(*esp, ret);
    r[R_ESP] = *esp;
    memcpy(cpu.r, r, sizeof cpu.r);
    call_indirect(rd32(SLEEP_SLOT), ret - 6);
    memcpy(r, cpu.r, sizeof cpu.r);
    *esp = r[R_ESP];
}

/* what a run of the unpacker wrote in its frame, for the memory below (per call: the routine
 * sleeps, and another thread may unpack meanwhile) */
typedef struct {
    uint32_t blocks, depth, len, n14, n18, eax, ecx, edx;
    int n14_set;
    uint8_t right[32]; /* which entries of the second pair table were written, in any block */
} Unpacked;

static void fast_unpack(Unpacked *last)
{
    const uint32_t esp0 = cpu.r[R_ESP];
    memset(last, 0, sizeof *last);
    uint32_t esp = esp0 - 0x248u;
    uint32_t eax = cpu.r[R_EAX], ecx = cpu.r[R_ECX], edx = cpu.r[R_EDX], ebx = cpu.r[R_EBX];
    uint32_t ebp = cpu.r[R_EBP], esi = cpu.r[R_ESI], edi = cpu.r[R_EDI];
    uint32_t r[8];
    esp -= 4; wr32(esp, ebx);
    esp -= 4; wr32(esp, ebp);
    const uint32_t src = rd32(esp + 0x258u);
    esp -= 4; wr32(esp, esi);
    esp -= 4; wr32(esp, edi);
    const uint32_t fr = esp; /* the frame: fr + 0x1c stack, + 0x58 and + 0x158 the pair tables */
    const uint32_t dst = rd32(fr + 0x25cu), size = rd32(fr + 0x264u), sleep_ms = rd32(fr + 0x268u);
    uint32_t n10 = 0, n14 = 0, n18 = 0; /* the slots at fr + 0x10, + 0x14, + 0x18 */
    int n14_set = 0;
    ebp = src;
    /* the entry's name, copied into the frame (repne scasb, rep movsd, rep movsb) */
    const uint32_t len = (uint32_t)strlen((const char *)G2H(src + 4)) + 1u;
    guest_memmove(fr + 0x1cu, src + 4, len);
    last->len = len;
    ecx = size;
    edi = size - 0x44u;
    eax = sleep_ms;
    edx = 0;
    ebx = fr + 0x1cu;
    if (sleep_ms) {
        r[R_EAX] = eax; r[R_ECX] = ecx; r[R_EDX] = edx; r[R_EBX] = ebx; r[R_EBP] = ebp; r[R_ESI] = src + 4 + len; r[R_EDI] = edi;
        wr32(fr + 0x10u, n10); wr32(fr + 0x18u, n18);
        unpack_sleep(&esp, sleep_ms, 0x42d64bu, r);
        eax = r[R_EAX]; ecx = r[R_ECX]; edx = r[R_EDX];
    }
    ebx = (ebx & 0xFFFF0000u) | rd8(src + 0x44u);
    esi = 1;
    if ((int32_t)edi <= 1) goto done;
block:
    last->blocks++;
    eax = sleep_ms;
    if (sleep_ms) {
        ecx = ++n10;
        if (n10 == 0x50u) {
            r[R_EAX] = eax; r[R_ECX] = ecx; r[R_EDX] = edx; r[R_EBX] = ebx; r[R_EBP] = ebp; r[R_ESI] = esi; r[R_EDI] = edi;
            wr32(fr + 0x10u, n10); wr32(fr + 0x18u, n18);
            if (n14_set) wr32(fr + 0x14u, n14);
            unpack_sleep(&esp, sleep_ms, 0x42d67du, r);
            eax = r[R_EAX]; ecx = r[R_ECX]; edx = r[R_EDX];
            n10 = 0;
        }
    }
    for (uint32_t i = 0; i < 0x100u; i++) wr8(fr + 0x58u + i, i);
    eax = 0x100u;
    ecx = 0;
table:
    if ((int16_t)(uint16_t)ebx > 0x7f) {
        ecx = ecx + ebx - 0x7fu;
        ebx = 0;
    }
    if ((uint16_t)ecx == 0x100u) goto count;
    if ((int16_t)(uint16_t)ebx < 0) goto next_run;
    edx = (uint32_t)(int32_t)(int16_t)(uint16_t)ebx + 1u;
    do {
        ebx = (ebx & 0xFFFFFF00u) | rd8(esi + src + 0x44u);
        esi++;
        eax = (uint32_t)(int32_t)(int16_t)(uint16_t)ecx;
        wr8(fr + eax + 0x58u, (uint8_t)ebx);
        if (!((int32_t)esi < (int32_t)edi)) esi = edi;
        ebx = (ebx & 0xFFFF0000u) | rd8(fr + eax + 0x58u);
        if ((uint16_t)ecx != (uint16_t)ebx) {
            ebx = (ebx & 0xFFFFFF00u) | rd8(esi + src + 0x44u);
            esi++;
            wr8(fr + eax + 0x158u, (uint8_t)ebx);
            last->right[(eax >> 3) & 31u] |= (uint8_t)(1u << (eax & 7u));
            if (eax > 0xffu) last->depth = 0xffffu; /* not a table index: do not remember this run */
            if (!((int32_t)esi < (int32_t)edi)) esi = edi;
        }
        ecx++;
        edx--;
    } while (edx != 0);
next_run:
    if ((uint16_t)ecx == 0x100u) goto count;
    ebx = (ebx & 0xFFFF0000u) | rd8(esi + src + 0x44u);
    esi++;
    if (!((int32_t)esi < (int32_t)edi)) esi = edi;
    goto table;
count:
    eax = (eax & 0xFFFF0000u) | rd8(esi + src + 0x44u);
    eax <<= 8;
    esi++;
    if (!((int32_t)esi < (int32_t)edi)) esi = edi;
    edx = (edx & 0xFFFF0000u) | rd8(esi + src + 0x44u);
    eax += edx;
    esi++;
    n14 = eax; n14_set = 1;
    if (!((int32_t)esi < (int32_t)edi)) esi = edi;
    ecx = 0;
    {
        /* The expansion. Whenever the stack is empty the lifted code holds the coded bytes
         * left in eax (= n14), and after a byte has gone out edx is the count of bytes
         * written and ebx the destination; nothing else of the registers survives a symbol.
         * So the loop keeps none of them, and they are set when it ends. The stack and both
         * tables are the frame's own bytes, as before. */
        uint8_t *const left = G2H(fr + 0x58u), *const right = G2H(fr + 0x158u), *const stk = G2H(fr + 0x1cu);
        const uint8_t *const in = G2H(src + 0x44u);
        uint8_t *const out = G2H(dst);
        uint32_t depth = last->depth, count = eax, written = n18;
        int any = 0;
        while ((uint16_t)count != 0) {
            count--;
            uint32_t sym = in[esi], l;
            esi++;
            if (!((int32_t)esi < (int32_t)edi)) esi = edi;
            any = 1;
            l = left[sym];
            if (l == sym) {
                out[written++] = (uint8_t)sym;
                continue;
            }
            uint32_t sp = 0;
            stk[sp++] = right[sym];
            stk[sp++] = (uint8_t)l;
            do {
                if (sp > depth) {
                    depth = sp;
                    if (sp >= 0x200u) hle_stop("byte-pair unpacker: the expansion stack left its frame");
                }
                sym = stk[--sp];
                l = left[sym];
                if (l == sym) {
                    out[written++] = (uint8_t)sym;
                } else {
                    stk[sp++] = right[sym];
                    stk[sp++] = (uint8_t)l;
                }
            } while (sp);
        }
        last->depth = depth;
        n18 = written;
        if (any) { edx = n18; ebx = dst; }
        edx &= 0xFFFF0000u; /* the 16-bit count it tested: zero */
        eax = count - 1;
        n14 = eax;
    }
    ebx = (ebx & 0xFFFF0000u) | rd8(esi + src + 0x44u);
    esi++;
    if ((int32_t)esi < (int32_t)edi) goto block;
done:
    {
        static int log_on = -1;
        if (log_on < 0) { const char *v = getenv("MBR_UNPACK_LOG"); log_on = v && atoi(v); }
        if (log_on) {
            uint32_t sum = 2166136261u; /* FNV-1a of the packed bytes, to find them in the archive */
            for (uint32_t i = 0; i < size; i++) sum = (sum ^ rd8(src + i)) * 16777619u;
            fprintf(stderr, "unpack frame %u thread-sleep %u name %s packed %u unpacked %u fnv %08x\n", hle_frame_number(), sleep_ms,
                    (const char *)G2H(src + 4), size, n18, sum);
        }
    }
    wr32(fr + 0x10u, n10);
    wr32(fr + 0x18u, n18);
    if (n14_set) wr32(fr + 0x14u, n14);
    last->n14 = n14; last->n14_set = n14_set; last->n18 = n18;
    last->eax = eax; last->ecx = ecx; last->edx = edx;
    cpu.r[R_EAX] = eax;
    cpu.r[R_ECX] = ecx;
    cpu.r[R_EDX] = edx;
    cpu.r[R_EDI] = rd32(fr);
    cpu.r[R_ESI] = rd32(fr + 4);
    cpu.r[R_EBP] = rd32(fr + 8);
    cpu.r[R_EBX] = rd32(fr + 12);
    cpu.ret_addr = rd32(esp0);
    cpu.r[R_ESP] = esp0 + 4;
}

/* ------------------------------------------------------------------ unpacked entries, remembered
 * The game unpacks the same archive entries again and again: of the 14 pictures (9.8 MB)
 * it unpacks in the frame that cuts to the loading screen, 12 were unpacked seconds before
 * for the character select and VS screens, and a rematch unpacks everything a second time.
 * So the result of an unpack is kept, with the packed bytes it came from, and the next call
 * with the same packed bytes gets a copy: the unpacked bytes, the registers, and exactly the
 * bytes of the frame that the routine writes (its counters, the entry's name, the expansion
 * stack as deep as it went, the first pair table, the entries of the second that any block
 * set; the rest of the frame keeps whatever was there, as it does in a real run). A call
 * that sleeps makes the same calls of Sleep as the real run, before the copy.
 *
 * Kept by use, most recent first, up to MBR_UNPACK_CACHE_MB (default 64; 0: none) of
 * unpacked bytes. */
/* The unpacked bytes are kept outside the wasm memory in the browser (as typed arrays of the
 * page): the module's own heap is 64 MB for everything and does not grow. */
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
EM_JS(int, js_blob_put, (uint32_t ptr, uint32_t n), {
    const b = Module.mbrBlobs || (Module.mbrBlobs = { next: 1, map: new Map() });
    const id = b.next++;
    b.map.set(id, HEAPU8.slice(ptr, ptr + n));
    return id;
});
EM_JS(void, js_blob_get, (int id, uint32_t ptr), { HEAPU8.set(Module.mbrBlobs.map.get(id), ptr); });
EM_JS(void, js_blob_free, (int id), { Module.mbrBlobs.map.delete(id); });
typedef int Blob;
static Blob blob_put(uint32_t guest, uint32_t n) { return js_blob_put(guest, n); }
static void blob_get(Blob b, uint32_t guest, uint32_t n) { (void)n; js_blob_get(b, guest); }
static void blob_free(Blob b) { js_blob_free(b); }
#else
typedef uint8_t *Blob;
static Blob blob_put(uint32_t guest, uint32_t n) { uint8_t *p = malloc(n ? n : 1); if (p) memcpy(p, G2H(guest), n); return p; }
static void blob_get(Blob b, uint32_t guest, uint32_t n) { memcpy(G2H(guest), b, n); }
static void blob_free(Blob b) { free(b); }
#endif

typedef struct Memo {
    struct Memo *prev, *next;
    uint64_t hash[2];
    uint32_t n_in, n_out, blocks, depth, len, n14, eax, ecx, edx;
    int n14_set, pins; /* pins: in use by a call that is sleeping, not to be dropped */
    uint8_t right_set[32], left[256], right[256], stack[0x23c];
    Blob out;
} Memo;
static Memo *memo_first, *memo_last;
static size_t memo_bytes;
static unsigned long memo_hits, memo_misses, memo_hit_bytes;

/* Two independent 64-bit hashes of the packed bytes in one pass: an entry is the same when
 * its length and both agree (the packed bytes themselves are not kept). */
static void memo_hash(const uint8_t *p, uint32_t n, uint64_t h[2])
{
    uint64_t a = 0x9E3779B97F4A7C15ull ^ n, b = 0xC2B2AE3D27D4EB4Full + n;
    while (n >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        a = (a ^ w) * 0xFF51AFD7ED558CCDull;
        a ^= a >> 32;
        b = (b + w) * 0xC4CEB9FE1A85EC53ull;
        b = (b << 27) | (b >> 37);
        p += 8; n -= 8;
    }
    while (n--) { a = (a ^ *p) * 0x100000001B3ull; b = (b + *p) * 0x9FB21C651E98DF25ull; b ^= b >> 31; p++; }
    h[0] = a ^ (a >> 29);
    h[1] = b ^ (b >> 33);
}

static void memo_unlink(Memo *m)
{
    if (m->prev) m->prev->next = m->next; else memo_first = m->next;
    if (m->next) m->next->prev = m->prev; else memo_last = m->prev;
}

static void memo_front(Memo *m)
{
    m->prev = NULL;
    m->next = memo_first;
    if (memo_first) memo_first->prev = m; else memo_last = m;
    memo_first = m;
}

/* bytes of the entry the routine can read: the name and the data up to the byte the input
 * index is held at, one past `size` */
static uint32_t unpack_input(uint32_t size) { return size >= 0x44u && size < 0x7fffffffu ? size + 1u : 0x45u; }

static void unpack_frame_sleep(uint32_t fr, uint32_t sleep_ms, uint32_t ret)
{
    uint32_t esp = fr, r[8];
    memcpy(r, cpu.r, sizeof r);
    unpack_sleep(&esp, sleep_ms, ret, r);
}

static void memo_unpack(void)
{
    const uint32_t esp0 = cpu.r[R_ESP], fr = esp0 - 0x258u;
    const uint32_t dst = rd32(esp0 + 4), src = rd32(esp0 + 8), size = rd32(esp0 + 12), sleep_ms = rd32(esp0 + 16);
    const uint32_t n_in = unpack_input(size);
    Unpacked last;
    if (!memo_cap || n_in > memo_cap / 4) {
        fast_unpack(&last);
        return;
    }
    uint64_t h[2];
    memo_hash(G2H(src), n_in, h);
    Memo *m;
    for (m = memo_first; m; m = m->next)
        if (m->hash[0] == h[0] && m->hash[1] == h[1] && m->n_in == n_in) break;
    if (!m) {
        memo_misses++;
        fast_unpack(&last);
        size_t need = (size_t)last.n18 + sizeof(Memo);
        if (last.depth > sizeof m->stack || last.len > sizeof m->stack || need > memo_cap / 2) return;
        /* the packed bytes are still what was hashed unless the routine unpacked over them */
        uint64_t h2[2];
        memo_hash(G2H(src), n_in, h2);
        if (h2[0] != h[0] || h2[1] != h[1]) return;
        m = calloc(1, sizeof *m);
        if (!m) return;
        m->out = blob_put(dst, last.n18);
        if (!m->out) { free(m); return; }
        m->hash[0] = h[0]; m->hash[1] = h[1]; m->n_in = n_in; m->n_out = last.n18;
        m->blocks = last.blocks; m->depth = last.depth; m->len = last.len;
        m->n14 = last.n14; m->n14_set = last.n14_set;
        m->eax = last.eax; m->ecx = last.ecx; m->edx = last.edx;
        memcpy(m->right_set, last.right, 32);
        memcpy(m->left, G2H(fr + 0x58u), 256);
        memcpy(m->right, G2H(fr + 0x158u), 256);
        memcpy(m->stack, G2H(fr + 0x1cu), sizeof m->stack);
        memo_front(m);
        memo_bytes += need;
        for (Memo *old = memo_last; memo_bytes > memo_cap && old && old != m;) {
            Memo *before = old->prev;
            if (!old->pins) {
                memo_unlink(old);
                memo_bytes -= (size_t)old->n_out + sizeof(Memo);
                blob_free(old->out); free(old);
            }
            old = before;
        }
        return;
    }
    memo_hits++;
    memo_hit_bytes += m->n_out;
    if (m != memo_first) { memo_unlink(m); memo_front(m); }
    /* the routine's pushes, then its sleeps, then everything it writes */
    wr32(fr + 12, cpu.r[R_EBX]);
    wr32(fr + 8, cpu.r[R_EBP]);
    wr32(fr + 4, cpu.r[R_ESI]);
    wr32(fr, cpu.r[R_EDI]);
    if (sleep_ms) {
        m->pins++;
        unpack_frame_sleep(fr, sleep_ms, 0x42d64bu);
        for (uint32_t k = m->blocks / 0x50u; k; k--) unpack_frame_sleep(fr, sleep_ms, 0x42d67du);
        m->pins--;
    }
    wr32(fr + 0x10u, sleep_ms ? m->blocks % 0x50u : 0);
    wr32(fr + 0x18u, m->n_out);
    if (m->n14_set) wr32(fr + 0x14u, m->n14);
    uint32_t top = m->len > m->depth ? m->len : m->depth; /* the name, then the stack over it */
    memcpy(G2H(fr + 0x1cu), m->stack, top);
    if (m->blocks) {
        memcpy(G2H(fr + 0x58u), m->left, 256);
        uint8_t *right = G2H(fr + 0x158u);
        for (uint32_t i = 0; i < 256; i++)
            if (m->right_set[i >> 3] & (1u << (i & 7u))) right[i] = m->right[i];
    }
    blob_get(m->out, dst, m->n_out);
    cpu.r[R_EAX] = m->eax;
    cpu.r[R_ECX] = m->ecx;
    cpu.r[R_EDX] = m->edx;
    cpu.ret_addr = rd32(esp0);
    cpu.r[R_ESP] = esp0 + 4;
}

/* ------------------------------------------------------------------ MBR_HLE_CHECK
 * Both versions from the same start: the hand-written one first, what it left is set aside,
 * the start is put back, and the lifted one runs (in_lifted makes its ENTER_FN fall through).
 * Compared: the CPU, the frame below the caller (`below` bytes under the entry stack pointer
 * and 24 above, the arguments), and `outn` bytes at `outp`. Not for the unpacker when it
 * sleeps: other threads run in between, so the two runs would not start alike. */
typedef struct { CPU cpu; uint8_t *stack, *out; } Snap;

static void snap_take(Snap *s, uint32_t esp0, uint32_t below, uint32_t outp, uint32_t outn)
{
    s->cpu = cpu;
    s->stack = malloc(below + 24);
    memcpy(s->stack, G2H(esp0 - below), below + 24);
    s->out = outn ? malloc(outn) : NULL;
    if (outn) memcpy(s->out, G2H(outp), outn);
}

static void snap_put(const Snap *s, uint32_t esp0, uint32_t below, uint32_t outp, uint32_t outn)
{
    cpu = s->cpu;
    memcpy(G2H(esp0 - below), s->stack, below + 24);
    if (outn) memcpy(G2H(outp), s->out, outn);
}

static void snap_free(Snap *s) { free(s->stack); free(s->out); }

static int cpu_same(const CPU *a, const CPU *b)
{
    return memcmp(a->r, b->r, sizeof a->r) == 0 && a->df == b->df && a->eflags_hi == b->eflags_hi && a->fs_base == b->fs_base &&
           a->ret_addr == b->ret_addr && a->cur_fn == b->cur_fn && a->flags == b->flags &&
           memcmp(a->fpr, b->fpr, sizeof a->fpr) == 0 && a->ftop == b->ftop && a->fcw == b->fcw && a->fsw == b->fsw &&
           a->fprec_single == b->fprec_single;
}

static void checked(int which, uint32_t addr, void (*fast)(void), void (*lifted)(void), uint32_t below, uint32_t outp, uint32_t outn)
{
    uint32_t esp0 = cpu.r[R_ESP];
    Snap before, mine, theirs;
    snap_take(&before, esp0, below, outp, outn);
    fast();
    snap_take(&mine, esp0, below, outp, outn);
    snap_put(&before, esp0, below, outp, outn);
    in_lifted++;
    lifted();
    in_lifted--;
    snap_take(&theirs, esp0, below, outp, outn);
    n_checked[which]++;
    int c = !cpu_same(&mine.cpu, &theirs.cpu);
    int s = memcmp(mine.stack, theirs.stack, below + 24) != 0;
    int o = outn && memcmp(mine.out, theirs.out, outn) != 0;
    if (c || s || o) {
        if (n_wrong[which]++ < 5) {
            fprintf(stderr, "HLE check %08x: %s%s%s differ\n", addr, c ? "cpu " : "", s ? "stack " : "", o ? "output" : "");
            if (c)
                for (int i = 0; i < 8; i++)
                    if (mine.cpu.r[i] != theirs.cpu.r[i]) fprintf(stderr, "  r%d %08x lifted %08x\n", i, mine.cpu.r[i], theirs.cpu.r[i]);
            if (s)
                for (uint32_t i = 0; i < below + 24; i++)
                    if (mine.stack[i] != theirs.stack[i]) { fprintf(stderr, "  first stack byte at esp%+d\n", (int)i - (int)below); break; }
            if (o)
                for (uint32_t i = 0; i < outn; i++)
                    if (mine.out[i] != theirs.out[i]) { fprintf(stderr, "  first output byte at +%u\n", i); break; }
        }
    }
    snap_free(&before); snap_free(&mine); snap_free(&theirs);
}

/* ------------------------------------------------------------------ a new track's first buffer
 * Starting a track (0x41ac20), the game decodes both halves of its stream buffer, 3.3 s of
 * MP3, before it returns: 128 frames, a fifth of a second of the original's time and still
 * some 25 ms of ours, in the frame that cuts to the loading screen and again in the frame a
 * battle begins. Filling a half is the stream thread's ordinary work: it fills the first
 * half when the event of the buffer's middle is signalled and the second on the event of
 * its end, the first before the second when both are. So the two calls of the refill
 * routine in the start (the ones that return to 0x41ac7c and 0x41ac88) only signal those
 * events. The thread, created a few lines later or already waiting, decodes the same frames
 * into the same places:
 *   the first half at once: its sleeps between frames do not wait (thr_hurry; they give the
 *     main thread its frames), and the buffer's Play, which the game calls right after the
 *     start, takes effect when that half is written (snd_hold_buffer), a frame or two later.
 *     The track is heard from its first sample, and the frame that started it is not held;
 *   the second half after that, in its own time, long before the 1.67 s are up.
 * A Stop before the thread got to them takes the two signals back, so stopping a track that
 * has just started does not wait for decoding that nobody will hear.
 *
 * Only with time slices on (real-time runs, and the MBR_THREAD_SLICE_CALLS test, whose sound
 * capture tools/sound_check.py then follows through every track start): unattended runs
 * keep the game's own order of events. */
#define STREAM_BUFFER 0x696090u /* the game's pointer to the stream's IDirectSoundBuffer8 */
void f_41ada0(void);
static unsigned long n_deferred, n_cleared;
static uint32_t pend_stream, pend_obj; /* the stream whose start was put off, and its buffer */
static int pend_first;                 /* its first half is still to be decoded */
static int in_refill;

/* ---- frames the decoder leaves out
 * The refill decodes 64 MP3 frames into a buffer of its own, one 4,608-byte slot a frame, and
 * then copies all 64 slots into the stream's half. It does not ask how much a frame decoded
 * to. 23 of the 65 tracks begin with a frame that only carries the encoder's tag (LAME), with
 * 416 bytes behind it that are no frame: 22 of the base game's 30 (data00.p: 01-07, 09,
 * 11-15, 81-88, 96) and 15.MP3 of 10.p. The decoder gives silence for the tag and
 * nothing for the next two calls (three in 03.MP3), so slots 1 and 2 keep what the buffer
 * held before, and that is played: 52 ms, 26 ms after the track starts, and again each time
 * the track starts over. The buffer is two blocks of GlobalAlloc(GMEM_FIXED) per track, not
 * zeroed, and here the blocks the track before has just freed. So such a track began with
 * 52 ms of what its block last held, at full volume: peaks of 2,900 to 13,400 after a change
 * of track in the Story run that found this, and 18,425 (full scale at the music's volume) in
 * the first track of a run, followed by the second of silence the Story tracks open with. At
 * its loop it repeated 52 ms of the refill before, 1.67 s earlier (88.MP3). The game's own code on x86 in a new
 * process (tests/audio/mp3_oracle.c) has silence there, its blocks being new; what Windows
 * hands a second track was not measured.
 *
 * So the buffer is cleared before every refill: a slot the decoder leaves out is silence.
 * Nothing else changes, every decoded slot being written over what was there (the same run
 * with and without: frames.log and sound.log equal, the capture different in those slots only). */
static void music_clear(uint32_t stream)
{
    const uint32_t which = rd8(stream + 0x18), frames = rd32(stream + 0x1c), slot = rd32(stream + 0x14c);
    const uint32_t half = rd32(stream + 0x34) >> 1; /* what the refill then locks in the stream's buffer */
    if (which > 1 || !half || half > (1u << 20) || (uint64_t)frames * slot != half) return;
    const uint32_t buf = rd32(stream + 0x190 + 4 * which);
    if (buf < GUEST_HEAP_LO || buf > GUEST_HEAP_HI - half) return;
    memset(G2H(buf), 0, half);
    n_cleared++;
}

static int music_put_off(void)
{
    const uint32_t esp = cpu.r[R_ESP], ret = rd32(esp), half = rd32(esp + 4), stream = rd32(esp + 8), sleeps = rd32(esp + 12);
    if (thr_current() == 0) {
        if (sleeps || (ret != 0x41ac7cu && ret != 0x41ac88u) || half != (ret == 0x41ac88u)) return 0;
        if (half == 0) {
            uint32_t obj = rd32(STREAM_BUFFER);
            if (!obj || !snd_hold_buffer(obj)) return 0;
            pend_stream = stream; pend_obj = obj; pend_first = 1;
            hle_event_set(rd32(stream)); /* the stream's events: middle, end, stop */
        } else {
            hle_event_set(rd32(stream + 4));
        }
        n_deferred++;
        cpu.ret_addr = ret;
        cpu.r[R_ESP] = esp + 16; /* ret 0xc */
        return 1;
    }
    if (pend_first && stream == pend_stream && half == 0) {
        /* the stream thread's first job for this track: the lifted routine, in a hurry */
        int me = thr_current();
        pend_first = 0;
        thr_hurry(me);
        music_clear(stream);
        in_refill++;
        f_41ada0();
        in_refill--;
        thr_hurry(0);
        return 1;
    }
    return 0;
}

static int music_refill(void)
{
    if (in_refill) return 0; /* the lifted routine, entered from music_put_off */
    if (thr_slices_on() && music_put_off()) return 1;
    music_clear(rd32(cpu.r[R_ESP] + 8));
    return 0;
}

/* The game stops the music with Stop on the buffer and a wait for the stream thread
 * (0x41aba0), then closes and frees everything of the stream and resets its state. The
 * thread only sees the stop between refills, and a refill it is in the middle of (64 MP3
 * frames into a buffer that is released the next moment) held the main thread for up to
 * 13 ms. hle_thread.c asks here whether such a thread may end in its sleep instead. */
#define STREAM_THREAD 0x41b3c0u

int hle_fast_abandon(uint32_t entry, uint32_t param)
{
    (void)param;
    if (fast_on < 0) fast_init();
    if (!fast_on || entry != STREAM_THREAD) return 0;
    in_refill = 0; /* the refill it was in does not return */
    pend_first = 0;
    return 1;
}

void hle_fast_buffer_stopped(uint32_t obj)
{
    if (!obj || obj != pend_obj) return;
    hle_event_reset(rd32(pend_stream));
    hle_event_reset(rd32(pend_stream + 4));
    pend_first = 0;
    pend_obj = 0;
}

int hle_fast(uint32_t a)
{
    if (fast_on < 0) fast_init();
    if (!fast_on || in_lifted) return 0;
    switch (a) {
    case 0x41ada0u:
        return music_refill();
    case 0x468810u:
        if (check_on) checked(0, a, fast_ftol, f_468810, 16, 0, 0);
        else fast_ftol();
        return 1;
    case 0x467540u:
        if (check_on) checked(1, a, fast_window, f_467540, 36, rd32(cpu.r[R_ESP] + 12), 128);
        else fast_window();
        return 1;
    case 0x42d5f0u: {
        uint32_t esp0 = cpu.r[R_ESP];
        if (check_on > 1) wr32(esp0 + 16, 0); /* MBR_HLE_CHECK=2: the loader's calls too, without their sleeps */
        if (check_on && !rd32(esp0 + 16)) {
            /* The unpacked size is not an argument but the count the routine leaves in its
             * frame. So: the hand-written run, its bytes set aside, the CPU and the frame put
             * back (the destination is simply written again), the lifted run, and then both
             * counts and that many bytes compared, besides the CPU and the frame. */
            uint32_t dst = rd32(esp0 + 4);
            Snap before, mine, theirs;
            snap_take(&before, esp0, 0x258, 0, 0);
            memo_unpack();
            uint32_t n_mine = rd32(esp0 - 0x258u + 0x18u);
            snap_take(&mine, esp0, 0x258, dst, n_mine);
            snap_put(&before, esp0, 0x258, 0, 0);
            in_lifted++;
            f_42d5f0();
            in_lifted--;
            uint32_t n_theirs = rd32(esp0 - 0x258u + 0x18u);
            snap_take(&theirs, esp0, 0x258, 0, 0);
            n_checked[2]++;
            int c = !cpu_same(&mine.cpu, &theirs.cpu), s = memcmp(mine.stack, theirs.stack, 0x258 + 24) != 0;
            int o = n_mine != n_theirs || (n_mine && memcmp(mine.out, G2H(dst), n_mine) != 0);
            if (c || s || o) {
                if (n_wrong[2]++ < 5) {
                    fprintf(stderr, "HLE check %08x: %s%s%s differ (%u bytes, lifted %u)\n", a, c ? "cpu " : "", s ? "stack " : "",
                            o ? "output" : "", n_mine, n_theirs);
                    if (c)
                        for (int i = 0; i < 8; i++)
                            if (mine.cpu.r[i] != theirs.cpu.r[i]) fprintf(stderr, "  r%d %08x lifted %08x\n", i, mine.cpu.r[i], theirs.cpu.r[i]);
                    if (s)
                        for (uint32_t i = 0; i < 0x258 + 24; i++)
                            if (mine.stack[i] != theirs.stack[i]) { fprintf(stderr, "  first stack byte at frame+%#x\n", i); break; }
                }
            }
            snap_free(&before); snap_free(&mine); snap_free(&theirs);
        } else {
            memo_unpack();
        }
        return 1;
    }
    }
    return 0;
}

void hle_fast_report(FILE *f)
{
    if (n_deferred) fprintf(f, "  buffer halves of new tracks left to the stream thread: %lu\n", n_deferred);
    if (n_cleared) fprintf(f, "  music refills into a cleared buffer: %lu\n", n_cleared);
    if (memo_hits + memo_misses)
        fprintf(f, "  unpacked entries remembered: %lu of %lu calls (%.1f MB not unpacked again), %.1f MB kept\n", memo_hits,
                memo_hits + memo_misses, (double)memo_hit_bytes / 1048576.0, (double)memo_bytes / 1048576.0);
    if (!check_on) return;
    static const char *name[] = { "_ftol", "synthesis window", "byte-pair unpacker" };
    for (int i = 0; i < 3; i++)
        fprintf(f, "  HLE check, %s: %lu calls compared, %lu different\n", name[i], n_checked[i], n_wrong[i]);
}
