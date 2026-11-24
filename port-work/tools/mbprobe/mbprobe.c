/*
 * mbprobe: Phase 0 reference probe for MELTY BLOOD ReACT (English v2.0 exe,
 * SHA-256 2dbfbf2fc32042cc...). It is built as a stand-in dinput8.dll placed next
 * to mbr.exe and loaded by Wine with WINEDLLOVERRIDES="dinput8=n,b".
 *
 * What it does (all in memory; mbr.exe on disk is never modified):
 *   - forwards DirectInput8Create and the COM exports to the system dinput8.dll;
 *   - optionally auto-confirms the "Startup Menu" launcher (dialog 101), choosing
 *     windowed mode and 16-bit color;
 *   - redirects the 3 calls to the frame limiter FUN_0040f8a0 (at 0x44680c,
 *     0x446823, 0x44682e) through a register-preserving stub, so it runs once per
 *     presented frame, before the original function;
 *   - per frame: logs frame number, elapsed ms, limiter mode, FPU control word and
 *     (optionally) a hash of the game's .data section;
 *   - dumps the D3D render target to a 24-bit BMP on chosen frames;
 *   - plays a frame-indexed keyboard script into the game's DirectInput keyboard,
 *     on top of the real keyboard (see load_input_script for the format);
 *   - can end the process after a given frame.
 *
 * Settings come from environment variables (Wine passes the Unix environment):
 *   MBPROBE_OUT        output folder (default: .\probe_out next to mbr.exe)
 *   MBPROBE_AUTO_OK    1 = auto-confirm the launcher (default 1)
 *   MBPROBE_FULLSCREEN 1 = pick full screen in the launcher (default 0 = windowed)
 *   MBPROBE_LAUNCHER   comma-separated control IDs of the launcher (dialog 101) to click
 *                      instead of the default "windowed (or MBPROBE_FULLSCREEN), 16-bit"
 *                      pair, e.g. 1002,1004 (windowed, 32-bit color). See
 *                      recompiler/PROGRESS-settings.md for every control.
 *   MBPROBE_DETAIL     comma-separated control IDs to click in "Detailed configuration"
 *                      (dialog 106), e.g. 1041,1044,1053; "-" opens it and clicks nothing.
 *                      When set (or with MBPROBE_DETAIL_SPEED), the probe opens dialog 106
 *                      from the launcher, clicks these, sets the game speed, confirms it
 *                      with OK, then confirms the launcher
 *   MBPROBE_DETAIL_SPEED  game speed typed into dialog 106's "Game speed (1-1000)" field
 *   MBPROBE_DUMP_EVERY dump the render target every N frames (default 0 = off)
 *   MBPROBE_DUMP_AT    comma-separated frame numbers to dump
 *   MBPROBE_HASH       1 = hash .data each frame in 256 KB chunks, 2 = only while the game
 *                      is in replay playback mode (byte at 0x78b605 == 1), 3 = while it
 *                      is recording or playing back (byte != 0); default 0
 *   MBPROBE_HASH_RANGES  hash these pieces instead of all of .data: comma-separated
 *                      start:len[:granularity], e.g. 0x7bfeec:0x29c0,0x7b6000:0x40000:0x1000
 *   MBPROBE_HASH_MASK  comma-separated start:len byte ranges zeroed before hashing the
 *                      MBPROBE_HASH_RANGES pieces (e.g. runtime-allocated ID fields)
 *   MBPROBE_STATESET   Windows path of a state-set file adding hash ranges and masks, one
 *                      per line: "range START LEN [GRAN]" or "mask START LEN [STRIDE COUNT]"
 *                      (a strided mask repeats COUNT times, STRIDE bytes apart); '#' starts a
 *                      comment (see port-work/tools/stateset/). Up to 256 ranges and 256 masks
 *                      in total with the two variables above.
 *   MBPROBE_WATCH      up to 8 comma-separated ADDR:SIZE (SIZE 1, 2 or 4): logged as
 *                      decimal columns w<addr> after the scene column of frames.log, e.g.
 *                      0x88babc:4 (replay tick), 0xa47354:1 (round index)
 *   MBPROBE_PAGES      page size (e.g. 0x1000): also write pages.log, the same format as
 *                      frames.log but hashing all of .data in pieces of this size (with the
 *                      masks applied), whenever frames.log rows are hashed. For state
 *                      surveys (tools/classify_pieces.py); large, never committed.
 *   MBPROBE_FPU_PC     24, 53 or 64: right after the game's IDirect3D7::CreateDevice
 *                      succeeds, set the x87 precision control of the calling thread to this
 *                      (rounding to nearest, exception masks kept), as Direct3D 7 on Windows
 *                      does for an application without DDSCL_FPUPRESERVE. From then on the
 *                      word is checked at every frame boundary and set again if anything
 *                      changed it (logged). Default: unset = leave Wine's behaviour alone
 *                      (the CRT's 0x027F, 53-bit, stays in force).
 *   MBPROBE_EXIT_AT    quit after this frame (default 0 = never)
 *   MBPROBE_INPUT      Windows path of a keyboard script (default: none)
 *
 * Default keyboard bindings (table at 0x47c27c, 15 bytes per player):
 *   P1: arrows; buttons N M COMMA PERIOD J K L
 *   P2: T(up) G(down) F(left) H(right); buttons Z X C V A S D
 * Which game button each key slot drives comes from cfg.cfg.
 */
#define COBJMACROS
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---- addresses in the English v2.0 mbr.exe (see BROWSER_PORT_PLAN.md §2.1, §6) ---- */
#define ADDR_LIMITER        0x0040f8a0u
#define ADDR_D3DDEVICE7_PTR 0x00642fb0u  /* IDirect3DDevice7* */
#define DATA_START          0x00476000u  /* .data VA */
#define DATA_END            0x00a5e41cu  /* .data VA + VirtualSize */
#define HASH_CHUNK          0x40000u     /* 256 KB: 24 chunk hashes per frame */
#define ADDR_REPLAY_MODE    0x0078b605u  /* byte: 0 off, 1 replay playback, 2 recording (VS HUMAN/COM) */
#define ADDR_SCENE          0x007cae0cu  /* byte: main-loop scene (FUN_00446040 switch; 5 = win screen) */
static const uint32_t limiter_call_sites[3] = { 0x0044680cu, 0x00446823u, 0x0044682eu };
static const uint8_t expected_image_sig[5] = { 0xe8, 0x8f, 0x90, 0xfc, 0xff }; /* call at 0x44680c */

/* ---- forwarding to the real dinput8 ---- */
typedef HRESULT (WINAPI *PFN_DI8Create)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);
typedef HRESULT (WINAPI *PFN_GetClassObject)(REFCLSID, REFIID, LPVOID *);
typedef HRESULT (WINAPI *PFN_Void)(void);
static HMODULE real_dinput8;

static FARPROC real_proc(const char *name)
{
    if (!real_dinput8) {
        char path[MAX_PATH];
        UINT n = GetSystemDirectoryA(path, MAX_PATH);
        if (n == 0 || n > MAX_PATH - 16) return NULL;
        strcat(path, "\\dinput8.dll");
        real_dinput8 = LoadLibraryA(path);
        if (!real_dinput8) return NULL;
    }
    return GetProcAddress(real_dinput8, name);
}

static void logf_main(const char *fmt, ...);

/* ---- scripted keyboard input ----
 * The game polls the DirectInput keyboard once per frame with GetDeviceState(256)
 * (FUN_00418970). The probe swaps in a private copy of two vtables:
 *   IDirectInput8::CreateDevice (slot 3): the keyboard device it returns gets ...
 *   IDirectInputDevice8::GetDeviceState (slot 9): real state OR scripted keys.
 * Only these two objects are affected; the real keyboard keeps working. If the real
 * call fails because the Wine window is not focused (input lost / not acquired), the
 * buffer is cleared and the scripted keys are still delivered, so runs work while
 * the window is in the background. */
static uint8_t inj_keys[256];
static void **di8_vtbl_copy, **kbd_vtbl_copy;
static void *orig_CreateDevice, *orig_GetDeviceState;
static const GUID guid_sys_keyboard = { 0x6f1d2b61, 0xd5a0, 0x11cf, { 0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static unsigned kbd_poll_failures;

typedef HRESULT (WINAPI *PFN_GetDeviceState)(void *, DWORD, LPVOID);
typedef HRESULT (WINAPI *PFN_CreateDevice)(void *, REFGUID, void **, LPUNKNOWN);

static HRESULT WINAPI hook_GetDeviceState(void *dev, DWORD cb, LPVOID data)
{
    HRESULT hr = ((PFN_GetDeviceState)orig_GetDeviceState)(dev, cb, data);
    if (cb != 256 || !data) return hr;
    if (FAILED(hr)) {
        memset(data, 0, 256);
        if (kbd_poll_failures++ == 0) logf_main("keyboard GetDeviceState failed (%08lx, window not focused?); delivering scripted keys only", hr);
        hr = S_OK; /* DI_OK */
    }
    uint8_t *state = data;
    for (int k = 0; k < 256; k++)
        if (inj_keys[k]) state[k] |= 0x80;
    return hr;
}

static void **swap_vtable(void *obj, int slots, int slot, void *hook, void **orig)
{
    void **old = *(void ***)obj;
    void **copy = malloc(sizeof(void *) * slots);
    if (!copy) return NULL;
    memcpy(copy, old, sizeof(void *) * slots);
    *orig = old[slot];
    copy[slot] = hook;
    *(void ***)obj = copy;
    return copy;
}

static HRESULT WINAPI hook_CreateDevice(void *di, REFGUID guid, void **dev, LPUNKNOWN outer)
{
    HRESULT hr = ((PFN_CreateDevice)orig_CreateDevice)(di, guid, dev, outer);
    if (SUCCEEDED(hr) && dev && *dev && IsEqualGUID(guid, &guid_sys_keyboard)) {
        if (!kbd_vtbl_copy) {
            /* IDirectInputDevice8A has 32 methods; GetDeviceState is slot 9 (+0x24). */
            kbd_vtbl_copy = swap_vtable(*dev, 32, 9, (void *)hook_GetDeviceState, &orig_GetDeviceState);
        } else {
            *(void ***)*dev = kbd_vtbl_copy;
        }
        logf_main("keyboard device %p wrapped for scripted input", *dev);
    }
    return hr;
}

HRESULT WINAPI DirectInput8Create(HINSTANCE h, DWORD ver, REFIID riid, LPVOID *out, LPUNKNOWN outer)
{
    PFN_DI8Create f = (PFN_DI8Create)real_proc("DirectInput8Create");
    if (!f) return E_FAIL;
    HRESULT hr = f(h, ver, riid, out, outer);
    if (SUCCEEDED(hr) && out && *out) {
        if (!di8_vtbl_copy) {
            /* IDirectInput8A has 11 methods; CreateDevice is slot 3 (+0x0c). */
            di8_vtbl_copy = swap_vtable(*out, 11, 3, (void *)hook_CreateDevice, &orig_CreateDevice);
        } else {
            *(void ***)*out = di8_vtbl_copy;
        }
        logf_main("DirectInput8Create(version %#lx) wrapped", ver);
    }
    return hr;
}

/* Script file (MBPROBE_INPUT): one line per step, '#' starts a comment. Steps run in
 * order; each runs at its frame, either absolute or +N frames after the previous step.
 *   <frame> press KEY [hold]          key down for `hold` frames (default 6), then up
 *   <frame> down KEY / up KEY         explicit key state
 *   <frame> dump                      save the render target as a BMP
 *   <frame> exit                      end the process
 *   <frame> dumpmem ADDR LEN          save LEN bytes of game memory from ADDR (inside the
 *                                     exe image) to mem_<frame>_<ADDR>.bin
 *   <frame> waitfor ADDR VALUE [max]  from <frame>, wait until the byte at ADDR (inside
 *                                     the exe image) equals VALUE; following +N steps
 *                                     count from the frame it matched. If `max` frames
 *                                     pass first, the run ends (logged as a timeout).
 *                                     ADDR:2 or ADDR:4 compares a 16- or 32-bit value;
 *                                     VALUE written !V waits until the value is not V.
 *   <frame> waitfor ADDR VALUE max skip  as above, but on timeout carry on with the next
 *                                     step instead of ending the run.
 *   <frame> guard ADDR VALUE          from <frame>, while the value at ADDR (ADDR:2/:4 as
 *                                     for waitfor) still equals VALUE, run the following
 *                                     steps normally; once it differs, skip ahead to the
 *                                     next waitfor (releasing scripted keys). Used to stop
 *                                     a round's inputs when the round ends. Up to 4 guards
 *                                     can be on at once (all must hold); a waitfor ends
 *                                     them.
 * KEY is a DirectInput key name (A-Z, 0-9, UP DOWN LEFT RIGHT, RETURN, ESCAPE, SPACE,
 * TAB, BACK, LSHIFT, RSHIFT, LCTRL, RCTRL, LALT, F1-F12, NUM0-NUM9, COMMA, PERIOD,
 * SLASH, SEMICOLON, MINUS, EQUALS) or a hex scancode such as 0x1c.
 * Useful byte: 0x7cae0c is the main-loop scene (5 = win screen, FUN_00413610). */
enum { OP_DOWN, OP_UP, OP_PRESS, OP_DUMP, OP_EXIT, OP_WAITFOR, OP_DUMPMEM, OP_GUARD };
struct script_line {
    int op, rel, key, lineno, size, negate, skip_on_timeout;
    unsigned n, hold, timeout;
    uint32_t addr, value;
};
static struct script_line *script;
static int script_n, script_cap, script_pc;
static unsigned script_anchor, waitfor_since;
static struct script_line *guards[4];   /* active guard steps */
static int guards_n;

static uint32_t read_value(const struct script_line *l)
{
    return l->size == 4 ? *(volatile uint32_t *)(uintptr_t)l->addr
         : l->size == 2 ? *(volatile uint16_t *)(uintptr_t)l->addr
         : *(volatile uint8_t *)(uintptr_t)l->addr;
}
static unsigned frame_no; /* frames seen by the limiter hook (defined below) */
static struct { int key; unsigned frame; } releases[64];
static int releases_n;

static int key_code(const char *name)
{
    static const struct { const char *n; int k; } named[] = {
        {"ESCAPE",0x01},{"ESC",0x01},{"MINUS",0x0C},{"EQUALS",0x0D},{"BACK",0x0E},{"TAB",0x0F},
        {"RETURN",0x1C},{"ENTER",0x1C},{"LCTRL",0x1D},{"SEMICOLON",0x27},{"LSHIFT",0x2A},
        {"COMMA",0x33},{"PERIOD",0x34},{"SLASH",0x35},{"RSHIFT",0x36},{"LALT",0x38},{"SPACE",0x39},
        {"NUM7",0x47},{"NUM8",0x48},{"NUM9",0x49},{"NUM4",0x4B},{"NUM5",0x4C},{"NUM6",0x4D},
        {"NUM1",0x4F},{"NUM2",0x50},{"NUM3",0x51},{"NUM0",0x52},{"RCTRL",0x9D},
        {"UP",0xC8},{"LEFT",0xCB},{"RIGHT",0xCD},{"DOWN",0xD0},
    };
    static const char *row1 = "QWERTYUIOP", *row2 = "ASDFGHJKL", *row3 = "ZXCVBNM", *digits = "1234567890";
    if (name[0] == '0' && (name[1] == 'x' || name[1] == 'X')) return (int)strtol(name, NULL, 16) & 0xff;
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (_stricmp(name, named[i].n) == 0) return named[i].k;
    if ((name[0] == 'F' || name[0] == 'f') && name[1] >= '1' && name[1] <= '9') {
        int n = atoi(name + 1);
        if (n >= 1 && n <= 10) return 0x3B + n - 1;
        if (n == 11) return 0x57;
        if (n == 12) return 0x58;
    }
    if (name[1] == 0) {
        char c = (char)toupper((unsigned char)name[0]);
        const char *p;
        if ((p = strchr(row1, c)) && c) return 0x10 + (int)(p - row1);
        if ((p = strchr(row2, c)) && c) return 0x1E + (int)(p - row2);
        if ((p = strchr(row3, c)) && c) return 0x2C + (int)(p - row3);
        if ((p = strchr(digits, c)) && c) return 0x02 + (int)(p - digits);
    }
    return -1;
}

static void add_line(struct script_line l)
{
    if (script_n == script_cap) {
        int cap = script_cap ? script_cap * 2 : 64;
        struct script_line *n = realloc(script, sizeof *n * cap);
        if (!n) return;
        script = n;
        script_cap = cap;
    }
    script[script_n++] = l;
}

static void load_input_script(void)
{
    char path[MAX_PATH], line[256];
    DWORD n = GetEnvironmentVariableA("MBPROBE_INPUT", path, sizeof path);
    if (!n || n >= sizeof path) return;
    FILE *f = fopen(path, "r");
    if (!f) { logf_main("input script %s not found", path); return; }
    int lineno = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char fr[32] = "", act[32] = "", a1[32] = "", a2[32] = "", a3[32] = "", a4[32] = "";
        if (sscanf(line, "%31s %31s %31s %31s %31s %31s", fr, act, a1, a2, a3, a4) < 2) continue;
        struct script_line l = { 0 };
        l.lineno = lineno;
        l.rel = fr[0] == '+';
        l.n = (unsigned)strtoul(fr + l.rel, NULL, 10);
        if (!_stricmp(act, "dump")) l.op = OP_DUMP;
        else if (!_stricmp(act, "exit")) l.op = OP_EXIT;
        else if (!_stricmp(act, "dumpmem")) {
            l.op = OP_DUMPMEM;
            l.addr = (uint32_t)strtoul(a1, NULL, 0);
            l.value = (uint32_t)strtoul(a2, NULL, 0);
            if (l.addr < 0x400000u || !l.value || l.addr + l.value > 0xa63000u) {
                logf_main("input script line %d: dumpmem needs a range inside the exe image", lineno);
                continue;
            }
        }
        else if (!_stricmp(act, "waitfor") || !_stricmp(act, "guard")) {
            l.op = _stricmp(act, "guard") ? OP_WAITFOR : OP_GUARD;
            char *colon = strchr(a1, ':');
            l.size = colon ? atoi(colon + 1) : 1;
            if (l.size != 2 && l.size != 4) l.size = 1;
            l.addr = (uint32_t)strtoul(a1, NULL, 0);
            l.negate = a2[0] == '!';
            l.value = (uint32_t)strtoul(a2 + l.negate, NULL, 0);
            if (l.size == 1) l.value &= 0xff;
            if (l.size == 2) l.value &= 0xffff;
            l.timeout = a3[0] ? (unsigned)strtoul(a3, NULL, 10) : 0;
            l.skip_on_timeout = !_stricmp(a4, "skip");
            if (l.addr < 0x400000u || l.addr >= 0xa63000u || !a2[0]) {
                logf_main("input script line %d: %s needs an address inside the exe image and a value", lineno, act);
                continue;
            }
        } else {
            l.key = key_code(a1);
            if (l.key < 0) { logf_main("input script line %d: unknown key '%s'", lineno, a1); continue; }
            if (!_stricmp(act, "down")) l.op = OP_DOWN;
            else if (!_stricmp(act, "up")) l.op = OP_UP;
            else if (!_stricmp(act, "press")) {
                l.op = OP_PRESS;
                l.hold = a2[0] ? (unsigned)strtoul(a2, NULL, 10) : 6;
                if (!l.hold) l.hold = 1;
            } else { logf_main("input script line %d: unknown action '%s'", lineno, act); continue; }
        }
        add_line(l);
    }
    fclose(f);
    logf_main("input script %s: %d steps", path, script_n);
}

static void end_run(const char *why, int dump);
static void dump_memory(uint32_t addr, uint32_t len);

/* Runs due script steps for this frame; returns 1 if a dump was requested. Key changes
 * take effect from the game's next keyboard poll. */
static int run_script(void)
{
    int dump = 0;
    for (int i = 0; i < releases_n;) {
        if (releases[i].frame <= frame_no) {
            inj_keys[releases[i].key] = 0;
            logf_main("frame %u: key %#04x up", frame_no, releases[i].key);
            releases[i] = releases[--releases_n];
        } else i++;
    }
    for (int g = 0; g < guards_n; g++) {
        struct script_line *gl = guards[g];
        if ((read_value(gl) == gl->value) != gl->negate) continue;
        int from = script_pc;
        while (script_pc < script_n && script[script_pc].op != OP_WAITFOR) script_pc++;
        memset(inj_keys, 0, sizeof inj_keys);
        releases_n = 0;
        logf_main("frame %u: guard at line %d no longer holds (value %lu); skipped %d steps, keys released",
                  frame_no, gl->lineno, (unsigned long)read_value(gl), script_pc - from);
        guards_n = 0;
        script_anchor = frame_no;
        break;
    }
    while (script_pc < script_n) {
        struct script_line *l = &script[script_pc];
        unsigned target = l->rel ? script_anchor + l->n : l->n;
        if (target > frame_no) break;
        if (l->op == OP_WAITFOR) {
            if (!waitfor_since) {
                waitfor_since = frame_no;
                logf_main("frame %u: waiting for %d-byte value at %#lx == %lu (line %d)", frame_no,
                          l->size, (unsigned long)l->addr, (unsigned long)l->value, l->lineno);
            }
            guards_n = 0;
            if ((read_value(l) == l->value) != l->negate) {
                logf_main("frame %u: condition met after %u frames", frame_no, frame_no - waitfor_since);
                script_anchor = frame_no;
                waitfor_since = 0;
                script_pc++;
                continue;
            }
            if (l->timeout && frame_no - waitfor_since >= l->timeout) {
                if (!l->skip_on_timeout) end_run("waitfor timed out", dump);
                logf_main("frame %u: waitfor at line %d timed out; carrying on", frame_no, l->lineno);
                script_anchor = frame_no;
                waitfor_since = 0;
                script_pc++;
                continue;
            }
            break;
        }
        script_anchor = target;
        switch (l->op) {
        case OP_DOWN: inj_keys[l->key] = 1; logf_main("frame %u: key %#04x down", frame_no, l->key); break;
        case OP_UP:   inj_keys[l->key] = 0; logf_main("frame %u: key %#04x up", frame_no, l->key); break;
        case OP_PRESS:
            inj_keys[l->key] = 1;
            logf_main("frame %u: key %#04x down", frame_no, l->key);
            if (releases_n < 64) {
                releases[releases_n].key = l->key;
                releases[releases_n].frame = frame_no + l->hold;
                releases_n++;
            }
            break;
        case OP_DUMP: dump = 1; break;
        case OP_DUMPMEM: dump_memory(l->addr, l->value); break;
        case OP_EXIT: end_run("script exit", dump); break;
        case OP_GUARD:
            if (guards_n < 4) guards[guards_n++] = l;
            logf_main("frame %u: guard on: %d-byte value at %#lx == %lu (line %d), now %lu", frame_no, l->size,
                      (unsigned long)l->addr, (unsigned long)l->value, l->lineno, (unsigned long)read_value(l));
            break;
        }
        script_pc++;
    }
    return dump;
}

/* ---- settings and logging ---- */
static char out_dir[MAX_PATH];
static FILE *log_main, *log_frames, *log_pages;
static uint32_t cfg_pages;
static struct { uint32_t addr; int size; } watches[8];
static int watches_n;
static char cfg_launcher[256], cfg_detail[256];
static int cfg_detail_speed = -1;
static int cfg_auto_ok = 1, cfg_fullscreen = 0, cfg_dump_every = 0, cfg_hash = 0, cfg_fpu_pc = 0;
static unsigned cfg_exit_at = 0;
static unsigned dump_at[64];
static int dump_at_n = 0;
static DWORD t0;
/* Hash ranges: each entry hashes [start, start+len) in pieces of `gran` bytes. */
#define MAX_RANGES 256
static struct { uint32_t start, len, gran; } hash_ranges[MAX_RANGES];
static int hash_ranges_n;
/* Byte ranges zeroed (in a copy) before hashing, e.g. runtime-allocated ID fields. */
static struct { uint32_t start, len, stride, count; } hash_masks[MAX_RANGES];
static int hash_masks_n;

static int env_int(const char *name, int def)
{
    char buf[64];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof buf);
    return (n && n < sizeof buf) ? atoi(buf) : def;
}

static void logf_main(const char *fmt, ...)
{
    if (!log_main) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(log_main, "[%8lu ms] ", (unsigned long)(GetTickCount() - t0));
    vfprintf(log_main, fmt, ap);
    fputc('\n', log_main);
    fflush(log_main);
    va_end(ap);
}

/* "START<sep>LEN[<sep>GRAN]": a hashed range inside the exe image. */
static void add_range(char *tok, char sep)
{
    char *end;
    uint32_t st = (uint32_t)strtoul(tok, &end, 0), ln = 0, gr = 0;
    while (*end == sep || *end == ' ' || *end == '\t') end++;
    ln = (uint32_t)strtoul(end, &end, 0);
    while (*end == sep || *end == ' ' || *end == '\t') end++;
    gr = *end ? (uint32_t)strtoul(end, NULL, 0) : ln;
    if (!gr) gr = ln;
    if (hash_ranges_n >= MAX_RANGES || st < 0x400000u || st + ln > 0xa63000u || !ln) return; /* exe image only */
    hash_ranges[hash_ranges_n].start = st;
    hash_ranges[hash_ranges_n].len = ln;
    hash_ranges[hash_ranges_n].gran = gr;
    hash_ranges_n++;
}

static void add_mask(char *tok, char sep)
{
    char *end;
    uint32_t st = (uint32_t)strtoul(tok, &end, 0), ln, stride = 0, count = 1;
    while (*end == sep || *end == ' ' || *end == '\t') end++;
    ln = (uint32_t)strtoul(end, &end, 0);
    while (*end == sep || *end == ' ' || *end == '\t') end++;
    if (*end >= '0' && *end <= '9') {
        stride = (uint32_t)strtoul(end, &end, 0);
        while (*end == sep || *end == ' ' || *end == '\t') end++;
        count = (uint32_t)strtoul(end, NULL, 0);
    }
    if (hash_masks_n >= MAX_RANGES || !ln || !count) return;
    if (!stride) { stride = ln; count = 1; }
    hash_masks[hash_masks_n].start = st;
    hash_masks[hash_masks_n].len = ln;
    hash_masks[hash_masks_n].stride = stride;
    hash_masks[hash_masks_n].count = count;
    hash_masks_n++;
}

static char stateset_path[MAX_PATH];

/* State-set file: "range START LEN [GRAN]" / "mask START LEN" lines, '#' comments. */
static void load_stateset(const char *path)
{
    char line[512];
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (!strncmp(p, "range", 5) && (p[5] == ' ' || p[5] == '\t')) add_range(p + 6, ' ');
        else if (!strncmp(p, "mask", 4) && (p[4] == ' ' || p[4] == '\t')) add_mask(p + 5, ' ');
    }
    fclose(f);
}

static void load_settings(void)
{
    char buf[4096];
    DWORD n = GetEnvironmentVariableA("MBPROBE_OUT", out_dir, sizeof out_dir);
    if (!n || n >= sizeof out_dir) {
        GetModuleFileNameA(NULL, out_dir, sizeof out_dir);
        char *slash = strrchr(out_dir, '\\');
        if (slash) slash[1] = 0;
        strcat(out_dir, "probe_out");
    }
    CreateDirectoryA(out_dir, NULL);
    cfg_auto_ok = env_int("MBPROBE_AUTO_OK", 1);
    cfg_fullscreen = env_int("MBPROBE_FULLSCREEN", 0);
    n = GetEnvironmentVariableA("MBPROBE_LAUNCHER", cfg_launcher, sizeof cfg_launcher);
    if (!n || n >= sizeof cfg_launcher) cfg_launcher[0] = 0;
    n = GetEnvironmentVariableA("MBPROBE_DETAIL", cfg_detail, sizeof cfg_detail);
    if (!n || n >= sizeof cfg_detail) cfg_detail[0] = 0;
    cfg_detail_speed = env_int("MBPROBE_DETAIL_SPEED", -1);
    cfg_dump_every = env_int("MBPROBE_DUMP_EVERY", 0);
    cfg_hash = env_int("MBPROBE_HASH", 0);
    cfg_exit_at = (unsigned)env_int("MBPROBE_EXIT_AT", 0);
    n = GetEnvironmentVariableA("MBPROBE_HASH_RANGES", buf, sizeof buf);
    if (n && n < sizeof buf)
        for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ","))
            add_range(tok, ':');
    n = GetEnvironmentVariableA("MBPROBE_HASH_MASK", buf, sizeof buf);
    if (n && n < sizeof buf)
        for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ","))
            add_mask(tok, ':');
    n = GetEnvironmentVariableA("MBPROBE_STATESET", stateset_path, sizeof stateset_path);
    if (n && n < sizeof stateset_path) load_stateset(stateset_path);
    else stateset_path[0] = 0;
    cfg_fpu_pc = env_int("MBPROBE_FPU_PC", 0);
    n = GetEnvironmentVariableA("MBPROBE_WATCH", buf, sizeof buf);
    if (n && n < sizeof buf)
        for (char *tok = strtok(buf, ","); tok && watches_n < 8; tok = strtok(NULL, ",")) {
            char *c = strchr(tok, ':');
            uint32_t a = (uint32_t)strtoul(tok, NULL, 0);
            int sz = c ? atoi(c + 1) : 1;
            if (sz != 2 && sz != 4) sz = 1;
            if (a < 0x400000u || a + sz > 0xa63000u) continue;
            watches[watches_n].addr = a;
            watches[watches_n].size = sz;
            watches_n++;
        }
    n = GetEnvironmentVariableA("MBPROBE_PAGES", buf, sizeof buf);
    cfg_pages = (n && n < sizeof buf) ? (uint32_t)strtoul(buf, NULL, 0) : 0;
    n = GetEnvironmentVariableA("MBPROBE_DUMP_AT", buf, sizeof buf);
    if (n && n < sizeof buf) {
        for (char *tok = strtok(buf, ","); tok && dump_at_n < 64; tok = strtok(NULL, ","))
            dump_at[dump_at_n++] = (unsigned)strtoul(tok, NULL, 10);
    }
}

/* ---- render-target dump to BMP ---- */
static int mask_shift(DWORD m) { int s = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; s++; } return s; }
static int mask_bits(DWORD m) { int b = 0; while (m) { b += m & 1; m >>= 1; } return b; }
static uint8_t chan8(DWORD px, DWORD m)
{
    if (!m) return 0;
    int s = mask_shift(m), b = mask_bits(m);
    DWORD v = (px & m) >> s, maxv = (1u << b) - 1;
    return (uint8_t)((v * 255 + maxv / 2) / maxv);
}

static void dump_render_target(unsigned frame)
{
    IDirect3DDevice7 *dev = *(IDirect3DDevice7 **)ADDR_D3DDEVICE7_PTR;
    IDirectDrawSurface7 *rt = NULL;
    DDSURFACEDESC2 sd;
    HRESULT hr;
    if (!dev) { logf_main("frame %u: no D3D device yet, skip dump", frame); return; }
    hr = IDirect3DDevice7_GetRenderTarget(dev, &rt);
    if (FAILED(hr) || !rt) { logf_main("frame %u: GetRenderTarget failed %08lx", frame, hr); return; }
    memset(&sd, 0, sizeof sd);
    sd.dwSize = sizeof sd;
    hr = IDirectDrawSurface7_Lock(rt, NULL, &sd, DDLOCK_WAIT | DDLOCK_READONLY, NULL);
    if (FAILED(hr)) { logf_main("frame %u: Lock failed %08lx", frame, hr); IDirectDrawSurface7_Release(rt); return; }

    DWORD w = sd.dwWidth, h = sd.dwHeight, bpp = sd.ddpfPixelFormat.dwRGBBitCount;
    DWORD rm = sd.ddpfPixelFormat.dwRBitMask, gm = sd.ddpfPixelFormat.dwGBitMask, bm = sd.ddpfPixelFormat.dwBBitMask;
    static int described;
    if (!described) {
        logf_main("render target %lux%lu, %lu bpp, masks R%08lx G%08lx B%08lx, pitch %ld",
                  w, h, bpp, rm, gm, bm, (long)sd.lPitch);
        described = 1;
    }
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\frame_%06u.bmp", out_dir, frame);
    FILE *f = fopen(path, "wb");
    if (f) {
        DWORD row = (w * 3 + 3) & ~3u, img = row * h;
        BITMAPFILEHEADER fh = { 0x4d42, (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + img), 0, 0,
                                (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)) };
        BITMAPINFOHEADER ih = { sizeof ih, (LONG)w, (LONG)h, 1, 24, BI_RGB, img, 2835, 2835, 0, 0 };
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&ih, sizeof ih, 1, f);
        uint8_t *line = calloc(1, row);
        for (LONG y = (LONG)h - 1; y >= 0 && line; y--) {
            const uint8_t *src = (const uint8_t *)sd.lpSurface + y * sd.lPitch;
            for (DWORD x = 0; x < w; x++) {
                DWORD px = bpp == 16 ? ((const uint16_t *)src)[x]
                         : bpp == 32 ? ((const uint32_t *)src)[x]
                         : bpp == 24 ? (DWORD)(src[x * 3] | src[x * 3 + 1] << 8 | src[x * 3 + 2] << 16) : 0;
                line[x * 3 + 0] = chan8(px, bm);
                line[x * 3 + 1] = chan8(px, gm);
                line[x * 3 + 2] = chan8(px, rm);
            }
            fwrite(line, 1, row, f);
        }
        free(line);
        fclose(f);
    }
    IDirectDrawSurface7_Unlock(rt, NULL);
    IDirectDrawSurface7_Release(rt);
    logf_main("frame %u: dumped %s", frame, path);
}

static void dump_memory(uint32_t addr, uint32_t len)
{
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\mem_%06u_%08lx.bin", out_dir, frame_no, (unsigned long)addr);
    FILE *f = fopen(path, "wb");
    if (!f) { logf_main("frame %u: cannot write %s", frame_no, path); return; }
    fwrite((const void *)(uintptr_t)addr, 1, len, f);
    fclose(f);
    logf_main("frame %u: dumped %lu bytes at %#lx to %s", frame_no, (unsigned long)len, (unsigned long)addr, path);
}

static void end_run(const char *why, int dump)
{
    logf_main("frame %u: %s", frame_no, why);
    if (dump) dump_render_target(frame_no);
    if (log_frames) fflush(log_frames);
    if (log_pages) fflush(log_pages);
    ExitProcess(0);
}

static uint64_t hash_words(const uint8_t *p, size_t n);

/* Hash [addr, addr+len) with MBPROBE_HASH_MASK ranges zeroed (on a copy). */
static uint64_t hash_masked(uint32_t addr, uint32_t len)
{
    static uint8_t *copy;
    static uint32_t copy_cap;
    int overlaps = 0;
    for (int m = 0; m < hash_masks_n; m++) {
        uint32_t lo = hash_masks[m].start, hi = lo + hash_masks[m].stride * (hash_masks[m].count - 1) + hash_masks[m].len;
        if (lo < addr + len && addr < hi) overlaps = 1;
    }
    if (!overlaps) return hash_words((const uint8_t *)(uintptr_t)addr, len);
    if (len > copy_cap) {
        uint8_t *n = realloc(copy, len);
        if (!n) return 0;
        copy = n;
        copy_cap = len;
    }
    memcpy(copy, (const void *)(uintptr_t)addr, len);
    for (int m = 0; m < hash_masks_n; m++) {
        uint32_t st = hash_masks[m].start, ml = hash_masks[m].len, sd = hash_masks[m].stride, n = hash_masks[m].count;
        /* entries k whose [st + k*sd, +ml) can overlap [addr, addr+len) */
        uint32_t k0 = addr + 1 > st + ml ? (addr + 1 - ml - st + sd - 1) / sd : 0;
        for (uint32_t k = k0; k < n; k++) {
            uint32_t es = st + k * sd, ee = es + ml;
            if (es >= addr + len) break;
            uint32_t lo = es > addr ? es : addr, hi = ee < addr + len ? ee : addr + len;
            if (lo < hi) memset(copy + (lo - addr), 0, hi - lo);
        }
    }
    return hash_words(copy, len);
}

/* ---- Direct3D 7 FPU behaviour (MBPROBE_FPU_PC) ----
 * Windows' Direct3D 7 switches the x87 to single precision on the thread that creates a
 * device unless the window's cooperative level has DDSCL_FPUPRESERVE (the game uses
 * DDSCL_NORMAL only), and the game keeps running that way. GPTK Wine's ddraw doesn't:
 * it saves the caller's control word around each device call and restores it, so the
 * CRT's 0x027F (53-bit) stays in force. With MBPROBE_FPU_PC set, the probe does what
 * Windows does: the IAT entry of DirectDrawCreateEx is wrapped; for each new
 * IDirectDraw7 the probe asks for its IDirect3D7 interface (Wine hands out the same
 * interface pointer to the game later) and swaps in a private vtable copy whose
 * CreateDevice (slot 4) sets the precision after a successful call. Wine's per-call
 * save/restore then preserves the forced word. pre_frame checks it every frame. */
static uint16_t fpu_forced_cw;          /* 0 until CreateDevice forced a word */
static unsigned fpu_reforced;           /* frames where something had changed it */
static DWORD fpu_thread;
static void **d3d7_vtbl_copy;
static void *orig_D3DCreateDevice;
typedef HRESULT (WINAPI *PFN_DirectDrawCreateEx)(GUID *, LPVOID *, REFIID, IUnknown *);
typedef HRESULT (WINAPI *PFN_D3DCreateDevice)(void *, REFCLSID, void *, void **);
static PFN_DirectDrawCreateEx real_DirectDrawCreateEx;
static const GUID iid_d3d7 = { 0xf5049e77, 0x4861, 0x11d2, { 0xa4, 0x07, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8 } };

static uint16_t read_cw(void) { uint16_t cw; __asm__ volatile("fnstcw %0" : "=m"(cw)); return cw; }
static void write_cw(uint16_t cw) { __asm__ volatile("fldcw %0" : : "m"(cw)); }

static HRESULT WINAPI hook_D3DCreateDevice(void *d3d, REFCLSID clsid, void *surf, void **dev)
{
    uint16_t before = read_cw();
    HRESULT hr = ((PFN_D3DCreateDevice)orig_D3DCreateDevice)(d3d, clsid, surf, dev);
    uint16_t after = read_cw();
    if (SUCCEEDED(hr) && cfg_fpu_pc) {
        uint16_t pc = cfg_fpu_pc == 24 ? 0 : cfg_fpu_pc == 64 ? 3 : 2;
        fpu_forced_cw = (uint16_t)((after & ~0x0F00) | (pc << 8)); /* precision, round to nearest */
        write_cw(fpu_forced_cw);
        fpu_thread = GetCurrentThreadId();
    }
    logf_main("IDirect3D7::CreateDevice -> %08lx on thread %lu: FPU control word %04x before, %04x after the call, now %04x",
              hr, GetCurrentThreadId(), before, after, read_cw());
    return hr;
}

static HRESULT WINAPI hook_DirectDrawCreateEx(GUID *guid, LPVOID *out, REFIID iid, IUnknown *outer)
{
    HRESULT hr = real_DirectDrawCreateEx(guid, out, iid, outer);
    if (SUCCEEDED(hr) && out && *out && cfg_fpu_pc) {
        IUnknown *dd = *out;
        void *d3d = NULL;
        if (SUCCEEDED(dd->lpVtbl->QueryInterface(dd, &iid_d3d7, &d3d)) && d3d) {
            if (!d3d7_vtbl_copy) {
                /* IDirect3D7: QI, AddRef, Release, EnumDevices, CreateDevice (slot 4), ... 8 methods */
                d3d7_vtbl_copy = swap_vtable(d3d, 8, 4, (void *)hook_D3DCreateDevice, &orig_D3DCreateDevice);
            } else if (*(void ***)d3d != d3d7_vtbl_copy) {
                *(void ***)d3d = d3d7_vtbl_copy;
            }
            ((IUnknown *)d3d)->lpVtbl->Release((IUnknown *)d3d);
            logf_main("DirectDrawCreateEx: IDirect3D7 %p wrapped (MBPROBE_FPU_PC=%d)", d3d, cfg_fpu_pc);
        } else {
            logf_main("DirectDrawCreateEx: QueryInterface(IDirect3D7) failed; MBPROBE_FPU_PC has no effect");
        }
    }
    return hr;
}

/* ---- per-frame hook ---- */
static unsigned frame_no;
static uint16_t last_cw = 0xffff;

/* Word-at-a-time hash (8 bytes per step); several times faster than byte-wise FNV
 * on the 6 MB .data section. Not cryptographic; only used to compare runs. */
static uint64_t hash_words(const uint8_t *p, size_t n)
{
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n;
    const uint64_t *w = (const uint64_t *)p;
    size_t words = n / 8;
    for (size_t i = 0; i < words; i++) {
        h ^= w[i];
        h *= 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (size_t i = words * 8; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

void __cdecl pre_frame(int mode)
{
    uint16_t cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    frame_no++;
    if (fpu_forced_cw && cw != fpu_forced_cw) {
        if (fpu_reforced++ < 20)
            logf_main("frame %u: FPU control word was %04x on thread %lu, set back to %04x", frame_no, cw,
                      GetCurrentThreadId(), fpu_forced_cw);
        write_cw(fpu_forced_cw);
    }
    if (cw != last_cw) {
        logf_main("frame %u: FPU control word %04x (precision %s, rounding %u)", frame_no, cw,
                  ((cw >> 8) & 3) == 0 ? "24-bit" : ((cw >> 8) & 3) == 2 ? "53-bit" : ((cw >> 8) & 3) == 3 ? "64-bit" : "reserved",
                  (cw >> 10) & 3);
        last_cw = cw;
    }
    if (log_frames) {
        uint8_t replay_mode = *(volatile uint8_t *)ADDR_REPLAY_MODE;
        uint8_t scene = *(volatile uint8_t *)ADDR_SCENE;
        fprintf(log_frames, "%u %lu %d %04x %u %u", frame_no, (unsigned long)(GetTickCount() - t0), mode, cw, replay_mode, scene);
        for (int w = 0; w < watches_n; w++) {
            uintptr_t a = watches[w].addr;
            unsigned long v = watches[w].size == 4 ? *(volatile uint32_t *)a : watches[w].size == 2 ? *(volatile uint16_t *)a : *(volatile uint8_t *)a;
            fprintf(log_frames, " %lu", v);
        }
        int hashing = cfg_hash == 1 || (cfg_hash == 2 && replay_mode == 1) || (cfg_hash == 3 && replay_mode != 0);
        if (log_pages) {
            fprintf(log_pages, "%u %lu %d %04x %u %u", frame_no, (unsigned long)(GetTickCount() - t0), mode, cw, replay_mode, scene);
            if (hashing)
                for (uint32_t a = DATA_START; a < DATA_END; a += cfg_pages) {
                    uint32_t len = DATA_END - a < cfg_pages ? DATA_END - a : cfg_pages;
                    fprintf(log_pages, " %016llx", (unsigned long long)hash_masked(a, len));
                }
            fputc('\n', log_pages);
            if (frame_no % 60 == 0) fflush(log_pages);
        }
        if (hashing) {
            if (hash_ranges_n) {
                for (int r = 0; r < hash_ranges_n; r++) {
                    uint32_t end = hash_ranges[r].start + hash_ranges[r].len;
                    for (uint32_t a = hash_ranges[r].start; a < end; a += hash_ranges[r].gran) {
                        uint32_t len = end - a < hash_ranges[r].gran ? end - a : hash_ranges[r].gran;
                        fprintf(log_frames, " %016llx", (unsigned long long)hash_masked(a, len));
                    }
                }
            } else {
                /* .data in 256 KB chunks, one hash each, so a divergence can be located. */
                for (uint32_t a = DATA_START; a < DATA_END; a += HASH_CHUNK) {
                    uint32_t len = DATA_END - a < HASH_CHUNK ? DATA_END - a : HASH_CHUNK;
                    fprintf(log_frames, " %016llx", (unsigned long long)hash_words((const uint8_t *)(uintptr_t)a, len));
                }
            }
        }
        fputc('\n', log_frames);
        if (frame_no % 60 == 0) fflush(log_frames);
    }
    int dump = cfg_dump_every > 0 && frame_no % (unsigned)cfg_dump_every == 0;
    for (int i = 0; i < dump_at_n && !dump; i++) dump = dump_at[i] == frame_no;
    if (run_script()) dump = 1;
    if (dump) dump_render_target(frame_no);
    if (frame_no == 1) logf_main("first frame reached the limiter (mode %d)", mode);
    if (cfg_exit_at && frame_no == cfg_exit_at) {
        logf_main("frame %u: MBPROBE_EXIT_AT reached, exiting", frame_no);
        if (log_frames) fflush(log_frames);
        if (log_pages) fflush(log_pages);
        ExitProcess(0);
    }
}

/* Register-preserving stub: the patched calls land here with the caller's return
 * address and the mode argument on the stack; after logging it tail-jumps to the
 * original limiter so the game sees an unchanged call. */
uint32_t orig_limiter = ADDR_LIMITER;
__asm__(
    ".text\n"
    ".globl _limiter_stub\n"
    "_limiter_stub:\n"
    "  pushal\n"
    "  pushfl\n"
    "  pushl 40(%esp)\n"      /* 4 (flags) + 32 (pushal) + 4 (return address) */
    "  call _pre_frame\n"
    "  addl $4, %esp\n"
    "  popfl\n"
    "  popal\n"
    "  jmp *_orig_limiter\n");
extern void limiter_stub(void);

static int patch_limiter_calls(void)
{
    if (memcmp((const void *)(uintptr_t)limiter_call_sites[0], expected_image_sig, 5) != 0) {
        logf_main("unexpected bytes at 0x44680c: not the English v2.0 exe, limiter hook NOT installed");
        return 0;
    }
    for (int i = 0; i < 3; i++) {
        uint8_t *site = (uint8_t *)(uintptr_t)limiter_call_sites[i];
        DWORD old;
        if (site[0] != 0xe8 || (uint32_t)(limiter_call_sites[i] + 5 + *(int32_t *)(site + 1)) != ADDR_LIMITER) {
            logf_main("call site %08x does not call the limiter, skipped", limiter_call_sites[i]);
            continue;
        }
        VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
        *(int32_t *)(site + 1) = (int32_t)((uintptr_t)limiter_stub - (limiter_call_sites[i] + 5));
        VirtualProtect(site, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), site, 5);
    }
    logf_main("limiter hook installed at 3 call sites");
    return 1;
}

/* ---- launcher auto-confirm (IAT hook of DialogBoxParamA) ---- */
typedef INT_PTR (WINAPI *PFN_DialogBoxParamA)(HINSTANCE, LPCSTR, HWND, DLGPROC, LPARAM);
static PFN_DialogBoxParamA real_DialogBoxParamA;
static DLGPROC launcher_proc;

/* Click every control ID in a comma-separated list (BM_CLICK, posted in order). */
static void click_list(HWND dlg, const char *list, const char *what)
{
    char buf[256];
    snprintf(buf, sizeof buf, "%s", list);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        int id = atoi(tok);
        HWND h = id ? GetDlgItem(dlg, id) : NULL;
        if (h) PostMessageA(h, BM_CLICK, 0, 0);
        logf_main("%s: click %d%s", what, id, h ? "" : " (no such control)");
    }
}

static HWND launcher_dlg;
static DLGPROC detail_proc;

static INT_PTR CALLBACK launcher_wrap(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR r = launcher_proc(dlg, msg, wp, lp);
    if (msg == WM_INITDIALOG) {
        launcher_dlg = dlg;
        if (cfg_launcher[0]) {
            click_list(dlg, cfg_launcher, "launcher");
        } else {
            HWND mode = GetDlgItem(dlg, cfg_fullscreen ? 1001 : 1002);
            HWND depth = GetDlgItem(dlg, 1003);
            if (mode) PostMessageA(mode, BM_CLICK, 0, 0);
            if (depth) PostMessageA(depth, BM_CLICK, 0, 0);
            logf_main("launcher: chose %s, 16-bit color", cfg_fullscreen ? "full screen" : "windowed");
        }
        if (cfg_detail[0] || cfg_detail_speed >= 0) {
            /* open "Detailed configuration"; its wrapper confirms the launcher afterwards */
            PostMessageA(dlg, WM_COMMAND, MAKEWPARAM(1039, BN_CLICKED), (LPARAM)GetDlgItem(dlg, 1039));
            logf_main("launcher: posted Detailed configuration");
        } else {
            PostMessageA(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)GetDlgItem(dlg, IDOK));
            logf_main("launcher: posted OK");
        }
    }
    return r;
}

static INT_PTR CALLBACK detail_wrap(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR r = detail_proc(dlg, msg, wp, lp);
    if (msg == WM_INITDIALOG) {
        if (cfg_detail[0] && strcmp(cfg_detail, "-")) click_list(dlg, cfg_detail, "detail");
        if (cfg_detail_speed >= 0) {
            SetDlgItemInt(dlg, 1057, (UINT)cfg_detail_speed, FALSE);
            logf_main("detail: game speed %d", cfg_detail_speed);
        }
        PostMessageA(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)GetDlgItem(dlg, IDOK));
        logf_main("detail: posted OK");
    }
    return r;
}

static INT_PTR WINAPI hook_DialogBoxParamA(HINSTANCE inst, LPCSTR tmpl, HWND parent, DLGPROC proc, LPARAM lp)
{
    UINT_PTR id = (UINT_PTR)tmpl;
    logf_main("DialogBoxParamA(template %s%u)", IS_INTRESOURCE(tmpl) ? "#" : "name ", IS_INTRESOURCE(tmpl) ? (unsigned)id : 0u);
    if (cfg_auto_ok && IS_INTRESOURCE(tmpl) && id == 101 && proc) {
        launcher_proc = proc;
        INT_PTR r = real_DialogBoxParamA(inst, tmpl, parent, launcher_wrap, lp);
        logf_main("launcher returned %ld", (long)r);
        return r;
    }
    if (cfg_auto_ok && IS_INTRESOURCE(tmpl) && id == 106 && proc && launcher_dlg) {
        detail_proc = proc;
        INT_PTR r = real_DialogBoxParamA(inst, tmpl, parent, detail_wrap, lp);
        logf_main("detail returned %ld; posting the launcher's OK", (long)r);
        PostMessageA(launcher_dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)GetDlgItem(launcher_dlg, IDOK));
        return r;
    }
    return real_DialogBoxParamA(inst, tmpl, parent, proc, lp);
}

/* Every message box is logged. "Sound card not found." appears when Wine's audio
 * driver is disabled (needed under Game Porting Toolkit 1.1, see the plan's Phase 0
 * notes); it is answered with OK automatically so unattended runs don't stop on it.
 * Any other box is shown normally. */
typedef int (WINAPI *PFN_MessageBoxA)(HWND, LPCSTR, LPCSTR, UINT);
static PFN_MessageBoxA real_MessageBoxA;

static int WINAPI hook_MessageBoxA(HWND owner, LPCSTR text, LPCSTR caption, UINT type)
{
    logf_main("MessageBoxA(caption \"%s\", text \"%s\", type %#x)", caption ? caption : "", text ? text : "", type);
    if (cfg_auto_ok && text && strstr(text, "Sound card not found")) {
        logf_main("  answered OK automatically");
        return IDOK;
    }
    return real_MessageBoxA(owner, text, caption, type);
}

static int hook_iat(const char *dll, const char *func, void *hook, void **orig)
{
    uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dirent = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dirent.VirtualAddress); d->Name; d++) {
        if (_stricmp((const char *)(base + d->Name), dll) != 0) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + d->OriginalFirstThunk);
        IMAGE_THUNK_DATA *slots = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, slots++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
            if (strcmp((const char *)ibn->Name, func) != 0) continue;
            DWORD old;
            VirtualProtect(&slots->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
            *orig = (void *)(uintptr_t)slots->u1.Function;
            slots->u1.Function = (uintptr_t)hook;
            VirtualProtect(&slots->u1.Function, sizeof(void *), old, &old);
            return 1;
        }
    }
    return 0;
}

/* ---- entry ---- */
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        char path[MAX_PATH];
        t0 = GetTickCount();
        load_settings();
        snprintf(path, sizeof path, "%s\\probe.log", out_dir);
        log_main = fopen(path, "w");
        snprintf(path, sizeof path, "%s\\frames.log", out_dir);
        log_frames = fopen(path, "w");
        if (log_frames) {
            fprintf(log_frames, "# frame elapsed_ms limiter_mode fpu_cw replay_mode scene");
            for (int w = 0; w < watches_n; w++) fprintf(log_frames, " w%lx", (unsigned long)watches[w].addr);
            fprintf(log_frames, "%s\n",
                    !cfg_hash ? "" : hash_ranges_n ? " [hashes of MBPROBE_HASH_RANGES pieces]" : " [24 hashes of .data in 256 KB chunks, from 0x476000]");
            fprintf(log_frames, "# pieces:");
            if (hash_ranges_n) {
                for (int r = 0; r < hash_ranges_n; r++)
                    for (uint32_t a = hash_ranges[r].start; a < hash_ranges[r].start + hash_ranges[r].len; a += hash_ranges[r].gran)
                        fprintf(log_frames, " %#lx", (unsigned long)a);
            } else {
                for (uint32_t a = DATA_START; a < DATA_END; a += HASH_CHUNK) fprintf(log_frames, " %#lx", (unsigned long)a);
            }
            fputc('\n', log_frames);
        }
        if (cfg_pages >= 0x100) {
            snprintf(path, sizeof path, "%s\\pages.log", out_dir);
            log_pages = fopen(path, "w");
            if (log_pages) {
                fprintf(log_pages, "# frame elapsed_ms limiter_mode fpu_cw replay_mode scene [hashes of .data in %#lx-byte pages, masks applied]\n# pieces:", (unsigned long)cfg_pages);
                for (uint32_t a = DATA_START; a < DATA_END; a += cfg_pages) fprintf(log_pages, " %#lx", (unsigned long)a);
                fputc('\n', log_pages);
            }
        }
        logf_main("mbprobe loaded: auto_ok=%d fullscreen=%d dump_every=%d dump_at=%d frames hash=%d exit_at=%u fpu_pc=%d",
                  cfg_auto_ok, cfg_fullscreen, cfg_dump_every, dump_at_n, cfg_hash, cfg_exit_at, cfg_fpu_pc);
        logf_main("hash set: %d ranges, %d masks%s%s", hash_ranges_n, hash_masks_n,
                  stateset_path[0] ? ", state-set file " : "", stateset_path);
        load_input_script();
        patch_limiter_calls();
        if (hook_iat("USER32.dll", "DialogBoxParamA", (void *)hook_DialogBoxParamA, (void **)&real_DialogBoxParamA))
            logf_main("DialogBoxParamA hooked");
        else
            logf_main("DialogBoxParamA import not found");
        if (cfg_fpu_pc) {
            if (hook_iat("DDRAW.dll", "DirectDrawCreateEx", (void *)hook_DirectDrawCreateEx, (void **)&real_DirectDrawCreateEx))
                logf_main("DirectDrawCreateEx hooked (MBPROBE_FPU_PC=%d)", cfg_fpu_pc);
            else
                logf_main("DirectDrawCreateEx import not found: MBPROBE_FPU_PC has no effect");
        }
        if (hook_iat("USER32.dll", "MessageBoxA", (void *)hook_MessageBoxA, (void **)&real_MessageBoxA))
            logf_main("MessageBoxA hooked");
        else
            logf_main("MessageBoxA import not found");
    } else if (reason == DLL_PROCESS_DETACH) {
        if (cfg_fpu_pc)
            logf_main("FPU: forced %04x on thread %lu; frames where it had been changed: %u", fpu_forced_cw, fpu_thread, fpu_reforced);
        logf_main("process detach after %u frames", frame_no);
        if (log_frames) fclose(log_frames);
        if (log_pages) fclose(log_pages);
        if (log_main) fclose(log_main);
    }
    return TRUE;
}
