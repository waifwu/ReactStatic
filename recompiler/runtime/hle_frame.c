/* The frame loop: HLE override of the game's present + 60 Hz limiter FUN_0040f8a0
 * (BROWSER_PORT_PLAN.md §2.1), frame dumps, frames.log, and the frame-indexed
 * keyboard script.
 *
 * Frame numbering and script semantics match the Phase 0 probe
 * (port-work/tools/mbprobe/mbprobe.c), so the same scripts drive both builds and
 * frame N means the same thing: N counts calls of FUN_0040f8a0, and on frame N the
 * probe runs due script steps and dumps the render target *before* the frame is
 * presented. Key changes take effect at the game's next keyboard poll.
 *
 * Environment (see README): MBR_OUT, MBR_INPUT, MBR_DUMP_AT, MBR_DUMP_EVERY,
 * MBR_EXIT_AT, MBR_HASH, MBR_HASH_RANGES, MBR_HASH_MASK, MBR_LOG_FRAMES.
 *
 * The browser build runs the same code: the page puts the script and state-set files in
 * Emscripten's in-memory file system and collects frames.log and the dumps from it. Only
 * the waiting differs (pace), because a browser frame ends by suspending the wasm stack. */
#include "hle.h"
#include "hle_launcher.h"
#include "hle_gfx.h"
#include "hle_dshow.h"
#include "hle_sound.h"
#include "hle_thread.h"
#include "hle_input.h"
#include "gfx.h"
#include "host.h"
#include "png.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define ADDR_LIMITER 0x0040f8a0u
#define ADDR_FRAME_COUNTER 0x00644074u  /* incremented by every limiter call */
#define ADDR_DDRAW 0x00647dccu          /* IDirectDraw7 */
#define ADDR_LAST_HRESULT 0x00647dd4u
#define ADDR_REPLAY_MODE 0x0078b605u
#define ADDR_SCENE 0x007cae0cu
#define DATA_START 0x00476000u
#define DATA_END 0x00a5e41cu
#define HASH_CHUNK 0x40000u

/* ------------------------------------------------------------------ settings */
static char out_dir[1024];
static FILE *frames_log;
static unsigned frame_no, exit_at, dump_every, log_frames = 3, logwin_a, logwin_b;
static unsigned dump_at[256];
#if defined(__EMSCRIPTEN__)
static unsigned canvas_at[64];          /* MBR_CANVAS_AT: frames at which the canvas itself is captured after the present */
static int canvas_at_n;
#endif
static unsigned dumpmem_at[256];        /* MBR_DUMPMEM_AT: frames at which MBR_DUMPMEM=ADDR:LEN[,ADDR:LEN] is dumped */
static int dumpmem_at_n;
static struct { uint32_t addr, len; } dumpmem_ranges[8];
static int dumpmem_n;
static int dump_at_n, hash_mode;
#define MAX_RANGES 256
static struct { uint32_t start, len, gran; } hash_ranges[MAX_RANGES];
static int hash_ranges_n;
static struct { uint32_t start, len, stride, count; } hash_masks[MAX_RANGES];
static int hash_masks_n;
static struct { uint32_t addr; int size; } watches[8]; /* MBR_WATCH: extra frames.log columns */
static int watches_n;
static double t_start;

unsigned hle_frame_number(void) { return frame_no; }

static void mkdirs(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    mkdir(tmp, 0755);
}

/* ------------------------------------------------------------------ script (probe format) */
enum { OP_DOWN, OP_UP, OP_PRESS, OP_DUMP, OP_EXIT, OP_WAITFOR, OP_DUMPMEM, OP_GUARD, OP_AXIS };
typedef struct {
    int op, rel, key, lineno, size, negate, skip_on_timeout;
    unsigned n, hold, timeout;
    uint32_t addr, value;
    float axis;                 /* OP_AXIS: the value, -1..1 */
} Step;
static Step *script;
static int script_n, script_pc;
static unsigned script_anchor, waitfor_since;
static uint8_t inj_keys[HLE_PAD_CODE_BASE + HLE_PAD_CODES]; /* DIK keys, then the scripted controllers (hle_input.h) */
static float inj_axes[16];
static int script_pads;
static struct { int key; unsigned frame; } releases[64];
static int releases_n;
static Step *guards[4];
static int guards_n;

static uint32_t read_value(const Step *l)
{
    return l->size == 4 ? rd32(l->addr) : l->size == 2 ? rd16(l->addr) : rd8(l->addr);
}

static int key_code(const char *name)
{
    static const struct { const char *n; int k; } named[] = {
        { "ESCAPE", 0x01 }, { "ESC", 0x01 }, { "MINUS", 0x0C }, { "EQUALS", 0x0D }, { "BACK", 0x0E }, { "TAB", 0x0F },
        { "RETURN", 0x1C }, { "ENTER", 0x1C }, { "LCTRL", 0x1D }, { "SEMICOLON", 0x27 }, { "LSHIFT", 0x2A },
        { "COMMA", 0x33 }, { "PERIOD", 0x34 }, { "SLASH", 0x35 }, { "RSHIFT", 0x36 }, { "LALT", 0x38 }, { "SPACE", 0x39 },
        { "NUM7", 0x47 }, { "NUM8", 0x48 }, { "NUM9", 0x49 }, { "NUM4", 0x4B }, { "NUM5", 0x4C }, { "NUM6", 0x4D },
        { "NUM1", 0x4F }, { "NUM2", 0x50 }, { "NUM3", 0x51 }, { "NUM0", 0x52 }, { "RCTRL", 0x9D },
        { "UP", 0xC8 }, { "LEFT", 0xCB }, { "RIGHT", 0xCD }, { "DOWN", 0xD0 },
    };
    static const char *row1 = "QWERTYUIOP", *row2 = "ASDFGHJKL", *row3 = "ZXCVBNM", *digits = "1234567890";
    if (name[0] == '0' && (name[1] == 'x' || name[1] == 'X')) return (int)strtol(name, NULL, 16) & 0xff;
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (strcasecmp(name, named[i].n) == 0) return named[i].k;
    if ((name[0] == 'F' || name[0] == 'f') && name[1] >= '1' && name[1] <= '9') {
        int n = atoi(name + 1);
        if (n >= 1 && n <= 10) return 0x3B + n - 1;
        if (n == 11) return 0x57;
        if (n == 12) return 0x58;
    }
    if (name[0] && name[1] == 0) {
        char c = (char)toupper((unsigned char)name[0]);
        const char *p;
        if ((p = strchr(row1, c))) return 0x10 + (int)(p - row1);
        if ((p = strchr(row2, c))) return 0x1E + (int)(p - row2);
        if ((p = strchr(row3, c))) return 0x2C + (int)(p - row3);
        if ((p = strchr(digits, c))) return 0x02 + (int)(p - digits);
    }
    return hle_input_pad_code(name); /* PAD1.A, PAD2.START, ... */
}

static void load_script(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "input script %s not found\n", path);
        exit(1);
    }
    char line[256];
    int lineno = 0, cap = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char fr[32] = "", act[32] = "", a1[32] = "", a2[32] = "", a3[32] = "", a4[32] = "";
        if (sscanf(line, "%31s %31s %31s %31s %31s %31s", fr, act, a1, a2, a3, a4) < 2) continue;
        Step l = { 0 };
        l.lineno = lineno;
        l.rel = fr[0] == '+';
        l.n = (unsigned)strtoul(fr + l.rel, NULL, 10);
        if (!strcasecmp(act, "dump")) l.op = OP_DUMP;
        else if (!strcasecmp(act, "exit")) l.op = OP_EXIT;
        else if (!strcasecmp(act, "dumpmem")) {
            l.op = OP_DUMPMEM;
            l.addr = (uint32_t)strtoul(a1, NULL, 0);
            l.value = (uint32_t)strtoul(a2, NULL, 0);
            if (l.addr < 0x400000u || !l.value || l.addr + l.value > 0xa63000u) {
                fprintf(stderr, "%s:%d: dumpmem needs a range inside the exe image\n", path, lineno);
                continue;
            }
        } else if (!strcasecmp(act, "waitfor") || !strcasecmp(act, "guard")) {
            l.op = strcasecmp(act, "guard") ? OP_WAITFOR : OP_GUARD;
            char *colon = strchr(a1, ':');
            l.size = colon ? atoi(colon + 1) : 1;
            if (l.size != 2 && l.size != 4) l.size = 1;
            l.addr = (uint32_t)strtoul(a1, NULL, 0);
            l.negate = a2[0] == '!';
            l.value = (uint32_t)strtoul(a2 + l.negate, NULL, 0);
            if (l.size == 1) l.value &= 0xff;
            if (l.size == 2) l.value &= 0xffff;
            l.timeout = a3[0] ? (unsigned)strtoul(a3, NULL, 10) : 0;
            l.skip_on_timeout = !strcasecmp(a4, "skip");
            if (l.addr < 0x400000u || l.addr >= 0xa63000u || !a2[0]) {
                fprintf(stderr, "%s:%d: %s needs an address inside the exe image and a value\n", path, lineno, act);
                continue;
            }
        } else if (!strcasecmp(act, "axis")) {
            l.op = OP_AXIS;
            l.key = hle_input_pad_axis(a1);
            l.axis = (float)atof(a2);
            if (l.key < 0 || !a2[0]) { fprintf(stderr, "%s:%d: axis needs PADn.LX|LY|RX|RY and a value\n", path, lineno); continue; }
            script_pads = 1;
        } else {
            l.key = key_code(a1);
            if (l.key >= HLE_PAD_CODE_BASE) script_pads = 1;
            if (l.key < 0) { fprintf(stderr, "%s:%d: unknown key '%s'\n", path, lineno, a1); continue; }
            if (!strcasecmp(act, "down")) l.op = OP_DOWN;
            else if (!strcasecmp(act, "up")) l.op = OP_UP;
            else if (!strcasecmp(act, "press")) {
                l.op = OP_PRESS;
                l.hold = a2[0] ? (unsigned)strtoul(a2, NULL, 10) : 6;
                if (!l.hold) l.hold = 1;
            } else { fprintf(stderr, "%s:%d: unknown action '%s'\n", path, lineno, act); continue; }
        }
        if (script_n == cap) {
            cap = cap ? cap * 2 : 64;
            script = realloc(script, sizeof *script * (size_t)cap);
        }
        script[script_n++] = l;
    }
    fclose(f);
    hle_log("input script %s: %d steps\n", path, script_n);
}

static void finish(const char *why, int dump);
static void dump_target(void);

static void dump_memory(uint32_t addr, uint32_t len)
{
    char path[1200];
    snprintf(path, sizeof path, "%s/mem_%06u_%08x.bin", out_dir, frame_no, addr);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(G2H(addr), 1, len, f);
    fclose(f);
    hle_log("frame %u: dumped %u bytes at %08x to %s\n", frame_no, len, addr, path);
}

/* Due steps for this frame; returns 1 if a dump was requested (the probe's run_script). */
static int run_script(void)
{
    int dump = 0;
    for (int i = 0; i < releases_n;) {
        if (releases[i].frame <= frame_no) {
            inj_keys[releases[i].key] = 0;
            hle_log("frame %u: key %#04x up\n", frame_no, releases[i].key);
            releases[i] = releases[--releases_n];
        } else i++;
    }
    for (int g = 0; g < guards_n; g++) {
        Step *gl = guards[g];
        if ((read_value(gl) == gl->value) != gl->negate) continue;
        int from = script_pc;
        while (script_pc < script_n && script[script_pc].op != OP_WAITFOR) script_pc++;
        memset(inj_keys, 0, sizeof inj_keys);
        memset(inj_axes, 0, sizeof inj_axes);
        releases_n = 0;
        hle_log("frame %u: guard at line %d no longer holds (value %u); skipped %d steps, keys released\n", frame_no,
                gl->lineno, read_value(gl), script_pc - from);
        guards_n = 0;
        script_anchor = frame_no;
        break;
    }
    while (script_pc < script_n) {
        Step *l = &script[script_pc];
        unsigned target = l->rel ? script_anchor + l->n : l->n;
        if (target > frame_no) break;
        if (l->op == OP_WAITFOR) {
            if (!waitfor_since) {
                waitfor_since = frame_no;
                hle_log("frame %u: waiting for %d-byte value at %08x == %u (line %d)\n", frame_no, l->size, l->addr,
                        l->value, l->lineno);
            }
            guards_n = 0;
            if ((read_value(l) == l->value) != l->negate) {
                hle_log("frame %u: condition met after %u frames\n", frame_no, frame_no - waitfor_since);
                script_anchor = frame_no;
                waitfor_since = 0;
                script_pc++;
                continue;
            }
            if (l->timeout && frame_no - waitfor_since >= l->timeout) {
                if (!l->skip_on_timeout) {
                    if (dump) dump_target();
                    char why[120];
                    snprintf(why, sizeof why, "script waitfor (line %d) timed out at frame %u", l->lineno, frame_no);
                    hle_stop(why); /* not an "exit:": the run failed */
                }
                hle_log("frame %u: waitfor at line %d timed out; carrying on\n", frame_no, l->lineno);
                script_anchor = frame_no;
                waitfor_since = 0;
                script_pc++;
                continue;
            }
            break;
        }
        script_anchor = target;
        switch (l->op) {
        case OP_DOWN: inj_keys[l->key] = 1; hle_log("frame %u: key %#04x down\n", frame_no, l->key); break;
        case OP_UP: inj_keys[l->key] = 0; hle_log("frame %u: key %#04x up\n", frame_no, l->key); break;
        case OP_PRESS:
            inj_keys[l->key] = 1;
            hle_log("frame %u: key %#04x down\n", frame_no, l->key);
            if (releases_n < 64) {
                releases[releases_n].key = l->key;
                releases[releases_n].frame = frame_no + l->hold;
                releases_n++;
            }
            break;
        case OP_AXIS: inj_axes[l->key] = l->axis; hle_log("frame %u: axis %d = %.3f\n", frame_no, l->key, (double)l->axis); break;
        case OP_DUMP: dump = 1; break;
        case OP_DUMPMEM: dump_memory(l->addr, l->value); break;
        case OP_EXIT: finish("script exit", dump); break;
        case OP_GUARD:
            if (guards_n < 4) guards[guards_n++] = l;
            hle_log("frame %u: guard on: %d-byte value at %08x == %u (line %d), now %u\n", frame_no, l->size, l->addr,
                    l->value, l->lineno, read_value(l));
            break;
        }
        script_pc++;
    }
    return dump;
}

const uint8_t *hle_script_pads(void) { return inj_keys + HLE_PAD_CODE_BASE; }
const float *hle_script_axes(void) { return inj_axes; }
int hle_script_uses_pads(void) { return script_pads; }

const uint8_t *hle_input_keys(void)
{
    static uint8_t k[256];
    /* keymap: identity without a keyboard configuration; mk: MBR_MOVIE_KEY (hle_dshow.c), usually NULL */
    const uint8_t *h = hle_keymap_apply(host_keys()), *mk = hle_dshow_keys();
    for (int i = 0; i < 256; i++) k[i] = (uint8_t)(h[i] | inj_keys[i] | (mk ? mk[i] : 0));
    return k;
}

/* ------------------------------------------------------------------ hashing (probe's frames.log columns) */
static uint64_t hash_words(const uint8_t *p, size_t n)
{
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n;
    size_t words = n / 8;
    for (size_t i = 0; i < words; i++) {
        uint64_t w;
        memcpy(&w, p + 8 * i, 8);
        h ^= w;
        h *= 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (size_t i = words * 8; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

static uint64_t hash_masked(uint32_t addr, uint32_t len)
{
    static uint8_t *copy;
    static uint32_t copy_cap;
    int overlaps = 0;
    for (int m = 0; m < hash_masks_n; m++) {
        uint32_t lo = hash_masks[m].start, hi = lo + hash_masks[m].stride * (hash_masks[m].count - 1) + hash_masks[m].len;
        if (lo < addr + len && addr < hi) overlaps = 1;
    }
    if (!overlaps) return hash_words(G2H(addr), len);
    if (len > copy_cap) {
        copy = realloc(copy, len);
        copy_cap = len;
    }
    memcpy(copy, G2H(addr), len);
    for (int m = 0; m < hash_masks_n; m++) {
        uint32_t st = hash_masks[m].start, ml = hash_masks[m].len, sd = hash_masks[m].stride, n = hash_masks[m].count;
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

static void log_frame(int mode)
{
    if (!frames_log) return;
    uint8_t replay = rd8(ADDR_REPLAY_MODE), scene = rd8(ADDR_SCENE);
    fprintf(frames_log, "%u %lu %d %04x %u %u", frame_no, (unsigned long)((host_now() - t_start) * 1000.0), mode, cpu.fcw,
            replay, scene);
    for (int w = 0; w < watches_n; w++) fprintf(frames_log, " %u", watches[w].size == 4 ? rd32(watches[w].addr)
                                                 : watches[w].size == 2 ? rd16(watches[w].addr) : rd8(watches[w].addr));
    if (hash_mode == 1 || (hash_mode == 2 && replay == 1) || (hash_mode == 3 && replay != 0)) {
        if (hash_ranges_n) {
            for (int r = 0; r < hash_ranges_n; r++) {
                uint32_t end = hash_ranges[r].start + hash_ranges[r].len;
                for (uint32_t a = hash_ranges[r].start; a < end; a += hash_ranges[r].gran) {
                    uint32_t len = end - a < hash_ranges[r].gran ? end - a : hash_ranges[r].gran;
                    fprintf(frames_log, " %016llx", (unsigned long long)hash_masked(a, len));
                }
            }
        } else {
            for (uint32_t a = DATA_START; a < DATA_END; a += HASH_CHUNK) {
                uint32_t len = DATA_END - a < HASH_CHUNK ? DATA_END - a : HASH_CHUNK;
                fprintf(frames_log, " %016llx", (unsigned long long)hash_words(G2H(a), len));
            }
        }
    }
    fputc('\n', frames_log);
    if (frame_no % 60 == 0) fflush(frames_log);
}

/* ------------------------------------------------------------------ init */
static int gfx_ready = -1;

int hle_gfx_init(void)
{
    if (gfx_ready >= 0) return gfx_ready;
    gfx_ready = (host_init(640, 480) == 0 && gfx_init() == 0) ? 0 : 1;
    if (!gfx_ready) {
        const HostConfig *h = host_config();
        hle_log("host window ready (headless %d, scale %d, paced %d): %s\n", h->headless, h->scale, h->pace,
                gfx_renderer_name());
    }
    return gfx_ready;
}

void hle_gfx_swap(void) { host_swap(); }

/* "START<sep>LEN[<sep>GRAN]" / "START<sep>LEN[<sep>STRIDE<sep>COUNT]", as the probe parses them */
static void add_range(char *tok, char sep)
{
    char *end;
    uint32_t st = (uint32_t)strtoul(tok, &end, 0), ln, gr;
    while (*end == sep || *end == ' ' || *end == '\t') end++;
    ln = (uint32_t)strtoul(end, &end, 0);
    while (*end == sep || *end == ' ' || *end == '\t') end++;
    gr = *end ? (uint32_t)strtoul(end, NULL, 0) : ln;
    if (!gr) gr = ln;
    if (hash_ranges_n >= MAX_RANGES || st < 0x400000u || st + ln > 0xa63000u || !ln) return;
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

static void parse_ranges(const char *v, int masks)
{
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", v);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        if (masks) add_mask(tok, ':');
        else add_range(tok, ':');
    }
}

/* port-work/tools/stateset/stateset.txt: "range START LEN [GRAN]" / "mask START LEN [STRIDE COUNT]" */
static void load_stateset(const char *path)
{
    char line[512];
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "state set %s not found\n", path);
        exit(1);
    }
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *q = line;
        while (*q == ' ' || *q == '\t') q++;
        if (!strncmp(q, "range", 5) && (q[5] == ' ' || q[5] == '\t')) add_range(q + 6, ' ');
        else if (!strncmp(q, "mask", 4) && (q[4] == ' ' || q[4] == '\t')) add_mask(q + 5, ' ');
    }
    fclose(f);
}

#if !defined(__EMSCRIPTEN__) /* a browser tab cannot interrupt its own main thread: the harness times out instead */
/* Watchdog (MBR_WATCHDOG seconds, default 20 headless / off with a window): when no
 * frame reaches the limiter for that long, report every fiber and stop. A spin-on-flag
 * or a wait nobody satisfies then ends the run with a diagnosis instead of a hang. */
static volatile unsigned wd_last_frame;
static unsigned wd_secs, wd_idle;
static void on_alarm(int sig)
{
    (void)sig;
    if (frame_no != wd_last_frame) { wd_last_frame = frame_no; wd_idle = 0; return; }
    if (++wd_idle < wd_secs) return;
    fprintf(stderr, "\nwatchdog: no frame for %u s (last frame %u)\n", wd_secs, frame_no);
    thr_dump_states(stderr);
    hle_log("watchdog: no frame for %u s (last frame %u)\n", wd_secs, frame_no);
    hle_flush_log();
    _exit(4);
}
#endif

void hle_frame_init(void)
{
    const char *v = getenv("MBR_OUT");
    snprintf(out_dir, sizeof out_dir, "%s", v && *v ? v : "out/run/frames");
    mkdirs(out_dir);
    char p[1200];
    snprintf(p, sizeof p, "%s/frames.log", out_dir);
    if (!((v = getenv("MBR_FRAMES_LOG")) && *v == '0')) frames_log = fopen(p, "w"); /* 0: none (long interactive sessions) */
    if ((v = getenv("MBR_EXIT_AT"))) exit_at = (unsigned)strtoul(v, NULL, 10);
    if ((v = getenv("MBR_DUMP_EVERY"))) dump_every = (unsigned)strtoul(v, NULL, 10);
    if ((v = getenv("MBR_LOG_FRAMES"))) log_frames = (unsigned)strtoul(v, NULL, 10);
    if ((v = getenv("MBR_LOG_WINDOW"))) {
        char *dash = strchr(v, '-');
        logwin_a = (unsigned)strtoul(v, NULL, 10);
        logwin_b = dash ? (unsigned)strtoul(dash + 1, NULL, 10) : logwin_a;
    }
    if ((v = getenv("MBR_HASH"))) hash_mode = atoi(v);
    if ((v = getenv("MBR_HASH_RANGES"))) parse_ranges(v, 0);
    if ((v = getenv("MBR_HASH_MASK"))) parse_ranges(v, 1);
    if ((v = getenv("MBR_STATESET")) && *v) load_stateset(v);
    if ((v = getenv("MBR_WATCH")) && *v) {
        char buf[512];
        snprintf(buf, sizeof buf, "%s", v);
        for (char *tok = strtok(buf, ","); tok && watches_n < 8; tok = strtok(NULL, ",")) {
            char *c = strchr(tok, ':');
            uint32_t a = (uint32_t)strtoul(tok, NULL, 0);
            int sz = c ? atoi(c + 1) : 1;
            if (sz != 2 && sz != 4) sz = 1;
            if (a < 0x400000u || a + (uint32_t)sz > 0xa63000u) continue;
            watches[watches_n].addr = a;
            watches[watches_n].size = sz;
            watches_n++;
        }
    }
    if ((v = getenv("MBR_DUMPMEM"))) {
        char buf[512];
        snprintf(buf, sizeof buf, "%s", v);
        for (char *t = strtok(buf, ","); t && dumpmem_n < 8; t = strtok(NULL, ",")) {
            char *c = strchr(t, ':');
            if (!c) continue;
            uint32_t a = (uint32_t)strtoul(t, NULL, 0), n = (uint32_t)strtoul(c + 1, NULL, 0);
            if (a < 0x400000u || !n || a + n > 0xa63000u) continue;
            dumpmem_ranges[dumpmem_n].addr = a;
            dumpmem_ranges[dumpmem_n].len = n;
            dumpmem_n++;
        }
    }
    if ((v = getenv("MBR_DUMPMEM_AT"))) {
        char buf[2048];
        snprintf(buf, sizeof buf, "%s", v);
        for (char *t = strtok(buf, ","); t && dumpmem_at_n < 256; t = strtok(NULL, ",")) dumpmem_at[dumpmem_at_n++] = (unsigned)strtoul(t, NULL, 10);
    }
    if ((v = getenv("MBR_DUMP_AT"))) {
        char buf[2048];
        snprintf(buf, sizeof buf, "%s", v);
        for (char *t = strtok(buf, ","); t && dump_at_n < 256; t = strtok(NULL, ",")) dump_at[dump_at_n++] = (unsigned)strtoul(t, NULL, 10);
    }
    if (frames_log) { /* the probe's header, so port-work/tools/compare_hashes.py reads both */
        fprintf(frames_log, "# frame elapsed_ms limiter_mode fpu_cw replay_mode scene");
        for (int w = 0; w < watches_n; w++) fprintf(frames_log, " w%x", watches[w].addr);
        fprintf(frames_log, "%s\n",
                !hash_mode ? "" : hash_ranges_n ? " [hashes of MBPROBE_HASH_RANGES pieces]" : " [24 hashes of .data in 256 KB chunks, from 0x476000]");
        fprintf(frames_log, "# pieces:");
        if (hash_ranges_n) {
            for (int r = 0; r < hash_ranges_n; r++)
                for (uint32_t a = hash_ranges[r].start; a < hash_ranges[r].start + hash_ranges[r].len; a += hash_ranges[r].gran)
                    fprintf(frames_log, " %#x", a);
        } else {
            for (uint32_t a = DATA_START; a < DATA_END; a += HASH_CHUNK) fprintf(frames_log, " %#x", a);
        }
        fputc('\n', frames_log);
    }
    if ((v = getenv("MBR_INPUT")) && *v) load_script(v);
#if defined(__EMSCRIPTEN__)
    if ((v = getenv("MBR_CANVAS_AT"))) {
        char buf[512];
        snprintf(buf, sizeof buf, "%s", v);
        for (char *t = strtok(buf, ","); t && canvas_at_n < 64; t = strtok(NULL, ",")) canvas_at[canvas_at_n++] = (unsigned)strtoul(t, NULL, 10);
    }
#else
    v = getenv("MBR_WATCHDOG");
    wd_secs = v ? (unsigned)strtoul(v, NULL, 10) : (getenv("MBR_HEADLESS") && atoi(getenv("MBR_HEADLESS")) ? 20u : 0u);
    if (wd_secs) {
        signal(SIGALRM, on_alarm);
        struct itimerval it = { { 1, 0 }, { 1, 0 } };
        setitimer(ITIMER_REAL, &it, NULL);
    }
#endif
    hle_log("frames: out %s, exit at %u, dump every %u, %d dump frames, hash mode %d\n", out_dir, exit_at, dump_every,
            dump_at_n, hash_mode);
}

/* ------------------------------------------------------------------ dumps, exit */
static void dump_target(void)
{
    uint8_t *rgba;
    int w, h;
    if (hle_gfx_read_target(&rgba, &w, &h) != 0) {
        hle_log("frame %u: no render target yet, dump skipped\n", frame_no);
        return;
    }
    uint8_t *rgb = malloc((size_t)w * (size_t)h * 3);
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) memcpy(rgb + 3 * i, rgba + 4 * i, 3);
    char path[1200];
    snprintf(path, sizeof path, "%s/frame_%06u.png", out_dir, frame_no);
    if (png_write(path, w, h, 3, rgb) == 0) hle_log("frame %u: dumped %s\n", frame_no, path);
    free(rgb);
}

/* ------------------------------------------------------------------ MBR_PROFILE=A-B (native)
 * Where a long frame's time goes: while the frame number is in A..B a second host thread
 * signals the main thread 10,000 times a second, the handler notes the program counter it
 * interrupted, and the stop summary lists the host functions seen most (f_ADDRESS is the
 * guest function at that address). The time is the function's own, not its callees'. */
#if !defined(__EMSCRIPTEN__)
#define _DARWIN_C_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>
#define PROF_MAX 200000
static uintptr_t prof_pc[PROF_MAX];
static volatile unsigned long prof_n;
static unsigned prof_a, prof_b;
static volatile int prof_run;
static pthread_t prof_main;

static void prof_signal(int sig, siginfo_t *si, void *uc_)
{
    (void)sig; (void)si;
    ucontext_t *uc = uc_;
    uintptr_t pc = 0;
#if defined(__aarch64__) && defined(__APPLE__)
    pc = (uintptr_t)__darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
#elif defined(__x86_64__) && defined(__APPLE__)
    pc = (uintptr_t)uc->uc_mcontext->__ss.__rip;
#endif
    if (prof_n < PROF_MAX) prof_pc[prof_n++] = pc;
}

static void *prof_thread(void *arg)
{
    (void)arg;
    while (prof_run) {
        usleep(100);
        if (frame_no >= prof_a && frame_no <= prof_b) pthread_kill(prof_main, SIGUSR2);
    }
    return NULL;
}

static void prof_start(void)
{
    const char *v = getenv("MBR_PROFILE");
    if (!v || sscanf(v, "%u-%u", &prof_a, &prof_b) != 2) return;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = prof_signal;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGUSR2, &sa, NULL);
    prof_main = pthread_self();
    pthread_t t;
    prof_run = 1;
    pthread_create(&t, NULL, prof_thread, NULL);
}

static void prof_report(FILE *f)
{
    if (!prof_run) return;
    prof_run = 0;
    static struct { const char *name; unsigned long n; } fn[2048];
    int nf = 0;
    for (unsigned long i = 0; i < prof_n; i++) {
        Dl_info di;
        const char *name = dladdr((void *)prof_pc[i], &di) && di.dli_sname ? di.dli_sname : "?";
        int k;
        for (k = 0; k < nf && fn[k].name != name && strcmp(fn[k].name, name); k++) {}
        if (k == nf) { if (nf == 2048) continue; fn[nf].name = name; fn[nf].n = 0; nf++; }
        fn[k].n++;
    }
    fprintf(f, "  profile of frames %u-%u: %lu samples\n", prof_a, prof_b, (unsigned long)prof_n);
    for (int r = 0; r < 28; r++) {
        int best = -1;
        for (int k = 0; k < nf; k++)
            if (fn[k].n && (best < 0 || fn[k].n > fn[best].n)) best = k;
        if (best < 0) break;
        fprintf(f, "    %-28s %6lu  %5.1f %%\n", fn[best].name, fn[best].n, 100.0 * (double)fn[best].n / (double)prof_n);
        fn[best].n = 0;
    }
}
#else
static void prof_start(void) {}
static void prof_report(FILE *f) { (void)f; }
#endif

void hle_frame_report(FILE *f)
{
    prof_report(f);
    char s[300];
    hle_gfx_stats(s, sizeof s);
    fprintf(f, "  frames: %u; %s\n", frame_no, s);
    hle_heap_report(f);
    hle_views_report(f);
    hle_fast_report(f);
    thr_report(f);
    hle_dshow_report(f);
}

static void finish(const char *why, int dump)
{
    if (dump) dump_target();
    if (frames_log) fflush(frames_log);
    char s[200];
    snprintf(s, sizeof s, "exit: %s at frame %u", why, frame_no);
    hle_stop(s);
}

/* ------------------------------------------------------------------ the limiter override */
/* Background threads in real-time runs get the time the frame has left (hle_thread.c "time
 * slices"): frame_yield() hands over until SLICE_MARGIN before the next 60 Hz deadline, or
 * before the one after it when less than SLICE_MIN would be left (a slow frame: the loading
 * screen then runs at half rate rather than the loader starving). Elsewhere it is the plain
 * yield it always was. */
#define SLICE_MIN 0.004
#if defined(__EMSCRIPTEN__)
#define SLICE_MARGIN 0.002
static double frame_woke; /* host time at which the last frame wait ended: a display refresh */

static void frame_yield(int mode)
{
    const HostConfig *h = host_config();
    if (!thr_slicing() || !h || !h->pace || mode == 0) {
        thr_yield();
        return;
    }
    const double period = 1.0 / hle_game_rate(), now = host_now();
    double end = (frame_woke > 0 && now - frame_woke < 0.25 ? frame_woke : now) + period - SLICE_MARGIN;
    while (end < now + SLICE_MIN) end += period;
    thr_yield_until(end);
}

/* Browser: the wait is one suspension of the wasm stack, ended by the display refresh that
 * carries the next 60 Hz deadline (host_web.c). Unpaced runs do not wait, but still hand
 * the browser a turn now and then so the tab stays alive. Other fibers get the same two
 * chances per frame as in the native loop below (once before the wait, once after); with
 * time slices the second one is only as long as a thread needs to see that what it waited
 * for has arrived (a download, hle_file_web.c), since the frame is due. */
static void pace(int mode)
{
    const HostConfig *h = host_config();
    if (!h) return;
    if (!h->pace || mode == 0) {
        if (h->pace) snd_pump();
        host_breathe();
        return;
    }
    snd_pump(); /* the sound ahead of the mix as it is now: for this wait, and for a next frame that takes long */
    host_frame_wait(); /* paced to the launcher's game speed, 60 by default */
    frame_woke = host_now();
    if (thr_slicing()) thr_yield_until(0);
    else thr_yield();
}
#else
#define SLICE_MARGIN 0.0015
static double next_deadline;

static void frame_yield(int mode)
{
    const HostConfig *h = host_config();
    if (!thr_slicing() || !h || !h->pace || mode == 0) {
        thr_yield();
        return;
    }
    const double period = 1.0 / hle_game_rate(), now = host_now();
    /* the deadline pace() is about to set */
    double end = (next_deadline == 0 || now - next_deadline > 0.25 ? now : next_deadline) + period - SLICE_MARGIN;
    while (end < now + SLICE_MIN) end += period;
    thr_yield_until(end);
}

static void pace(int mode)
{
    const HostConfig *h = host_config();
    if (!h || !h->pace || mode == 0) return;
    const double period = 1.0 / hle_game_rate(); /* the launcher's game speed, 60 by default */
    double now = host_now();
    if (next_deadline == 0 || now - next_deadline > 0.25) next_deadline = now; /* first frame or a long stall: resync */
    next_deadline += period;
    for (;;) {
        now = host_now();
        double left = next_deadline - now;
        if (left <= 0) break;
        if (thr_slicing()) thr_yield_raised(); /* the others had their slice in frame_yield() */
        else thr_yield();
        host_poll();
        snd_pump();
        left = next_deadline - host_now(); /* a thread may have run meanwhile */
        if (left > 0.002) host_sleep(left - 0.0015);
    }
}
#endif

static void frame_limiter(void)
{
    uint32_t esp = cpu.r[R_ESP];
    uint32_t ret = rd32(esp);
    int mode = (int)rd32(esp + 4);
    uint32_t result = 0;
#if defined(__EMSCRIPTEN__)
    double shown = 0; /* host time at which the browser could first take this frame, when that is before its wait */
#endif
    wr32(ADDR_FRAME_COUNTER, rd32(ADDR_FRAME_COUNTER) + 1);
    frame_no++;
    if (frame_no == 1) { t_start = host_now(); prof_start(); }
    log_frame(mode);
    int dump = dump_every && frame_no % dump_every == 0;
    for (int i = 0; i < dump_at_n && !dump; i++) dump = dump_at[i] == frame_no;
    for (int i = 0; i < dumpmem_at_n; i++)
        if (dumpmem_at[i] == frame_no)
            for (int r = 0; r < dumpmem_n; r++) dump_memory(dumpmem_ranges[r].addr, dumpmem_ranges[r].len);
    if (run_script()) dump = 1;
    if (dump) dump_target();
    if (frame_no == 1) hle_log("first frame reached the limiter (mode %d)\n", mode);
    hle_log("--- frame %u\n", frame_no);
    if (exit_at && frame_no == exit_at) finish("MBR_EXIT_AT reached", 0);
    if (frame_no == log_frames) {
        hle_log("frame %u: from here on each call site is logged only for its first occurrences (MBR_LOG_FRAMES)\n", frame_no);
        hle_set_quiet(1);
    }
    if (logwin_a && frame_no == logwin_a) { hle_log("frame %u: verbose logging on (MBR_LOG_WINDOW)\n", frame_no); hle_set_quiet(0); }
    if (logwin_a && frame_no == logwin_b + 1) { hle_log("frame %u: verbose logging off\n", frame_no); hle_set_quiet(1); }
    if (rd32(ADDR_DDRAW)) {
        /* the original waits (pumping messages), then blits the back buffer to the window */
        host_poll();
        if (host_quit_requested()) {
            static int sent;
            if (!sent++) hle_user32_post_close();
        }
        if (!hle_user32_pump()) finish("WM_QUIT", 0);
        if (mode) hle_clock_frame();
        hle_views_frame();
#if defined(__EMSCRIPTEN__)
        /* A paced frame in the browser goes to the canvas now, before the wait, not after it
         * as in the original. The wait ends inside a display refresh's own callback, the keys
         * are read right after it (below), and the game then computes the next frame at once,
         * still inside that callback as a rule. Presented after its wait, that frame lay
         * finished for a whole refresh and went to the browser with the *next* one. Presented
         * here, the browser has it for the refresh it was computed in: one refresh (16.7 ms at
         * 60 Hz) less from a key to its picture, whenever the frame is done before the browser
         * takes the page's picture, and never later than before.
         * The game's own thread is inside this call from here to the old place, so it draws
         * nothing in between. Unattended runs are not paced and keep the original order
         * (their frame dumps and canvas captures are the same as before), as does a call that
         * does not wait (mode 0). */
        const HostConfig *hc = host_config();
        const int early = hc && hc->pace && mode != 0;
        if (early) {
            hle_gfx_present_backbuffer();
            for (int i = 0; i < canvas_at_n; i++)
                if (canvas_at[i] == frame_no) host_canvas_capture(frame_no);
        }
        frame_yield(mode);
        /* What the page's latency readout is told: not when the frame was drawn into the canvas
         * but when the browser can first take it, which is when the wasm next lets go of the
         * main thread. Between the two lies the other threads' slice (frame_yield: up to 12 ms
         * of a loader's work during a battle load, nothing in a fight). */
        if (early) shown = host_now();
        pace(mode);
        if (!early) {
            hle_gfx_present_backbuffer();
            for (int i = 0; i < canvas_at_n; i++)
                if (canvas_at[i] == frame_no) host_canvas_capture(frame_no);
        }
        snd_frame(frame_no);
#else
        frame_yield(mode);
        pace(mode);
        hle_gfx_present_backbuffer();
        snd_frame(frame_no);
#endif
        wr32(ADDR_LAST_HRESULT, 0);
        result = 1;
    }
    hle_input_frame(frame_no); /* controllers: latched here, where scripted keys change too */
#if defined(__EMSCRIPTEN__)
    host_frame_mark(frame_no, (int)result, shown);
#endif
    cpu.r[R_EAX] = result;
    cpu.ret_addr = ret;
    cpu.r[R_ESP] = esp + 4;
}

int rt_override(uint32_t a)
{
    if (a == ADDR_LIMITER) {
        frame_limiter();
        return 1;
    }
    return hle_fast(a);
}
