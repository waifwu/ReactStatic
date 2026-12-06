/* Runs the game's own MP3 decoder on real x86 (a 32-bit Windows program run under Wine,
 * i.e. Rosetta 2 on Apple silicon), to check the lifted decoder against it. Not part of the
 * game build; see PROGRESS-audio.md, "MP3 decoder".
 *
 *   mp3_oracle init MBR.EXE OUT       map mbr.exe's sections at 0x400000, call the decoder's
 *                                     table set-up FUN_0045f5d0, write .data+.bss
 *                                     [0x476000, 0xA63000) to OUT
 *   mp3_oracle stream MBR.EXE ARCHIVE OFFSET SIZE N OUT
 *                                     map a pristine image, run the BGM object's constructor,
 *                                     set the loop flag, then the game's own BGM set-up
 *                                     FUN_0041a1a0(archive, size, offset) (real Win32 calls
 *                                     bound into the IAT, stand-ins for the DirectSound
 *                                     objects), the clear FUN_0041a270 and refills
 *                                     FUN_0041ada0 of halves 0, 1, 0, 1, ... as the streamer
 *                                     thread makes them (2 + N calls); write everything the
 *                                     game unlocks, in order, to OUT
 *   mp3_oracle refill SNAPSHOT OUT    load a runtime snapshot (MBR_SOUND_DEBUG_SNAPSHOT: the
 *                                     image, the small-block heap and the sound arena as the
 *                                     lifted game had them just before a BGM refill), put a
 *                                     stand-in for the BGM buffer at 0x696090, call the game's
 *                                     refill FUN_0041ada0(half, 0xa4cb90, 0) and write what it
 *                                     unlocks to OUT
 *
 * Nothing it reads or writes is committed: both the exe and the snapshots are the user's. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The game's image range. Wine maps its own files there at start-up, so this program is
 * linked at image base 0x400000 with this section at 0x401000 (see the build line in
 * tests/audio/README.md) and its own code above 0xA70000. */
__attribute__((section(".gm"), used)) uint8_t game_image[0x00A63000u - 0x00401000u];
/* the same for the snapshot's heap and sound-arena windows (hle_dsound.c snapshot_maybe) */
__attribute__((section(".gh"), used)) uint8_t game_heap[0x00800000u];
__attribute__((section(".ga"), used)) uint8_t game_arena[0x00400000u];

static void *fixed(uint32_t addr, uint32_t size)
{
    void *p = VirtualAlloc((void *)(uintptr_t)addr, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!p) { /* Wine reserves the default exe range at start-up: commit inside its reservation */
        MEMORY_BASIC_INFORMATION mi;
        for (uint32_t a = addr; a < addr + size; a = (uint32_t)(uintptr_t)mi.BaseAddress + (uint32_t)mi.RegionSize) {
            if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi)) break;
            fprintf(stderr, "  %08lx..%08lx state %lx type %lx protect %lx\n", (unsigned long)(uintptr_t)mi.BaseAddress,
                    (unsigned long)((uintptr_t)mi.BaseAddress + mi.RegionSize), mi.State, mi.Type, mi.Protect);
        }
        p = VirtualAlloc((void *)(uintptr_t)addr, size, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    }
    if (p != (void *)(uintptr_t)addr) {
        fprintf(stderr, "VirtualAlloc(%08x, %x) failed: %p, error %lu\n", addr, size, p, GetLastError());
        exit(2);
    }
    return p;
}

static uint8_t *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*n);
    if (fread(b, 1, *n, f) != *n) { perror(path); exit(2); }
    fclose(f);
    return b;
}

static FILE *out;
static uint8_t dsbuf[589824];
static HRESULT __stdcall f_Lock(void *self, DWORD off, DWORD bytes, void **p1, DWORD *n1, void **p2, DWORD *n2, DWORD flags)
{
    (void)self; (void)flags;
    if (off + bytes > sizeof dsbuf) { fprintf(stderr, "Lock past the buffer\n"); exit(3); }
    *p1 = dsbuf + off;
    *n1 = bytes;
    if (p2) *p2 = NULL;
    if (n2) *n2 = 0;
    return 0;
}
static HRESULT __stdcall f_Unlock(void *self, void *p1, DWORD n1, void *p2, DWORD n2)
{
    (void)self;
    if (p1 && n1) fwrite(p1, 1, n1, out);
    if (p2 && n2) fwrite(p2, 1, n2, out);
    return 0;
}
static void f_other(void) { fprintf(stderr, "unexpected IDirectSoundBuffer method\n"); exit(3); }
static void *vtbl[24];
static void *fake_obj[1] = { vtbl };

/* stand-ins for IDirectSound8, IDirectSoundBuffer8 and IDirectSoundNotify */
static HRESULT __stdcall f_ok1(void *self) { (void)self; return 0; }
static HRESULT __stdcall f_ok2(void *self, DWORD a) { (void)self; (void)a; return 0; }
static HRESULT __stdcall f_ok3(void *self, DWORD a, DWORD b) { (void)self; (void)a; (void)b; return 0; }
static HRESULT __stdcall f_ok4(void *self, DWORD a, DWORD b, DWORD c) { (void)self; (void)a; (void)b; (void)c; return 0; }
static void *buf_vtbl[24], *ds_vtbl[12], *nt_vtbl[4];
static void *fake_buf[1] = { buf_vtbl }, *fake_ds[1] = { ds_vtbl }, *fake_nt[1] = { nt_vtbl };
static HRESULT __stdcall f_CreateSoundBuffer(void *self, void *desc, void **pp, void *unk)
{
    (void)self; (void)desc; (void)unk;
    *pp = fake_buf;
    return 0;
}
static HRESULT __stdcall f_QI(void *self, void *iid, void **pp) { (void)self; (void)iid; *pp = fake_nt; return 0; }
static void f_trap(void) { fprintf(stderr, "unexpected import or method called\n"); exit(3); }

static uint32_t thiscall3(uint32_t fn, uint32_t self, uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t r;
    __asm__ volatile("pushl %4\n\tpushl %3\n\tpushl %2\n\tmovl %1, %%ecx\n\tcall *%5\n\t"
                     : "=a"(r) : "r"(self), "r"(a), "r"(b), "r"(c), "r"(fn) : "ecx", "edx", "memory", "cc");
    return r;
}
static uint32_t thiscall1(uint32_t fn, uint32_t self, uint32_t a)
{
    uint32_t r;
    __asm__ volatile("pushl %2\n\tmovl %1, %%ecx\n\tcall *%3\n\t" : "=a"(r) : "r"(self), "r"(a), "r"(fn) : "ecx", "edx", "memory", "cc");
    return r;
}

static void load_pristine(const uint8_t *in, uint8_t *img)
{
    uint32_t pe = *(uint32_t *)(in + 0x3c);
    uint16_t nsec = *(uint16_t *)(in + pe + 6), opt = *(uint16_t *)(in + pe + 20);
    const uint8_t *sec = in + pe + 24 + opt;
    for (int i = 0; i < nsec; i++, sec += 40) {
        uint32_t va = *(uint32_t *)(sec + 12), raw = *(uint32_t *)(sec + 16), ptr = *(uint32_t *)(sec + 20);
        if (va < 0x1000u || 0x400000u + va + raw > 0x00A63000u) continue; /* .new00 lies above; nothing here uses it */
        memcpy(img + va, in + ptr, raw);
    }
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: mp3_oracle init|refill IN OUT, or stream EXE ARCHIVE OFFSET SIZE N OUT\n"); return 2; }
    uint8_t *img = (uint8_t *)0x00400000u;
    if ((uintptr_t)game_image != 0x00401000u) { fprintf(stderr, "link error: .gm at %p\n", (void *)game_image); return 2; }
    DWORD old;
    VirtualProtect(game_image, sizeof game_image, PAGE_EXECUTE_READWRITE, &old);
    out = fopen(argv[argc - 1], "wb");
    if (!out) { perror(argv[3]); return 2; }
    unsigned short cw = 0x027F; /* a fresh thread's control word, as the streamer has */
    __asm__ volatile("fldcw %0" : : "m"(cw));
    size_t n;
    uint8_t *in = slurp(argv[2], &n);
    if (strcmp(argv[1], "stream") == 0 && argc == 8) {
        load_pristine(in, img);
        /* the IAT: every slot traps, except the Win32 calls the BGM set-up and refill make */
        for (uint32_t a = 0x00473000u; a < 0x004732b0u; a += 4) *(void **)(uintptr_t)a = (void *)f_trap;
        HMODULE k = GetModuleHandleA("kernel32.dll"), u = LoadLibraryA("user32.dll");
        static const struct { uint32_t slot; int user; const char *name; } bind[] = {
            { 0x47304c, 0, "GetSystemInfo" }, { 0x473070, 0, "CreateFileMappingA" }, { 0x47306c, 0, "MapViewOfFile" },
            { 0x47307c, 0, "UnmapViewOfFile" }, { 0x473160, 0, "CloseHandle" }, { 0x473074, 0, "CreateEventA" },
            { 0x473064, 0, "GlobalAlloc" }, { 0x47305c, 0, "GlobalFree" }, { 0x4730f0, 0, "WaitForSingleObject" },
            { 0x4730f4, 0, "Sleep" }, { 0x47322c, 1, "MessageBoxA" },
        };
        for (size_t i = 0; i < sizeof bind / sizeof bind[0]; i++)
            *(void **)(uintptr_t)bind[i].slot = (void *)GetProcAddress(bind[i].user ? u : k, bind[i].name);
        for (int i = 0; i < 24; i++) buf_vtbl[i] = (void *)f_trap;
        for (int i = 0; i < 12; i++) ds_vtbl[i] = (void *)f_trap;
        for (int i = 0; i < 4; i++) nt_vtbl[i] = (void *)f_trap;
        buf_vtbl[0] = (void *)f_QI; buf_vtbl[2] = (void *)f_ok1; buf_vtbl[11] = (void *)f_Lock; buf_vtbl[12] = (void *)f_ok4;
        buf_vtbl[13] = (void *)f_ok2; buf_vtbl[15] = (void *)f_ok2; buf_vtbl[18] = (void *)f_ok1; buf_vtbl[19] = (void *)f_Unlock;
        ds_vtbl[2] = (void *)f_ok1; ds_vtbl[3] = (void *)f_CreateSoundBuffer;
        nt_vtbl[2] = (void *)f_ok1; nt_vtbl[3] = (void *)f_ok3;
        *(void **)0x006960a0u = fake_ds;
        ((void (*)(void))0x00453950u)();   /* the BGM object's constructor (a CRT initializer) */
        *(uint32_t *)0x00a4cd58u = 1;      /* loop, as FUN_00453ab0(1) sets it */
        const uint32_t obj = 0xa4cb90u;
        HANDLE h = CreateFileA(argv[3], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot open %s\n", argv[3]); return 2; }
        uint32_t off = (uint32_t)strtoul(argv[4], NULL, 0), size = (uint32_t)strtoul(argv[5], NULL, 0), nref = (uint32_t)atoi(argv[6]);
        uint32_t r = thiscall3(0x0041a1a0u, obj, (uint32_t)(uintptr_t)h, size, off);
        fprintf(stderr, "FUN_0041a1a0 -> %u; buffer bytes %u\n", r, *(uint32_t *)(obj + 0x34));
        if (!r) return 3;
        thiscall1(0x0041a270u, obj, *(uint32_t *)(obj + 0x34));
        for (uint32_t i = 0; i < 2 + nref; i++) thiscall3(0x0041ada0u, obj, i & 1, obj, 0);
    } else if (strcmp(argv[1], "init") == 0) {
        load_pristine(in, img);
        ((void (*)(void))0x0045f5d0u)();
        fwrite((void *)0x00476000u, 1, 0x00A63000u - 0x00476000u, out);
    } else if (strcmp(argv[1], "refill") == 0) {
        if (n < 8 || memcmp(in, "MBRSNAP1", 8)) { fprintf(stderr, "not a snapshot\n"); return 2; }
        size_t p = 8;
        uint32_t half = 0, obj = 0xa4cb90u;
        while (p + 8 <= n) {
            uint32_t a = *(uint32_t *)(in + p), len = *(uint32_t *)(in + p + 4);
            p += 8;
            if (a == 0) { half = *(uint32_t *)(in + p); p += len; continue; }
            if (a == 0x00400000u) { /* the image: skip the header page, which is this program's own */
                memcpy((void *)0x00401000u, in + p + 0x1000, len - 0x1000);
            } else if ((a == 0x01000000u && (uintptr_t)game_heap == a && len <= sizeof game_heap) ||
                       (a == 0x17000000u && (uintptr_t)game_arena == a && len <= sizeof game_arena)) {
                memcpy((void *)(uintptr_t)a, in + p, len);
            } else {
                fixed(a, len);
                memcpy((void *)(uintptr_t)a, in + p, len);
            }
            p += len;
        }
        for (int i = 0; i < 24; i++) vtbl[i] = (void *)f_other;
        vtbl[11] = (void *)f_Lock;   /* +0x2c */
        vtbl[19] = (void *)f_Unlock; /* +0x4c */
        *(void **)0x00696090u = fake_obj;
        fprintf(stderr, "refill half %u\n", half);
        __asm__ volatile("pushl $0\n\tpushl %1\n\tpushl %0\n\tmovl %1, %%ecx\n\tcall *%2\n\t"
                         : : "r"(half), "r"(obj), "r"(0x0041ada0u) : "eax", "ecx", "edx", "memory", "cc");
    } else {
        return 2;
    }
    fclose(out);
    return 0;
}
