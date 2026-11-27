/* HLE core: configuration, thunks, import binding, call log, callbacks, COM objects. */
#include "hle.h"
#include "hle_thread.h"
#include "host.h"
#include "layout.h"
#include "hle_sound.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
/* the page shows this and the test harness records it: the stop reason is the proof that
 * a run ended where it should (and not in a trap) */
EM_JS(void, js_host_stopped, (const char *why, int ok, double calls, double traps, int unimplemented), {
    if (Module.mbr && Module.mbr.onStop) Module.mbr.onStop(UTF8ToString(why), !!ok, calls, traps, unimplemented);
});
#endif

static HleConfig cfg;
const HleConfig *hle_config(void) { return &cfg; }

static void envstr(char *dst, size_t n, const char *var, const char *def)
{
    const char *v = getenv(var);
    snprintf(dst, n, "%s", v && *v ? v : def);
}

static void mkdirs(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    mkdir(tmp, 0755);
}

static FILE *logf_;
static int log_off; /* MBR_LOG=/dev/null (the browser's game page): nothing is formatted at all */

void hle_config_init(void)
{
    envstr(cfg.game_dir, sizeof cfg.game_dir, "MBR_GAME_DIR", ".");
    char def[1100];
    snprintf(def, sizeof def, "%s/mbr.exe", cfg.game_dir);
    envstr(cfg.exe_path, sizeof cfg.exe_path, "MBR_EXE", def);
    snprintf(def, sizeof def, "%s/../..", cfg.game_dir);
    envstr(cfg.drive_c, sizeof cfg.drive_c, "MBR_DRIVE_C", def);
    envstr(cfg.overlay_dir, sizeof cfg.overlay_dir, "MBR_OVERLAY", "out/run/overlay");
    envstr(cfg.guest_dir, sizeof cfg.guest_dir, "MBR_GUEST_DIR", "C:\\Games\\MeltyBloodReACT");
    envstr(cfg.log_path, sizeof cfg.log_path, "MBR_LOG", "out/run/hle.log");
    const char *st = getenv("MBR_STOP_AT"); /* set but empty: never stop */
    snprintf(cfg.stop_at, sizeof cfg.stop_at, "%s", st ? st : "");
    const char *s = getenv("MBR_SOUND");
    cfg.sound = s && *s ? *s == '1' : -1;
    s = getenv("MBR_INITIAL_ESP");
    cfg.initial_esp = s ? (uint32_t)strtoul(s, NULL, 16) : 0x0012FF00u; /* matches Wine: GetVersionExA(0012fddc) */
    mkdirs(cfg.overlay_dir);
    log_off = strcmp(cfg.log_path, "/dev/null") == 0;
    if (strcmp(cfg.log_path, "-") == 0) {
        logf_ = stderr;
    } else {
        char dir[1024];
        snprintf(dir, sizeof dir, "%s", cfg.log_path);
        char *sl = strrchr(dir, '/');
        if (sl) { *sl = 0; mkdirs(dir); }
        logf_ = fopen(cfg.log_path, "w");
        if (!logf_) { perror(cfg.log_path); exit(1); }
    }
    if (getenv("MBR_LOG_UNBUFFERED")) setvbuf(logf_, NULL, _IONBF, 0); /* nothing is lost when a run dies in a trap */
    hle_log("config: game_dir=%s drive_c=%s overlay=%s guest_dir=%s stop_at=%s sound=%d\n",
            cfg.game_dir, cfg.drive_c, cfg.overlay_dir, cfg.guest_dir, cfg.stop_at, cfg.sound);
}

/* ------------------------------------------------------------------ logging */
void hle_log(const char *fmt, ...)
{
    if (log_off) return;
    static int times = -1; /* MBR_LOG_TIMES=1: every entry starts with the host time in ms */
    if (times < 0) { const char *v = getenv("MBR_LOG_TIMES"); times = v && atoi(v); }
    if (times) fprintf(logf_ ? logf_ : stderr, "%10.2f ", host_now() * 1e3);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(logf_ ? logf_ : stderr, fmt, ap);
    va_end(ap);
}

void hle_flush_log(void)
{
    if (logf_) fflush(logf_);
}

static unsigned long n_calls;
static int quiet;
static unsigned quiet_repeat = 20;
int hle_log_verbose(void) { return !quiet && !log_off; }
void hle_set_quiet(int on)
{
    const char *v = getenv("MBR_LOG_REPEAT");
    if (v) quiet_repeat = (unsigned)strtoul(v, NULL, 10);
    quiet = on;
}

/* per-entry-point call counts for quiet logging (open addressing on the HleDef pointer) */
#define CALLCOUNT_SLOTS 4096
static struct { const HleDef *d; unsigned long n; } callcount[CALLCOUNT_SLOTS];
static unsigned long count_call(const HleDef *d)
{
    size_t h = ((uintptr_t)d >> 4) & (CALLCOUNT_SLOTS - 1);
    while (callcount[h].d && callcount[h].d != d) h = (h + 1) & (CALLCOUNT_SLOTS - 1);
    callcount[h].d = d;
    return ++callcount[h].n;
}
#define MAX_UNIMPL 256
static const HleDef *unimpl[MAX_UNIMPL];
static unsigned long unimpl_count[MAX_UNIMPL];
static int n_unimpl;

void hle_note_unimplemented(const HleDef *d)
{
    for (int i = 0; i < n_unimpl; i++)
        if (unimpl[i] == d) { unimpl_count[i]++; return; }
    if (n_unimpl < MAX_UNIMPL) { unimpl[n_unimpl] = d; unimpl_count[n_unimpl++] = 1; }
    hle_log("  ^ not implemented: returned 0\n");
}

void hle_stop(const char *why)
{
    hle_log("STOP: %s\n", why);
    fprintf(stderr, "stop: %s\n", why);
    fprintf(stderr, "  HLE calls: %lu, unknown-target traps: %lu, unimplemented imports called: %d\n",
            n_calls, rt_trap_count(), n_unimpl);
    for (int i = 0; i < n_unimpl; i++)
        fprintf(stderr, "    %s.%s x%lu\n", unimpl[i]->dll, unimpl[i]->name, unimpl_count[i]);
    unsigned rt_functions_entered(void);
    if (rt_functions_entered())
        fprintf(stderr, "  distinct guest functions entered: %u of %zu\n", rt_functions_entered(), g_guest_func_count);
    hle_frame_report(stderr);
    snd_report(stderr);
    snd_shutdown();
    fprintf(stderr, "  call log: %s\n", cfg.log_path);
    hle_flush_log();
    int ok = strncmp(why, "reached ", 8) == 0 || strncmp(why, "exit: ", 6) == 0 || strcmp(why, "ExitProcess(0)") == 0;
#if defined(__EMSCRIPTEN__)
    /* with suspended stacks around, Emscripten may keep its runtime alive at exit() and
     * skip the stdio flush: the page reads frames.log and the dumps right after this */
    fflush(NULL);
    js_host_stopped(why, ok, (double)n_calls, (double)rt_trap_count(), n_unimpl);
#endif
    exit(ok ? 0 : 2);
}

/* Wine-relay-shaped call lines: "Call KERNEL32.GetVersion() ret=0046917d" */
static void fmt_arg(char *out, size_t n, char kind, uint32_t v)
{
    if (kind == 's' && v) {
        /* same escaping as Wine's debugstr_a, so strings compare with the relay trace */
        const char *p = gstr(v);
        char esc[400];
        size_t k = 0, i = 0;
        for (; p[i] && i < 80 && k < sizeof esc - 8; i++) {
            unsigned char ch = (unsigned char)p[i];
            if (ch == '\n') { esc[k++] = '\\'; esc[k++] = 'n'; }
            else if (ch == '\r') { esc[k++] = '\\'; esc[k++] = 'r'; }
            else if (ch == '\t') { esc[k++] = '\\'; esc[k++] = 't'; }
            else if (ch == '"' || ch == '\\') { esc[k++] = '\\'; esc[k++] = (char)ch; }
            else if (ch < 0x20 || ch >= 0x7f) k += (size_t)snprintf(esc + k, sizeof esc - k, "\\x%02x", ch);
            else esc[k++] = (char)ch;
        }
        esc[k] = 0;
        snprintf(out, n, "%08x \"%s\"%s", v, esc, p[i] ? "..." : "");
    } else if (kind == 'r' && v >= 0x10000) {
        fmt_arg(out, n, 's', v);
    } else if (kind == 'w' && v) {
        /* Wine's debugstr_w escaping */
        char s[600];
        size_t k = 0;
        uint32_t a = v;
        int cnt = 0;
        for (; cnt < 80 && k < sizeof s - 8; a += 2, cnt++) {
            uint16_t ch = rd16(a);
            if (!ch) break;
            if (ch == '\n') { s[k++] = '\\'; s[k++] = 'n'; }
            else if (ch == '\r') { s[k++] = '\\'; s[k++] = 'r'; }
            else if (ch == '\t') { s[k++] = '\\'; s[k++] = 't'; }
            else if (ch == '"' || ch == '\\') { s[k++] = '\\'; s[k++] = (char)ch; }
            else if (ch < 0x20 || ch > 0x7e) k += (size_t)snprintf(s + k, sizeof s - k, "\\%04x", ch);
            else s[k++] = (char)ch;
        }
        s[k] = 0;
        snprintf(out, n, "%08x L\"%s\"%s", v, s, (cnt == 80 && rd16(a)) ? "..." : "");
    } else if (kind == 'g' && v) {
        char g[40];
        guid_str(v, g);
        snprintf(out, n, "%08x %s", v, g);
    } else {
        snprintf(out, n, "%08x", v);
    }
}

static void log_call(const HleDef *d, HleCtx *c)
{
    char line[1200];
    size_t k = 0;
    int nargs = d->argbytes / 4;
    const char *dll = d->dll;
    char dllname[32];
    snprintf(dllname, sizeof dllname, "%s", dll);
    char *dot = strstr(dllname, ".DLL");
    if (dot) *dot = 0;
    k += (size_t)snprintf(line + k, sizeof line - k, "Call %s%s%s(", strcmp(dllname, "COM") ? dllname : "COM ",
                          strcmp(dllname, "COM") ? "." : "", d->name);
    for (int i = 0; i < nargs && k < sizeof line - 200; i++) {
        char a[300];
        char kind = (d->fmt && (int)strlen(d->fmt) > i) ? d->fmt[i] : 'x';
        fmt_arg(a, sizeof a, kind, ARG(i));
        k += (size_t)snprintf(line + k, sizeof line - k, "%s%s", i ? "," : "", a);
    }
    snprintf(line + k, sizeof line - k, ") ret=%08x\n", c->ret);
    hle_log("%s", line);
}

/* ------------------------------------------------------------------ thunks */
#define MAX_THUNKS ((HLE_THUNK_HI - HLE_THUNK_BASE) / 16)
static const HleDef *thunks[MAX_THUNKS];
static uint32_t n_thunks;

uint32_t hle_thunk_for(const HleDef *d)
{
    for (uint32_t i = 0; i < n_thunks; i++)
        if (thunks[i] == d) return HLE_THUNK_BASE + 16 * i;
    if (n_thunks >= MAX_THUNKS) { fprintf(stderr, "out of HLE thunks\n"); exit(1); }
    thunks[n_thunks] = d;
    return HLE_THUNK_BASE + 16 * n_thunks++;
}

void hle_invoke(const HleDef *d)
{
    HleCtx c = { cpu.r[R_ESP], rd32(cpu.r[R_ESP]), d };
    n_calls++;
    int logged = !log_off && (!quiet || count_call(d) <= quiet_repeat || !d->impl);
    if (logged) log_call(d, &c);
    if (cfg.stop_at[0] && strcmp(d->name, cfg.stop_at) == 0) {
        char why[200];
        snprintf(why, sizeof why, "reached %s.%s (called from %08x)", d->dll, d->name, c.ret);
        hle_stop(why);
    }
    uint32_t r;
    if (d->impl) {
        r = d->impl(&c);
    } else if (strcmp(d->dll, "COM") == 0) {
        char why[200];
        snprintf(why, sizeof why, "unimplemented COM method %s (called from %08x)", d->name, c.ret);
        hle_stop(why);
    } else {
        hle_note_unimplemented(d);
        r = 0;
    }
    cpu.r[R_EAX] = r;
    cpu.r[R_ESP] = c.esp + 4u + (uint32_t)d->argbytes;
    cpu.ret_addr = c.ret;
    if (logged) { /* only then: over a million calls a match, nearly all of them not logged */
        char dllname[32];
        snprintf(dllname, sizeof dllname, "%s", d->dll);
        char *dot = strstr(dllname, ".DLL");
        if (dot) *dot = 0;
        hle_log("Ret  %s%s%s() retval=%08x ret=%08x\n", strcmp(dllname, "COM") ? dllname : "COM ",
                strcmp(dllname, "COM") ? "." : "", d->name, r, c.ret);
    }
    if (thr_preempt_armed) thr_preempt_point(); /* a background thread's time slice (hle_thread.c) */
}

void hle_call_thunk(uint32_t addr)
{
    uint32_t i = (addr - HLE_THUNK_BASE) / 16;
    if ((addr & 15) || i >= n_thunks) {
        hle_log("TRAP call into HLE thunk area at %08x with no thunk\n", addr);
        hle_stop("bad thunk");
    }
    hle_invoke(thunks[i]);
}

/* ------------------------------------------------------------------ registry */
static const struct { const HleDef *defs; const size_t *count; } modules[] = {
    { hle_kernel32, &hle_kernel32_count },
    { hle_user32, &hle_user32_count },
    { hle_misc, &hle_misc_count },
    { hle_ddraw, &hle_ddraw_count },
};

const HleDef *hle_find(const char *dll, const char *name)
{
    for (size_t m = 0; m < sizeof modules / sizeof modules[0]; m++)
        for (size_t i = 0; i < *modules[m].count; i++) {
            const HleDef *d = &modules[m].defs[i];
            if (strcasecmp(d->dll, dll) == 0 && strcmp(d->name, name) == 0) return d;
        }
    return NULL;
}

static const HleDef **import_defs;

void hle_call_import(int index)
{
    hle_invoke(import_defs[index]);
}

void hle_init(void)
{
    import_defs = calloc(g_import_count, sizeof *import_defs);
    int implemented = 0;
    for (size_t i = 0; i < g_import_count; i++) {
        const ImportDesc *im = &g_imports[i];
        const HleDef *impl = hle_find(im->dll, im->name);
        HleDef *d = malloc(sizeof *d);
        d->dll = im->dll;
        d->name = im->name;
        d->argbytes = im->argbytes;
        d->fmt = impl ? impl->fmt : "";
        d->impl = impl ? impl->impl : NULL;
        if (impl && impl->argbytes >= 0 && impl->argbytes != im->argbytes)
            hle_log("warning: %s.%s argbytes %d in HLE vs %d in import table\n", im->dll, im->name, impl->argbytes,
                    im->argbytes);
        if (impl && impl->impl) implemented++;
        import_defs[i] = d;
        wr32(im->slot, hle_thunk_for(d));
    }
    hle_log("imports: %zu bound, %d implemented, %zu logged-only stubs\n", g_import_count, implemented,
            g_import_count - (size_t)implemented);
}

/* ------------------------------------------------------------------ guest memory helpers */
static uint32_t hle_brk = HLE_DATA_LO;

uint32_t hle_alloc(uint32_t size)
{
    uint32_t a = (hle_brk + 15u) & ~15u;
    if (a + size > HLE_DATA_HI) { fprintf(stderr, "HLE data region exhausted\n"); exit(1); }
    hle_brk = a + size;
    memset(G2H(a), 0, size);
    return a;
}

uint32_t hle_strdup(const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    uint32_t a = hle_alloc(n);
    memcpy(G2H(a), s, n);
    return a;
}

const char *gstr(uint32_t a) { return a ? (const char *)G2H(a) : ""; }

void gput_str(uint32_t dst, const char *s, uint32_t max)
{
    if (!max) return;
    uint32_t n = (uint32_t)strlen(s);
    if (n >= max) n = max - 1;
    memcpy(G2H(dst), s, n);
    wr8(dst + n, 0);
}

void ggetmem(void *dst, uint32_t src, uint32_t n) { memcpy(dst, G2H(src), n); }
void gputmem(uint32_t dst, const void *src, uint32_t n) { memcpy(G2H(dst), src, n); }

/* ------------------------------------------------------------------ host -> guest calls */
uint32_t guest_stack_mark(void) { return cpu.r[R_ESP]; }
void guest_stack_release(uint32_t mark) { cpu.r[R_ESP] = mark; }

uint32_t guest_stack_push_bytes(const void *data, uint32_t n)
{
    cpu.r[R_ESP] = (cpu.r[R_ESP] - ((n + 3u) & ~3u)) & ~3u;
    if (data) memcpy(G2H(cpu.r[R_ESP]), data, n);
    else memset(G2H(cpu.r[R_ESP]), 0, n);
    return cpu.r[R_ESP];
}

uint32_t guest_call(uint32_t fn, int nargs, const uint32_t *args)
{
    uint32_t saved[8];
    memcpy(saved, cpu.r, sizeof saved);
    uint32_t saved_ret = cpu.ret_addr, saved_fn = cpu.cur_fn;
    uint32_t esp = cpu.r[R_ESP];
    for (int i = nargs - 1; i >= 0; i--) { esp -= 4; wr32(esp, args[i]); }
    esp -= 4;
    wr32(esp, CALLBACK_RET_MAGIC);
    cpu.r[R_ESP] = esp;
    call_indirect(fn, 0);
    if (cpu.ret_addr != CALLBACK_RET_MAGIC) {
        hle_log("TRAP callback %08x returned to %08x instead of the HLE caller\n", fn, cpu.ret_addr);
        hle_stop("callback return mismatch");
    }
    if (cpu.r[R_ESP] != esp + 4u + 4u * (uint32_t)nargs)
        hle_log("warning: callback %08x left esp %08x, expected %08x (not stdcall?)\n", fn, cpu.r[R_ESP],
                esp + 4u + 4u * (uint32_t)nargs);
    if (cpu.r[R_EBX] != saved[R_EBX] || cpu.r[R_ESI] != saved[R_ESI] || cpu.r[R_EDI] != saved[R_EDI] ||
        cpu.r[R_EBP] != saved[R_EBP])
        hle_log("warning: callback %08x did not preserve ebx/esi/edi/ebp\n", fn);
    uint32_t r = cpu.r[R_EAX];
    memcpy(cpu.r, saved, sizeof saved);
    cpu.ret_addr = saved_ret;
    cpu.cur_fn = saved_fn;
    return r;
}

/* ------------------------------------------------------------------ COM */
#define MAX_CLASSES 64
static ComClass *classes[MAX_CLASSES];
static int n_classes;

static int class_id(ComClass *cls)
{
    for (int i = 0; i < n_classes; i++)
        if (classes[i] == cls) return i;
    if (n_classes >= MAX_CLASSES) { fprintf(stderr, "too many COM classes\n"); exit(1); }
    classes[n_classes] = cls;
    return n_classes++;
}

/* freed objects by size (12 + extra, rounded to 16), so long runs do not exhaust the HLE data region */
#define COM_FREE_CLASSES 72
static uint32_t com_freelist[COM_FREE_CLASSES];

uint32_t com_new(ComClass *cls, uint32_t extra)
{
    if (!cls->vtbl) {
        cls->vtbl = hle_alloc(4u * (uint32_t)cls->count);
        for (int i = 0; i < cls->count; i++) wr32(cls->vtbl + 4u * (uint32_t)i, hle_thunk_for(&cls->methods[i]));
    }
    uint32_t size = (12 + extra + 15u) & ~15u, fc = size / 16;
    uint32_t obj;
    if (fc < COM_FREE_CLASSES && com_freelist[fc]) {
        obj = com_freelist[fc];
        com_freelist[fc] = rd32(obj + 12);
        guest_memset(obj, 0, size);
    } else {
        obj = hle_alloc(size);
    }
    wr32(obj, cls->vtbl);
    wr32(obj + 4, 1);
    wr32(obj + 8, (uint32_t)class_id(cls) | (fc << 16));
    if (!quiet) hle_log("  COM object %08x created: %s\n", obj, cls->name);
    return obj;
}

void com_free(uint32_t obj)
{
    uint32_t fc = rd32(obj + 8) >> 16;
    wr32(obj + 8, 0xFFFFu);  /* class id no longer valid: a use after free traps in com_class_of */
    if (fc && fc < COM_FREE_CLASSES) {
        wr32(obj + 12, com_freelist[fc]);
        com_freelist[fc] = obj;
    }
}

ComClass *com_class_of(uint32_t obj)
{
    uint32_t id = rd32(obj + 8) & 0xFFFFu;
    if (id >= (uint32_t)n_classes) {
        hle_log("TRAP %08x is not an HLE COM object\n", obj);
        hle_stop("bad COM object");
    }
    return classes[id];
}

uint32_t com_extra(uint32_t obj) { return obj + 12; }

void guid_str(uint32_t a, char out[40])
{
    uint8_t g[16];
    ggetmem(g, a, 16);
    snprintf(out, 40, "{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}", g[0] | g[1] << 8 | g[2] << 16 | (uint32_t)g[3] << 24,
             g[4] | g[5] << 8, g[6] | g[7] << 8, g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}

int guid_eq(uint32_t a, const char *text)
{
    char s[40];
    guid_str(a, s);
    return strcasecmp(s, text) == 0;
}

uint32_t com_QueryInterface(HleCtx *c)
{
    uint32_t self = ARG(0), riid = ARG(1), ppv = ARG(2);
    ComClass *cls = com_class_of(self);
    char g[40];
    guid_str(riid, g);
    if (guid_eq(riid, "{00000000-0000-0000-c000-000000000046}")) { /* IUnknown */
        wr32(self + 4, rd32(self + 4) + 1);
        wr32(ppv, self);
        return 0;
    }
    uint8_t iid[16];
    ggetmem(iid, riid, 16);
    const ComClass *t = cls->query ? cls->query(iid) : NULL;
    if (!t) {
        hle_log("  %s::QueryInterface %s -> E_NOINTERFACE\n", cls->name, g);
        if (ppv) wr32(ppv, 0);
        return 0x80004002u;
    }
    if (t == cls) {
        wr32(self + 4, rd32(self + 4) + 1);
        wr32(ppv, self);
    } else {
        wr32(ppv, com_new((ComClass *)t, 0));
    }
    hle_log("  %s::QueryInterface %s -> %s %08x\n", cls->name, g, t->name, rd32(ppv));
    return 0;
}

uint32_t com_AddRef(HleCtx *c)
{
    uint32_t self = ARG(0);
    uint32_t n = rd32(self + 4) + 1;
    wr32(self + 4, n);
    return n;
}

uint32_t com_Release(HleCtx *c)
{
    uint32_t self = ARG(0);
    uint32_t n = rd32(self + 4);
    if (n) n--;
    wr32(self + 4, n);
    return n;
}

/* ------------------------------------------------------------------ modules */
#include "hle_modules.h"

static const struct { const char *name; uint32_t handle; } fake_modules[] = {
    /* values as the Wine reference returned where the trace shows them */
    { "KERNEL32.DLL", 0x7b600000u }, { "USER32.DLL", 0x7b100000u }, { "GDI32.DLL", 0x7a800000u },
    { "ADVAPI32.DLL", 0x7a200000u }, { "OLE32.DLL", 0x79a00000u }, { "WINMM.DLL", 0x79400000u },
    { "DDRAW.DLL", 0x011f0000u }, { "DINPUT.DLL", 0x67ac0000u }, { "DINPUT8.DLL", 0x67a00000u },
    { "DSOUND.DLL", 0x67000000u },
    /* only loaded by the DirectX version probe, which reports "8.0 or Higher" when it loads */
    { "D3D8.DLL", 0x66e00000u },
};

uint32_t hle_module_handle(const char *name)
{
    const char *base = name;
    for (const char *p = name; *p; p++)
        if (*p == '\\' || *p == '/') base = p + 1;
    char n[64];
    snprintf(n, sizeof n, "%s", base);
    if (!strchr(n, '.')) strncat(n, ".DLL", sizeof n - strlen(n) - 1);
    for (size_t i = 0; i < sizeof fake_modules / sizeof fake_modules[0]; i++)
        if (strcasecmp(fake_modules[i].name, n) == 0) return fake_modules[i].handle;
    return 0;
}

const char *hle_module_name(uint32_t h)
{
    for (size_t i = 0; i < sizeof fake_modules / sizeof fake_modules[0]; i++)
        if (fake_modules[i].handle == h) return fake_modules[i].name;
    return NULL;
}

uint32_t hle_proc_address(const char *dll, const char *name)
{
    for (size_t i = 0; i < g_import_count; i++)
        if (strcasecmp(import_defs[i]->dll, dll) == 0 && strcmp(import_defs[i]->name, name) == 0)
            return hle_thunk_for(import_defs[i]);
    const HleDef *d = hle_find(dll, name);
    if (d && d->argbytes >= 0) return hle_thunk_for(d);
    if (d) hle_log("  %s!%s has no argument size; GetProcAddress fails\n", dll, name);
    return 0;
}
