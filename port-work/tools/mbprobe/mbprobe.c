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
 *   MBPROBE_DUMP_EVERY dump the render target every N frames (default 0 = off)
 *   MBPROBE_DUMP_AT    comma-separated frame numbers to dump
 *   MBPROBE_HASH       1 = hash .data each frame in 256 KB chunks, 2 = only while the game
 *                      is in replay playback mode (byte at 0x78b605 == 1), 3 = while it
 *                      is recording or playing back (byte != 0); default 0
 *   MBPROBE_HASH_RANGES  hash these pieces instead of all of .data: comma-separated
 *                      start:len[:granularity], e.g. 0x7bfeec:0x29c0,0x7b6000:0x40000:0x1000
 *   MBPROBE_HASH_MASK  comma-separated start:len byte ranges zeroed before hashing the
 *                      MBPROBE_HASH_RANGES pieces (e.g. runtime-allocated ID fields)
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
 * KEY is a DirectInput key name (A-Z, 0-9, UP DOWN LEFT RIGHT, RETURN, ESCAPE, SPACE,
 * TAB, BACK, LSHIFT, RSHIFT, LCTRL, RCTRL, LALT, F1-F12, NUM0-NUM9, COMMA, PERIOD,
 * SLASH, SEMICOLON, MINUS, EQUALS) or a hex scancode such as 0x1c.
 * Useful byte: 0x7cae0c is the main-loop scene (5 = win screen, FUN_00413610). */
enum { OP_DOWN, OP_UP, OP_PRESS, OP_DUMP, OP_EXIT, OP_WAITFOR, OP_DUMPMEM };
struct script_line {
    int op, rel, key, lineno;
    unsigned n, hold, timeout;
    uint32_t addr, value;
};
static struct script_line *script;
static int script_n, script_cap, script_pc;
static unsigned script_anchor, waitfor_since;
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
        char fr[32] = "", act[32] = "", a1[32] = "", a2[32] = "", a3[32] = "";
        if (sscanf(line, "%31s %31s %31s %31s %31s", fr, act, a1, a2, a3) < 2) continue;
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
        else if (!_stricmp(act, "waitfor")) {
            l.op = OP_WAITFOR;
            l.addr = (uint32_t)strtoul(a1, NULL, 0);
            l.value = (uint32_t)strtoul(a2, NULL, 0) & 0xff;
            l.timeout = a3[0] ? (unsigned)strtoul(a3, NULL, 10) : 0;
            if (l.addr < 0x400000u || l.addr >= 0xa63000u || !a2[0]) {
                logf_main("input script line %d: waitfor needs an address inside the exe image and a value", lineno);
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
    while (script_pc < script_n) {
        struct script_line *l = &script[script_pc];
        unsigned target = l->rel ? script_anchor + l->n : l->n;
        if (target > frame_no) break;
        if (l->op == OP_WAITFOR) {
            if (!waitfor_since) {
                waitfor_since = frame_no;
                logf_main("frame %u: waiting for byte %#lx == %lu (line %d)", frame_no,
                          (unsigned long)l->addr, (unsigned long)l->value, l->lineno);
            }
            if (*(volatile uint8_t *)(uintptr_t)l->addr == (uint8_t)l->value) {
                logf_main("frame %u: condition met after %u frames", frame_no, frame_no - waitfor_since);
                script_anchor = frame_no;
                waitfor_since = 0;
                script_pc++;
                continue;
            }
            if (l->timeout && frame_no - waitfor_since >= l->timeout) end_run("waitfor timed out", dump);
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
        }
        script_pc++;
    }
    return dump;
}

/* ---- settings and logging ---- */
static char out_dir[MAX_PATH];
static FILE *log_main, *log_frames;
static int cfg_auto_ok = 1, cfg_fullscreen = 0, cfg_dump_every = 0, cfg_hash = 0;
static unsigned cfg_exit_at = 0;
static unsigned dump_at[64];
static int dump_at_n = 0;
static DWORD t0;
/* Hash ranges: each entry hashes [start, start+len) in pieces of `gran` bytes. */
static struct { uint32_t start, len, gran; } hash_ranges[32];
static int hash_ranges_n;
/* Byte ranges zeroed (in a copy) before hashing, e.g. runtime-allocated ID fields. */
static struct { uint32_t start, len; } hash_masks[32];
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

static void load_settings(void)
{
    char buf[512];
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
    cfg_dump_every = env_int("MBPROBE_DUMP_EVERY", 0);
    cfg_hash = env_int("MBPROBE_HASH", 0);
    cfg_exit_at = (unsigned)env_int("MBPROBE_EXIT_AT", 0);
    n = GetEnvironmentVariableA("MBPROBE_HASH_RANGES", buf, sizeof buf);
    if (n && n < sizeof buf) {
        for (char *tok = strtok(buf, ","); tok && hash_ranges_n < 32; tok = strtok(NULL, ",")) {
            uint32_t st = 0, ln = 0, gr = 0;
            char *c1 = strchr(tok, ':');
            if (!c1) continue;
            st = (uint32_t)strtoul(tok, NULL, 0);
            ln = (uint32_t)strtoul(c1 + 1, NULL, 0);
            char *c2 = strchr(c1 + 1, ':');
            gr = c2 ? (uint32_t)strtoul(c2 + 1, NULL, 0) : ln;
            if (st < 0x400000u || st + ln > 0xa63000u || !ln || !gr) continue; /* exe image only */
            hash_ranges[hash_ranges_n].start = st;
            hash_ranges[hash_ranges_n].len = ln;
            hash_ranges[hash_ranges_n].gran = gr;
            hash_ranges_n++;
        }
    }
    n = GetEnvironmentVariableA("MBPROBE_HASH_MASK", buf, sizeof buf);
    if (n && n < sizeof buf) {
        for (char *tok = strtok(buf, ","); tok && hash_masks_n < 32; tok = strtok(NULL, ",")) {
            char *c1 = strchr(tok, ':');
            if (!c1) continue;
            hash_masks[hash_masks_n].start = (uint32_t)strtoul(tok, NULL, 0);
            hash_masks[hash_masks_n].len = (uint32_t)strtoul(c1 + 1, NULL, 0);
            if (hash_masks[hash_masks_n].len) hash_masks_n++;
        }
    }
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
    ExitProcess(0);
}

static uint64_t hash_words(const uint8_t *p, size_t n);

/* Hash [addr, addr+len) with MBPROBE_HASH_MASK ranges zeroed (on a copy). */
static uint64_t hash_masked(uint32_t addr, uint32_t len)
{
    static uint8_t copy[HASH_CHUNK];
    int overlaps = 0;
    for (int m = 0; m < hash_masks_n; m++)
        if (hash_masks[m].start < addr + len && addr < hash_masks[m].start + hash_masks[m].len) overlaps = 1;
    if (!overlaps || len > sizeof copy) return hash_words((const uint8_t *)(uintptr_t)addr, len);
    memcpy(copy, (const void *)(uintptr_t)addr, len);
    for (int m = 0; m < hash_masks_n; m++) {
        uint32_t lo = hash_masks[m].start > addr ? hash_masks[m].start : addr;
        uint32_t hi = hash_masks[m].start + hash_masks[m].len < addr + len ? hash_masks[m].start + hash_masks[m].len : addr + len;
        if (lo < hi) memset(copy + (lo - addr), 0, hi - lo);
    }
    return hash_words(copy, len);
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
        if (cfg_hash == 1 || (cfg_hash == 2 && replay_mode == 1) || (cfg_hash == 3 && replay_mode != 0)) {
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

static INT_PTR CALLBACK launcher_wrap(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR r = launcher_proc(dlg, msg, wp, lp);
    if (msg == WM_INITDIALOG) {
        HWND mode = GetDlgItem(dlg, cfg_fullscreen ? 1001 : 1002);
        HWND depth = GetDlgItem(dlg, 1003);
        if (mode) PostMessageA(mode, BM_CLICK, 0, 0);
        if (depth) PostMessageA(depth, BM_CLICK, 0, 0);
        PostMessageA(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)GetDlgItem(dlg, IDOK));
        logf_main("launcher: chose %s, 16-bit color, posted OK", cfg_fullscreen ? "full screen" : "windowed");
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
            fprintf(log_frames, "# frame elapsed_ms limiter_mode fpu_cw replay_mode scene%s\n",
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
        logf_main("mbprobe loaded: auto_ok=%d fullscreen=%d dump_every=%d dump_at=%d frames hash=%d exit_at=%u",
                  cfg_auto_ok, cfg_fullscreen, cfg_dump_every, dump_at_n, cfg_hash, cfg_exit_at);
        load_input_script();
        patch_limiter_calls();
        if (hook_iat("USER32.dll", "DialogBoxParamA", (void *)hook_DialogBoxParamA, (void **)&real_DialogBoxParamA))
            logf_main("DialogBoxParamA hooked");
        else
            logf_main("DialogBoxParamA import not found");
        if (hook_iat("USER32.dll", "MessageBoxA", (void *)hook_MessageBoxA, (void **)&real_MessageBoxA))
            logf_main("MessageBoxA hooked");
        else
            logf_main("MessageBoxA import not found");
    } else if (reason == DLL_PROCESS_DETACH) {
        logf_main("process detach after %u frames", frame_no);
        if (log_frames) fclose(log_frames);
        if (log_main) fclose(log_main);
    }
    return TRUE;
}
