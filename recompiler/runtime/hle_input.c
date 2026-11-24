/* Controllers and input mapping (hle_input.h).
 *
 * What the game does (recompiler/PROGRESS-gamepads.md has the details and addresses):
 *   - At start-up it enumerates game controllers once (EnumDevices, callback 0x4184e0), up to
 *     16; joystick i drives player i (players 0..3; VS uses 0 and 1). It never enumerates
 *     again, so devices that appear later are invisible to it.
 *   - Each frame FUN_00438800 reads every joystick twice (direction, then buttons), each time
 *     Poll + GetDeviceState(DIJOYSTATE2). It reads lX and lY only (after setting their range to
 *     +-65535, thresholds near +-1/3), never the POV hat, and buttons 0..9 only.
 *   - Button b drives "slot" b; function f (A B C D A+D A+B A+B+C - - PAUSE) reads the slot that
 *     cfg.cfg assigns to it (0x9e2fd0 + 10p + f). Keyboard key f of a player also writes slot
 *     [f], so the keyboard always drives the same functions: its keys are fixed in the exe.
 *
 * So the port offers a fixed number of virtual joysticks (MBR_PADS) at start-up, and the host
 * attaches physical pads to them and detaches them as they come and go; a slot without a pad
 * reads neutral. Everything the game's own configuration expresses (which button is which
 * function) stays in cfg.cfg. The host adds what it cannot: which pad is which player, how a
 * d-pad, hat or stick becomes the two axes, and the keyboard keys.
 *
 * Determinism: the state the game reads is latched once per frame (hle_input_frame, at the
 * same frame boundary where scripted keys change), never read live. Unattended runs see no
 * joysticks unless their script drives a virtual controller, so they enumerate, allocate and
 * behave exactly as before this file existed. */
#include "hle_input.h"
#include "host.h"
#include "host_pad.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

#define MAX_SLOTS 4
#define GUID_D1_BASE 0x4d425230u /* virtual joystick instance GUIDs: {4d42523N-6a6f-7900-...} */

/* ------------------------------------------------------------------ settings */
static int inited, n_slots, host_pads_on, log_pads;

typedef struct {               /* a direction source for a non-standard pad: button, axis side or hat axis */
    char kind;                  /* 0 none, 'b' button, '+'/'-' axis side */
    int index;
} DirSrc;

typedef struct {
    int mode;                   /* 0 auto, 1 none (keyboard only), 2 by id */
    char id[96];
    DirSrc dir[4][2];           /* up down left right, two sources each */
} PlayerCfg;

static struct {
    PlayerCfg player[MAX_SLOTS];
    float deadzone;             /* left stick: radius below which it is neutral (0..1) */
    int stick;                  /* 1: the left stick drives the direction */
    int key_cfg;                /* any keyboard binding given */
    uint8_t keymap[256];        /* physical DIK -> game DIK (0: none) */
} cfg;

/* ------------------------------------------------------------------ the game's keyboard keys */
/* The game's own table at 0x47c27c (15 bytes per player): down, up, left, right, then the keys
 * of functions 0..6. Listed here in the order the configuration names them. */
static const char *const action_names[11] = { "UP", "DOWN", "LEFT", "RIGHT", "A", "B", "C", "D", "AD", "AB", "ABC" };
static const uint8_t game_keys[2][11] = {
    { 0xC8, 0xD0, 0xCB, 0xCD, 0x31, 0x32, 0x33, 0x34, 0x24, 0x25, 0x26 }, /* arrows; N M , . J K L */
    { 0x14, 0x22, 0x21, 0x23, 0x2C, 0x2D, 0x2E, 0x2F, 0x1E, 0x1F, 0x20 }, /* T G F H; Z X C V A S D */
};
#define DIK_F5 0x3F            /* pause, read directly (FUN_0043d9b0); the browser keeps F5 for itself */

/* action index: 0..21 players' keys, 22 pause */
static int action_of(const char *s)
{
    if (!strcasecmp(s, "PAUSE")) return 22;
    if ((s[0] == 'P' || s[0] == 'p') && (s[1] == '1' || s[1] == '2') && s[2] == '.') {
        for (int a = 0; a < 11; a++)
            if (!strcasecmp(s + 3, action_names[a])) return (s[1] - '1') * 11 + a;
    }
    return -1;
}
static uint8_t action_key(int a) { return a == 22 ? DIK_F5 : game_keys[a / 11][a % 11]; }

/* ------------------------------------------------------------------ configuration text */
/* One directive per line, '#' starts a comment:
 *   key ACTION DIK|none   bind a physical key (DirectInput scancode, hex) to P1.UP .. P2.ABC or
 *                         PAUSE; several lines may bind one action; an action with no line keeps
 *                         the game's key; "none" leaves it without a key
 *   pad N auto|none|id TEXT   player N's pad: the next free one, none, or the first whose id
 *                         contains TEXT
 *   deadzone R            left stick neutral radius, 0..0.95 (default 0.4)
 *   stick on|off          whether the left stick moves (default on)
 *   dir N up|down|left|right bI|aI+|aI-   an extra direction source for player N's pad */
static void config_defaults(void)
{
    memset(&cfg, 0, sizeof cfg);
    cfg.deadzone = 0.4f;
    cfg.stick = 1;
    for (int i = 0; i < 256; i++) cfg.keymap[i] = (uint8_t)i;
}

static void config_parse(const char *text, const char *origin)
{
    config_defaults();
    int bound[23] = { 0 };
    struct { int phys, action; } binds[128];
    int nb = 0, bad = 0;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[256];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = 0;
        p = e ? e + 1 : NULL;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char w0[32] = "", w1[32] = "", w2[32] = "", w3[100] = "";
        int n = sscanf(line, "%31s %31s %31s %99[^\r\n]", w0, w1, w2, w3);
        if (n < 1) continue;
        if (!strcasecmp(w0, "key") && n >= 3) {
            int a = action_of(w1);
            if (a < 0) { bad++; continue; }
            bound[a] = 1;
            if (strcasecmp(w2, "none") && nb < 128) {
                long k = strtol(w2, NULL, 16);
                if (k > 0 && k < 256) { binds[nb].phys = (int)k; binds[nb].action = a; nb++; }
                else bad++;
            }
        } else if (!strcasecmp(w0, "pad") && n >= 3) {
            int pl = atoi(w1) - 1;
            if (pl < 0 || pl >= MAX_SLOTS) { bad++; continue; }
            PlayerCfg *pc = &cfg.player[pl];
            if (!strcasecmp(w2, "auto")) pc->mode = 0;
            else if (!strcasecmp(w2, "none")) pc->mode = 1;
            else if (!strcasecmp(w2, "id") && n >= 4) { pc->mode = 2; snprintf(pc->id, sizeof pc->id, "%s", w3); }
            else bad++;
        } else if (!strcasecmp(w0, "deadzone") && n >= 2) {
            float d = (float)atof(w1);
            cfg.deadzone = d < 0 ? 0 : d > 0.95f ? 0.95f : d;
        } else if (!strcasecmp(w0, "stick") && n >= 2) {
            cfg.stick = strcasecmp(w1, "off") != 0;
        } else if (!strcasecmp(w0, "dir") && n >= 4) {
            int pl = atoi(w1) - 1;
            static const char *dn[4] = { "up", "down", "left", "right" };
            int d = -1;
            for (int i = 0; i < 4; i++) if (!strcasecmp(w2, dn[i])) d = i;
            if (pl < 0 || pl >= MAX_SLOTS || d < 0) { bad++; continue; }
            DirSrc s = { 0, 0 };
            if (w3[0] == 'b' || w3[0] == 'B') { s.kind = 'b'; s.index = atoi(w3 + 1); }
            else if (w3[0] == 'a' || w3[0] == 'A') {
                s.index = atoi(w3 + 1);
                size_t l = strlen(w3);
                s.kind = l > 1 && w3[l - 1] == '-' ? '-' : '+';
            }
            if (!s.kind || s.index < 0 || s.index >= 32) { bad++; continue; }
            DirSrc *slot = cfg.player[pl].dir[d][0].kind ? &cfg.player[pl].dir[d][1] : &cfg.player[pl].dir[d][0];
            *slot = s;
        } else bad++;
    }
    /* Keyboard: an action with a configured binding loses its default key; then each binding
     * points its physical key at the action's game key. Keys nobody mentions pass through. */
    for (int a = 0; a < 23; a++)
        if (bound[a]) { cfg.keymap[action_key(a)] = 0; cfg.key_cfg = 1; }
    for (int i = 0; i < nb; i++) cfg.keymap[binds[i].phys] = action_key(binds[i].action);
    hle_log("input: configuration from %s: %d key bindings, deadzone %.2f%s%s\n", origin, nb, (double)cfg.deadzone,
            cfg.stick ? "" : ", stick off", bad ? " (some lines not understood)" : "");
}

/* ------------------------------------------------------------------ start-up */
static int env_int(const char *n, int def)
{
    const char *v = getenv(n);
    return v && *v ? atoi(v) : def;
}

static void input_init(void)
{
    if (inited) return;
    inited = 1;
    config_defaults();
    int headless = env_int("MBR_HEADLESS", 0);
    /* Unattended runs offer no joystick unless the script drives one: their enumeration,
     * allocations and state stay exactly what they were before controllers existed. */
    n_slots = env_int("MBR_PADS", headless && !hle_script_uses_pads() ? 0 : 2);
    if (n_slots < 0) n_slots = 0;
    if (n_slots > MAX_SLOTS) n_slots = MAX_SLOTS;
    host_pads_on = env_int("MBR_PADS_HOST", headless ? 0 : 1);
    log_pads = env_int("MBR_LOG_PADS", 0);
    const char *path = getenv("MBR_CONTROLS");
    if (path && *path) {
        FILE *f = fopen(path, "rb");
        if (f) {
            char buf[16384];
            size_t n = fread(buf, 1, sizeof buf - 1, f);
            buf[n] = 0;
            fclose(f);
            config_parse(buf, path);
        } else hle_log("input: MBR_CONTROLS %s not found, defaults used\n", path);
    }
    hle_log("input: %d virtual joysticks, physical pads %s\n", n_slots, host_pads_on ? "read" : "ignored");
}

/* ------------------------------------------------------------------ keyboard */
const uint8_t *hle_keymap_apply(const uint8_t *host)
{
    if (!inited) input_init();
    if (!cfg.key_cfg) return host;
    static uint8_t out[256];
    memset(out, 0, sizeof out);
    for (int i = 0; i < 256; i++)
        if (host[i] && cfg.keymap[i]) out[cfg.keymap[i]] = 1;
    return out;
}

/* ------------------------------------------------------------------ pads -> what the game reads */
enum { D_UP = 1, D_DOWN = 2, D_LEFT = 4, D_RIGHT = 8 };
typedef struct { uint32_t buttons; int dirs; } PadOut;

static struct {                 /* per physical index: a non-standard pad's hat-as-axis, learned */
    int32_t serial;
    uint16_t hat_axes;          /* bit a: axis a rests outside [-1, 1] (Chrome's encoding of a hat) */
} learned[HOST_PAD_MAX];

static int stick_dirs(float x, float y)
{
    float r = sqrtf(x * x + y * y);
    if (r < cfg.deadzone || r < 0.05f) return 0;
    /* eight equal 45-degree sectors, centred on the cardinal and diagonal directions */
    double ang = atan2(-(double)y, (double)x) * 180.0 / 3.14159265358979323846;
    int sector = (int)floor((ang + 22.5) / 45.0);
    sector = ((sector % 8) + 8) % 8;
    static const int dirs[8] = { D_RIGHT, D_UP | D_RIGHT, D_UP, D_UP | D_LEFT, D_LEFT, D_DOWN | D_LEFT, D_DOWN, D_DOWN | D_RIGHT };
    return dirs[sector];
}

static int hat_axis_dirs(float v)
{
    if (v < -1.05f || v > 1.05f) return 0; /* resting */
    static const int dirs[8] = { D_UP, D_UP | D_RIGHT, D_RIGHT, D_DOWN | D_RIGHT, D_DOWN, D_DOWN | D_LEFT, D_LEFT, D_UP | D_LEFT };
    int i = (int)lroundf((v + 1.0f) * 3.5f);
    return i >= 0 && i < 8 ? dirs[i] : 0;
}

static void map_pad(const HostPad *hp, int phys, const PlayerCfg *pc, PadOut *o)
{
    o->buttons = 0;
    o->dirs = 0;
    if (!hp->connected) return;
    for (int b = 0; b < hp->nbuttons && b < 32; b++) {
        if (hp->buttons[b] <= 0.5f) continue;
        if (hp->standard && b >= 12 && b <= 15) o->dirs |= D_UP << (b - 12);
        else o->buttons |= 1u << b;
    }
    if (!hp->standard) {
        if (hp->hat >= 0) {
            if (hp->hat & 1) o->dirs |= D_UP;
            if (hp->hat & 2) o->dirs |= D_RIGHT;
            if (hp->hat & 4) o->dirs |= D_DOWN;
            if (hp->hat & 8) o->dirs |= D_LEFT;
        }
        if (phys >= 0) {
            if (learned[phys].serial != hp->serial) { learned[phys].serial = hp->serial; learned[phys].hat_axes = 0; }
            for (int a = 0; a < hp->naxes && a < 16; a++)
                if (hp->axes[a] > 1.05f) learned[phys].hat_axes |= (uint16_t)(1u << a);
            for (int a = 0; a < hp->naxes && a < 16; a++)
                if (learned[phys].hat_axes & (1u << a)) o->dirs |= hat_axis_dirs(hp->axes[a]);
        }
    }
    int stick_ok = cfg.stick && hp->naxes >= 2;
    if (phys >= 0 && !hp->standard && (learned[phys].hat_axes & 3)) stick_ok = 0;
    if (stick_ok) o->dirs |= stick_dirs(hp->axes[0], hp->axes[1]);
    if (pc)
        for (int d = 0; d < 4; d++)
            for (int k = 0; k < 2; k++) {
                const DirSrc *s = &pc->dir[d][k];
                if (s->kind == 'b' && s->index < hp->nbuttons && hp->buttons[s->index] > 0.5f) o->dirs |= 1 << d;
                if ((s->kind == '+' || s->kind == '-') && s->index < hp->naxes) {
                    float v = hp->axes[s->index];
                    if (v >= -1.05f && v <= 1.05f && (s->kind == '+' ? v > 0.5f : v < -0.5f)) o->dirs |= 1 << d;
                }
            }
}

/* ------------------------------------------------------------------ per-frame latch */
static HostPad hpads[HOST_PAD_MAX];
static int32_t assigned[MAX_SLOTS];    /* serial of the physical pad attached to each slot, 0 none */
static int assigned_idx[MAX_SLOTS];
static struct { uint32_t buttons; int dirs; } latch[MAX_SLOTS];
static struct { int32_t min, max; } range[MAX_SLOTS][3]; /* lX lY lZ, as SetProperty(DIPROP_RANGE) left them */

static void assign_pads(void)
{
    int taken[HOST_PAD_MAX] = { 0 };
    for (int s = 0; s < n_slots; s++) {        /* keep pads that are still there */
        assigned_idx[s] = -1;
        if (!assigned[s] || cfg.player[s].mode == 1) { assigned[s] = 0; continue; }
        for (int i = 0; i < HOST_PAD_MAX; i++)
            if (hpads[i].connected && hpads[i].serial == assigned[s] && !taken[i]) { assigned_idx[s] = i; taken[i] = 1; break; }
        if (assigned_idx[s] < 0) {
            hle_log("input: player %d's pad was disconnected\n", s + 1);
            assigned[s] = 0;
        }
    }
    for (int pass = 0; pass < 2; pass++)      /* by id first, then the free pads in order */
        for (int s = 0; s < n_slots; s++) {
            const PlayerCfg *pc = &cfg.player[s];
            if (assigned[s] || pc->mode == 1 || (pass == 0) != (pc->mode == 2)) continue;
            for (int i = 0; i < HOST_PAD_MAX; i++) {
                if (!hpads[i].connected || taken[i]) continue;
                if (pc->mode == 2 && !strcasestr(hpads[i].id, pc->id)) continue;
                assigned[s] = hpads[i].serial;
                assigned_idx[s] = i;
                taken[i] = 1;
                hle_log("input: pad %d (%s%s) is player %d\n", i, hpads[i].id, hpads[i].standard ? ", standard layout" : "", s + 1);
                break;
            }
        }
}

#if defined(__EMSCRIPTEN__)
/* Configuration and live button assignments from the page (web/lib/controls-*.js). Both are
 * taken here, at the frame boundary, never from an event handler. */
EM_JS(int, js_controls_take, (char *buf, int cap), {
    const m = Module.mbr || {};
    if (typeof m.controlsText !== 'string') return -1;
    const bytes = new TextEncoder().encode(m.controlsText);
    m.controlsText = null;
    const n = Math.min(bytes.length, cap - 1);
    HEAPU8.set(bytes.subarray(0, n), buf);
    HEAPU8[buf + n] = 0;
    return n;
});
EM_JS(int, js_padcfg_take, (uint8_t *out), {
    const m = Module.mbr || {};
    if (!m.padcfgQueue || !m.padcfgQueue.length) return -1;
    const c = m.padcfgQueue.shift();
    for (let i = 0; i < 10; i++) HEAPU8[out + i] = c.slots[i];
    HEAPU8[out + 10] = c.menu[0];
    HEAPU8[out + 11] = c.menu[1];
    HEAPU8[out + 12] = c.macros;
    return c.player;
});
#endif

static void take_page_input(void)
{
#if defined(__EMSCRIPTEN__)
    static char buf[16384];
    if (js_controls_take(buf, (int)sizeof buf) >= 0) config_parse(buf, "the page");
    uint8_t c[13];
    int p;
    while ((p = js_padcfg_take(c)) >= 0) {
        if (p > 3) continue;
        /* the same bytes the launcher's controller dialog writes (0x444320, 0x4447ff, 0x4444e4);
         * the game saves them to cfg.cfg itself when it next writes the file */
        for (int i = 0; i < 10; i++) wr8(0x9e2fd0u + 10u * (uint32_t)p + (uint32_t)i, c[i]);
        wr8(0x9e2ff8u + 2u * (uint32_t)p, c[10]);
        wr8(0x9e2ff9u + 2u * (uint32_t)p, c[11]);
        wr8(0xa46174u + (uint32_t)p, (rd8(0xa46174u + (uint32_t)p) & ~7u) | (c[12] & 7u));
        hle_log("input: player %d's button configuration changed by the page\n", p + 1);
    }
#endif
}

void hle_input_frame(unsigned frame)
{
    if (!inited) input_init();
    take_page_input();
    if (!n_slots) return;
    if (host_pads_on && host_config()) host_pads_read(hpads, HOST_PAD_MAX);
    else memset(hpads, 0, sizeof hpads);
    assign_pads();
    const uint8_t *sp = hle_script_pads();
    const float *sa = hle_script_axes();
    for (int s = 0; s < n_slots; s++) {
        PadOut o = { 0, 0 }, so = { 0, 0 };
        if (assigned_idx[s] >= 0) map_pad(&hpads[assigned_idx[s]], assigned_idx[s], &cfg.player[s], &o);
        /* the scripted controller of this player: a standard-layout pad that is always there */
        HostPad v;
        memset(&v, 0, sizeof v);
        v.connected = 1;
        v.standard = 1;
        v.nbuttons = 32;
        v.naxes = 4;
        v.hat = -1;
        for (int b = 0; b < 32; b++) v.buttons[b] = sp[s * 64 + b] ? 1.0f : 0.0f;
        for (int a = 0; a < 4; a++) v.axes[a] = sa[s * 4 + a];
        map_pad(&v, -1, NULL, &so);
        uint32_t buttons = o.buttons | so.buttons;
        int dirs = o.dirs | so.dirs;
        /* opposite directions resolve as the game's keyboard code does: down beats up, left beats right */
        if ((dirs & D_UP) && (dirs & D_DOWN)) dirs &= ~D_UP;
        if ((dirs & D_LEFT) && (dirs & D_RIGHT)) dirs &= ~D_RIGHT;
        if (log_pads && (buttons != latch[s].buttons || dirs != latch[s].dirs))
            hle_log("frame %u: joystick %d buttons %08x dirs %x\n", frame, s, buttons, dirs);
        latch[s].buttons = buttons;
        latch[s].dirs = dirs;
    }
}

/* ------------------------------------------------------------------ DirectInput side */
int hle_input_joy_of_guid(uint32_t g)
{
    if (!inited) input_init();
    uint32_t d1 = rd32(g);
    if (d1 - GUID_D1_BASE >= (uint32_t)n_slots) return -1;
    if (rd16(g + 4) != 0x6a6f || rd16(g + 6) != 0x7900) return -1;
    return (int)(d1 - GUID_D1_BASE);
}

uint32_t hle_input_EnumDevices(HleCtx *c)
{
    if (!inited) input_init();
    uint32_t type = ARG(1), cb = ARG(2), ref = ARG(3);
    int offered = 0;
    for (int s = 0; s < MAX_SLOTS; s++)
        for (int a = 0; a < 3; a++) { range[s][a].min = 0; range[s][a].max = 65535; } /* DirectInput's default */
    if ((type == 0 || type == 4) && cb) { /* DI8DEVCLASS_ALL or DI8DEVCLASS_GAMECTRL */
        uint32_t mark = guest_stack_mark();
        uint32_t d = guest_stack_push_bytes(NULL, 580);
        for (int s = 0; s < n_slots; s++) {
            guest_memset(d, 0, 580);
            wr32(d, 580);                              /* DIDEVICEINSTANCEA */
            wr32(d + 4, GUID_D1_BASE + (uint32_t)s);   /* guidInstance */
            wr16(d + 8, 0x6a6f);
            wr16(d + 10, 0x7900);
            wr32(d + 20, 0x4d425250u);                 /* guidProduct */
            wr16(d + 24, 0x6a6f);
            wr16(d + 26, 0x7900);
            wr32(d + 36, 0x00010215u);                 /* DI8DEVTYPE_GAMEPAD, standard, HID */
            char name[32];
            snprintf(name, sizeof name, "Controller %d", s + 1);
            gput_str(d + 40, name, 260);
            gput_str(d + 300, "Virtual controller", 260);
            wr16(d + 576, 1);                          /* generic desktop */
            wr16(d + 578, 5);                          /* game pad */
            uint32_t args[2] = { d, ref };
            offered++;
            if (guest_call(cb, 2, args) == 0) break;   /* DIENUM_STOP */
        }
        guest_stack_release(mark);
    }
    hle_log("  EnumDevices(type %u): %d virtual joysticks offered\n", type, offered);
    return 0;
}

void hle_input_joy_property(int slot, uint32_t prop, uint32_t h)
{
    if (slot < 0 || slot >= MAX_SLOTS || prop != 4 || !h) return; /* DIPROP_RANGE only */
    if (rd32(h) < 24 || rd32(h + 12) != 1) return;                 /* DIPROPRANGE, DIPH_BYOFFSET */
    uint32_t obj = rd32(h + 8);
    if (obj > 8 || obj % 4) return;                                /* lX, lY, lZ */
    range[slot][obj / 4].min = (int32_t)rd32(h + 16);
    range[slot][obj / 4].max = (int32_t)rd32(h + 20);
}

void hle_input_joy_state(int slot, uint32_t out, uint32_t n)
{
    guest_memset(out, 0, n);
    if (slot < 0 || slot >= n_slots || (n != 0x110 && n != 0x50)) return; /* DIJOYSTATE2, DIJOYSTATE */
    int dirs = latch[slot].dirs;
    for (int a = 0; a < 3; a++) {
        int32_t lo = range[slot][a].min, hi = range[slot][a].max;
        int32_t v = (int32_t)(((int64_t)lo + hi) / 2);
        if (a == 0 && (dirs & D_LEFT)) v = lo;
        if (a == 0 && (dirs & D_RIGHT)) v = hi;
        if (a == 1 && (dirs & D_UP)) v = lo;
        if (a == 1 && (dirs & D_DOWN)) v = hi;
        wr32(out + 4u * (uint32_t)a, (uint32_t)v);
    }
    for (int i = 0; i < 4; i++) wr32(out + 0x20 + 4u * (uint32_t)i, 0xFFFFFFFFu); /* POV centred */
    for (int b = 0; b < 32; b++)
        if (latch[slot].buttons & (1u << b)) wr8(out + 0x30 + (uint32_t)b, 0x80);
}

/* ------------------------------------------------------------------ script names */
int hle_input_pad_code(const char *name)
{
    if (strncasecmp(name, "PAD", 3) || name[3] < '1' || name[3] > '4' || name[4] != '.') return -1;
    int p = name[3] - '1';
    const char *c = name + 5;
    static const struct { const char *n; int b; } named[] = {
        { "A", 0 }, { "SOUTH", 0 }, { "B", 1 }, { "EAST", 1 }, { "X", 2 }, { "WEST", 2 }, { "Y", 3 }, { "NORTH", 3 },
        { "LB", 4 }, { "RB", 5 }, { "LT", 6 }, { "RT", 7 }, { "BACK", 8 }, { "SELECT", 8 }, { "START", 9 },
        { "LS", 10 }, { "RS", 11 }, { "UP", 12 }, { "DOWN", 13 }, { "LEFT", 14 }, { "RIGHT", 15 }, { "HOME", 16 },
    };
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (!strcasecmp(c, named[i].n)) return HLE_PAD_CODE_BASE + p * 64 + named[i].b;
    if ((c[0] == 'B' || c[0] == 'b') && isdigit((unsigned char)c[1])) {
        int b = atoi(c + 1);
        if (b >= 0 && b < 32) return HLE_PAD_CODE_BASE + p * 64 + b;
    }
    return -1;
}

int hle_input_pad_axis(const char *name)
{
    if (strncasecmp(name, "PAD", 3) || name[3] < '1' || name[3] > '4' || name[4] != '.') return -1;
    static const char *axes[4] = { "LX", "LY", "RX", "RY" };
    for (int a = 0; a < 4; a++)
        if (!strcasecmp(name + 5, axes[a])) return (name[3] - '1') * 4 + a;
    return -1;
}
