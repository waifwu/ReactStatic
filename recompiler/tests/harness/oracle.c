/* Ground-truth runner: a 32-bit Windows program (i686-w64-mingw32-gcc) run under Wine,
 * so the snippets execute as real x86 (through Rosetta 2 on Apple silicon).
 * Reads a case file on stdin, writes a result file on stdout (layout.h). */
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "layout.h"

extern uint32_t g_in[8], g_out[8], g_code, g_host_esp;
extern int run_snippet(void);
extern void snippet_recover(void);
static volatile int g_running;
static volatile DWORD g_exc;

static LONG CALLBACK veh(EXCEPTION_POINTERS *ep)
{
    if (!g_running) return EXCEPTION_CONTINUE_SEARCH;
    g_running = 0;
    g_exc = ep->ExceptionRecord->ExceptionCode;
    ep->ContextRecord->Esp = g_host_esp;
    ep->ContextRecord->Eip = (DWORD)(uintptr_t)snippet_recover;
    return EXCEPTION_CONTINUE_EXECUTION;
}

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

static void *fixed_alloc(uint32_t addr, uint32_t size, DWORD prot)
{
    void *p = VirtualAlloc((void *)(uintptr_t)addr, size, MEM_RESERVE | MEM_COMMIT, prot);
    if (p != (void *)(uintptr_t)addr) {
        fprintf(stderr, "oracle: VirtualAlloc(%08x, %x) failed (%p, error %lu)\n", addr, size, p, GetLastError());
        exit(2);
    }
    return p;
}

int main(void)
{
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    /* reserve the fixed regions before anything else can be allocated there */
    fixed_alloc(T_TEXT_BASE, T_TEXT_MAX, PAGE_EXECUTE_READWRITE);
    uint8_t *data = fixed_alloc(T_DATA_BASE, T_DATA_SIZE, PAGE_READWRITE);
    fixed_alloc(T_STACK_LO, T_STACK_HI - T_STACK_LO, PAGE_READWRITE);
    size_t n;
    uint8_t *buf = read_all(&n);
    uint32_t *w = (uint32_t *)buf;
    if (n < 16 || w[0] != T_MAGIC_CASES || w[1] != T_VERSION) {
        fprintf(stderr, "oracle: bad case file (%u bytes)\n", (unsigned)n);
        return 2;
    }
    uint32_t text_base = w[2], text_size = w[3];
    if (text_base != T_TEXT_BASE || text_size > T_TEXT_MAX) {
        fprintf(stderr, "oracle: text %08x+%x outside the reserved range\n", text_base, text_size);
        return 2;
    }
    memcpy((void *)(uintptr_t)text_base, buf + 16, text_size);
    FlushInstructionCache(GetCurrentProcess(), (void *)(uintptr_t)text_base, text_size);
    size_t off = 16 + ((text_size + 3) & ~3u);
    uint32_t nsnip = *(uint32_t *)(buf + off);
    off += 4;
    AddVectoredExceptionHandler(1, veh);
    uint32_t hdr[3] = {T_MAGIC_RESULT, T_VERSION, nsnip};
    fwrite(hdr, 4, 3, stdout);
    for (uint32_t s = 0; s < nsnip; s++) {
        uint32_t *h = (uint32_t *)(buf + off);
        uint32_t entry = h[0], nin = h[1], msz = h[2];
        off += 12;
        fwrite(h, 4, 3, stdout);
        for (uint32_t i = 0; i < nin; i++) {
            const uint32_t *regs = (const uint32_t *)(buf + off);
            const uint8_t *mem = buf + off + 32;
            off += 32 + msz;
            memcpy(data, mem, msz);
            memcpy(g_in, regs, 32);
            g_in[4] = T_STACK_INIT + 4;
            g_code = entry;
            g_exc = 0;
            g_running = 1;
            int trapped = run_snippet();
            g_running = 0;
            uint32_t status = trapped ? 1u : 0u;
            fwrite(&status, 4, 1, stdout);
            if (trapped) {
                uint32_t z[8] = {g_exc, 0, 0, 0, 0, 0, 0, 0};
                fwrite(z, 4, 8, stdout);
            } else {
                fwrite(g_out, 4, 8, stdout);
            }
            fwrite(data, 1, msz, stdout);
        }
    }
    fflush(stdout);
    return 0;
}
