/* HLE (high-level emulation) of the Win32/DirectX APIs the game imports.
 *
 * Every import, every function handed out by GetProcAddress and every COM method
 * gets a *thunk*: a unique guest address in [HLE_THUNK_BASE, HLE_THUNK_HI). The IAT
 * is filled with thunk addresses, COM vtables in guest memory hold them, and
 * call_indirect() routes a thunk address to its HleDef. The guest never executes
 * thunk memory.
 *
 * An HLE implementation is called with the guest stack as the guest left it:
 * [esp] = return address, [esp+4..] = arguments. It returns the value for EAX;
 * hle_invoke() then pops the return address and argbytes (stdcall).
 */
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include "rt.h"

typedef struct HleCtx {
    uint32_t esp;                 /* guest ESP at entry: points at the return address */
    uint32_t ret;                 /* guest return address */
    const struct HleDef *def;
} HleCtx;

typedef uint32_t (*HleImpl)(HleCtx *c);

/* fmt: one char per argument for the call log:
 *   x hex, s ANSI string, w UTF-16 string, r resource id or string, g GUID pointer */
typedef struct HleDef {
    const char *dll;              /* "KERNEL32.DLL", or "COM" for interface methods */
    const char *name;             /* "CreateFileA" or "IDirectDraw::QueryInterface" */
    int argbytes;                 /* stdcall argument bytes (COM: including `this`); -1 = from import table */
    const char *fmt;
    HleImpl impl;                 /* NULL: logged, counted, returns 0 */
} HleDef;

#define ARG(i) rd32(c->esp + 4u + 4u * (uint32_t)(i))

/* ---- configuration (environment variables, see README) ---- */
typedef struct HleConfig {
    char exe_path[1024];          /* MBR_EXE */
    char game_dir[1024];          /* MBR_GAME_DIR: host folder that is the game's current directory */
    char drive_c[1024];           /* MBR_DRIVE_C: host folder that is C:\ */
    char overlay_dir[1024];       /* MBR_OVERLAY: files the game writes go here */
    char guest_dir[260];          /* MBR_GUEST_DIR: the game folder as the game sees it */
    char log_path[1024];          /* MBR_LOG */
    char stop_at[128];            /* MBR_STOP_AT: import name that ends the run */
    int sound;                    /* MBR_SOUND: 1 on, 0 off, -1 unset (on in real-time runs only; hle_sound.h) */
    uint32_t initial_esp;
} HleConfig;
void hle_config_init(void);
const HleConfig *hle_config(void);

/* ---- registry of implementations ---- */
void hle_init(void);
const HleDef *hle_find(const char *dll, const char *name);
uint32_t hle_thunk_for(const HleDef *d);
void hle_call_thunk(uint32_t addr);
void hle_invoke(const HleDef *d);

/* ---- logging and stopping ---- */
void hle_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void hle_flush_log(void);
void hle_stop(const char *why) RT_NORETURN;
void hle_note_unimplemented(const HleDef *d);
void hle_set_quiet(int on);
int hle_log_verbose(void);    /* full call logging is on (start-up frames, MBR_LOG_WINDOW) */   /* after the first frames: log each HLE entry point only for its first calls */
void hle_frame_init(void);    /* hle_frame.c: MBR_OUT, MBR_INPUT, dumps, exit frame */
void hle_frame_report(FILE *f);

/* ---- guest memory helpers ---- */
void guest_commit(uint32_t lo, uint32_t hi);
uint32_t hle_alloc(uint32_t size);            /* zeroed, 16-aligned, HLE data region, never freed */
uint32_t hle_heap_alloc(uint32_t size, int zero); /* guest heap (same allocator as HeapAlloc), 8-aligned */
void hle_heap_free(uint32_t p);
void hle_heap_report(FILE *f);
void hle_views_frame(void);          /* file views that fill in the background (hle_kernel32.c) */
void hle_views_report(FILE *f);
int hle_fast(uint32_t addr);          /* hand-written twins of hot guest routines (hle_fast.c) */
void hle_fast_report(FILE *f);
int hle_fast_abandon(uint32_t entry, uint32_t param); /* a joined thread that may end where it sleeps */
uint32_t hle_strdup(const char *s);
const char *gstr(uint32_t a);                 /* host view of a guest C string ("" for NULL) */
void gput_str(uint32_t dst, const char *s, uint32_t max); /* copy with truncation, NUL-terminated */
void ggetmem(void *dst, uint32_t src, uint32_t n);
void gputmem(uint32_t dst, const void *src, uint32_t n);

/* ---- host-to-guest calls (window/dialog procedures, enumeration callbacks) ---- */
uint32_t guest_call(uint32_t fn, int nargs, const uint32_t *args);
uint32_t guest_stack_push_bytes(const void *data, uint32_t n); /* reserve n bytes below ESP; returns address */
uint32_t guest_stack_mark(void);
void guest_stack_release(uint32_t mark);

/* ---- errors ---- */
extern uint32_t g_last_error;

/* ---- COM objects ---- */
typedef struct ComClass {
    const char *name;
    const HleDef *methods;        /* argbytes include `this`; impl NULL = trap */
    int count;
    const struct ComClass *(*query)(const uint8_t iid[16]); /* QueryInterface target class, or NULL */
    uint32_t vtbl;                /* built on first use */
} ComClass;
uint32_t com_new(ComClass *cls, uint32_t extra);  /* object: +0 vtbl, +4 refcount, +8 class id, +12 extra */
void com_free(uint32_t obj);                     /* recycle an object whose refcount reached 0 */
ComClass *com_class_of(uint32_t obj);
uint32_t com_extra(uint32_t obj);                /* guest address of the extra bytes */
uint32_t com_QueryInterface(HleCtx *c);
uint32_t com_AddRef(HleCtx *c);
uint32_t com_Release(HleCtx *c);
void guid_str(uint32_t a, char out[40]);
int guid_eq(uint32_t a, const char *text);       /* text "{xxxxxxxx-xxxx-...}" */

/* ---- module tables, one per file ---- */
extern const HleDef hle_kernel32[];
extern const size_t hle_kernel32_count;
extern const HleDef hle_user32[];
extern const size_t hle_user32_count;
extern const HleDef hle_misc[];
extern const size_t hle_misc_count;
extern const HleDef hle_ddraw[];
extern const size_t hle_ddraw_count;

unsigned long rt_trap_count(void);
