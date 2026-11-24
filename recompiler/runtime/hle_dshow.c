/* DirectShow HLE: the filter graph the opening movie is played through.
 *
 * The game (FUN_00418c30 and neighbours, PROGRESS-movie.md) creates CLSID_FilterGraph,
 * queries IMediaControl, IVideoWindow, IMediaEventEx, IMediaSeeking and IMediaPosition,
 * asks for its notify message (WM_USER+2) with SetNotifyFlags(0) / SetNotifyWindow, then
 * per movie: AddSourceFilter(file), FindPin(L"Output"), a remove/re-add dance over
 * EnumFilters, Render(pin), SetTimeFormat(TIME_FORMAT_MEDIA_TIME), put_CurrentPosition(0),
 * and the video window set-up (style, owner = the game window, 0,0,640,480, visible,
 * foreground); then Run. It learns the end from its window procedure (0x43da80 ->
 * 0x418d70): GetEvent until E_ABORT; EC_COMPLETE / EC_USERABORT stop the graph (or rewind
 * it when the loop flag 0x47bc70 is set; the script's MP command clears it).
 *
 * What this models, and what it does not:
 *   - One graph at a time (the game never has two). Its interfaces share one reference
 *     count, as the real filter graph manager's do; the last Release destroys it.
 *   - The timeline is the HLE's own (movie.h): the duration from the file's timestamps,
 *     the position from the sound clock (real time when paced, virtual when not), and
 *     EC_COMPLETE when the position reaches the end. It is raised by hle_dshow_poll(),
 *     called where the game looks at its message queue (PeekMessageA), which is where
 *     it would see a message posted by DirectShow's own thread.
 *   - The picture: while the video window is visible, the present shows the movie (from
 *     the back end, black when it has none) instead of the game's surface. The game only
 *     ever places it over its whole client area.
 *   - MBR_MOVIE (see README "Opening movie"): `play` runs the movie for its length,
 *     `end` raises EC_COMPLETE as soon as it runs. Unset: `play`, except in a paced run
 *     with no back end that can show the file, where a black window for 86 s helps no one.
 *   - A file that is missing or not an MPEG-1 system stream: AddSourceFilter / Render
 *     fail as DirectShow's would, and Run completes at once (with no renderer, a real
 *     graph would never send EC_COMPLETE and the game would wait for a key).
 */
#include "hle.h"
#include "hle_dshow.h"
#include "hle_file.h"
#include "hle_gfx.h"
#include "hle_sound.h"
#include "hle_thread.h"
#include "gfx.h"
#include "host.h"
#include "movie.h"
#include "png.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define S_OK_ 0u
#define S_FALSE_ 1u
#define E_NOTIMPL_ 0x80004001u
#define E_NOINTERFACE_ 0x80004002u
#define E_ABORT_ 0x80004004u
#define E_FAIL_ 0x80004005u
#define HR_FILE_NOT_FOUND 0x80070002u
#define VFW_E_NOT_FOUND 0x80040216u
#define VFW_E_UNSUPPORTED_STREAM 0x8004022Fu
#define EC_COMPLETE 1

/* ------------------------------------------------------------------ state */
enum { IF_GRAPH, IF_CONTROL, IF_EVENT, IF_WINDOW, IF_SEEKING, IF_POSITION, IF_N };

#define MAX_FILTERS 8
#define MAX_EVENTS 8

static struct Graph {
    int exists;
    uint32_t refs;                  /* shared by every interface of the graph */
    uint32_t obj[IF_N];             /* guest COM objects, one per interface, created on first QI */
    uint32_t filters[MAX_FILTERS];  /* filters in the graph (the graph holds a reference) */
    int nfilters;
    /* notification */
    uint32_t notify_hwnd, notify_msg, notify_inst, notify_flags;
    struct { uint32_t code, p1, p2; } ev[MAX_EVENTS];
    int nev;
    /* media */
    char path[260];                 /* guest path of the rendered file */
    int rendered;                   /* Render succeeded: the timeline is valid */
    int shows;                      /* the back end can show this file */
    double duration;                /* seconds */
    int state;                      /* 0 stopped, 1 paused, 2 running (FILTER_STATE) */
    double pos;                     /* position while not running */
    double t0;                      /* sound-clock time of position 0 while running */
    int completed;                  /* EC_COMPLETE raised for this run */
    /* video window */
    int visible;
    uint32_t owner, style, wx, wy, ww, wh;
} g;

static double key_at = -1;          /* MBR_MOVIE_KEY (hle_dshow_keys) */
static int force_decode;            /* MBR_MOVIE_DECODE=1: decode in unpaced runs too (tests) */
static double dump_t[32];           /* MBR_MOVIE_DUMP: movie positions whose picture is written as PNG */
static int dump_n, dump_i;
static int key_dik = 0x31;
static uint8_t key_table[256];
static int movie_mode = -1;         /* MBR_MOVIE: 1 play, 0 end at once, -1 unset */
static int movie_rt, movie_rt_w, movie_rt_h, movie_rt_blank;
static unsigned long n_frames_shown, n_movies, n_completed, n_presents;
static double decode_s, decode_max;     /* host time spent in movie_be_frame */

static double now_pos(void)
{
    if (g.state == 2) return hle_sound_clock() - g.t0;
    return g.pos;
}

/* ------------------------------------------------------------------ back end (weak defaults: none) */
__attribute__((weak)) const char *movie_be_name(void) { return "none"; }
__attribute__((weak)) int movie_be_open(const char *guest_path) { (void)guest_path; return 0; }
__attribute__((weak)) void movie_be_close(void) {}
__attribute__((weak)) int movie_be_frame(double t, const uint8_t **rgba, int *w, int *h) { (void)t; (void)rgba; (void)w; (void)h; return -1; }
__attribute__((weak)) void movie_be_state(int running, double t) { (void)running; (void)t; }
__attribute__((weak)) void movie_be_mix(int32_t *acc, double pos, int n) { (void)acc; (void)pos; (void)n; }
__attribute__((weak)) double movie_be_picture_time(void) { return -1; }

/* the mixer's extra source (hle_sound.h): the movie's sound while it runs */
static void mix_movie(int32_t *acc, double t, int n)
{
    if (g.exists && g.shows && g.rendered && g.state == 2 && !g.completed) movie_be_mix(acc, t - g.t0, n);
}

/* ------------------------------------------------------------------ helpers */
static void wide_to_ansi(uint32_t w, char *out, size_t n)
{
    size_t i = 0;
    if (w)
        for (; i + 1 < n; i++) {
            uint16_t ch = rd16(w + 2u * (uint32_t)i);
            if (!ch) break;
            out[i] = ch < 0x80 ? (char)ch : '?';
        }
    out[i] = 0;
}

static void push_event(uint32_t code, uint32_t p1, uint32_t p2)
{
    if (g.nev < MAX_EVENTS) {
        g.ev[g.nev].code = code;
        g.ev[g.nev].p1 = p1;
        g.ev[g.nev].p2 = p2;
        g.nev++;
    }
    /* SetNotifyFlags(AM_MEDIAEVENT_NONOTIFY = 1) would silence the window message */
    if (g.notify_hwnd && !(g.notify_flags & 1)) hle_user32_post(g.notify_hwnd, g.notify_msg, 0, g.notify_inst);
}

static void raise_complete(const char *why)
{
    if (g.completed) return;
    g.completed = 1;
    n_completed++;
    hle_log("  DirectShow: EC_COMPLETE at position %.3f s (%s), frame %u\n", now_pos(), why, hle_frame_number());
    push_event(EC_COMPLETE, 0, 0);
}

static void obj_release_free(uint32_t obj)
{
    uint32_t n = rd32(obj + 4);
    if (n) n--;
    wr32(obj + 4, n);
    if (!n) com_free(obj);
}

static void graph_destroy(void)
{
    hle_log("  DirectShow: filter graph released\n");
    for (int i = 0; i < g.nfilters; i++) obj_release_free(g.filters[i]);
    for (int i = 0; i < IF_N; i++)
        if (g.obj[i]) com_free(g.obj[i]);
    if (g.rendered) movie_be_close();
    memset(&g, 0, sizeof g);
}

/* ------------------------------------------------------------------ classes */
static ComClass cls_graph, cls_control, cls_event, cls_window, cls_seeking, cls_position, cls_filter, cls_pin,
    cls_enum;
static ComClass *const IF_CLASS[IF_N] = { &cls_graph, &cls_control, &cls_event, &cls_window, &cls_seeking,
                                          &cls_position };

/* QueryInterface on any interface of the graph */
static int iid_index(uint32_t riid)
{
    static const struct { const char *iid; int idx; } map[] = {
        { "{00000000-0000-0000-c000-000000000046}", IF_GRAPH },    /* IUnknown */
        { "{56a8689f-0ad4-11ce-b03a-0020af0ba770}", IF_GRAPH },    /* IFilterGraph */
        { "{56a868a9-0ad4-11ce-b03a-0020af0ba770}", IF_GRAPH },    /* IGraphBuilder */
        { "{56a868b1-0ad4-11ce-b03a-0020af0ba770}", IF_CONTROL },  /* IMediaControl */
        { "{56a868b6-0ad4-11ce-b03a-0020af0ba770}", IF_EVENT },    /* IMediaEvent */
        { "{56a868c0-0ad4-11ce-b03a-0020af0ba770}", IF_EVENT },    /* IMediaEventEx */
        { "{56a868b4-0ad4-11ce-b03a-0020af0ba770}", IF_WINDOW },   /* IVideoWindow */
        { "{36b73880-c2c8-11cf-8b46-00805f6cef60}", IF_SEEKING },  /* IMediaSeeking */
        { "{56a868b2-0ad4-11ce-b03a-0020af0ba770}", IF_POSITION }, /* IMediaPosition */
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (guid_eq(riid, map[i].iid)) return map[i].idx;
    return -1;
}

static uint32_t graph_iface(int idx)
{
    if (!g.obj[idx]) g.obj[idx] = com_new(IF_CLASS[idx], 0);
    return g.obj[idx];
}

static uint32_t g_QueryInterface(HleCtx *c)
{
    uint32_t riid = ARG(1), ppv = ARG(2);
    int idx = iid_index(riid);
    char s[40];
    guid_str(riid, s);
    if (idx < 0) {
        hle_log("  FilterGraph::QueryInterface %s -> E_NOINTERFACE\n", s);
        if (ppv) wr32(ppv, 0);
        return E_NOINTERFACE_;
    }
    g.refs++;
    wr32(ppv, graph_iface(idx));
    hle_log("  FilterGraph::QueryInterface %s -> %s %08x\n", s, IF_CLASS[idx]->name, rd32(ppv));
    return S_OK_;
}
static uint32_t g_AddRef(HleCtx *c) { (void)c; return ++g.refs; }
static uint32_t g_Release(HleCtx *c)
{
    (void)c;
    if (g.refs && --g.refs == 0) {
        graph_destroy();
        return 0;
    }
    return g.refs;
}

static uint32_t ok0(HleCtx *c) { (void)c; return S_OK_; }

/* ---- source filter and its pin ---- */
/* extra bytes of a filter: +0 its output pin (0 until FindPin) */
static uint32_t f_Release(HleCtx *c)
{
    uint32_t self = ARG(0), n = rd32(self + 4);
    if (n) n--;
    wr32(self + 4, n);
    if (!n) {
        uint32_t pin = rd32(com_extra(self));
        if (pin) obj_release_free(pin);
        com_free(self);
    }
    return n;
}
static uint32_t f_FindPin(HleCtx *c)
{
    uint32_t self = ARG(0), id = ARG(1), pp = ARG(2);
    char name[64];
    wide_to_ansi(id, name, sizeof name);
    if (strcmp(name, "Output") != 0) {
        if (pp) wr32(pp, 0);
        return VFW_E_NOT_FOUND;
    }
    uint32_t pin = rd32(com_extra(self));
    if (!pin) {
        pin = com_new(&cls_pin, 4);
        wr32(com_extra(pin), self);       /* +0 owning filter */
        wr32(com_extra(self), pin);       /* the filter keeps one reference */
    }
    wr32(pin + 4, rd32(pin + 4) + 1);
    wr32(pp, pin);
    return S_OK_;
}
static uint32_t pin_Release(HleCtx *c)
{
    uint32_t self = ARG(0), n = rd32(self + 4);
    if (n) n--;
    wr32(self + 4, n);
    if (!n) com_free(self);
    return n;
}

/* ---- enumerator: +0 index ---- */
static uint32_t en_Next(HleCtx *c)
{
    uint32_t self = ARG(0), want = ARG(1), out = ARG(2), fetched = ARG(3);
    uint32_t i = rd32(com_extra(self)), got = 0;
    while (got < want && (int)i < g.nfilters) {
        uint32_t f = g.filters[i++];
        wr32(f + 4, rd32(f + 4) + 1);
        wr32(out + 4u * got++, f);
    }
    wr32(com_extra(self), i);
    if (fetched) wr32(fetched, got);
    return got == want ? S_OK_ : S_FALSE_;
}
static uint32_t en_Skip(HleCtx *c)
{
    uint32_t self = ARG(0), n = ARG(1), i = rd32(com_extra(self));
    uint32_t left = (int)i < g.nfilters ? (uint32_t)g.nfilters - i : 0;
    uint32_t step = n < left ? n : left;
    wr32(com_extra(self), i + step);
    return step == n ? S_OK_ : S_FALSE_;
}
static uint32_t en_Reset(HleCtx *c) { wr32(com_extra(ARG(0)), 0); return S_OK_; }
static uint32_t en_Release(HleCtx *c) { return pin_Release(c); }

/* ---- IGraphBuilder ---- */
static uint32_t gb_AddFilter(HleCtx *c)
{
    uint32_t f = ARG(1);
    if (!f) return 0x80004003u; /* E_POINTER */
    if (g.nfilters == MAX_FILTERS) return E_FAIL_;
    wr32(f + 4, rd32(f + 4) + 1);
    g.filters[g.nfilters++] = f;
    return S_OK_;
}
static uint32_t gb_RemoveFilter(HleCtx *c)
{
    uint32_t f = ARG(1);
    for (int i = 0; i < g.nfilters; i++)
        if (g.filters[i] == f) {
            memmove(&g.filters[i], &g.filters[i + 1], sizeof(uint32_t) * (size_t)(g.nfilters - i - 1));
            g.nfilters--;
            obj_release_free(f);
            return S_OK_;
        }
    return E_FAIL_;
}
static uint32_t gb_EnumFilters(HleCtx *c)
{
    uint32_t e = com_new(&cls_enum, 4);
    wr32(ARG(1), e);
    return S_OK_;
}

static uint32_t add_source(const char *path, uint32_t pp)
{
    uint32_t attr;
    if (hf_attributes(path, &attr) != 0 || (attr & 0x10)) {
        hle_log("  DirectShow: source \"%s\" not found\n", path);
        if (pp) wr32(pp, 0);
        return HR_FILE_NOT_FOUND;
    }
    uint32_t f = com_new(&cls_filter, 4);
    snprintf(g.path, sizeof g.path, "%s", path);
    wr32(f + 4, 2); /* the caller's reference and the graph's */
    if (g.nfilters < MAX_FILTERS) g.filters[g.nfilters++] = f;
    if (pp) wr32(pp, f);
    return S_OK_;
}

static uint32_t render_source(void)
{
    if (!g.path[0]) return VFW_E_NOT_FOUND;
    char info[200];
    double d = movie_scan_duration(g.path, info, sizeof info);
    if (d <= 0) {
        hle_log("  DirectShow: \"%s\": %s\n", g.path, info);
        return VFW_E_UNSUPPORTED_STREAM;
    }
    if (g.rendered) movie_be_close();
    g.rendered = 1;
    g.duration = d;
    g.pos = 0;
    g.state = 0;
    g.completed = 0;
    g.shows = movie_be_open(g.path);
    n_movies++;
    hle_log("  DirectShow: \"%s\": %s; duration %.3f s; back end %s %s\n", g.path, info, d, movie_be_name(),
            g.shows ? "shows it" : "cannot show it");
    return S_OK_;
}

static uint32_t gb_Render(HleCtx *c)
{
    (void)c;
    return render_source();
}
static uint32_t gb_RenderFile(HleCtx *c)
{
    char path[260];
    wide_to_ansi(ARG(1), path, sizeof path);
    uint32_t hr = add_source(path, 0);
    if (hr) return hr;
    return render_source();
}
static uint32_t gb_AddSourceFilter(HleCtx *c)
{
    char path[260];
    wide_to_ansi(ARG(1), path, sizeof path);
    return add_source(path, ARG(3));
}

/* ---- IMediaControl ---- */
static int mode_play(void)
{
    if (movie_mode >= 0) return movie_mode;
    if (!hle_clock_is_virtual() && !g.shows) return 0;
    return 1;
}

static uint32_t mc_Run(HleCtx *c)
{
    (void)c;
    if (g.state != 2) {
        g.state = 2;
        g.t0 = hle_sound_clock() - g.pos;
        snd_set_extra_source(mix_movie); /* re-speculate the mix with the movie's sound in it */
        hle_log("  DirectShow: Run at position %.3f s, frame %u\n", g.pos, hle_frame_number());
        if (g.shows) movie_be_state(1, g.pos);
        const HostConfig *hc = host_config();
        if (g.shows && hc && (hc->pace || force_decode)) {
            /* decode the first picture and sound now, before the mixer next runs */
            const uint8_t *px;
            int w, h;
            movie_be_frame(g.pos, &px, &w, &h);
        }
    }
    if (!g.rendered) raise_complete("nothing rendered");
    else if (!mode_play()) raise_complete(movie_mode == 0 ? "MBR_MOVIE=end" : "no back end shows it");
    else if (g.pos >= g.duration) raise_complete("at the end");
    return S_OK_;
}
static void to_state(int st)
{
    if (g.state == 2) snd_set_extra_source(mix_movie); /* marks the speculative mix stale: no movie sound past a stop */
    if (g.state == 2) {
        g.pos = now_pos();
        if (g.pos > g.duration && g.rendered) g.pos = g.duration;
        if (g.shows) movie_be_state(0, g.pos);
    }
    g.state = st;
}
static uint32_t mc_Pause(HleCtx *c) { (void)c; to_state(1); return S_OK_; }
static uint32_t mc_Stop(HleCtx *c)
{
    (void)c;
    if (g.state) hle_log("  DirectShow: Stop at position %.3f s, frame %u\n", now_pos(), hle_frame_number());
    to_state(0);
    return S_OK_;
}
static uint32_t mc_GetState(HleCtx *c)
{
    if (ARG(2)) wr32(ARG(2), (uint32_t)g.state);
    return S_OK_;
}

/* ---- IMediaEventEx ---- */
static uint32_t me_GetEvent(HleCtx *c)
{
    uint32_t pc = ARG(1), p1 = ARG(2), p2 = ARG(3);
    if (!g.nev) {
        if (pc) wr32(pc, 0);
        return E_ABORT_; /* the queue is empty (timeout 0) */
    }
    if (pc) wr32(pc, g.ev[0].code);
    if (p1) wr32(p1, g.ev[0].p1);
    if (p2) wr32(p2, g.ev[0].p2);
    memmove(&g.ev[0], &g.ev[1], sizeof g.ev[0] * (size_t)(g.nev - 1));
    g.nev--;
    return S_OK_;
}
static uint32_t me_SetNotifyWindow(HleCtx *c)
{
    g.notify_hwnd = ARG(1);
    g.notify_msg = ARG(2);
    g.notify_inst = ARG(3);
    return S_OK_;
}
static uint32_t me_SetNotifyFlags(HleCtx *c) { g.notify_flags = ARG(1); return S_OK_; }
static uint32_t me_GetNotifyFlags(HleCtx *c) { if (ARG(1)) wr32(ARG(1), g.notify_flags); return S_OK_; }

/* ---- IVideoWindow ---- */
static uint32_t vw_put_WindowStyle(HleCtx *c) { g.style = ARG(1); return S_OK_; }
static uint32_t vw_put_Visible(HleCtx *c)
{
    int v = ARG(1) != 0;
    if (v != g.visible) hle_log("  DirectShow: video window %s, frame %u\n", v ? "shown" : "hidden", hle_frame_number());
    g.visible = v;
    return S_OK_;
}
static uint32_t vw_get_Visible(HleCtx *c) { if (ARG(1)) wr32(ARG(1), g.visible ? 0xFFFFFFFFu : 0); return S_OK_; }
static uint32_t vw_put_Owner(HleCtx *c) { g.owner = ARG(1); return S_OK_; }
static uint32_t vw_SetWindowPosition(HleCtx *c)
{
    g.wx = ARG(1); g.wy = ARG(2); g.ww = ARG(3); g.wh = ARG(4);
    return S_OK_;
}

/* ---- IMediaSeeking / IMediaPosition ---- */
static double arg_double(HleCtx *c, int i)
{
    uint64_t u = (uint64_t)ARG(i) | (uint64_t)ARG(i + 1) << 32;
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}
static void put_double(uint32_t a, double d)
{
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    wr32(a, (uint32_t)u);
    wr32(a + 4, (uint32_t)(u >> 32));
}
/* The game asks for TIME_FORMAT_BYTE ({7b785571-...}), not TIME_FORMAT_MEDIA_TIME, and then
 * only seeks through IMediaPosition (seconds), which no time format affects. */
static uint32_t ms_SetTimeFormat(HleCtx *c) { (void)c; return S_OK_; }
static uint32_t mp_get_Duration(HleCtx *c) { put_double(ARG(1), g.duration); return S_OK_; }
static uint32_t mp_put_CurrentPosition(HleCtx *c)
{
    double p = arg_double(c, 1);
    if (p < 0) p = 0;
    g.pos = p;
    g.completed = 0;
    if (g.state == 2) {
        g.t0 = hle_sound_clock() - p;
        if (g.shows) movie_be_state(1, p);
    }
    return S_OK_;
}
static uint32_t mp_get_CurrentPosition(HleCtx *c) { put_double(ARG(1), now_pos()); return S_OK_; }

/* ------------------------------------------------------------------ method tables */
#define M(I, name, bytes) { "COM", I "::" name, bytes, "", NULL }
#define MI(I, name, bytes, fn) { "COM", I "::" name, bytes, "", fn }
#define GUNK(I) MI(I, "QueryInterface", 12, g_QueryInterface), MI(I, "AddRef", 4, g_AddRef), MI(I, "Release", 4, g_Release)
#define DISPATCH(I) M(I, "GetTypeInfoCount", 8), M(I, "GetTypeInfo", 16), M(I, "GetIDsOfNames", 24), M(I, "Invoke", 36)

#define IGB "IGraphBuilder"
static const HleDef gb_methods[] = {
    GUNK(IGB), MI(IGB, "AddFilter", 12, gb_AddFilter), MI(IGB, "RemoveFilter", 8, gb_RemoveFilter),
    MI(IGB, "EnumFilters", 8, gb_EnumFilters), M(IGB, "FindFilterByName", 12), M(IGB, "ConnectDirect", 16),
    M(IGB, "Reconnect", 8), M(IGB, "Disconnect", 8), M(IGB, "SetDefaultSyncSource", 4), M(IGB, "Connect", 12),
    MI(IGB, "Render", 8, gb_Render), MI(IGB, "RenderFile", 12, gb_RenderFile),
    MI(IGB, "AddSourceFilter", 16, gb_AddSourceFilter), M(IGB, "SetLogFile", 8), M(IGB, "Abort", 4),
    M(IGB, "ShouldOperationContinue", 4),
};
#define IMC "IMediaControl"
static const HleDef mc_methods[] = {
    GUNK(IMC), DISPATCH(IMC), MI(IMC, "Run", 4, mc_Run), MI(IMC, "Pause", 4, mc_Pause), MI(IMC, "Stop", 4, mc_Stop),
    MI(IMC, "GetState", 12, mc_GetState), M(IMC, "RenderFile", 8), M(IMC, "AddSourceFilter", 12),
    M(IMC, "get_FilterCollection", 8), M(IMC, "get_RegFilterCollection", 8), MI(IMC, "StopWhenReady", 4, mc_Stop),
};
#define IME "IMediaEventEx"
static const HleDef me_methods[] = {
    GUNK(IME), DISPATCH(IME), M(IME, "GetEventHandle", 8), MI(IME, "GetEvent", 20, me_GetEvent),
    M(IME, "WaitForCompletion", 12), MI(IME, "CancelDefaultHandling", 8, ok0),
    MI(IME, "RestoreDefaultHandling", 8, ok0), MI(IME, "FreeEventParams", 16, ok0),
    MI(IME, "SetNotifyWindow", 16, me_SetNotifyWindow), MI(IME, "SetNotifyFlags", 8, me_SetNotifyFlags),
    MI(IME, "GetNotifyFlags", 8, me_GetNotifyFlags),
};
#define IVW "IVideoWindow"
static const HleDef vw_methods[] = {
    GUNK(IVW), DISPATCH(IVW), M(IVW, "put_Caption", 8), M(IVW, "get_Caption", 8),
    MI(IVW, "put_WindowStyle", 8, vw_put_WindowStyle), M(IVW, "get_WindowStyle", 8), M(IVW, "put_WindowStyleEx", 8),
    M(IVW, "get_WindowStyleEx", 8), M(IVW, "put_AutoShow", 8), M(IVW, "get_AutoShow", 8), M(IVW, "put_WindowState", 8),
    M(IVW, "get_WindowState", 8), M(IVW, "put_BackgroundPalette", 8), M(IVW, "get_BackgroundPalette", 8),
    MI(IVW, "put_Visible", 8, vw_put_Visible), MI(IVW, "get_Visible", 8, vw_get_Visible), M(IVW, "put_Left", 8),
    M(IVW, "get_Left", 8), M(IVW, "put_Width", 8), M(IVW, "get_Width", 8), M(IVW, "put_Top", 8), M(IVW, "get_Top", 8),
    M(IVW, "put_Height", 8), M(IVW, "get_Height", 8), MI(IVW, "put_Owner", 8, vw_put_Owner), M(IVW, "get_Owner", 8),
    M(IVW, "put_MessageDrain", 8), M(IVW, "get_MessageDrain", 8), M(IVW, "get_BorderColor", 8),
    M(IVW, "put_BorderColor", 8), M(IVW, "get_FullScreenMode", 8), M(IVW, "put_FullScreenMode", 8),
    MI(IVW, "SetWindowForeground", 8, ok0), M(IVW, "NotifyOwnerMessage", 20),
    MI(IVW, "SetWindowPosition", 20, vw_SetWindowPosition), M(IVW, "GetWindowPosition", 20),
    M(IVW, "GetMinIdealImageSize", 12), M(IVW, "GetMaxIdealImageSize", 12), M(IVW, "GetRestorePosition", 20),
    M(IVW, "HideCursor", 8), M(IVW, "IsCursorHidden", 8),
};
#define IMS "IMediaSeeking"
static const HleDef ms_methods[] = {
    GUNK(IMS), M(IMS, "GetCapabilities", 8), M(IMS, "CheckCapabilities", 8), M(IMS, "IsFormatSupported", 8),
    M(IMS, "QueryPreferredFormat", 8), M(IMS, "GetTimeFormat", 8), M(IMS, "IsUsingTimeFormat", 8),
    MI(IMS, "SetTimeFormat", 8, ms_SetTimeFormat), M(IMS, "GetDuration", 8), M(IMS, "GetStopPosition", 8),
    M(IMS, "GetCurrentPosition", 8), M(IMS, "ConvertTimeFormat", 24), M(IMS, "SetPositions", 20),
    M(IMS, "GetPositions", 12), M(IMS, "GetAvailable", 12), M(IMS, "SetRate", 12), M(IMS, "GetRate", 8),
    M(IMS, "GetPreroll", 8),
};
#define IMP "IMediaPosition"
static const HleDef mp_methods[] = {
    GUNK(IMP), DISPATCH(IMP), MI(IMP, "get_Duration", 8, mp_get_Duration),
    MI(IMP, "put_CurrentPosition", 12, mp_put_CurrentPosition), MI(IMP, "get_CurrentPosition", 8, mp_get_CurrentPosition),
    M(IMP, "get_StopTime", 8), M(IMP, "put_StopTime", 12), M(IMP, "get_PrerollTime", 8), M(IMP, "put_PrerollTime", 12),
    M(IMP, "put_Rate", 12), M(IMP, "get_Rate", 8), M(IMP, "CanSeekForward", 8), M(IMP, "CanSeekBackward", 8),
};
#define IBF "IBaseFilter (source)"
static const HleDef f_methods[] = {
    MI(IBF, "QueryInterface", 12, com_QueryInterface), MI(IBF, "AddRef", 4, com_AddRef), MI(IBF, "Release", 4, f_Release),
    M(IBF, "GetClassID", 8), MI(IBF, "Stop", 4, ok0), MI(IBF, "Pause", 4, ok0), MI(IBF, "Run", 12, ok0),
    M(IBF, "GetState", 12), M(IBF, "SetSyncSource", 8), M(IBF, "GetSyncSource", 8), M(IBF, "EnumPins", 8),
    MI(IBF, "FindPin", 12, f_FindPin), M(IBF, "QueryFilterInfo", 8), M(IBF, "JoinFilterGraph", 12),
    M(IBF, "QueryVendorInfo", 8),
};
#define IPN "IPin (source output)"
static const HleDef pin_methods[] = {
    MI(IPN, "QueryInterface", 12, com_QueryInterface), MI(IPN, "AddRef", 4, com_AddRef), MI(IPN, "Release", 4, pin_Release),
    M(IPN, "Connect", 12), M(IPN, "ReceiveConnection", 12), M(IPN, "Disconnect", 4), M(IPN, "ConnectedTo", 8),
    M(IPN, "ConnectionMediaType", 8), M(IPN, "QueryPinInfo", 8), M(IPN, "QueryDirection", 8), M(IPN, "QueryId", 8),
    M(IPN, "QueryAccept", 8), M(IPN, "EnumMediaTypes", 8), M(IPN, "QueryInternalConnections", 12),
    M(IPN, "EndOfStream", 4), M(IPN, "BeginFlush", 4), M(IPN, "EndFlush", 4), M(IPN, "NewSegment", 24),
};
#define IEF "IEnumFilters"
static const HleDef en_methods[] = {
    MI(IEF, "QueryInterface", 12, com_QueryInterface), MI(IEF, "AddRef", 4, com_AddRef), MI(IEF, "Release", 4, en_Release),
    MI(IEF, "Next", 16, en_Next), MI(IEF, "Skip", 8, en_Skip), MI(IEF, "Reset", 4, en_Reset), M(IEF, "Clone", 8),
};
#define N(a) (int)(sizeof a / sizeof a[0])
static ComClass cls_graph = { IGB, gb_methods, N(gb_methods), NULL, 0 };
static ComClass cls_control = { IMC, mc_methods, N(mc_methods), NULL, 0 };
static ComClass cls_event = { IME, me_methods, N(me_methods), NULL, 0 };
static ComClass cls_window = { IVW, vw_methods, N(vw_methods), NULL, 0 };
static ComClass cls_seeking = { IMS, ms_methods, N(ms_methods), NULL, 0 };
static ComClass cls_position = { IMP, mp_methods, N(mp_methods), NULL, 0 };
static ComClass cls_filter = { IBF, f_methods, N(f_methods), NULL, 0 };
static ComClass cls_pin = { IPN, pin_methods, N(pin_methods), NULL, 0 };
static ComClass cls_enum = { IEF, en_methods, N(en_methods), NULL, 0 };

/* ------------------------------------------------------------------ hooks */
uint32_t hle_dshow_create(uint32_t riid, uint32_t ppv)
{
    static int read_env;
    if (!read_env) {
        read_env = 1;
        const char *v = getenv("MBR_MOVIE");
        if (v && *v) movie_mode = (!strcmp(v, "0") || !strcasecmp(v, "end")) ? 0 : 1;
        v = getenv("MBR_MOVIE_DECODE");
        force_decode = v && atoi(v) > 0;
        v = getenv("MBR_MOVIE_DUMP");
        for (const char *q = v; q && *q && dump_n < 32;) {
            dump_t[dump_n++] = atof(q);
            q = strchr(q, ',');
            if (q) q++;
        }
        v = getenv("MBR_MOVIE_KEY");
        if (v && *v) {
            key_at = atof(v);
            const char *colon = strchr(v, ':');
            if (colon) key_dik = (int)strtol(colon + 1, NULL, 0) & 0xFF;
        }
    }
    int idx = iid_index(riid);
    if (idx < 0) {
        if (ppv) wr32(ppv, 0);
        return E_NOINTERFACE_;
    }
    if (g.exists) {
        /* the game releases its graph before making a new one; if it ever did not, the
         * old one is simply forgotten (its objects stay valid but inert) */
        hle_log("  DirectShow: a second filter graph replaces the first\n");
        memset(&g, 0, sizeof g);
    }
    g.exists = 1;
    g.refs = 1;
    snd_set_extra_source(mix_movie);
    wr32(ppv, graph_iface(idx));
    hle_log("  DirectShow: filter graph created (back end %s, MBR_MOVIE %s)\n", movie_be_name(),
            movie_mode < 0 ? "unset" : movie_mode ? "play" : "end");
    return S_OK_;
}

/* MBR_MOVIE_KEY=SEC[:DIK]: hold key DIK (default 0x31, N) for 0.2 s of movie time from
 * position SEC. Scripted input (MBR_INPUT) is per presented frame, and the game presents
 * none while its movie plays, so this is how unattended runs test the skip path. */

const uint8_t *hle_dshow_keys(void)
{
    if (key_at < 0 || !g.exists || g.state != 2) return NULL;
    double p = now_pos();
    int down = p >= key_at && p < key_at + 0.2;
    if (key_table[key_dik] != down) {
        key_table[key_dik] = (uint8_t)down;
        hle_log("  DirectShow: MBR_MOVIE_KEY %02x %s at position %.3f s\n", key_dik, down ? "down" : "up", p);
    }
    return key_table;
}

static void present_movie(void);

/* MBR_MOVIE_DUMP: after the present, the movie render target as presented (read back from
 * GL, so the check covers the upload too), and in the browser the canvas itself
 * (canvas_9000NN.png, NN = the dump's index: the frame counter does not move here). */
static void dump_pictures(double pos)
{
    while (dump_i < dump_n && pos >= dump_t[dump_i]) {
        const char *o = getenv("MBR_OUT");
        char path[1100];
        snprintf(path, sizeof path, "%s/movie_%06d.png", o && *o ? o : "out/run/frames", (int)lround(dump_t[dump_i] * 1000));
        uint8_t *px = malloc((size_t)movie_rt_w * (size_t)movie_rt_h * 4);
        int ok = 0;
        if (px) {
            gfx_target_read(movie_rt, px);
            ok = png_write(path, movie_rt_w, movie_rt_h, 4, px) == 0;
            free(px);
        }
#if defined(__EMSCRIPTEN__)
        host_canvas_capture(900000u + (unsigned)dump_i);
#endif
        hle_log("  DirectShow: MBR_MOVIE_DUMP %.3f s: position %.4f s, picture time %.4f s -> %s%s\n", dump_t[dump_i], pos,
                movie_be_picture_time(), path, ok ? "" : " (write failed)");
        dump_i++;
    }
}

void hle_dshow_poll(void)
{
    if (!g.exists) return;
    if (g.state == 2 && !g.completed && g.rendered && now_pos() >= g.duration) raise_complete("reached the end");
    if (!g.visible || !g.owner) return;
    /* The game presents nothing while the movie plays (its main loop skips the limiter and
     * sleeps 10 ms per message-pump pass), so this stands in for the video renderer's own
     * thread, and for the host polling the limiter would do. */
    const HostConfig *h = host_config();
    if (!h) return;
    if (!h->pace) {
        if (force_decode) { /* tests: pictures on the guest clock instead of real time */
            static double vnext;
            double s = hle_sound_clock();
            if (s >= vnext || s + 1.0 < vnext) {
                vnext = s + 1.0 / 60.0;
                if (hle_gfx_init() == 0) present_movie();
            }
        }
#if defined(__EMSCRIPTEN__)
        host_breathe(); /* the limiter would have, every ~100 ms */
#endif
        return;
    }
    static double next;
    double t = host_now();
    if (t >= next) {
        next = t + 1.0 / 60.0;
        if (hle_gfx_init() == 0) {
            present_movie();
            hle_gfx_swap();
        }
    }
    host_poll();
    if (host_quit_requested()) {
        static int sent;
        if (!sent++) hle_user32_post_close();
    }
    snd_pump();
}

int hle_dshow_present(void)
{
    if (!g.exists || !g.visible || !g.owner) return 0;
    present_movie();
    return 1;
}

static void present_movie(void)
{
    const uint8_t *px = NULL;
    int w = 0, h = 0;
    /* only paced runs decode: unpaced runs show nothing anyway, and stay independent of the decoder */
    const HostConfig *hc = host_config();
    double pos = now_pos();
    int r = -1;
    if (g.shows && hc && (hc->pace || force_decode)) {
        double t0h = host_now();
        r = movie_be_frame(pos, &px, &w, &h);
        double dt = host_now() - t0h;
        decode_s += dt;
        if (dt > decode_max) decode_max = dt;
    }
    n_presents++;
    if (r == 1 && px && (!movie_rt || w != movie_rt_w || h != movie_rt_h)) {
        movie_rt = gfx_target_new(w, h);
        movie_rt_w = w;
        movie_rt_h = h;
    }
    if (!movie_rt) {
        movie_rt = gfx_target_new(640, 480);
        movie_rt_w = 640;
        movie_rt_h = 480;
        movie_rt_blank = 0;
    }
    if (r == 1 && px) {
        gfx_target_write(movie_rt, px);
        movie_rt_blank = 0;
        n_frames_shown++;
    } else if (r < 0 && !movie_rt_blank) {
        gfx_target_clear(movie_rt, 0, 0, movie_rt_w, movie_rt_h, 0xFF000000u);
        movie_rt_blank = 1;
    }
    gfx_present(movie_rt);
    if (r >= 0 && dump_i < dump_n) dump_pictures(pos);
}

void hle_dshow_report(void *file)
{
    FILE *f = file;
    if (!n_movies) return;
    fprintf(f, "  movie: %lu rendered, %lu completed, %lu pictures shown in %lu presents (back end %s); decoding %.2f s, "
            "longest call %.1f ms\n", n_movies, n_completed, n_frames_shown, n_presents, movie_be_name(), decode_s, decode_max * 1e3);
}

/* ------------------------------------------------------------------ MPEG-1 system stream timing */
/* A minimal program-stream walk over the head and the tail of the file: the first and last
 * presentation timestamps of the audio (0xC0-0xDF) and video (0xE0-0xEF) streams, the video
 * frame rate (sequence header) and the audio bit rate (first MPEG audio frame header). */
typedef struct {
    int64_t first_a, first_v, last_a, max_v;
    uint64_t a_bytes_after_last;   /* audio payload bytes from the last audio PTS's packet on */
    double fps;
    int abitrate;                  /* bit/s */
    int w, h;
} PsScan;

static int64_t pts5(const uint8_t *p)
{
    return ((int64_t)(p[0] >> 1) & 7) << 30 | (int64_t)p[1] << 22 | (int64_t)(p[2] >> 1) << 15 | (int64_t)p[3] << 7 |
           (int64_t)(p[4] >> 1);
}

static void es_probe(PsScan *s, int video, const uint8_t *p, size_t n)
{
    if (video && !s->fps) {
        for (size_t i = 0; i + 8 <= n; i++)
            if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 && p[i + 3] == 0xB3) {
                static const double rates[16] = { 0, 24000.0 / 1001, 24, 25, 30000.0 / 1001, 30, 50, 60000.0 / 1001, 60 };
                s->w = p[i + 4] << 4 | p[i + 5] >> 4;
                s->h = (p[i + 5] & 15) << 8 | p[i + 6];
                s->fps = rates[p[i + 7] & 15];
                break;
            }
    }
    if (!video && !s->abitrate) {
        for (size_t i = 0; i + 4 <= n; i++)
            if (p[i] == 0xFF && (p[i + 1] & 0xF0) == 0xF0) {
                static const int l1[16] = { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0 };
                static const int l2[16] = { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0 };
                static const int l3[16] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 };
                int layer = (p[i + 1] >> 1) & 3, bi = p[i + 2] >> 4;
                int kb = layer == 3 ? l1[bi] : layer == 2 ? l2[bi] : layer == 1 ? l3[bi] : 0;
                if (kb) { s->abitrate = kb * 1000; break; }
            }
    }
}

/* walk packs from a pack start; tail = 1 records the last timestamps */
static void ps_walk(PsScan *s, const uint8_t *b, size_t n, int tail)
{
    size_t i = 0;
    while (i + 4 <= n) {
        if (!(b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1)) { i++; continue; }
        uint8_t id = b[i + 3];
        if (id == 0xBA) {
            if (i + 5 > n) break;
            if ((b[i + 4] & 0xC0) == 0x40) { /* MPEG-2 pack header */
                if (i + 14 > n) break;
                i += 14 + (b[i + 13] & 7);
            } else {
                i += 12;
            }
            continue;
        }
        if (id == 0xB9) { i += 4; continue; }
        if (id < 0xBB) { i++; continue; } /* not a system start code: resync */
        if (i + 6 > n) break;
        size_t len = (size_t)b[i + 4] << 8 | b[i + 5];
        size_t end = i + 6 + len;
        if (end > n) break;
        int audio = id >= 0xC0 && id <= 0xDF, video = id >= 0xE0 && id <= 0xEF;
        if (audio || video) {
            size_t k = i + 6;
            int64_t pts = -1;
            if ((b[k] & 0xC0) == 0x80) { /* MPEG-2 PES header */
                if (k + 3 <= end && (b[k + 1] & 0x80) && k + 8 <= end) pts = pts5(b + k + 3);
                k += 3 + (k + 2 < end ? b[k + 2] : 0);
            } else {
                while (k < end && b[k] == 0xFF) k++;
                if (k < end && (b[k] & 0xC0) == 0x40) k += 2;
                if (k < end && (b[k] & 0xF0) == 0x20) { if (k + 5 <= end) pts = pts5(b + k); k += 5; }
                else if (k < end && (b[k] & 0xF0) == 0x30) { if (k + 5 <= end) pts = pts5(b + k); k += 10; }
                else k += 1;
            }
            if (k > end) k = end;
            es_probe(s, video, b + k, end - k);
            if (pts >= 0) {
                if (audio) {
                    if (s->first_a < 0) s->first_a = pts;
                    if (tail) { s->last_a = pts; s->a_bytes_after_last = 0; }
                } else {
                    if (s->first_v < 0) s->first_v = pts;
                    if (tail && pts > s->max_v) s->max_v = pts;
                }
            }
            if (audio && tail && s->last_a >= 0) s->a_bytes_after_last += end - k;
        }
        i = end;
    }
}

double movie_scan_duration(const char *guest_path, char *info, int info_n)
{
    const uint32_t CHUNK = 256u * 1024u;
    snprintf(info, (size_t)info_n, "cannot read");
    uint32_t err;
    char where[300];
    int fd = hf_open(guest_path, 0x80000000u, 3, &err, where, sizeof where);
    if (fd < 0) return -1;
    uint64_t size = 0;
    hf_size(fd, &size);
    uint32_t buf = hle_arena_alloc(CHUNK);
    PsScan s = { .first_a = -1, .first_v = -1, .last_a = -1, .max_v = -1 };
    uint64_t pos;
    hf_seek(fd, 0, 0, &pos);
    uint32_t got = hf_read(fd, buf, CHUNK);
    const uint8_t *head = (const uint8_t *)G2H(buf);
    int is_ps = got >= 4 && head[0] == 0 && head[1] == 0 && head[2] == 1 && head[3] == 0xBA;
    if (is_ps) ps_walk(&s, head, got, 0);
    if (is_ps && size > CHUNK) {
        /* the tail: from the first pack start in the last CHUNK bytes */
        hf_seek(fd, (int64_t)(size - CHUNK), 0, &pos);
        got = hf_read(fd, buf, CHUNK);
        const uint8_t *t = (const uint8_t *)G2H(buf);
        size_t i = 0;
        while (i + 4 <= got && !(t[i] == 0 && t[i + 1] == 0 && t[i + 2] == 1 && t[i + 3] == 0xBA)) i++;
        ps_walk(&s, t + i, got - i, 1);
    } else if (is_ps) {
        ps_walk(&s, head, got, 1);
    }
    hle_arena_free(buf);
    hf_close(fd);
    if (!is_ps) { snprintf(info, (size_t)info_n, "not an MPEG program stream"); return -1; }
    int64_t first = s.first_a >= 0 && (s.first_v < 0 || s.first_a < s.first_v) ? s.first_a : s.first_v;
    if (first < 0) { snprintf(info, (size_t)info_n, "no timestamps"); return -1; }
    double end_a = s.last_a >= 0 && s.abitrate ? (double)s.last_a / 90000.0 + (double)s.a_bytes_after_last * 8.0 / s.abitrate : 0;
    double end_v = s.max_v >= 0 ? (double)s.max_v / 90000.0 + (s.fps > 0 ? 1.0 / s.fps : 0) : 0;
    double end = end_a > end_v ? end_a : end_v;
    double d = end - (double)first / 90000.0;
    snprintf(info, (size_t)info_n, "MPEG-1 PS %dx%d %.3f fps, audio %d kbit/s; start %.6f, video end %.6f, audio end %.6f",
             s.w, s.h, s.fps, s.abitrate / 1000, (double)first / 90000.0, end_v, end_a);
    return d > 0 ? d : -1;
}
