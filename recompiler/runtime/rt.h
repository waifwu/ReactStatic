/* Runtime for recompiled guest code: CPU state, guest memory access, x87 model.
 *
 * Guest address = offset into g_mem. On the native build g_mem is a 4 GB
 * PROT_NONE reservation with the used regions committed (rt.c), so any
 * 32-bit guest address is a valid host pointer offset and stray accesses fault
 * with a report instead of silently reading zeros. The wasm build maps guest
 * addresses straight onto linear memory (see "guest memory" below); there a stray
 * access inside the memory does not fault.
 */
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__GNUC__)
#define RT_LIKELY(x) __builtin_expect(!!(x), 1)
#define RT_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define RT_NORETURN __attribute__((noreturn))
#else
#define RT_LIKELY(x) (x)
#define RT_UNLIKELY(x) (x)
#define RT_NORETURN
#endif

enum { R_EAX, R_ECX, R_EDX, R_EBX, R_ESP, R_EBP, R_ESI, R_EDI };

typedef struct CPU {
    uint32_t r[8];        /* EAX ECX EDX EBX ESP EBP ESI EDI */
    uint32_t df;          /* direction flag */
    uint32_t eflags_hi;   /* EFLAGS bits other than the arithmetic flags/DF, as written by popfd */
    uint32_t fs_base;     /* guest address of the TEB */
    uint32_t ret_addr;    /* return address popped by the most recent `ret` */
    uint32_t cur_fn;      /* entry of the most recently entered guest function */
    uint32_t flags;       /* arithmetic flags handed from a callee's ret to a caller that branches on them */
    /* x87: values are kept as IEEE doubles (53-bit mantissa); see README "x87 model" */
    double fpr[8];        /* physical registers; ST(i) = fpr[(ftop + i) & 7] */
    uint32_t ftop;
    uint16_t fcw;         /* control word */
    uint16_t fsw;         /* status word without TOP (C0-C3, exception bits) */
    uint8_t fprec_single; /* cached: precision control = 24-bit */
} CPU;

extern CPU cpu;

/* ---------------- guest memory ----------------
 * Native: g_mem is the base of a 4 GB reservation (rt.c). wasm: guest address = offset in
 * the module's linear memory, so an access is a plain load or store with no base to add;
 * Emscripten's own data, stack and heap are linked above GUEST_TOP (layout.h, Makefile).
 * -DRT_GUEST_BASE_VAR builds the wasm with a base pointer instead (g_mem stays 0), to
 * measure what the identity mapping saves. */
#if defined(__EMSCRIPTEN__) && !defined(RT_GUEST_BASE_VAR)
#define RT_GUEST_IDENTITY 1
#define GPTR(a) ((uint8_t *)(uintptr_t)(uint32_t)(a))
#else
extern uint8_t *g_mem;
#define GPTR(a) (g_mem + (uint32_t)(a))
#endif
static inline uint8_t rd8(uint32_t a) { return *GPTR(a); }
static inline uint16_t rd16(uint32_t a) { uint16_t v; memcpy(&v, GPTR(a), 2); return v; }
static inline uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, GPTR(a), 4); return v; }
static inline uint64_t rd64(uint32_t a) { uint64_t v; memcpy(&v, GPTR(a), 8); return v; }
static inline void wr8(uint32_t a, uint32_t v) { *GPTR(a) = (uint8_t)v; }
static inline void wr16(uint32_t a, uint32_t v) { uint16_t x = (uint16_t)v; memcpy(GPTR(a), &x, 2); }
static inline void wr32(uint32_t a, uint32_t v) { memcpy(GPTR(a), &v, 4); }
static inline void wr64(uint32_t a, uint64_t v) { memcpy(GPTR(a), &v, 8); }
static inline float rdf32(uint32_t a) { float v; memcpy(&v, GPTR(a), 4); return v; }
static inline double rdf64(uint32_t a) { double v; memcpy(&v, GPTR(a), 8); return v; }
static inline void wrf32(uint32_t a, float v) { memcpy(GPTR(a), &v, 4); }
static inline void wrf64(uint32_t a, double v) { memcpy(GPTR(a), &v, 8); }
static inline void *G2H(uint32_t a) { return GPTR(a); }
double rdf80(uint32_t a);
void wrf80(uint32_t a, double v);
void guest_memmove(uint32_t dst, uint32_t src, uint32_t n);
void guest_memset(uint32_t dst, uint32_t v, uint32_t n);

/* ---------------- generated-code glue ---------------- */
#define SYNC_IN() do { eax = cpu.r[0]; ecx = cpu.r[1]; edx = cpu.r[2]; ebx = cpu.r[3]; \
    esp = cpu.r[4]; ebp = cpu.r[5]; esi = cpu.r[6]; edi = cpu.r[7]; } while (0)
#define SYNC_OUT() do { cpu.r[0] = eax; cpu.r[1] = ecx; cpu.r[2] = edx; cpu.r[3] = ebx; \
    cpu.r[4] = esp; cpu.r[5] = ebp; cpu.r[6] = esi; cpu.r[7] = edi; } while (0)

/* Overrides: guest functions replaced wholesale by hand-written HLE code (plan §4.1
 * step 5). Every generated function starts with ENTER_FN(<its constant address>), so
 * RT_IS_OVERRIDE folds to 0 in all other functions and costs nothing there. The
 * override runs with the guest stack as the caller left it ([esp] = return address)
 * and must pop the return address into cpu.ret_addr itself, like a guest `ret`.
 * 0x40f8a0 is the frame limiter (hle_frame.c); the others are hot loops with a
 * hand-written twin that leaves exactly what the lifted code leaves (hle_fast.c). */
#define RT_IS_OVERRIDE(a) ((a) == 0x40f8a0u || (a) == 0x468810u || (a) == 0x467540u || (a) == 0x42d5f0u || (a) == 0x41ada0u)
int rt_override(uint32_t a); /* 0: not taken over this time, the lifted code runs (hle_fast.c) */

#if defined(RT_WATCH)
/* debug builds: -DRT_WATCH=0xADDR reports every guest function entry at which the dword
 * at ADDR has changed since the previous entry (make build EXTRA_CFLAGS=-DRT_WATCH=0x...) */
void rt_watch_check(uint32_t a);
#define ENTER_FN(a) do { rt_watch_check(a); cpu.cur_fn = (a); \
    if (RT_IS_OVERRIDE(a) && rt_override(a)) return; } while (0)
#elif defined(RT_TRACE) || defined(RT_COVERAGE)
void rt_trace_fn(uint32_t a);
#define ENTER_FN(a) do { cpu.cur_fn = (a); rt_trace_fn(a); \
    if (RT_IS_OVERRIDE(a) && rt_override(a)) return; } while (0)
#else
#define ENTER_FN(a) do { cpu.cur_fn = (a); if (RT_IS_OVERRIDE(a) && rt_override(a)) return; } while (0)
#endif

/* After every call: the callee's `ret` must have popped the address the caller pushed. */
#define CHECK_RET(expected, site) do { if (RT_UNLIKELY(cpu.ret_addr != (expected))) \
    ret_mismatch((expected), (site)); } while (0)

#define FLAGS_TO_CPU() (cpu.flags = cf | (pf << 2) | (af << 4) | (zf << 6) | (sf << 7) | (of << 11))
#define FLAGS_FROM_CPU() do { uint32_t f_ = cpu.flags; cf = f_ & 1u; pf = (f_ >> 2) & 1u; af = (f_ >> 4) & 1u; \
    zf = (f_ >> 6) & 1u; sf = (f_ >> 7) & 1u; of = (f_ >> 11) & 1u; } while (0)
#define PF8(x) ((uint32_t)!__builtin_parity((uint32_t)(x) & 0xFFu))

typedef struct { uint32_t addr; void (*fn)(void); } GuestFunc;
typedef struct { uint32_t slot; const char *dll; const char *name; int argbytes; } ImportDesc;
extern const GuestFunc g_guest_funcs[];
extern const size_t g_guest_func_count;
extern const ImportDesc g_imports[];
extern const size_t g_import_count;
extern const char g_gen_exe_sha256[];
extern const uint32_t g_gen_image_base, g_gen_entry;

void call_indirect(uint32_t target, uint32_t site);
void jump_indirect(uint32_t target, uint32_t site);
void hle_call_import(int index);
#define CALL_IMPORT(i) hle_call_import(i)

void ret_mismatch(uint32_t expected, uint32_t site);
void unimplemented(uint32_t site, const char *what);
void fell_off(uint32_t addr);
void trap_int(uint32_t site, int n);
void divide_error(uint32_t site) RT_NORETURN;
void noreturn_returned(uint32_t site);
void hle_cpuid(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d);
uint64_t hle_rdtsc(void);

/* ---------------- x87 ---------------- */
#define ST(i) cpu.fpr[(cpu.ftop + (i)) & 7u]
#define FPU_PI 3.14159265358979323846
#define FPU_L2E 1.44269504088896340736
#define FPU_L2T 3.32192809488736234787
#define FPU_LG2 0.301029995663981195214
#define FPU_LN2 0.693147180559945309417

static inline void fpush(double v) { cpu.ftop = (cpu.ftop - 1) & 7u; cpu.fpr[cpu.ftop] = v; }
static inline void fpop(void) { cpu.ftop = (cpu.ftop + 1) & 7u; }
/* Precision control: 24-bit rounds every result to float; 53- and 64-bit keep the double. */
static inline double FPREC(double v) { return cpu.fprec_single ? (double)(float)v : v; }
static inline uint16_t fsw_get(void) { return (uint16_t)((cpu.fsw & ~0x3800u) | ((cpu.ftop & 7u) << 11)); }
static inline void fcom_set(double a, double b)
{
    uint16_t c;
    if (a > b) c = 0;
    else if (a < b) c = 0x0100;           /* C0 */
    else if (a == b) c = 0x4000;          /* C3 */
    else c = 0x4500;                      /* unordered: C3 C2 C0 */
    cpu.fsw = (uint16_t)((cpu.fsw & ~0x4700u) | c);
}
void fldcw_set(uint16_t v);
static inline float fround_f32(double v) { return (float)v; } /* a store to a 32-bit float */
double fround_int(double v);
uint32_t fist16(double v, int trunc);
uint32_t fist32(double v, int trunc);
uint64_t fist64(double v, int trunc);
void fxam_set(void);
void fpu_init(void);
void fpu_save(uint32_t a);
void fpu_restore(uint32_t a);
