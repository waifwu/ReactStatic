/* USER32 and GDI32 HLE: one fake top-level window, a message queue, and modal
 * dialogs whose guest dialog procedure is driven by the HLE. Handle and atom values
 * are the ones the Wine reference returned, so the call logs line up. */
#include "hle.h"
#include "layout.h"
#include "hle_gfx.h"
#include "hle_file.h"
#include "hle_launcher.h"
#include "hle_dshow.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define HWND_MAIN 0x0002004Au
#define HWND_DLG 0x0001006Au
#define HWND_DESKTOP 0x00010020u
#define DLG_CTRL_BASE 0x00030000u

enum {
    WM_CREATE = 0x01, WM_DESTROY = 0x02, WM_MOVE = 0x03, WM_SIZE = 0x05, WM_ACTIVATE = 0x06, WM_SETFOCUS = 0x07,
    WM_KILLFOCUS = 0x08, WM_ENABLE = 0x0A, WM_SETTEXT = 0x0C, WM_PAINT = 0x0F, WM_CLOSE = 0x10, WM_QUIT = 0x12,
    WM_ERASEBKGND = 0x14, WM_SHOWWINDOW = 0x18, WM_ACTIVATEAPP = 0x1C, WM_CANCELMODE = 0x1F,
    WM_WINDOWPOSCHANGING = 0x46, WM_WINDOWPOSCHANGED = 0x47, WM_NCCREATE = 0x81, WM_NCDESTROY = 0x82,
    WM_NCCALCSIZE = 0x83, WM_NCPAINT = 0x85, WM_NCACTIVATE = 0x86, WM_INITDIALOG = 0x110, WM_COMMAND = 0x111,
    WM_QUERYNEWPALETTE = 0x30F, WM_IME_SETCONTEXT = 0x281,
};

static const char *msg_name(uint32_t m)
{
    switch (m) {
#define N(x) case x: return #x;
    N(WM_CREATE) N(WM_DESTROY) N(WM_MOVE) N(WM_SIZE) N(WM_ACTIVATE) N(WM_SETFOCUS) N(WM_KILLFOCUS) N(WM_ENABLE)
    N(WM_SETTEXT) N(WM_PAINT) N(WM_CLOSE) N(WM_QUIT) N(WM_ERASEBKGND) N(WM_SHOWWINDOW) N(WM_ACTIVATEAPP)
    N(WM_CANCELMODE) N(WM_WINDOWPOSCHANGING) N(WM_WINDOWPOSCHANGED) N(WM_NCCREATE) N(WM_NCDESTROY)
    N(WM_NCCALCSIZE) N(WM_NCPAINT) N(WM_NCACTIVATE) N(WM_INITDIALOG) N(WM_COMMAND) N(WM_QUERYNEWPALETTE)
    N(WM_IME_SETCONTEXT)
#undef N
    }
    static char buf[16];
    snprintf(buf, sizeof buf, "%04x", m);
    return buf;
}

/* ------------------------------------------------------------------ state */
static uint32_t class_wndproc, class_name_atom;
static uint32_t main_style, main_x, main_y, main_w, main_h, main_userdata;
static int main_exists;
static uint32_t focus_hwnd, active_hwnd;
static int cursor_count;

typedef struct { uint32_t hwnd, msg, wp, lp; } Msg;
#define QMAX 64
static Msg queue[QMAX];
static int qhead, qlen;

static void post(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    if (qlen == QMAX) return;
    queue[(qhead + qlen++) % QMAX] = (Msg){ hwnd, msg, wp, lp };
}

/* dialog */
static uint32_t dlg_proc, dlg_result;
static int dlg_active, dlg_ended;
typedef struct { uint32_t id; uint32_t checked; char text[256]; } Ctrl;
#define CMAX 128
static Ctrl ctrls[CMAX];
static int nctrls;

static Ctrl *ctrl(uint32_t id)
{
    for (int i = 0; i < nctrls; i++)
        if (ctrls[i].id == id) return &ctrls[i];
    if (nctrls == CMAX) return &ctrls[0];
    ctrls[nctrls].id = id;
    return &ctrls[nctrls++];
}

static uint32_t ctrl_id_of(uint32_t hwnd) { return hwnd >= DLG_CTRL_BASE && hwnd < DLG_CTRL_BASE + 0x10000 ? hwnd - DLG_CTRL_BASE : 0; }

/* ------------------------------------------------------------------ sending */
static uint32_t send(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    uint32_t proc = 0;
    const char *kind = "window";
    if (hwnd == HWND_MAIN && main_exists) proc = class_wndproc;
    else if (hwnd == HWND_DLG && dlg_active) { proc = dlg_proc; kind = "dialog"; }
    if (!proc) return 0;
    hle_log("Call %s proc %08X (hwnd=%08X,msg=%s,wp=%08x,lp=%08x)\n", kind, proc, hwnd, msg_name(msg), wp, lp);
    uint32_t args[4] = { hwnd, msg, wp, lp };
    uint32_t r = guest_call(proc, 4, args);
    hle_log("Ret  %s proc %08X (hwnd=%08X,msg=%s,wp=%08x,lp=%08x) retval=%08x\n", kind, proc, hwnd, msg_name(msg), wp,
            lp, r);
    return r;
}

static uint32_t push_rect(uint32_t l, uint32_t t, uint32_t r, uint32_t b)
{
    uint32_t v[4] = { l, t, r, b };
    return guest_stack_push_bytes(v, 16);
}

static uint32_t push_windowpos(uint32_t hwnd, uint32_t flags)
{
    uint32_t v[7] = { hwnd, 0, main_x, main_y, main_w, main_h, flags };
    return guest_stack_push_bytes(v, 28);
}

/* ------------------------------------------------------------------ windows */
static uint32_t u_RegisterClassA(HleCtx *c)
{
    uint32_t wc = ARG(0);
    class_wndproc = rd32(wc + 4);
    class_name_atom = 0xC02B;
    hle_log("  class \"%s\" wndproc %08x\n", gstr(rd32(wc + 36)), class_wndproc);
    return class_name_atom;
}

static uint32_t u_CreateWindowExA(HleCtx *c)
{
    if (main_exists) { hle_log("  second top-level window not supported\n"); return 0; }
    main_style = ARG(3);
    main_x = ARG(4); main_y = ARG(5); main_w = ARG(6); main_h = ARG(7);
    main_exists = 1;
    uint32_t mark = guest_stack_mark();
    uint32_t cs_v[12] = { ARG(11), ARG(10), ARG(9), ARG(8), main_h, main_w, main_y, main_x, main_style, ARG(2), ARG(1), ARG(0) };
    uint32_t cs = guest_stack_push_bytes(cs_v, sizeof cs_v);
    /* the message sequence Wine delivered for this window (minus IME and mac-driver resizes) */
    if (!send(HWND_MAIN, WM_NCCREATE, 0, cs)) { main_exists = 0; guest_stack_release(mark); return 0; }
    uint32_t rc = push_rect(main_x, main_y, main_x + main_w, main_y + main_h);
    send(HWND_MAIN, WM_NCCALCSIZE, 0, rc);
    if (send(HWND_MAIN, WM_CREATE, 0, cs) == 0xFFFFFFFFu) { main_exists = 0; guest_stack_release(mark); return 0; }
    send(HWND_MAIN, WM_SIZE, 0, 0);
    send(HWND_MAIN, WM_MOVE, 0, 0x00160003u);
    if (main_style & 0x10000000u) { /* WS_VISIBLE */
        send(HWND_MAIN, WM_SHOWWINDOW, 1, 0);
        uint32_t wp = push_windowpos(HWND_MAIN, 0x43);
        send(HWND_MAIN, WM_WINDOWPOSCHANGING, 0, wp);
        send(HWND_MAIN, WM_QUERYNEWPALETTE, 0, 0);
        send(HWND_MAIN, WM_ACTIVATEAPP, 1, 0);
        send(HWND_MAIN, WM_NCACTIVATE, 1, 0);
        active_hwnd = HWND_MAIN;
        send(HWND_MAIN, WM_ACTIVATE, 1, 0);
        send(HWND_MAIN, WM_NCPAINT, 1, 0);
        send(HWND_MAIN, WM_WINDOWPOSCHANGED, 0, wp);
        post(HWND_MAIN, WM_PAINT, 0, 0);
    }
    guest_stack_release(mark);
    return HWND_MAIN;
}

static void destroy_main(void);

static uint32_t u_DefWindowProcA(HleCtx *c)
{
    uint32_t hwnd = ARG(0), msg = ARG(1), wp = ARG(2);
    switch (msg) {
    case WM_NCCREATE: return 1;
    case WM_NCACTIVATE: return 1;
    case WM_IME_SETCONTEXT: return 1;
    case WM_ERASEBKGND: return 1;
    case WM_ACTIVATE:
        if (wp & 0xFFFF) { focus_hwnd = hwnd; send(hwnd, WM_SETFOCUS, 0, 0); }
        return 0;
    case WM_CLOSE: /* like Windows: DefWindowProc destroys the window; the game then posts WM_QUIT */
        if (hwnd == HWND_MAIN) destroy_main();
        return 0;
    default: return 0;
    }
}

static uint32_t u_ShowWindow(HleCtx *c) { (void)c; return 1; }
static uint32_t u_UpdateWindow(HleCtx *c) { (void)c; return 1; }

static uint32_t u_SetFocus(HleCtx *c)
{
    uint32_t prev = focus_hwnd;
    focus_hwnd = ARG(0);
    return prev;
}

static uint32_t u_GetFocus(HleCtx *c) { (void)c; return focus_hwnd; }
static uint32_t u_GetActiveWindow(HleCtx *c) { (void)c; return active_hwnd; }
static uint32_t u_SetForegroundWindow(HleCtx *c) { (void)c; return 1; }
static uint32_t u_FindWindowA(HleCtx *c) { (void)c; return 0; }
static uint32_t u_GetLastActivePopup(HleCtx *c) { return ARG(0); }
static uint32_t u_GetDesktopWindow(HleCtx *c) { (void)c; return HWND_DESKTOP; }

static uint32_t u_ShowCursor(HleCtx *c)
{
    cursor_count += ARG(0) ? 1 : -1;
    return (uint32_t)cursor_count;
}

static uint32_t u_LoadIconA(HleCtx *c) { (void)c; return 0x00020046u; }
static uint32_t u_LoadCursorA(HleCtx *c) { (void)c; return 0x00020040u; }

static uint32_t u_GetWindowLongA(HleCtx *c)
{
    switch ((int32_t)ARG(1)) {
    case -6: return IMAGE_LO;               /* GWL_HINSTANCE */
    case -4: return class_wndproc;          /* GWL_WNDPROC */
    case -16: return main_style;            /* GWL_STYLE */
    case -21: return main_userdata;         /* GWL_USERDATA */
    default: return 0;
    }
}

static uint32_t u_SetWindowLongA(HleCtx *c)
{
    uint32_t old = 0;
    switch ((int32_t)ARG(1)) {
    case -4: old = class_wndproc; class_wndproc = ARG(2); break;
    case -16: old = main_style; main_style = ARG(2); break;
    case -21: old = main_userdata; main_userdata = ARG(2); break;
    default: break;
    }
    return old;
}

static uint32_t u_SetWindowTextA(HleCtx *c) { (void)c; return 1; }

static uint32_t u_GetSystemMetrics(HleCtx *c)
{
    switch (ARG(0)) {
    case 0: return 1470;  /* SM_CXSCREEN: the reference's display */
    case 1: return 956;   /* SM_CYSCREEN */
    case 4: return 22;    /* SM_CYCAPTION */
    case 5: case 6: return 1;
    case 7: case 8: return 3;
    default: return 0;
    }
}

static uint32_t u_AdjustWindowRect(HleCtx *c)
{
    uint32_t r = ARG(0);
    wr32(r, rd32(r) - 3);
    wr32(r + 4, rd32(r + 4) - 22);
    wr32(r + 8, rd32(r + 8) + 3);
    wr32(r + 12, rd32(r + 12) + 3);
    return 1;
}

static uint32_t u_GetClientRect(HleCtx *c)
{
    int32_t w = (int32_t)main_w - 6, h = (int32_t)main_h - 25;
    uint32_t r = ARG(1);
    wr32(r, 0); wr32(r + 4, 0);
    wr32(r + 8, (uint32_t)(w > 0 ? w : 0));
    wr32(r + 12, (uint32_t)(h > 0 ? h : 0));
    return 1;
}

static uint32_t u_GetWindowRect(HleCtx *c)
{
    uint32_t r = ARG(1);
    wr32(r, main_x); wr32(r + 4, main_y); wr32(r + 8, main_x + main_w); wr32(r + 12, main_y + main_h);
    return 1;
}

static uint32_t u_MoveWindow(HleCtx *c)
{
    main_x = ARG(1); main_y = ARG(2); main_w = ARG(3); main_h = ARG(4);
    return 1;
}

static uint32_t u_ClientToScreen(HleCtx *c)
{
    uint32_t p = ARG(1);
    wr32(p, rd32(p) + main_x + 3);
    wr32(p + 4, rd32(p + 4) + main_y + 22);
    return 1;
}

static void destroy_main(void)
{
    if (!main_exists) return;
    send(HWND_MAIN, WM_DESTROY, 0, 0);
    send(HWND_MAIN, WM_NCDESTROY, 0, 0);
    main_exists = 0;
}

static uint32_t u_DestroyWindow(HleCtx *c)
{
    if (ARG(0) == HWND_MAIN) destroy_main();
    return 1;
}

static uint32_t u_InvalidateRect(HleCtx *c) { post(ARG(0), WM_PAINT, 0, 0); return 1; }
static uint32_t u_GetDC(HleCtx *c) { (void)c; return 0x0001001Cu; }
static uint32_t u_ReleaseDC(HleCtx *c) { (void)c; return 1; }

static uint32_t u_SetRect(HleCtx *c)
{
    uint32_t r = ARG(0);
    wr32(r, ARG(1)); wr32(r + 4, ARG(2)); wr32(r + 8, ARG(3)); wr32(r + 12, ARG(4));
    return 1;
}

static uint32_t u_OffsetRect(HleCtx *c)
{
    uint32_t r = ARG(0);
    wr32(r, rd32(r) + ARG(1)); wr32(r + 8, rd32(r + 8) + ARG(1));
    wr32(r + 4, rd32(r + 4) + ARG(2)); wr32(r + 12, rd32(r + 12) + ARG(2));
    return 1;
}

static uint32_t u_CharUpperA(HleCtx *c)
{
    uint32_t p = ARG(0);
    if (p < 0x10000) return (uint32_t)toupper((int)(p & 0xFF));
    for (uint32_t a = p; rd8(a); a++) {
        uint8_t ch = rd8(a);
        if ((ch >= 'a' && ch <= 'z') || (ch >= 0xE0 && ch <= 0xFE && ch != 0xF7)) wr8(a, ch - 0x20u);
    }
    return p;
}

static uint32_t u_GetKeyboardState(HleCtx *c) { memset(G2H(ARG(0)), 0, 256); return 1; }
static uint32_t u_SetTimer(HleCtx *c) { return ARG(1) ? ARG(1) : 1; }
static uint32_t u_KillTimer(HleCtx *c) { (void)c; return 1; }

/* ------------------------------------------------------------------ messages */
static uint32_t u_PeekMessageA(HleCtx *c)
{
    uint32_t m = ARG(0), remove = ARG(4) & 1;
    hle_dshow_poll(); /* the movie: completion message, picture, input (hle_dshow.c) */
    if (!qlen) return 0;
    Msg *q = &queue[qhead];
    wr32(m, q->hwnd); wr32(m + 4, q->msg); wr32(m + 8, q->wp); wr32(m + 12, q->lp);
    wr32(m + 16, 0); wr32(m + 20, 0); wr32(m + 24, 0);
    if (remove) { qhead = (qhead + 1) % QMAX; qlen--; }
    return 1;
}

static uint32_t u_GetMessageA(HleCtx *c)
{
    if (!qlen) hle_stop("GetMessageA with an empty queue (would block)");
    u_PeekMessageA(c);
    qhead = (qhead + 1) % QMAX;
    qlen--;
    return rd32(ARG(0) + 4) != WM_QUIT;
}

static uint32_t u_TranslateMessage(HleCtx *c) { (void)c; return 0; }

static uint32_t u_DispatchMessageA(HleCtx *c)
{
    uint32_t m = ARG(0);
    return send(rd32(m), rd32(m + 4), rd32(m + 8), rd32(m + 12));
}

static uint32_t u_SendMessageA(HleCtx *c)
{
    uint32_t id = ctrl_id_of(ARG(0));
    if (id) {
        if (ARG(1) == 0xF0) return ctrl(id)->checked;          /* BM_GETCHECK */
        if (ARG(1) == 0xF1) { ctrl(id)->checked = ARG(2); return 0; } /* BM_SETCHECK */
        return 0;
    }
    return send(ARG(0), ARG(1), ARG(2), ARG(3));
}

/* the frame limiter's message pump (FUN_0040f8a0 runs PeekMessage/GetMessage/Dispatch) */
int hle_user32_pump(void)
{
    hle_dshow_poll();
    while (qlen) {
        Msg m = queue[qhead];
        qhead = (qhead + 1) % QMAX;
        qlen--;
        if (m.msg == WM_QUIT) return 0;
        send(m.hwnd ? m.hwnd : HWND_MAIN, m.msg, m.wp, m.lp);
    }
    return 1;
}

void hle_user32_post_close(void)
{
    hle_log("host window closed: WM_CLOSE to the game window\n");
    post(HWND_MAIN, WM_CLOSE, 0, 0);
}

void hle_user32_post(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) { post(hwnd, msg, wp, lp); } /* hle_dshow.h */

static uint32_t u_PostQuitMessage(HleCtx *c) { post(0, WM_QUIT, ARG(0), 0); return 0; }

static uint32_t u_MessageBoxA(HleCtx *c)
{
    hle_log("  MessageBox \"%s\": \"%s\" -> IDOK\n", gstr(ARG(2)), gstr(ARG(1)));
    return 1;
}

/* ------------------------------------------------------------------ dialogs */
/* The launcher ("Startup Menu", template 101): radios 1001 full screen / 1002 windowed
 * (app.cfg +0, a dword), 1003 16-bit / 1004 32-bit colour (app.cfg +4: 16 or 32). Its
 * WM_INITDIALOG sets them from app.cfg, or, with no app.cfg (a copy that has never run, such
 * as a fresh browser import), from the game's defaults: full screen, 16-bit. That default is
 * replaced by windowed, as the Phase 0 probe did by clicking it, so a fresh copy starts as it
 * always has here; an app.cfg that asks for full screen is honoured. MBR_FULLSCREEN=0|1 and
 * MBR_COLOR_DEPTH=16|32 override both. The OK handler only reads the radio states. */
static void launcher_choice(void)
{
    uint32_t attr;
    int fresh = hf_attributes(".\\app.cfg", &attr) != 0;
    const char *fs = getenv("MBR_FULLSCREEN"), *cd = getenv("MBR_COLOR_DEPTH");
    int full = ctrl(1001)->checked;
    if (fs && *fs) full = atoi(fs) != 0;
    else if (fresh && full) {
        full = 0;
        hle_log("  launcher: no app.cfg, so the default full screen becomes windowed\n");
    }
    ctrl(1001)->checked = (uint32_t)full;
    ctrl(1002)->checked = (uint32_t)!full;
    if (cd && *cd) {
        ctrl(1003)->checked = atoi(cd) == 16;
        ctrl(1004)->checked = atoi(cd) == 32;
    }
    hle_log("  launcher: %s, colour %s\n", full ? "full screen" : "windowed",
            ctrl(1003)->checked ? "16-bit" : ctrl(1004)->checked ? "32-bit" : "as in app.cfg");
}

/* The small control API hle_launcher.c uses to answer the launcher like a user would. */
uint32_t hle_dlg_checked(uint32_t id) { return ctrl(id)->checked; }
void hle_dlg_set_checked(uint32_t id, uint32_t v) { ctrl(id)->checked = v; }
void hle_dlg_set_text(uint32_t id, const char *s) { snprintf(ctrl(id)->text, sizeof ctrls[0].text, "%s", s); }
uint32_t hle_dlg_command(uint32_t id) { return send(HWND_DLG, WM_COMMAND, id, DLG_CTRL_BASE + id); }

static uint32_t u_DialogBoxParamA(HleCtx *c)
{
    uint32_t tmpl = ARG(1), owner = ARG(2), proc = ARG(3), param = ARG(4);
    /* A dialog opened from a dialog (the launcher's "Detailed configuration") runs with the
     * outer one's state set aside; both use HWND_DLG, which is fine while modal. */
    struct { uint32_t proc, result; int active, ended, n; Ctrl c[CMAX]; } *outer = NULL;
    if (dlg_active) {
        outer = malloc(sizeof *outer);
        if (!outer) return 0xFFFFFFFFu;
        outer->proc = dlg_proc; outer->result = dlg_result; outer->active = dlg_active; outer->ended = dlg_ended;
        outer->n = nctrls;
        memcpy(outer->c, ctrls, sizeof ctrls);
    }
    hle_log("  dialog template %s%u, proc %08x%s\n", tmpl < 0x10000 ? "#" : "", tmpl < 0x10000 ? tmpl : 0, proc,
            outer ? " (nested)" : "");
    if (!outer) {
        /* what Wine sent to the owner when the modal dialog disabled it */
        send(owner, WM_CANCELMODE, 0, 0);
        send(owner, WM_KILLFOCUS, 0, 0);
        send(owner, WM_ENABLE, 0, 0);
    }
    dlg_proc = proc;
    dlg_active = 1;
    dlg_ended = 0;
    nctrls = 0;
    send(HWND_DLG, WM_INITDIALOG, DLG_CTRL_BASE + 1, param);
    if (!dlg_ended && tmpl == 101) launcher_choice();

    /* the launcher's choices: stored settings, test overrides (hle_launcher.c) */
    if (!dlg_ended && tmpl < 0x10000) hle_launcher_dialog(tmpl);
    if (!dlg_ended) {
        /* no user: confirm the dialog the way the Phase 0 probe does */
        send(HWND_DLG, WM_COMMAND, 1, DLG_CTRL_BASE + 1);
    }
    if (!dlg_ended) hle_stop("dialog did not end after IDOK");
    uint32_t result = dlg_result;
    if (outer) {
        dlg_proc = outer->proc; dlg_result = outer->result; dlg_active = outer->active; dlg_ended = outer->ended;
        nctrls = outer->n;
        memcpy(ctrls, outer->c, sizeof ctrls);
        free(outer);
        return result;
    }
    dlg_active = 0;
    send(owner, WM_ENABLE, 1, 0);
    return result;
}

static uint32_t u_EndDialog(HleCtx *c)
{
    dlg_ended = 1;
    dlg_result = ARG(1);
    return 1;
}

static uint32_t u_GetDlgItem(HleCtx *c) { return DLG_CTRL_BASE + (ARG(1) & 0xFFFF); }
static uint32_t u_GetDlgCtrlID(HleCtx *c) { return ctrl_id_of(ARG(0)); }
static uint32_t u_CheckDlgButton(HleCtx *c) { ctrl(ARG(1))->checked = ARG(2); return 1; }
static uint32_t u_IsDlgButtonChecked(HleCtx *c) { return ctrl(ARG(1))->checked; }

static uint32_t u_CheckRadioButton(HleCtx *c)
{
    for (uint32_t id = ARG(1); id <= ARG(2); id++) ctrl(id)->checked = (id == ARG(3));
    return 1;
}

static uint32_t u_SetDlgItemTextA(HleCtx *c)
{
    snprintf(ctrl(ARG(1))->text, sizeof ctrls[0].text, "%s", gstr(ARG(2)));
    return 1;
}

static uint32_t u_GetDlgItemTextA(HleCtx *c)
{
    const char *t = ctrl(ARG(1))->text;
    gput_str(ARG(2), t, ARG(3));
    return (uint32_t)strlen(t);
}

static uint32_t u_SetDlgItemInt(HleCtx *c)
{
    if (ARG(3)) snprintf(ctrl(ARG(1))->text, sizeof ctrls[0].text, "%d", (int32_t)ARG(2));
    else snprintf(ctrl(ARG(1))->text, sizeof ctrls[0].text, "%u", ARG(2));
    return 1;
}

static uint32_t u_GetDlgItemInt(HleCtx *c)
{
    const char *t = ctrl(ARG(1))->text;
    if (ARG(2)) wr32(ARG(2), *t != 0);
    return (uint32_t)strtol(t, NULL, 10);
}

static uint32_t u_SendDlgItemMessageA(HleCtx *c)
{
    Ctrl *k = ctrl(ARG(1));
    switch (ARG(2)) {
    case 0xF0: return k->checked;            /* BM_GETCHECK */
    case 0xF1: k->checked = ARG(3); return 0;/* BM_SETCHECK */
    default: return 0;
    }
}

/* ------------------------------------------------------------------ GDI32 */
static uint32_t g_GetStockObject(HleCtx *c) { (void)c; return 0x01900024u; }
static uint32_t g_DeleteObject(HleCtx *c) { (void)c; return 1; }
static uint32_t g_SelectObject(HleCtx *c) { (void)c; return 0x018A0021u; }
static uint32_t g_SetBkColor(HleCtx *c) { (void)c; return 0xFFFFFF; }
static uint32_t g_SetTextColor(HleCtx *c) { (void)c; return 0; }
static uint32_t g_TextOutA(HleCtx *c) { (void)c; return 1; }
static uint32_t g_CreateFontIndirectA(HleCtx *c) { (void)c; return 0x018A0042u; }

#define U(name, fmt) { "USER32.DLL", #name, -1, fmt, u_##name }
#define G(name, fmt) { "GDI32.DLL", #name, -1, fmt, g_##name }
const HleDef hle_user32[] = {
    U(RegisterClassA, ""), U(CreateWindowExA, "xssxxxxxxxxx"), U(DefWindowProcA, ""), U(ShowWindow, ""),
    U(UpdateWindow, ""), U(SetFocus, ""), U(GetFocus, ""), U(GetActiveWindow, ""), U(SetForegroundWindow, ""),
    U(FindWindowA, "ss"), U(GetLastActivePopup, ""), U(GetDesktopWindow, ""), U(ShowCursor, ""), U(LoadIconA, "xr"),
    U(LoadCursorA, "xr"), U(GetWindowLongA, ""), U(SetWindowLongA, ""), U(SetWindowTextA, "xs"),
    U(GetSystemMetrics, ""), U(AdjustWindowRect, ""), U(GetClientRect, ""), U(GetWindowRect, ""), U(MoveWindow, ""),
    U(ClientToScreen, ""), U(DestroyWindow, ""), U(InvalidateRect, ""), U(GetDC, ""), U(ReleaseDC, ""),
    U(SetRect, ""), U(OffsetRect, ""), U(CharUpperA, "s"), U(GetKeyboardState, ""), U(SetTimer, ""),
    U(KillTimer, ""), U(PeekMessageA, ""), U(GetMessageA, ""), U(TranslateMessage, ""), U(DispatchMessageA, ""),
    U(SendMessageA, ""), U(PostQuitMessage, ""), U(MessageBoxA, "xssx"), U(DialogBoxParamA, "xrxxx"),
    U(EndDialog, ""), U(GetDlgItem, ""), U(GetDlgCtrlID, ""), U(CheckDlgButton, ""), U(IsDlgButtonChecked, ""),
    U(CheckRadioButton, ""), U(SetDlgItemTextA, "xxs"), U(GetDlgItemTextA, ""), U(SetDlgItemInt, ""),
    U(GetDlgItemInt, ""), U(SendDlgItemMessageA, ""),
    G(GetStockObject, ""), G(DeleteObject, ""), G(SelectObject, ""), G(SetBkColor, ""), G(SetTextColor, ""),
    G(TextOutA, "xxxsx"), G(CreateFontIndirectA, ""),
};
const size_t hle_user32_count = sizeof hle_user32 / sizeof hle_user32[0];
