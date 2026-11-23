/* Lifted-side runner: the test snippets as lifted by mbrecomp, linked with the real
 * runtime (runtime/rt.c, compiled with -Dmain=rt_main_unused) and the stubs below in
 * place of the HLE layer. Reads a case file on stdin and writes a result file on
 * stdout in the oracle's format (layout.h). Lifter traps (divide error, unimplemented
 * instruction, return mismatch) end the snippet through hle_stop -> longjmp. */
#define _DARWIN_C_SOURCE
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "rt.h"
#include "hle.h"
#include "layout.h"

static jmp_buf g_jb;
static int g_in_snippet;
static FILE *g_log;

void hle_log(const char *fmt, ...)
{
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
}
void hle_flush_log(void) { if (g_log) fflush(g_log); }
void hle_stop(const char *why)
{
    hle_log("stop: %s (function %08x)\n", why, cpu.cur_fn);
    if (g_in_snippet) longjmp(g_jb, 1);
    fprintf(stderr, "lifted: stop outside a snippet: %s\n", why);
    exit(3);
}
static HleConfig g_cfg;
const HleConfig *hle_config(void) { return &g_cfg; }
void hle_config_init(void) {}
void hle_init(void) {}
void hle_call_thunk(uint32_t addr) { hle_log("thunk %08x called\n", addr); hle_stop("HLE thunk called from a test"); }

static uint8_t *read_all(size_t *n)
{
    size_t cap = 1 << 20, len = 0;
    uint8_t *b = malloc(cap);
    for (;;) {
        if (len == cap) b = realloc(b, cap *= 2);
        size_t k = fread(b + len, 1, cap - len, stdin);
        if (k == 0) break;
        len += k;
    }
    *n = len;
    return b;
}

static void commit_range(uint32_t lo, uint32_t hi)
{
    uint64_t pg = (uint64_t)getpagesize();
    uint64_t l = lo & ~(pg - 1), h = ((uint64_t)hi + pg - 1) & ~(pg - 1);
    if (mprotect(g_mem + l, (size_t)(h - l), PROT_READ | PROT_WRITE) != 0) { perror("mprotect"); exit(2); }
}

static void (*find_fn(uint32_t a))(void)
{
    size_t lo = 0, hi = g_guest_func_count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_guest_funcs[mid].addr < a) lo = mid + 1;
        else hi = mid;
    }
    return (lo < g_guest_func_count && g_guest_funcs[lo].addr == a) ? g_guest_funcs[lo].fn : NULL;
}

int main(int argc, char **argv)
{
    if (argc > 1) g_log = fopen(argv[1], "w");
    size_t n;
    uint8_t *buf = read_all(&n);
    uint32_t *w = (uint32_t *)buf;
    if (n < 16 || w[0] != T_MAGIC_CASES || w[1] != T_VERSION) { fprintf(stderr, "lifted: bad case file\n"); return 2; }
    void *p = mmap(NULL, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); return 2; }
    g_mem = p;
    commit_range(T_DATA_BASE, T_DATA_BASE + T_DATA_SIZE);
    commit_range(T_STACK_LO, T_STACK_HI);
    uint32_t text_base = w[2], text_size = w[3];
    if (text_base != T_TEXT_BASE || text_size > T_TEXT_MAX) { fprintf(stderr, "lifted: bad text range\n"); return 2; }
    commit_range(T_TEXT_BASE, T_TEXT_BASE + T_TEXT_MAX);    /* jump tables and data in .text are read */
    memcpy(g_mem + text_base, buf + 16, text_size);
    size_t off = 16 + ((text_size + 3) & ~3u);
    uint32_t nsnip = *(uint32_t *)(buf + off);
    off += 4;
    uint32_t hdr[3] = {T_MAGIC_RESULT, T_VERSION, nsnip};
    fwrite(hdr, 4, 3, stdout);
    uint8_t *data = g_mem + T_DATA_BASE;
    for (uint32_t s = 0; s < nsnip; s++) {
        uint32_t *h = (uint32_t *)(buf + off);
        uint32_t entry = h[0], nin = h[1], msz = h[2];
        off += 12;
        fwrite(h, 4, 3, stdout);
        void (*fn)(void) = find_fn(entry);
        for (uint32_t i = 0; i < nin; i++) {
            const uint32_t *regs = (const uint32_t *)(buf + off);
            const uint8_t *mem = buf + off + 32;
            off += 32 + msz;
            memcpy(data, mem, msz);
            memcpy(cpu.r, regs, 32);
            cpu.r[R_ESP] = T_STACK_INIT;
            wr32(T_STACK_INIT, T_SENTINEL);
            cpu.df = 0;
            cpu.eflags_hi = 0x200;
            cpu.flags = 0;
            cpu.ret_addr = 0;
            cpu.fs_base = T_DATA_BASE + 0x8000u;   /* a stand-in TEB inside the data block */
            fpu_init();
            uint32_t status;
            if (!fn) {
                hle_log("no lifted function at %08x\n", entry);
                status = 1;
            } else {
                g_in_snippet = 1;
                if (setjmp(g_jb) == 0) {
                    fn();
                    status = cpu.ret_addr == T_SENTINEL ? 0u : 2u;
                } else {
                    status = 1;
                }
                g_in_snippet = 0;
            }
            fwrite(&status, 4, 1, stdout);
            if (status == 1) {
                uint32_t z[8] = {0};
                fwrite(z, 4, 8, stdout);
            } else {
                fwrite(cpu.r, 4, 8, stdout);
            }
            fwrite(data, 1, msz, stdout);
        }
    }
    fflush(stdout);
    if (g_log) fclose(g_log);
    return 0;
}

/* Symbols rt.c may reference on other branches (graphics-hle: guest clock, image
 * diff, frame hooks, overrides). Weak, so the real ones win if they are linked. */
__attribute__((weak)) double hle_clock(void) { return 0.0; }
__attribute__((weak)) int imgdiff_main(int argc, char **argv) { (void)argc; (void)argv; return 1; }
__attribute__((weak)) void hle_frame_init(void) {}
__attribute__((weak)) void rt_override(uint32_t a) { (void)a; hle_stop("override called from a test"); }

/* tables.c of the test program provides g_guest_funcs etc.; these satisfy rt.c */
const ImportDesc g_imports[] = {{0, "", "", 0}};
const size_t g_import_count = 0;
const char g_gen_exe_sha256[] = "";
const uint32_t g_gen_image_base = T_TEXT_BASE, g_gen_entry = T_TEXT_BASE;
