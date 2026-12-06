/* DirectDraw 7 + Direct3D 7 HLE (BROWSER_PORT_PLAN.md §2.2, §4.3, §7), plus the
 * DirectDraw 1/2 and surface 1/3/4 objects the DirectX version probe touches.
 *
 * Surfaces are CPU buffers in guest memory (what Lock returns) plus, depending on
 * use, a GL texture (uploaded at draw time when the CPU copy is dirty) or a GL
 * render target (3D device surfaces; read back on Lock when the GPU copy is newer).
 *
 * The four enumerations offer the lists, names and formats of the Wine reference run
 * (port-work/logs/run8_ddraw.log and the reference Debug.txt): a 1470x956 32-bit
 * XRGB desktop, the three Wine D3D7 devices, D16/D32 Z formats, and the 14 texture
 * formats in Wine's order. The D3DDEVICEDESC7 capability bits and the device
 * description strings are this HLE's own choice; the trace does not show them. The game picks the T&L HAL device, a windowed
 * DDSCL_NORMAL cooperative level and a 640x480 offscreen 3D render target. */
#include "hle.h"
#include "layout.h"
#include "gfx.h"
#include "hle_gfx.h"
#include "host.h"
#include "hle_thread.h"

#include "hle_dshow.h"

#include <stdlib.h>
#include <string.h>

#define DD_OK 0u
#define DDERR_NOTFOUND 0x887600FFu
#define DDERR_INVALIDPARAMS 0x80070057u
#define DDERR_INVALIDPIXELFORMAT 0x88760091u
#define DDERR_NOTLOCKED 0x88760248u   /* MAKE_DDHRESULT(584); the game's Unlock wrapper (0x411736) fails on it and retries on anything else */
#define DDERR_INVALIDMODE 0x88760078u
#define DDERR_NOEXCLUSIVEMODE 0x887600E1u
#define DDERR_NOTFLIPPABLE 0x88760246u
#define DDERR_NOCOLORKEY 0x887600D7u
#define E_NOINTERFACE 0x80004002u

/* ------------------------------------------------------------------ display (as the Wine reference) */
#define DISP_W 1470
#define DISP_H 956

/* ------------------------------------------------------------------ pixel formats */
enum { PF_UNKNOWN, PF_XRGB8888, PF_ARGB8888, PF_ARGB4444, PF_ARGB1555, PF_XRGB1555, PF_RGB565, PF_PAL8, PF_Z16, PF_Z32 };
static const struct { const char *name; int bpp; uint32_t flags, r, g, b, a; } PF[] = {
    [PF_UNKNOWN] = { "?", 0, 0, 0, 0, 0, 0 },
    [PF_XRGB8888] = { "X8R8G8B8", 32, 0x40, 0xFF0000, 0xFF00, 0xFF, 0 },
    [PF_ARGB8888] = { "A8R8G8B8", 32, 0x41, 0xFF0000, 0xFF00, 0xFF, 0xFF000000u },
    [PF_ARGB4444] = { "A4R4G4B4", 16, 0x41, 0xF00, 0xF0, 0xF, 0xF000 },
    [PF_ARGB1555] = { "A1R5G5B5", 16, 0x41, 0x7C00, 0x3E0, 0x1F, 0x8000 },
    [PF_XRGB1555] = { "X1R5G5B5", 16, 0x40, 0x7C00, 0x3E0, 0x1F, 0 },
    [PF_RGB565] = { "R5G6B5", 16, 0x40, 0xF800, 0x7E0, 0x1F, 0 },
    [PF_PAL8] = { "P8", 8, 0x60, 0, 0, 0, 0 },
    [PF_Z16] = { "D16", 16, 0x400, 0, 0xFFFF, 0, 0 },
    [PF_Z32] = { "D32", 32, 0x400, 0, 0xFFFFFFFFu, 0, 0 },
};
#define DISP_PF PF_XRGB8888

/* The display mode. Windowed (DDSCL_NORMAL) it is the desktop above, as the Wine reference
 * reported it. In exclusive full-screen mode SetDisplayMode changes it; GetDisplayMode, new
 * primary surfaces and offscreen surfaces without a pixel format then follow it, as on Windows.
 * Nothing on the host changes: the "display" is the guest's view only, and the host shows the
 * primary's contents scaled into its window or canvas (host_display.c may go fullscreen). */
static struct {
    int w, h, pf;
    int exclusive;               /* DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN in force */
    uint32_t owner;              /* the DirectDraw object that took exclusive mode */
} disp = { DISP_W, DISP_H, DISP_PF, 0, 0 };

/* 16-bit display format: R5G6B5, what Windows drivers and Wine report for 16-bit modes.
 * MBR_DISPLAY16=555 reports X1R5G5B5 instead, to exercise the game's RGB 555 code path. */
static int disp16_pf(void)
{
    const char *v = getenv("MBR_DISPLAY16");
    return v && !strcmp(v, "555") ? PF_XRGB1555 : PF_RGB565;
}

static void disp_notify(void) { host_display_game_mode(disp.exclusive, disp.w, disp.h, PF[disp.pf].bpp); }

static void disp_restore(void)
{
    disp.w = DISP_W;
    disp.h = DISP_H;
    disp.pf = DISP_PF;
}

static int pf_from_ddpf(uint32_t p)
{
    uint32_t flags = rd32(p + 4), bits = rd32(p + 12);
    uint32_t r = rd32(p + 16), g = rd32(p + 20), b = rd32(p + 24), a = rd32(p + 28);
    if (flags & 0x400) return bits == 16 ? PF_Z16 : bits == 32 ? PF_Z32 : PF_UNKNOWN;
    if (flags & 0x20) return PF_PAL8;
    if (!(flags & 0x40)) return PF_UNKNOWN;
    for (int i = PF_XRGB8888; i <= PF_RGB565; i++)
        if ((int)bits == PF[i].bpp && r == PF[i].r && g == PF[i].g && b == PF[i].b &&
            ((flags & 1) ? a : 0) == PF[i].a)
            return i;
    return PF_UNKNOWN;
}

static void put_ddpf(uint32_t p, int pf)
{
    guest_memset(p, 0, 32);
    wr32(p, 32);
    wr32(p + 4, PF[pf].flags);
    wr32(p + 12, (uint32_t)PF[pf].bpp);
    wr32(p + 16, PF[pf].r);
    wr32(p + 20, PF[pf].g);
    wr32(p + 24, PF[pf].b);
    wr32(p + 28, PF[pf].a);
}

/* ------------------------------------------------------------------ surfaces */
typedef struct Surf {
    int live, primary;
    int w, h, pf;
    uint32_t pitch, mem;          /* guest pixels (0 until needed for the primary) */
    uint32_t caps, caps2;
    int has_ck;
    uint32_t ck_lo, ck_hi;
    int tex;                      /* gfx texture, when used as one */
    int rt;                       /* gfx render target, when a 3D device renders to it */
    int cpu_dirty;                /* CPU copy newer than the GPU copy */
    int gpu_dirty;                /* render target newer than the CPU copy */
    int ifaces;                   /* live COM objects for this surface */
    uint32_t clipper, palette;
    int locks;
    int back;                     /* flip chain: the attached back buffer (front buffer only) */
    uint32_t back_obj;            /* its interface; the chain's own reference */
    int front;                    /* flip chain: the front buffer (back buffer only) */
    int disp_fmt;                 /* in the display's format (primary, back buffer, no DDSD_PIXELFORMAT) */
    uint32_t ver;                 /* changes whenever the CPU copy may have changed */
    int blt_tex;                  /* the CPU copy as a keyed copy source (blt_on_gpu), or 0 */
    uint32_t blt_ver;             /* ... made from this version of the CPU copy */
    int blt_keyed;                /* ... with this colour key (or none) */
    uint32_t blt_lo, blt_hi;
} Surf;
#define MAX_SURF 8192
static Surf surfs[MAX_SURF];
static unsigned long n_surf_created, n_surf_freed, n_locks;

static int surf_new(void)
{
    for (int i = 1; i < MAX_SURF; i++)
        if (!surfs[i].live) {
            memset(&surfs[i], 0, sizeof surfs[i]);
            surfs[i].live = 1;
            return i;
        }
    hle_stop("out of DirectDraw surfaces");
}

static int surf_of(uint32_t obj) { return obj ? (int)rd32(com_extra(obj)) : 0; }

static void surf_alloc_mem(Surf *s)
{
    if (s->mem) return;
    /* A surface in the display's format reserves 4 bytes per pixel whatever the display depth.
     * Its CPU copy comes from the same region allocator as the game's large heap blocks, and on
     * Windows the back buffer is not in the process at all, so a 16-bit display mode must not
     * move the game's own allocations (it moved one buffer by 0x90000 before). */
    uint32_t n = s->pitch * (uint32_t)s->h;
    if (s->disp_fmt && n < (uint32_t)s->w * 4u * (uint32_t)s->h) n = (uint32_t)s->w * 4u * (uint32_t)s->h;
    s->mem = hle_heap_alloc(n, 1);
    if (!s->mem) hle_stop("guest heap exhausted (surface memory)");
    s->ver++;
}

static void surf_free(int i)
{
    Surf *s = &surfs[i];
    if (s->back_obj) {
        /* A complex surface is destroyed with its root, whatever references the game still
         * holds to the attached back buffer: the game itself never releases the back buffer it
         * got from GetAttachedSurface in full-screen mode (teardown at 0x40d1d0 skips it). */
        int b = s->back;
        com_free(s->back_obj);
        if (b && surfs[b].live) surf_free(b);
        s->back = 0;
        s->back_obj = 0;
    }
    if (s->mem) hle_heap_free(s->mem);
    if (s->tex) gfx_texture_free(s->tex);
    if (s->blt_tex) gfx_texture_free(s->blt_tex);
    /* render targets are few and kept (the gfx layer does not recycle them) */
    s->live = 0;
    n_surf_freed++;
}

static uint8_t expand5(uint32_t v) { return (uint8_t)((v * 255 + 15) / 31); }
static uint8_t expand6(uint32_t v) { return (uint8_t)((v * 255 + 31) / 63); }

static uint32_t palette_rgba[256]; /* last palette set on any surface (8-bit paths are not expected) */

/* CPU copy -> RGBA8. The format is chosen once per row, not per pixel, and the 5- and 6-bit
 * channel expansions come from tables made with expand5/expand6: the bytes are the same, and
 * the pixel loops are simple enough to run fast (a match converts about 110 million pixels,
 * nearly all of them in the frames that load a scene). */
static void surf_to_rgba(const Surf *s, uint8_t *out)
{
    static uint8_t lut5[32], lut6[64];
    static int luts;
    if (!luts) {
        for (uint32_t i = 0; i < 32; i++) lut5[i] = expand5(i);
        for (uint32_t i = 0; i < 64; i++) lut6[i] = expand6(i);
        luts = 1;
    }
    const int w = s->w;
    for (int y = 0; y < s->h; y++) {
        const uint8_t *row = (const uint8_t *)G2H(s->mem + s->pitch * (uint32_t)y);
        uint8_t *o = out + (size_t)y * (size_t)w * 4;
        switch (s->pf) {
        case PF_XRGB8888:
        case PF_ARGB8888: { /* B,G,R,A -> R,G,B,A; X8R8G8B8 gets alpha 255 */
            const uint32_t a = s->pf == PF_XRGB8888 ? 0xFF000000u : 0;
            for (int x = 0; x < w; x++) {
                uint32_t v;
                memcpy(&v, row + 4 * x, 4);
                v = (v & 0xFF00FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16) | a;
                memcpy(o + 4 * x, &v, 4);
            }
            break;
        }
        case PF_ARGB4444:
            for (int x = 0; x < w; x++, o += 4) {
                uint32_t p = (uint32_t)(row[2 * x] | row[2 * x + 1] << 8);
                o[0] = (uint8_t)(((p >> 8) & 15) * 17); o[1] = (uint8_t)(((p >> 4) & 15) * 17);
                o[2] = (uint8_t)((p & 15) * 17); o[3] = (uint8_t)((p >> 12) * 17);
            }
            break;
        case PF_ARGB1555:
        case PF_XRGB1555: {
            const int keyed = s->pf == PF_ARGB1555;
            for (int x = 0; x < w; x++, o += 4) {
                uint32_t p = (uint32_t)(row[2 * x] | row[2 * x + 1] << 8);
                o[0] = lut5[(p >> 10) & 31]; o[1] = lut5[(p >> 5) & 31]; o[2] = lut5[p & 31];
                o[3] = keyed ? ((p & 0x8000) ? 255 : 0) : 255;
            }
            break;
        }
        case PF_RGB565:
            for (int x = 0; x < w; x++, o += 4) {
                uint32_t p = (uint32_t)(row[2 * x] | row[2 * x + 1] << 8);
                o[0] = lut5[(p >> 11) & 31]; o[1] = lut6[(p >> 5) & 63]; o[2] = lut5[p & 31]; o[3] = 255;
            }
            break;
        case PF_PAL8:
            for (int x = 0; x < w; x++) {
                uint32_t v = (palette_rgba[row[x]] & 0x00FFFFFFu) | 0xFF000000u;
                memcpy(o + 4 * x, &v, 4);
            }
            break;
        default:
            for (int x = 0; x < w; x++, o += 4) { o[0] = o[1] = o[2] = 0; o[3] = 255; }
            break;
        }
    }
}

/* RGBA8 -> CPU copy (render-target readback; only 32-bit targets are expected) */
static void surf_from_rgba(Surf *s, const uint8_t *in)
{
    for (int y = 0; y < s->h; y++) {
        uint8_t *row = (uint8_t *)G2H(s->mem + s->pitch * (uint32_t)y);
        const uint8_t *i = in + (size_t)y * (size_t)s->w * 4;
        for (int x = 0; x < s->w; x++, i += 4) {
            if (PF[s->pf].bpp == 32) {
                row[4 * x] = i[2]; row[4 * x + 1] = i[1]; row[4 * x + 2] = i[0]; row[4 * x + 3] = s->pf == PF_ARGB8888 ? i[3] : 0;
            } else if (s->pf == PF_RGB565) {
                uint32_t p = (uint32_t)(i[0] >> 3) << 11 | (uint32_t)(i[1] >> 2) << 5 | (uint32_t)(i[2] >> 3);
                row[2 * x] = (uint8_t)p; row[2 * x + 1] = (uint8_t)(p >> 8);
            } else {
                uint32_t p = (uint32_t)(i[0] >> 3) << 10 | (uint32_t)(i[1] >> 3) << 5 | (uint32_t)(i[2] >> 3) | 0x8000u;
                row[2 * x] = (uint8_t)p; row[2 * x + 1] = (uint8_t)(p >> 8);
            }
        }
    }
}

static uint8_t *scratch(size_t n)
{
    static uint8_t *buf;
    static size_t cap;
    if (n > cap) {
        free(buf);
        buf = malloc(n);
        cap = n;
    }
    return buf;
}

/* make the CPU copy current */
static void surf_sync_cpu(Surf *s)
{
    surf_alloc_mem(s);
    if (s->rt && s->gpu_dirty) {
        uint8_t *px = scratch((size_t)s->w * (size_t)s->h * 4);
        gfx_target_read(s->rt, px);
        surf_from_rgba(s, px);
        s->gpu_dirty = 0;
        s->ver++;
    }
}

/* make the GPU copy (texture or render target) current */
static void surf_sync_gpu(Surf *s)
{
    if (!s->cpu_dirty || !s->mem) return;
    uint8_t *px = scratch((size_t)s->w * (size_t)s->h * 4);
    surf_to_rgba(s, px);
    if (s->rt) {
        gfx_target_write(s->rt, px);
    } else {
        if (!s->tex) s->tex = gfx_texture_new();
        gfx_texture_upload(s->tex, s->w, s->h, px);
    }
    s->cpu_dirty = 0;
}

static void surf_make_target(Surf *s)
{
    if (s->rt) return;
    /* a 16-bit surface (the back buffer of a 16-bit display mode) renders at 16-bit precision */
    s->rt = gfx_target_new_fmt(s->w, s->h, s->pf == PF_RGB565 ? GFX_FMT_RGB565 : s->pf == PF_XRGB1555 ? GFX_FMT_RGB555 : GFX_FMT_RGBA8);
    if (s->mem) { s->cpu_dirty = 1; s->ver++; } /* carry over whatever the CPU copy holds */
    surf_sync_gpu(s);
}

static void put_surface_desc(uint32_t d, const Surf *s, uint32_t lp)
{
    uint32_t size = rd32(d) == 108 ? 108 : 124;
    guest_memset(d, 0, size);
    wr32(d, size);
    uint32_t flags = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000; /* CAPS HEIGHT WIDTH PITCH PIXELFORMAT */
    if (lp) flags |= 0x800;                          /* LPSURFACE */
    if (s->has_ck) flags |= 0x10000;                 /* CKSRCBLT */
    wr32(d + 4, flags);
    wr32(d + 8, (uint32_t)s->h);
    wr32(d + 12, (uint32_t)s->w);
    wr32(d + 16, s->pitch);
    wr32(d + 36, lp);
    wr32(d + 64, s->ck_lo);
    wr32(d + 68, s->ck_hi);
    put_ddpf(d + 72, s->pf);
    wr32(d + 104, s->caps);
    if (size == 124) wr32(d + 108, s->caps2);
}

/* ------------------------------------------------------------------ COM helpers */
#define QI_ADDREF_RELEASE(I, qi, rel) { "COM", I "::QueryInterface", 12, "xgx", qi }, \
    { "COM", I "::AddRef", 4, "", com_AddRef }, { "COM", I "::Release", 4, "", rel }
#define M(I, name, bytes) { "COM", I "::" name, bytes, "", NULL }
#define MI(I, name, bytes, fn) { "COM", I "::" name, bytes, "", fn }

static uint32_t ok0(HleCtx *c) { (void)c; return 0; }

static int iid_is(uint32_t riid, const char *text) { return guid_eq(riid, text); }
#define IID_IDirectDraw "{6c14db80-a733-11ce-a521-0020af0be560}"
#define IID_IDirectDraw2 "{b3a6f3e0-2b43-11cf-a2de-00aa00b93356}"
#define IID_IDirectDraw7 "{15e65ec0-3b9c-11d2-b92f-00609797ea5b}"
#define IID_IDirect3D7 "{f5049e77-4861-11d2-a407-00a0c90629a8}"
#define IID_IDirectDrawSurface "{6c14db81-a733-11ce-a521-0020af0be560}"
#define IID_IDirectDrawSurface3 "{da044e00-69b2-11d0-a1d5-00aa00b8dfbb}"
#define IID_IDirectDrawSurface4 "{0b2b8630-ad35-11d0-8ea6-00609797ea5b}"
#define IID_IDirectDrawSurface7 "{06675a80-3b9b-11d2-b92f-00609797ea5b}"
#define IID_IDirect3DTnLHalDevice "{f5049e78-4861-11d2-a407-00a0c90629a8}"
#define IID_IDirect3DHALDevice "{84e63de0-46aa-11cf-816f-0000c020156e}"
#define IID_IDirect3DRGBDevice "{a4665c60-2673-11cf-a31a-00aa00b93356}"

static uint32_t addref(uint32_t obj)
{
    wr32(obj + 4, rd32(obj + 4) + 1);
    return obj;
}

/* ------------------------------------------------------------------ classes (declared below) */
static ComClass cls_dd1, cls_dd2, cls_dd7, cls_d3d7, cls_dev7, cls_dds1, cls_dds3, cls_dds4, cls_dds7, cls_clipper, cls_palette;

static uint32_t surf_iface(int si, ComClass *cls)
{
    uint32_t o = com_new(cls, 4);
    wr32(com_extra(o), (uint32_t)si);
    surfs[si].ifaces++;
    return o;
}

static uint32_t dds_Release(HleCtx *c)
{
    uint32_t self = ARG(0);
    uint32_t n = rd32(self + 4);
    if (n) n--;
    wr32(self + 4, n);
    if (!n) {
        int si = surf_of(self);
        int f = si ? surfs[si].front : 0;
        if (f && surfs[f].live && surfs[f].back_obj == self) return 0; /* the chain's reference: freed with the front */
        com_free(self);
        if (si && --surfs[si].ifaces == 0) surf_free(si);
    }
    return n;
}

static uint32_t dds_QueryInterface(HleCtx *c)
{
    uint32_t self = ARG(0), riid = ARG(1), ppv = ARG(2);
    int si = surf_of(self);
    ComClass *t = NULL;
    if (iid_is(riid, IID_IDirectDrawSurface)) t = &cls_dds1;
    else if (iid_is(riid, IID_IDirectDrawSurface3)) t = &cls_dds3;
    else if (iid_is(riid, IID_IDirectDrawSurface4)) t = &cls_dds4;
    else if (iid_is(riid, IID_IDirectDrawSurface7)) t = &cls_dds7;
    if (!t) {
        char g[40];
        guid_str(riid, g);
        hle_log("  surface QueryInterface %s -> E_NOINTERFACE\n", g);
        if (ppv) wr32(ppv, 0);
        return E_NOINTERFACE;
    }
    if (com_class_of(self) == t) wr32(ppv, addref(self));
    else wr32(ppv, surf_iface(si, t));
    return 0;
}

/* ------------------------------------------------------------------ IDirectDrawSurface methods */
static uint32_t dds_Lock(HleCtx *c)
{
    Surf *s = &surfs[surf_of(ARG(0))];
    uint32_t rect = ARG(1), desc = ARG(2);
    surf_sync_cpu(s);
    uint32_t p = s->mem;
    if (rect) p += (uint32_t)rd32(rect + 4) * s->pitch + rd32(rect) * (uint32_t)(PF[s->pf].bpp / 8);
    put_surface_desc(desc, s, p);
    s->locks++;
    n_locks++;
    return DD_OK;
}

static uint32_t dds_Unlock(HleCtx *c)
{
    Surf *s = &surfs[surf_of(ARG(0))];
    if (!s->locks) return DDERR_NOTLOCKED;
    s->locks--;
    s->cpu_dirty = 1; /* conservatively: DDLOCK_READONLY is not tracked per lock */
    s->ver++;
    return DD_OK;
}

static uint32_t dds_GetSurfaceDesc(HleCtx *c)
{
    put_surface_desc(ARG(1), &surfs[surf_of(ARG(0))], 0);
    return DD_OK;
}

static uint32_t dds_GetPixelFormat(HleCtx *c)
{
    put_ddpf(ARG(1), surfs[surf_of(ARG(0))].pf);
    return DD_OK;
}

static uint32_t dds_GetCaps(HleCtx *c)
{
    Surf *s = &surfs[surf_of(ARG(0))];
    wr32(ARG(1), s->caps);
    if (com_class_of(ARG(0)) == &cls_dds7 || com_class_of(ARG(0)) == &cls_dds4) {
        wr32(ARG(1) + 4, s->caps2);
        wr32(ARG(1) + 8, 0);
        wr32(ARG(1) + 12, 0);
    }
    return DD_OK;
}

static uint32_t dds_SetColorKey(HleCtx *c)
{
    Surf *s = &surfs[surf_of(ARG(0))];
    uint32_t flags = ARG(1), ck = ARG(2);
    if (flags & 0x8) { /* DDCKEY_SRCBLT */
        s->has_ck = ck != 0;
        s->ck_lo = ck ? rd32(ck) : 0;
        s->ck_hi = ck ? rd32(ck + 4) : 0;
    }
    hle_log("  SetColorKey flags %x key %08x-%08x\n", flags, s->ck_lo, s->ck_hi);
    return DD_OK;
}

static uint32_t dds_GetColorKey(HleCtx *c)
{
    Surf *s = &surfs[surf_of(ARG(0))];
    if (!s->has_ck) return DDERR_NOCOLORKEY;
    wr32(ARG(2), s->ck_lo);
    wr32(ARG(2) + 4, s->ck_hi);
    return DD_OK;
}

static uint32_t dds_SetClipper(HleCtx *c)
{
    surfs[surf_of(ARG(0))].clipper = ARG(1);
    if (ARG(1)) addref(ARG(1));
    return DD_OK;
}

static uint32_t dds_SetPalette(HleCtx *c)
{
    surfs[surf_of(ARG(0))].palette = ARG(1);
    hle_log("  SetPalette %08x\n", ARG(1));
    return DD_OK;
}

static uint32_t dds_GetAttachedSurface(HleCtx *c)
{
    Surf *s = &surfs[surf_of(ARG(0))];
    uint32_t want = ARG(1) ? rd32(ARG(1)) : 0;
    if (s->back && surfs[s->back].live && (surfs[s->back].caps & want) == want) {
        wr32(ARG(2), addref(s->back_obj));
        hle_log("  GetAttachedSurface caps %08x: back buffer #%d -> %08x\n", want, s->back, s->back_obj);
        return DD_OK;
    }
    hle_log("  GetAttachedSurface caps %08x: none attached\n", want);
    if (ARG(2)) wr32(ARG(2), 0);
    return DDERR_NOTFOUND;
}

static uint32_t present_surface(int si);

static uint32_t pf_unpack(int pf, uint32_t p) /* raw -> ARGB8888 (fill colours) */
{
    switch (pf) {
    case PF_RGB565: return 0xFF000000u | (uint32_t)expand5((p >> 11) & 31) << 16 | (uint32_t)expand6((p >> 5) & 63) << 8 | expand5(p & 31);
    case PF_ARGB1555:
    case PF_XRGB1555: return 0xFF000000u | (uint32_t)expand5((p >> 10) & 31) << 16 | (uint32_t)expand5((p >> 5) & 31) << 8 | expand5(p & 31);
    case PF_ARGB4444: return ((p >> 12) & 15) * 0x11000000u | ((p >> 8) & 15) * 0x110000u | ((p >> 4) & 15) * 0x1100u | (p & 15) * 0x11u;
    default: return p;
    }
}

static void cpu_fill(Surf *s, int x0, int y0, int x1, int y1, uint32_t raw)
{
    int bpp = PF[s->pf].bpp / 8;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            uint32_t a = s->mem + (uint32_t)y * s->pitch + (uint32_t)(x * bpp);
            if (bpp == 4) wr32(a, raw);
            else if (bpp == 2) wr16(a, raw);
            else wr8(a, raw);
        }
}

static void read_rect(uint32_t r, Surf *s, int *x0, int *y0, int *x1, int *y1)
{
    if (r) { *x0 = (int)rd32(r); *y0 = (int)rd32(r + 4); *x1 = (int)rd32(r + 8); *y1 = (int)rd32(r + 12); }
    else { *x0 = 0; *y0 = 0; *x1 = s->w; *y1 = s->h; }
    if (*x0 < 0) *x0 = 0;
    if (*y0 < 0) *y0 = 0;
    if (*x1 > s->w) *x1 = s->w;
    if (*y1 > s->h) *y1 = s->h;
}

/* A same-size copy from an X8R8G8B8 surface held on the CPU into an X8R8G8B8 render target, done
 * on the GPU. Story Mode copies its text layer onto the back buffer this way every frame; the
 * CPU path below would read the whole target back (which waits for the GPU), copy it, convert
 * it and upload it again: 85% of an unpaced Story run's main-thread time in the browser. The
 * source goes up as a texture whose alpha marks the pixels the colour key skips, tested on the
 * raw values exactly as the CPU loop tests them, and is made again only when the surface's
 * content (ver) or its key changes. Stretched copies, other formats, 16-bit targets and render
 * targets as sources stay on the CPU path. MBR_BLT_CPU=1 sends every copy there. */
static unsigned long n_gpu_blts;

static int blt_on_gpu(int si, int di, uint32_t srect, uint32_t drect, uint32_t flags)
{
    static int cpu_only = -1;
    if (cpu_only < 0) {
        const char *v = getenv("MBR_BLT_CPU");
        cpu_only = v && *v == '1';
    }
    Surf *s = &surfs[si], *d = &surfs[di];
    if (cpu_only || si == di || !d->rt || s->rt || s->pf != PF_XRGB8888 || d->pf != PF_XRGB8888) return 0;
    int x0, y0, x1, y1, sx0, sy0, sx1, sy1;
    read_rect(drect, d, &x0, &y0, &x1, &y1);
    read_rect(srect, s, &sx0, &sy0, &sx1, &sy1);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || sx1 - sx0 != w || sy1 - sy0 != h) return 0;
    int key = (flags & 0x8000) && s->has_ck; /* DDBLT_KEYSRC */
    surf_alloc_mem(s);
    if (!s->blt_tex || s->blt_ver != s->ver || s->blt_keyed != key || (key && (s->blt_lo != s->ck_lo || s->blt_hi != s->ck_hi))) {
        uint8_t *px = scratch((size_t)s->w * (size_t)s->h * 4);
        for (int y = 0; y < s->h; y++) {
            const uint8_t *row = (const uint8_t *)G2H(s->mem + s->pitch * (uint32_t)y);
            uint8_t *o = px + (size_t)y * (size_t)s->w * 4;
            for (int x = 0; x < s->w; x++) {
                uint32_t v;
                memcpy(&v, row + 4 * x, 4);
                uint32_t a = key && v >= s->ck_lo && v <= s->ck_hi ? 0 : 0xFF000000u;
                uint32_t rgba = (v & 0x0000FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16) | a;
                memcpy(o + 4 * x, &rgba, 4);
            }
        }
        if (!s->blt_tex) s->blt_tex = gfx_texture_new();
        gfx_texture_upload(s->blt_tex, s->w, s->h, px);
        s->blt_ver = s->ver;
        s->blt_keyed = key;
        s->blt_lo = s->ck_lo;
        s->blt_hi = s->ck_hi;
    }
    if (d->cpu_dirty) surf_sync_gpu(d);
    gfx_target_blit_keyed(d->rt, s->blt_tex, sx0, sy0, x0, y0, w, h);
    d->gpu_dirty = 1;
    n_gpu_blts++;
    return 1;
}

static uint32_t dds_Blt(HleCtx *c)
{
    int di = surf_of(ARG(0)), si = surf_of(ARG(2));
    Surf *d = &surfs[di];
    uint32_t drect = ARG(1), srect = ARG(3), flags = ARG(4), fx = ARG(5);
    int x0, y0, x1, y1;
    read_rect(drect, d, &x0, &y0, &x1, &y1);
    if (flags & 0x400) { /* DDBLT_COLORFILL */
        uint32_t raw = fx ? rd32(fx + 0x50) : 0;
        if (d->primary) return DD_OK; /* the window is redrawn by the next present */
        if (d->rt) {
            if (d->cpu_dirty) surf_sync_gpu(d);
            gfx_target_clear(d->rt, x0, y0, x1, y1, pf_unpack(d->pf, raw));
            d->gpu_dirty = 1;
        } else {
            surf_alloc_mem(d);
            cpu_fill(d, x0, y0, x1, y1, raw);
            d->cpu_dirty = 1;
            d->ver++;
        }
        return DD_OK;
    }
    if (!si) {
        char why[100];
        snprintf(why, sizeof why, "IDirectDrawSurface::Blt flags %08x without a source is not implemented", flags);
        hle_stop(why);
    }
    if (d->primary) return present_surface(si);
    if (blt_on_gpu(si, di, srect, drect, flags)) return DD_OK;
    /* surface-to-surface copy on the CPU: nearest-neighbour stretch, same format, optional source key */
    Surf *s = &surfs[si];
    surf_sync_cpu(s);
    surf_sync_cpu(d);
    int sx0, sy0, sx1, sy1;
    read_rect(srect, s, &sx0, &sy0, &sx1, &sy1);
    if (s->pf != d->pf) {
        char why[120];
        snprintf(why, sizeof why, "IDirectDrawSurface::Blt between formats %s -> %s is not implemented", PF[s->pf].name, PF[d->pf].name);
        hle_stop(why);
    }
    int bpp = PF[s->pf].bpp / 8, key = (flags & 0x8000) && s->has_ck; /* DDBLT_KEYSRC */
    int dw = x1 - x0, dh = y1 - y0, sw = sx1 - sx0, sh = sy1 - sy0;
    for (int y = 0; y < dh && sh > 0; y++)
        for (int x = 0; x < dw && sw > 0; x++) {
            uint32_t sa = s->mem + (uint32_t)(sy0 + y * sh / dh) * s->pitch + (uint32_t)((sx0 + x * sw / dw) * bpp);
            uint32_t da = d->mem + (uint32_t)(y0 + y) * d->pitch + (uint32_t)((x0 + x) * bpp);
            uint32_t v = bpp == 4 ? rd32(sa) : bpp == 2 ? rd16(sa) : rd8(sa);
            if (key && v >= s->ck_lo && v <= s->ck_hi) continue;
            if (bpp == 4) wr32(da, v); else if (bpp == 2) wr16(da, v); else wr8(da, v);
        }
    d->cpu_dirty = 1;
    d->ver++;
    return DD_OK;
}

/* Flip exchanges the front and back buffers' memory, as DirectDraw does: the back buffer
 * interface then holds the previous front image. The game only flips in its own limiter
 * (FUN_0040f8a0, mode 0xff in full-screen mode), which the HLE replaces, so this is not
 * reached in practice; the override presents the back buffer instead (hle_frame.c). */
static uint32_t dds_Flip(HleCtx *c)
{
    int fi = surf_of(ARG(0));
    Surf *f = &surfs[fi];
    if (!f->back || !surfs[f->back].live) return DDERR_NOTFLIPPABLE;
    Surf *b = &surfs[f->back];
    Surf t = *f;
    f->mem = b->mem; f->rt = b->rt; f->tex = b->tex; f->cpu_dirty = b->cpu_dirty; f->gpu_dirty = b->gpu_dirty;
    b->mem = t.mem; b->rt = t.rt; b->tex = t.tex; b->cpu_dirty = t.cpu_dirty; b->gpu_dirty = t.gpu_dirty;
    f->ver++; /* the memory changed hands: neither keyed copy source still matches */
    b->ver++;
    return present_surface(fi);
}

static uint32_t hdc_next = 0x0001FD00u;
static uint32_t dds_GetDC(HleCtx *c)
{
    (void)c;
    (void)hdc_next;
    hle_stop("IDirectDrawSurface::GetDC is not implemented (GDI drawing on surfaces)");
}

static uint32_t dds_ReleaseDC(HleCtx *c) { (void)c; return DD_OK; }
static uint32_t dds_IsLost(HleCtx *c) { (void)c; return DD_OK; }
static uint32_t dds_Restore(HleCtx *c) { (void)c; return DD_OK; }
static uint32_t dds_PageLock(HleCtx *c) { (void)c; return DD_OK; }
static uint32_t dds_SetPriority(HleCtx *c) { (void)c; return DD_OK; }

static uint32_t dds_GetDDInterface(HleCtx *c);

#define DDS_COMMON(I) \
    QI_ADDREF_RELEASE(I, dds_QueryInterface, dds_Release), M(I, "AddAttachedSurface", 8), \
    M(I, "AddOverlayDirtyRect", 8), MI(I, "Blt", 24, dds_Blt), M(I, "BltBatch", 16), M(I, "BltFast", 24), \
    M(I, "DeleteAttachedSurface", 12), M(I, "EnumAttachedSurfaces", 12), M(I, "EnumOverlayZOrders", 16), \
    MI(I, "Flip", 12, dds_Flip), MI(I, "GetAttachedSurface", 12, dds_GetAttachedSurface), M(I, "GetBltStatus", 8), \
    MI(I, "GetCaps", 8, dds_GetCaps), M(I, "GetClipper", 8), MI(I, "GetColorKey", 12, dds_GetColorKey), \
    MI(I, "GetDC", 8, dds_GetDC), M(I, "GetFlipStatus", 8), M(I, "GetOverlayPosition", 12), M(I, "GetPalette", 8), \
    MI(I, "GetPixelFormat", 8, dds_GetPixelFormat), MI(I, "GetSurfaceDesc", 8, dds_GetSurfaceDesc), \
    M(I, "Initialize", 12), MI(I, "IsLost", 4, dds_IsLost), MI(I, "Lock", 20, dds_Lock), \
    MI(I, "ReleaseDC", 8, dds_ReleaseDC), MI(I, "Restore", 4, dds_Restore), MI(I, "SetClipper", 8, dds_SetClipper), \
    MI(I, "SetColorKey", 12, dds_SetColorKey), M(I, "SetOverlayPosition", 12), MI(I, "SetPalette", 8, dds_SetPalette), \
    MI(I, "Unlock", 8, dds_Unlock), M(I, "UpdateOverlay", 24), M(I, "UpdateOverlayDisplay", 8), \
    M(I, "UpdateOverlayZOrder", 12)
#define DDS3_EXTRA(I) MI(I, "GetDDInterface", 8, dds_GetDDInterface), MI(I, "PageLock", 8, dds_PageLock), \
    MI(I, "PageUnlock", 8, dds_PageLock), M(I, "SetSurfaceDesc", 12)
#define DDS4_EXTRA(I) M(I, "SetPrivateData", 20), M(I, "GetPrivateData", 16), M(I, "FreePrivateData", 8), \
    M(I, "GetUniquenessValue", 8), M(I, "ChangeUniquenessValue", 4)

static const HleDef dds1_methods[] = { DDS_COMMON("IDirectDrawSurface") };
static const HleDef dds3_methods[] = { DDS_COMMON("IDirectDrawSurface3"), DDS3_EXTRA("IDirectDrawSurface3") };
static const HleDef dds4_methods[] = { DDS_COMMON("IDirectDrawSurface4"), DDS3_EXTRA("IDirectDrawSurface4"),
                                       DDS4_EXTRA("IDirectDrawSurface4") };
static const HleDef dds7_methods[] = { DDS_COMMON("IDirectDrawSurface7"), DDS3_EXTRA("IDirectDrawSurface7"),
                                       DDS4_EXTRA("IDirectDrawSurface7"),
                                       MI("IDirectDrawSurface7", "SetPriority", 8, dds_SetPriority),
                                       M("IDirectDrawSurface7", "GetPriority", 8), M("IDirectDrawSurface7", "SetLOD", 8),
                                       M("IDirectDrawSurface7", "GetLOD", 8) };
#define NM(a) (int)(sizeof a / sizeof a[0])
static ComClass cls_dds1 = { "IDirectDrawSurface", dds1_methods, NM(dds1_methods), NULL, 0 };
static ComClass cls_dds3 = { "IDirectDrawSurface3", dds3_methods, NM(dds3_methods), NULL, 0 };
static ComClass cls_dds4 = { "IDirectDrawSurface4", dds4_methods, NM(dds4_methods), NULL, 0 };
static ComClass cls_dds7 = { "IDirectDrawSurface7", dds7_methods, NM(dds7_methods), NULL, 0 };

/* ------------------------------------------------------------------ clipper, palette */
static uint32_t clip_SetHWnd(HleCtx *c) { wr32(com_extra(ARG(0)), ARG(2)); return DD_OK; }
static uint32_t clip_GetHWnd(HleCtx *c) { wr32(ARG(1), rd32(com_extra(ARG(0)))); return DD_OK; }
static const HleDef clipper_methods[] = {
    QI_ADDREF_RELEASE("IDirectDrawClipper", com_QueryInterface, com_Release), M("IDirectDrawClipper", "GetClipList", 16),
    MI("IDirectDrawClipper", "GetHWnd", 8, clip_GetHWnd), M("IDirectDrawClipper", "Initialize", 12),
    M("IDirectDrawClipper", "IsClipListChanged", 8), M("IDirectDrawClipper", "SetClipList", 12),
    MI("IDirectDrawClipper", "SetHWnd", 12, clip_SetHWnd),
};
static ComClass cls_clipper = { "IDirectDrawClipper", clipper_methods, NM(clipper_methods), NULL, 0 };

static void pal_set(uint32_t obj, uint32_t start, uint32_t n, uint32_t entries)
{
    uint32_t base = com_extra(obj);
    for (uint32_t i = 0; i < n && start + i < 256; i++) wr32(base + 4 * (start + i), rd32(entries + 4 * i));
    for (int i = 0; i < 256; i++) palette_rgba[i] = rd32(base + 4u * (uint32_t)i);
}
static uint32_t pal_SetEntries(HleCtx *c) { pal_set(ARG(0), ARG(2), ARG(3), ARG(4)); return DD_OK; }
static uint32_t pal_GetEntries(HleCtx *c)
{
    for (uint32_t i = 0; i < ARG(3) && ARG(2) + i < 256; i++) wr32(ARG(4) + 4 * i, rd32(com_extra(ARG(0)) + 4 * (ARG(2) + i)));
    return DD_OK;
}
static const HleDef palette_methods[] = {
    QI_ADDREF_RELEASE("IDirectDrawPalette", com_QueryInterface, com_Release), M("IDirectDrawPalette", "GetCaps", 8),
    MI("IDirectDrawPalette", "GetEntries", 20, pal_GetEntries), M("IDirectDrawPalette", "Initialize", 16),
    MI("IDirectDrawPalette", "SetEntries", 20, pal_SetEntries),
};
static ComClass cls_palette = { "IDirectDrawPalette", palette_methods, NM(palette_methods), NULL, 0 };

/* ------------------------------------------------------------------ IDirectDraw7 */
static uint32_t the_dd7;

static uint32_t dd_CreateSurface(HleCtx *c)
{
    uint32_t desc = ARG(1), out = ARG(2);
    uint32_t dflags = rd32(desc + 4), caps = rd32(desc + 104);
    uint32_t caps2 = rd32(desc) >= 124 ? rd32(desc + 108) : 0;
    int si = surf_new();
    Surf *s = &surfs[si];
    s->caps = caps;
    s->caps2 = caps2;
    if (caps & 0x200) { /* DDSCAPS_PRIMARYSURFACE */
        s->primary = 1;
        s->disp_fmt = 1;
        s->w = disp.w;
        s->h = disp.h;
        s->pf = disp.pf;
        s->caps |= 0x4000 | 0x8000 | 0x10000000; /* VIDEOMEMORY VISIBLE LOCALVIDMEM, as Wine reported */
    } else {
        if (!(dflags & 0x2) || !(dflags & 0x4)) {
            hle_log("  CreateSurface without width/height (flags %08x)\n", dflags);
            s->live = 0;
            return DDERR_INVALIDPARAMS;
        }
        s->w = (int)rd32(desc + 12);
        s->h = (int)rd32(desc + 8);
        s->pf = (dflags & 0x1000) ? pf_from_ddpf(desc + 72) : disp.pf;
        s->disp_fmt = !(dflags & 0x1000);
        if (s->pf == PF_UNKNOWN) {
            char g[8] = { 0 };
            memcpy(g, G2H(desc + 72 + 8), 4);
            char why[120];
            snprintf(why, sizeof why, "CreateSurface: unsupported pixel format (flags %08x fourcc '%s' bits %u)",
                     rd32(desc + 76), g, rd32(desc + 84));
            hle_stop(why);
        }
        if (!(caps & (0x1000 | 0x800))) s->caps |= 0x4000 | 0x10000000; /* VIDEOMEMORY LOCALVIDMEM unless texture/SYSTEMMEMORY */
    }
    int nback = 0;
    if (caps & 0x18) { /* DDSCAPS_COMPLEX | DDSCAPS_FLIP */
        /* The full-screen path (0x40e9f0 with flags 2) asks for a primary flip chain with one
         * back buffer: DDSD_BACKBUFFERCOUNT, caps PRIMARYSURFACE|FLIP|COMPLEX|3DDEVICE. No other
         * complex surface (mipmaps, cube maps, longer chains) is created by the game. */
        nback = (dflags & 0x20) ? (int)rd32(desc + 20) : 0;
        if (!s->primary || (caps & 0x18) != 0x18 || nback != 1) {
            char why[120];
            snprintf(why, sizeof why, "CreateSurface: complex surface (caps %08x, %d back buffers) is not implemented", caps, nback);
            hle_stop(why);
        }
        if (!disp.exclusive) {
            s->live = 0;
            hle_log("  CreateSurface: a flipping primary needs exclusive mode\n");
            return DDERR_NOEXCLUSIVEMODE;
        }
        s->caps |= 0x20; /* FRONTBUFFER */
    }
    s->pitch = ((uint32_t)s->w * (uint32_t)PF[s->pf].bpp / 8 + 3u) & ~3u;
    if (!s->primary) surf_alloc_mem(s);
    n_surf_created++;
    ComClass *cls = com_class_of(ARG(0)) == &cls_dd7 ? &cls_dds7 : &cls_dds1;
    uint32_t obj = surf_iface(si, cls);
    wr32(out, obj);
    hle_log("  surface #%d %dx%d %s caps %08x/%08x -> %08x\n", si, s->w, s->h, PF[s->pf].name, s->caps, s->caps2, obj);
    if (nback) {
        int bi = surf_new();
        Surf *b = &surfs[bi];
        s = &surfs[si];
        b->w = s->w;
        b->h = s->h;
        b->pf = s->pf;
        b->pitch = s->pitch;
        /* what DirectDraw gives the back buffer of a flipping primary: the chain's caps without
         * PRIMARYSURFACE/FRONTBUFFER/VISIBLE, plus BACKBUFFER, in local video memory */
        b->caps = (s->caps & ~(0x200u | 0x20u | 0x8000u)) | 0x4u | 0x4000u | 0x10000000u;
        b->caps2 = s->caps2;
        b->front = si;
        b->disp_fmt = 1;
        surf_alloc_mem(b);
        n_surf_created++;
        s->back = bi;
        s->back_obj = surf_iface(bi, cls);
        hle_log("  surface #%d %dx%d %s caps %08x/%08x -> %08x (back buffer of #%d)\n", bi, b->w, b->h, PF[b->pf].name,
                b->caps, b->caps2, s->back_obj, si);
    }
    return DD_OK;
}

static void fill_mode(uint32_t d, int w, int h, int bpp)
{
    guest_memset(d, 0, 124);
    wr32(d, 124);
    wr32(d + 4, 0x2 | 0x4 | 0x8 | 0x1000 | 0x40000); /* HEIGHT WIDTH PITCH PIXELFORMAT REFRESHRATE */
    wr32(d + 8, (uint32_t)h);
    wr32(d + 12, (uint32_t)w);
    wr32(d + 16, (uint32_t)(w * bpp / 8));
    wr32(d + 24, 0); /* refresh rate (Wine enumerated "@0") */
    put_ddpf(d + 72, bpp == 32 ? PF_XRGB8888 : bpp == 16 ? PF_RGB565 : PF_PAL8);
}

static uint32_t dd_EnumDisplayModes(HleCtx *c)
{
    uint32_t ctx = ARG(3), cb = ARG(4);
    /* the modes Wine enumerated on the reference machine, in its order */
    static const int modes[][2] = { { 960, 600 }, { 1024, 640 }, { 1024, 666 }, { 1280, 800 }, { 1280, 832 },
                                    { 1470, 918 }, { 1470, 956 }, { 1710, 1068 }, { 1710, 1112 }, { 1920, 1200 },
                                    { 2048, 1280 }, { 2048, 1332 }, { 2560, 1600 }, { 2560, 1664 } };
    static const int depths[3] = { 32, 16, 8 };
    uint32_t mark = guest_stack_mark();
    uint32_t d = guest_stack_push_bytes(NULL, 124);
    int n = 0;
    for (int b = 0; b < 3; b++)
        for (size_t m = 0; m < sizeof modes / sizeof modes[0]; m++) {
            fill_mode(d, modes[m][0], modes[m][1], depths[b]);
            uint32_t args[2] = { d, ctx };
            n++;
            if (guest_call(cb, 2, args) == 0) { b = 3; break; }
        }
    guest_stack_release(mark);
    hle_log("  EnumDisplayModes: %d modes offered\n", n);
    return DD_OK;
}

static uint32_t dd_GetDisplayMode(HleCtx *c)
{
    fill_mode(ARG(1), disp.w, disp.h, PF[disp.pf].bpp);
    if (disp.pf != PF_RGB565 && PF[disp.pf].bpp == 16) put_ddpf(ARG(1) + 72, disp.pf);
    return DD_OK;
}

/* Exclusive full-screen mode (plan §2.1-§2.2; PROGRESS-fullscreen.md). The game asks for
 * DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN (0x11) when its launcher setting is "full screen"
 * (app.cfg +0), then SetDisplayMode(640, 480, 16 or 32). Taking or leaving exclusive mode only
 * changes what the guest sees; the host is told (host_display.c) and may go fullscreen. */
static uint32_t dd_SetCooperativeLevel(HleCtx *c)
{
    uint32_t f = ARG(2);
    hle_log("  SetCooperativeLevel hwnd %08x flags %08x%s\n", ARG(1), f,
            (f & 0x8) ? " (DDSCL_NORMAL)" : (f & 0x11) == 0x11 ? " (DDSCL_EXCLUSIVE|DDSCL_FULLSCREEN)" : "");
    if ((f & 0x11) == 0x11) {
        if (f & 0x8) return DDERR_INVALIDPARAMS;
        disp.exclusive = 1;
        disp.owner = ARG(0);
        disp_notify();
        return DD_OK;
    }
    if (f & 0x11) return DDERR_INVALIDPARAMS; /* EXCLUSIVE and FULLSCREEN go together */
    if ((f & 0x8) && disp.exclusive && disp.owner == ARG(0)) {
        disp.exclusive = 0;
        disp.owner = 0;
        disp_restore();
        disp_notify();
    }
    return DD_OK;
}

/* 8-bit modes are accepted (Windows has them); the game reaches one only through a hand-edited
 * app.cfg, and then finds no 3D device that renders to 8 bits (PROGRESS-fullscreen.md). */
static uint32_t dd_SetDisplayMode(HleCtx *c)
{
    uint32_t w = ARG(1), h = ARG(2), bpp = ARG(3);
    if (!disp.exclusive) {
        hle_log("  SetDisplayMode %ux%ux%u without exclusive mode\n", w, h, bpp);
        return DDERR_NOEXCLUSIVEMODE;
    }
    if (w < 320 || h < 200 || w > 2560 || h > 1600 || (bpp != 8 && bpp != 16 && bpp != 32)) {
        hle_log("  SetDisplayMode %ux%ux%u: no such mode\n", w, h, bpp);
        return DDERR_INVALIDMODE;
    }
    disp.w = (int)w;
    disp.h = (int)h;
    disp.pf = bpp == 32 ? PF_XRGB8888 : bpp == 16 ? disp16_pf() : PF_PAL8;
    hle_log("  display mode %ux%u %s\n", w, h, PF[disp.pf].name);
    disp_notify();
    return DD_OK;
}

static uint32_t dd_RestoreDisplayMode(HleCtx *c)
{
    (void)c;
    disp_restore();
    disp_notify();
    return DD_OK;
}

static uint32_t dd_GetAvailableVidMem(HleCtx *c)
{
    /* what Wine reported on the reference machine (Debug.txt: 4090.64 MB, free 4073.38 MB) */
    if (ARG(2)) wr32(ARG(2), 0xFFAA39DFu);
    if (ARG(3)) wr32(ARG(3), 0xFE96277Fu);
    return DD_OK;
}

static uint32_t dd_GetDeviceIdentifier(HleCtx *c)
{
    uint32_t p = ARG(1);
    guest_memset(p, 0, 1068);
    gput_str(p, "nvd3dum.dll", 512);                  /* as the reference's Debug.txt */
    gput_str(p + 512, "NVIDIA GeForce 8800 GTX", 512);
    wr32(p + 1024, (13u << 16) | 4052u);              /* driver version 9.16.13.4052 */
    wr32(p + 1028, (9u << 16) | 16u);
    wr32(p + 1032, 0x10DE);
    wr32(p + 1036, 0x0193);
    return DD_OK;
}

static uint32_t dd_CreateClipper(HleCtx *c)
{
    wr32(ARG(2), com_new(&cls_clipper, 4));
    return DD_OK;
}

static uint32_t dd_CreatePalette(HleCtx *c)
{
    uint32_t o = com_new(&cls_palette, 1024);
    if (ARG(2)) pal_set(o, 0, 256, ARG(2));
    wr32(ARG(3), o);
    hle_log("  CreatePalette flags %08x -> %08x\n", ARG(1), o);
    return DD_OK;
}

static uint32_t dd_QueryInterface(HleCtx *c)
{
    uint32_t self = ARG(0), riid = ARG(1), ppv = ARG(2);
    if (iid_is(riid, IID_IDirect3D7) && com_class_of(self) == &cls_dd7) {
        wr32(ppv, com_new(&cls_d3d7, 0));
        return DD_OK;
    }
    if (iid_is(riid, IID_IDirectDraw7) && com_class_of(self) == &cls_dd7) { wr32(ppv, addref(self)); return DD_OK; }
    if (iid_is(riid, IID_IDirectDraw)) { wr32(ppv, com_class_of(self) == &cls_dd1 ? addref(self) : com_new(&cls_dd1, 0)); return DD_OK; }
    if (iid_is(riid, IID_IDirectDraw2)) { wr32(ppv, com_class_of(self) == &cls_dd2 ? addref(self) : com_new(&cls_dd2, 0)); return DD_OK; }
    char g[40];
    guid_str(riid, g);
    hle_log("  DirectDraw QueryInterface %s -> E_NOINTERFACE\n", g);
    if (ppv) wr32(ppv, 0);
    return E_NOINTERFACE;
}

/* every flag waits for the next blank (the game passes DDWAITVB_BLOCKBEGIN): thr_wait_vblank */
static uint32_t dd_WaitForVerticalBlank(HleCtx *c) { (void)c; thr_wait_vblank(); return DD_OK; }
static uint32_t dd_Release(HleCtx *c)
{
    uint32_t n = com_Release(c);
    if (!n && ARG(0) == the_dd7) the_dd7 = 0;
    if (!n && disp.exclusive && disp.owner == ARG(0)) { /* releasing the object ends exclusive mode */
        disp.exclusive = 0;
        disp.owner = 0;
        disp_restore();
        disp_notify();
    }
    return n;
}

#define IDD_COMMON(I) \
    QI_ADDREF_RELEASE(I, dd_QueryInterface, dd_Release), M(I, "Compact", 4), MI(I, "CreateClipper", 16, dd_CreateClipper), \
    MI(I, "CreatePalette", 20, dd_CreatePalette), MI(I, "CreateSurface", 16, dd_CreateSurface), \
    M(I, "DuplicateSurface", 12), MI(I, "EnumDisplayModes", 20, dd_EnumDisplayModes), M(I, "EnumSurfaces", 20), \
    M(I, "FlipToGDISurface", 4), M(I, "GetCaps", 12), MI(I, "GetDisplayMode", 8, dd_GetDisplayMode), \
    M(I, "GetFourCCCodes", 12), M(I, "GetGDISurface", 8), M(I, "GetMonitorFrequency", 8), M(I, "GetScanLine", 8), \
    M(I, "GetVerticalBlankStatus", 8), M(I, "Initialize", 8), MI(I, "RestoreDisplayMode", 4, dd_RestoreDisplayMode), \
    MI(I, "SetCooperativeLevel", 12, dd_SetCooperativeLevel)

static const HleDef dd1_methods[] = { IDD_COMMON("IDirectDraw"), MI("IDirectDraw", "SetDisplayMode", 16, dd_SetDisplayMode),
                                      MI("IDirectDraw", "WaitForVerticalBlank", 12, dd_WaitForVerticalBlank) };
static const HleDef dd2_methods[] = { IDD_COMMON("IDirectDraw2"), MI("IDirectDraw2", "SetDisplayMode", 24, dd_SetDisplayMode),
                                      MI("IDirectDraw2", "WaitForVerticalBlank", 12, dd_WaitForVerticalBlank),
                                      MI("IDirectDraw2", "GetAvailableVidMem", 16, dd_GetAvailableVidMem) };
#define DD7 "IDirectDraw7"
static const HleDef dd7_methods[] = {
    IDD_COMMON(DD7), MI(DD7, "SetDisplayMode", 24, dd_SetDisplayMode),
    MI(DD7, "WaitForVerticalBlank", 12, dd_WaitForVerticalBlank), MI(DD7, "GetAvailableVidMem", 16, dd_GetAvailableVidMem),
    M(DD7, "GetSurfaceFromDC", 12), MI(DD7, "RestoreAllSurfaces", 4, ok0), MI(DD7, "TestCooperativeLevel", 4, ok0),
    MI(DD7, "GetDeviceIdentifier", 12, dd_GetDeviceIdentifier), M(DD7, "StartModeTest", 16), M(DD7, "EvaluateMode", 12),
};
static ComClass cls_dd1 = { "IDirectDraw", dd1_methods, NM(dd1_methods), NULL, 0 };
static ComClass cls_dd2 = { "IDirectDraw2", dd2_methods, NM(dd2_methods), NULL, 0 };
static ComClass cls_dd7 = { "IDirectDraw7", dd7_methods, NM(dd7_methods), NULL, 0 };

static uint32_t dds_GetDDInterface(HleCtx *c)
{
    wr32(ARG(1), the_dd7 ? addref(the_dd7) : 0);
    return the_dd7 ? DD_OK : DDERR_INVALIDPARAMS;
}

/* ------------------------------------------------------------------ IDirect3D7 */
static const struct { const char *desc, *name, *iid; uint32_t devcaps; } DEVICES[] = {
    /* Wine's d3d7 device list (names as the reference Debug.txt printed them) */
    { "WINE Direct3D7 Hardware Transform and Lighting acceleration using WineD3D", "Wine D3D7 T&L HAL", IID_IDirect3DTnLHalDevice, 0x000BBBF1u },
    { "WINE Direct3D7 Hardware acceleration using WineD3D", "Direct3D HAL", IID_IDirect3DHALDevice, 0x000ABBF1u },
    { "WINE Direct3D7 RGB Software Emulation using WineD3D", "Wine D3D7 RGB", IID_IDirect3DRGBDevice, 0x0002BBF1u },
};

static void put_guid(uint32_t p, const char *text)
{
    unsigned d1, d2, d3, b[8];
    sscanf(text, "{%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}", &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &b[6], &b[7]);
    wr32(p, d1);
    wr16(p + 4, d2);
    wr16(p + 6, d3);
    for (int i = 0; i < 8; i++) wr8(p + 8 + (uint32_t)i, b[i]);
}

static void put_primcaps(uint32_t p)
{
    wr32(p, 56);
    wr32(p + 4, 0x2 | 0x10 | 0x20 | 0x40);           /* MiscCaps: MASKZ CULLNONE CULLCW CULLCCW */
    wr32(p + 8, 0x1 | 0x10 | 0x20 | 0x80 | 0x100 | 0x2000 | 0x8000 | 0x10000 | 0x20000 | 0x100000 | 0x200000);
    wr32(p + 12, 0xFF);                              /* ZCmpCaps: all */
    wr32(p + 16, 0x1FFF);                            /* SrcBlendCaps: all 13 */
    wr32(p + 20, 0x1FFF);                            /* DestBlendCaps */
    wr32(p + 24, 0xFF);                              /* AlphaCmpCaps */
    wr32(p + 28, 0x8 | 0x200 | 0x4000 | 0x80000);    /* ShadeCaps: gouraud colour/specular/alpha, fog */
    wr32(p + 32, 0x1 | 0x4 | 0x8 | 0x80 | 0x400);    /* TextureCaps: PERSPECTIVE ALPHA TRANSPARENCY ALPHAPALETTE PROJECTED */
    wr32(p + 36, 0x0303033Fu);                       /* TextureFilterCaps */
    wr32(p + 40, 0xFF);                              /* TextureBlendCaps */
    wr32(p + 44, 0x1F);                              /* TextureAddressCaps */
    wr32(p + 48, 0);
    wr32(p + 52, 0);
}

static void put_devdesc7(uint32_t p, int dev)
{
    guest_memset(p, 0, 236);
    wr32(p, DEVICES[dev].devcaps);
    put_primcaps(p + 4);
    put_primcaps(p + 60);
    wr32(p + 116, 0x700);   /* render bit depths 16/24/32 */
    wr32(p + 120, 0x700);   /* Z bit depths */
    wr32(p + 124, 1);       /* min texture 1x1, max 16384x16384 (reference Debug.txt) */
    wr32(p + 128, 1);
    wr32(p + 132, 16384);
    wr32(p + 136, 16384);
    wr32(p + 140, 32768);
    wr32(p + 144, 32768);
    wr32(p + 148, 16);
    wrf32(p + 152, -32768.f);
    wrf32(p + 156, -32768.f);
    wrf32(p + 160, 32767.f);
    wrf32(p + 164, 32767.f);
    wrf32(p + 168, 0.f);
    wr32(p + 172, 0xFF);
    wr32(p + 176, 8);       /* FVFCaps: 8 texture coordinate sets */
    wr32(p + 180, 0x03FFFFFFu);
    wr16(p + 184, 8);       /* max texture blend stages (Debug.txt: 8) */
    wr16(p + 186, 8);
    wr32(p + 188, 8);
    wrf32(p + 192, 1e10f);
    put_guid(p + 196, DEVICES[dev].iid);
    wr16(p + 212, 6);
    wr16(p + 214, 4);
    wr32(p + 216, 0x3F);
}

static uint32_t d3d_EnumDevices(HleCtx *c)
{
    uint32_t cb = ARG(1), ctx = ARG(2);
    for (int i = 0; i < 3; i++) {
        uint32_t mark = guest_stack_mark();
        uint32_t desc = guest_stack_push_bytes(DEVICES[i].desc, (uint32_t)strlen(DEVICES[i].desc) + 1);
        uint32_t name = guest_stack_push_bytes(DEVICES[i].name, (uint32_t)strlen(DEVICES[i].name) + 1);
        uint32_t dd = guest_stack_push_bytes(NULL, 236);
        put_devdesc7(dd, i);
        uint32_t args[4] = { desc, name, dd, ctx };
        uint32_t r = guest_call(cb, 4, args);
        guest_stack_release(mark);
        if (!r) break;
    }
    return DD_OK;
}

static uint32_t d3d_EnumZBufferFormats(HleCtx *c)
{
    uint32_t cb = ARG(2), ctx = ARG(3);
    static const uint32_t z[3][4] = { { 0x400, 16, 0, 0xFFFF }, { 0x400, 32, 0, 0xFFFFFFFFu }, { 0x4400, 32, 8, 0x00FFFFFFu } };
    for (int i = 0; i < 3; i++) {
        uint32_t mark = guest_stack_mark();
        uint32_t p = guest_stack_push_bytes(NULL, 32);
        wr32(p, 32);
        wr32(p + 4, z[i][0]);
        wr32(p + 12, z[i][1]);  /* dwZBufferBitDepth */
        wr32(p + 16, z[i][2]);  /* dwStencilBitDepth */
        wr32(p + 20, z[i][3]);  /* dwZBitMask */
        wr32(p + 24, i == 2 ? 0xFF000000u : 0);
        uint32_t args[2] = { p, ctx };
        uint32_t r = guest_call(cb, 2, args);
        guest_stack_release(mark);
        if (!r) break;
    }
    return DD_OK;
}

static uint32_t the_dev7;
static uint32_t d3d_CreateDevice(HleCtx *c);

static const HleDef d3d7_methods[] = {
    QI_ADDREF_RELEASE("IDirect3D7", com_QueryInterface, com_Release),
    MI("IDirect3D7", "EnumDevices", 12, d3d_EnumDevices), MI("IDirect3D7", "CreateDevice", 16, d3d_CreateDevice),
    M("IDirect3D7", "CreateVertexBuffer", 16), MI("IDirect3D7", "EnumZBufferFormats", 16, d3d_EnumZBufferFormats),
    MI("IDirect3D7", "EvictManagedTextures", 4, ok0),
};
static ComClass cls_d3d7 = { "IDirect3D7", d3d7_methods, NM(d3d7_methods), NULL, 0 };

/* ------------------------------------------------------------------ IDirect3DDevice7 */
static struct {
    uint32_t rs[256];
    uint32_t tss[8][32];
    int tex[8];                 /* surface index per stage */
    uint32_t tex_obj[8];
    int rt_surf;
    uint32_t rt_obj;
    int vp[4];
    unsigned long draws, prims, frames_with_draws;
} dev;

static void dev_defaults(void)
{
    memset(dev.rs, 0, sizeof dev.rs);
    memset(dev.tss, 0, sizeof dev.tss);
    dev.rs[4] = 1;      /* TEXTUREPERSPECTIVE */
    dev.rs[7] = 0;      /* ZENABLE: no depth buffer attached */
    dev.rs[8] = 3;      /* FILLMODE solid */
    dev.rs[9] = 2;      /* SHADEMODE gouraud */
    dev.rs[14] = 1;     /* ZWRITEENABLE */
    dev.rs[16] = 1;     /* LASTPIXEL */
    dev.rs[19] = 2;     /* SRCBLEND one */
    dev.rs[20] = 1;     /* DESTBLEND zero */
    dev.rs[22] = 3;     /* CULLMODE ccw */
    dev.rs[23] = 4;     /* ZFUNC lessequal */
    dev.rs[25] = 8;     /* ALPHAFUNC always */
    dev.rs[60] = 0xFFFFFFFFu; /* TEXTUREFACTOR */
    dev.rs[137] = 1;    /* LIGHTING */
    for (int s = 0; s < 8; s++) {
        dev.tss[s][1] = s ? 1 : 4;   /* COLOROP: modulate / disable */
        dev.tss[s][2] = 2;           /* COLORARG1 texture */
        dev.tss[s][3] = 1;           /* COLORARG2 current */
        dev.tss[s][4] = s ? 1 : 2;   /* ALPHAOP: selectarg1 / disable */
        dev.tss[s][5] = 2;
        dev.tss[s][6] = 1;
        dev.tss[s][11] = (uint32_t)s; /* TEXCOORDINDEX */
        dev.tss[s][12] = 1;          /* ADDRESS wrap */
        dev.tss[s][13] = 1;
        dev.tss[s][14] = 1;
        dev.tss[s][16] = 1;          /* MAGFILTER point */
        dev.tss[s][17] = 1;          /* MINFILTER point */
        dev.tss[s][18] = 1;          /* MIPFILTER none */
        dev.tex[s] = 0;
        dev.tex_obj[s] = 0;
    }
}

static uint32_t dev_GetCaps(HleCtx *c)
{
    put_devdesc7(ARG(1), 0);
    return DD_OK;
}

static uint32_t dev_EnumTextureFormats(HleCtx *c)
{
    uint32_t cb = ARG(1), ctx = ARG(2);
    /* Wine's list, in its order (reference Debug.txt): 6 RGB formats, DXT1-5, then 3 bump formats */
    static const uint32_t f[14][7] = {
        /* flags, fourcc, bits, r/du, g/dv, b/lum, a */
        { 0x40, 0, 16, 0x7C00, 0x3E0, 0x1F, 0 },
        { 0x41, 0, 16, 0x7C00, 0x3E0, 0x1F, 0x8000 },
        { 0x41, 0, 16, 0xF00, 0xF0, 0xF, 0xF000 },
        { 0x40, 0, 16, 0xF800, 0x7E0, 0x1F, 0 },
        { 0x40, 0, 32, 0xFF0000, 0xFF00, 0xFF, 0 },
        { 0x41, 0, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000u },
        { 0x4, 0x31545844, 0, 0, 0, 0, 0 }, /* DXT1 */
        { 0x4, 0x32545844, 0, 0, 0, 0, 0 },
        { 0x4, 0x33545844, 0, 0, 0, 0, 0 },
        { 0x4, 0x34545844, 0, 0, 0, 0, 0 },
        { 0x4, 0x35545844, 0, 0, 0, 0, 0 },
        { 0x80000, 0, 16, 0xFF, 0xFF00, 0, 0 },              /* V8U8 */
        { 0xC0000, 0, 16, 0x1F, 0x3E0, 0xFC00, 0 },          /* L6V5U5 */
        { 0xC0000, 0, 32, 0xFF, 0xFF00, 0xFF0000, 0 },       /* X8L8V8U8 */
    };
    for (int i = 0; i < 14; i++) {
        uint32_t mark = guest_stack_mark();
        uint32_t p = guest_stack_push_bytes(NULL, 32);
        wr32(p, 32);
        for (int k = 0; k < 7; k++) wr32(p + 4 + 4u * (uint32_t)k, f[i][k]);
        uint32_t args[2] = { p, ctx };
        uint32_t r = guest_call(cb, 2, args);
        guest_stack_release(mark);
        if (!r) break;
    }
    return DD_OK;
}

static uint32_t dev_SetRenderState(HleCtx *c)
{
    uint32_t st = ARG(1), v = ARG(2);
    if (st < 256) dev.rs[st] = v;
    if (st == 7 && v) hle_log("  ZENABLE %u requested but no depth buffer is attached\n", v);
    return DD_OK;
}

static uint32_t dev_GetRenderState(HleCtx *c)
{
    wr32(ARG(2), ARG(1) < 256 ? dev.rs[ARG(1)] : 0);
    return DD_OK;
}

static uint32_t dev_SetTextureStageState(HleCtx *c)
{
    uint32_t s = ARG(1), st = ARG(2), v = ARG(3);
    if (s < 8 && st < 32) {
        dev.tss[s][st] = v;
        if (st == 12) dev.tss[s][13] = dev.tss[s][14] = v; /* D3DTSS_ADDRESS sets U and V */
    }
    return DD_OK;
}

static uint32_t dev_GetTextureStageState(HleCtx *c)
{
    wr32(ARG(3), ARG(1) < 8 && ARG(2) < 32 ? dev.tss[ARG(1)][ARG(2)] : 0);
    return DD_OK;
}

static uint32_t dev_SetTexture(HleCtx *c)
{
    uint32_t s = ARG(1), obj = ARG(2);
    if (s >= 8) return DDERR_INVALIDPARAMS;
    if (obj) addref(obj);
    if (dev.tex_obj[s]) {
        /* release the previous binding the way the guest would */
        uint32_t old = dev.tex_obj[s];
        uint32_t n = rd32(old + 4);
        if (n) n--;
        wr32(old + 4, n);
        if (!n) {
            int si = surf_of(old);
            com_free(old);
            if (si && --surfs[si].ifaces == 0) surf_free(si);
        }
    }
    dev.tex_obj[s] = obj;
    dev.tex[s] = obj ? surf_of(obj) : 0;
    return DD_OK;
}

static uint32_t dev_GetTexture(HleCtx *c)
{
    uint32_t s = ARG(1);
    wr32(ARG(2), s < 8 && dev.tex_obj[s] ? addref(dev.tex_obj[s]) : 0);
    return DD_OK;
}

static uint32_t dev_SetViewport(HleCtx *c)
{
    uint32_t v = ARG(1);
    dev.vp[0] = (int)rd32(v);
    dev.vp[1] = (int)rd32(v + 4);
    dev.vp[2] = (int)rd32(v + 8);
    dev.vp[3] = (int)rd32(v + 12);
    hle_log("  viewport %d,%d %dx%d z %g-%g\n", dev.vp[0], dev.vp[1], dev.vp[2], dev.vp[3], rdf32(v + 16), rdf32(v + 20));
    return DD_OK;
}

static uint32_t dev_GetViewport(HleCtx *c)
{
    uint32_t v = ARG(1);
    for (int i = 0; i < 4; i++) wr32(v + 4u * (uint32_t)i, (uint32_t)dev.vp[i]);
    wrf32(v + 16, 0.f);
    wrf32(v + 20, 1.f);
    return DD_OK;
}

static uint32_t dev_SetTransform(HleCtx *c) { (void)c; return DD_OK; } /* only pre-transformed vertices are drawn */
static uint32_t dev_BeginScene(HleCtx *c) { (void)c; return DD_OK; }
static uint32_t dev_EndScene(HleCtx *c) { (void)c; return DD_OK; }

static Surf *dev_target(void)
{
    if (!dev.rt_surf || !surfs[dev.rt_surf].live) hle_stop("Direct3D device has no live render target");
    Surf *rt = &surfs[dev.rt_surf];
    surf_make_target(rt);
    if (rt->cpu_dirty) surf_sync_gpu(rt);
    return rt;
}

static uint32_t dev_Clear(HleCtx *c)
{
    uint32_t count = ARG(1), rects = ARG(2), flags = ARG(3), color = ARG(4);
    if (!(flags & 1)) return DD_OK; /* only D3DCLEAR_TARGET has something to clear (no Z buffer) */
    Surf *rt = dev_target();
    int vx0 = dev.vp[0], vy0 = dev.vp[1], vx1 = dev.vp[0] + dev.vp[2], vy1 = dev.vp[1] + dev.vp[3];
    if (!count || !rects) {
        gfx_target_clear(rt->rt, vx0, vy0, vx1, vy1, color);
    } else {
        for (uint32_t i = 0; i < count; i++) {
            uint32_t r = rects + 16 * i;
            int x0 = (int)rd32(r), y0 = (int)rd32(r + 4), x1 = (int)rd32(r + 8), y1 = (int)rd32(r + 12);
            gfx_target_clear(rt->rt, x0 > vx0 ? x0 : vx0, y0 > vy0 ? y0 : vy0, x1 < vx1 ? x1 : vx1, y1 < vy1 ? y1 : vy1, color);
        }
    }
    rt->gpu_dirty = 1;
    return DD_OK;
}

static GfxVertex *vbuf;
static uint16_t *ibuf;
static size_t vcap, icap;

static int fetch_vertices(uint32_t fvf, uint32_t verts, uint32_t n)
{
    if ((fvf & 0xE) != 0x4) {
        char why[120];
        snprintf(why, sizeof why, "DrawPrimitive with FVF %08x (only pre-transformed XYZRHW vertices are implemented)", fvf);
        hle_stop(why);
    }
    uint32_t off_diffuse = 0, off_specular = 0, stride = 16;
    if (fvf & 0x20) stride += 4;                         /* PSIZE */
    if (fvf & 0x40) { off_diffuse = stride; stride += 4; }
    if (fvf & 0x80) { off_specular = stride; stride += 4; }
    uint32_t ntex = (fvf >> 8) & 0xF, off_tex = stride;
    for (uint32_t t = 0; t < ntex; t++) {
        uint32_t fmt = (fvf >> (16 + 2 * t)) & 3;        /* 0: 2 floats, 1: 3, 2: 4, 3: 1 */
        stride += fmt == 0 ? 8 : fmt == 1 ? 12 : fmt == 2 ? 16 : 4;
    }
    if (n > vcap) {
        vcap = n + 1024;
        vbuf = realloc(vbuf, vcap * sizeof *vbuf);
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = verts + i * stride;
        GfxVertex *v = &vbuf[i];
        v->x = rdf32(p);
        v->y = rdf32(p + 4);
        v->z = rdf32(p + 8);
        v->rhw = rdf32(p + 12);
        v->diffuse = off_diffuse ? rd32(p + off_diffuse) : 0xFFFFFFFFu;
        v->specular = off_specular ? rd32(p + off_specular) : 0;
        v->u0 = ntex > 0 ? rdf32(p + off_tex) : 0;
        v->v0 = ntex > 0 ? rdf32(p + off_tex + 4) : 0;
        v->u1 = ntex > 1 ? rdf32(p + off_tex + 8) : v->u0;
        v->v1 = ntex > 1 ? rdf32(p + off_tex + 12) : v->v0;
    }
    return 0;
}

static int dither_allowed = 1; /* MBR_DITHER=0 renders 16-bit targets without dithering */

static void build_state(GfxState *g)
{
    memset(g, 0, sizeof *g);
    for (int s = 0; s < 2; s++) {
        GfxStage *st = &g->st[s];
        uint32_t *t = dev.tss[s];
        st->colorop = (int)t[1]; st->carg1 = (int)t[2]; st->carg2 = (int)t[3];
        st->alphaop = (int)t[4]; st->aarg1 = (int)t[5]; st->aarg2 = (int)t[6];
        st->texcoord = (int)(t[11] & 0xFFFF);
        st->addressu = (int)t[13]; st->addressv = (int)t[14];
        st->magfilter = (int)t[16]; st->minfilter = (int)t[17];
        int si = dev.tex[s];
        if (si && surfs[si].live) {
            Surf *ts = &surfs[si];
            if (!ts->tex && !ts->rt) { ts->cpu_dirty = 1; ts->ver++; }
            surf_sync_gpu(ts);
            st->tex = ts->tex;
        }
    }
    g->blend_enable = dev.rs[27] != 0;
    g->srcblend = (int)dev.rs[19];
    g->destblend = (int)dev.rs[20];
    g->alphatest_enable = dev.rs[15] != 0;
    g->alphafunc = (int)dev.rs[25];
    g->alpharef = (int)(dev.rs[24] & 0xFF);
    g->specular_enable = dev.rs[29] != 0;
    g->dither_enable = dev.rs[26] != 0 && dither_allowed; /* D3DRENDERSTATE_DITHERENABLE; used on 16-bit targets only */
    g->tfactor = dev.rs[60];
    g->vp_x = dev.vp[0]; g->vp_y = dev.vp[1]; g->vp_w = dev.vp[2]; g->vp_h = dev.vp[3];
}

static uint32_t draw(uint32_t type, uint32_t fvf, uint32_t verts, uint32_t nv, uint32_t idx, uint32_t ni)
{
    if (!nv) return DD_OK;
    Surf *rt = dev_target();
    fetch_vertices(fvf, verts, nv);
    if (idx) {
        if (ni > icap) {
            icap = ni + 4096;
            ibuf = realloc(ibuf, icap * 2);
        }
        for (uint32_t i = 0; i < ni; i++) {
            ibuf[i] = rd16(idx + 2 * i);
            if (ibuf[i] >= nv) hle_stop("DrawIndexedPrimitive index out of range");
        }
    }
    GfxState g;
    build_state(&g);
    if (hle_log_verbose()) {
        const GfxVertex *v = &vbuf[0];
        hle_log("  draw prim %u fvf %x nv %u ni %u | tex0 #%d %s tex1 #%d %s | s0 %d(%x,%x)/%d(%x,%x) s1 %d(%x,%x)/%d(%x,%x) tci %d,%d"
                " | blend %d %d/%d atest %d %d/%d spec %d | v0 %.1f,%.1f z%.3f w%.3f d%08x s%08x uv %.3f,%.3f %.3f,%.3f\n",
                type, fvf, nv, ni, dev.tex[0], dev.tex[0] ? PF[surfs[dev.tex[0]].pf].name : "-", dev.tex[1],
                dev.tex[1] ? PF[surfs[dev.tex[1]].pf].name : "-", g.st[0].colorop, g.st[0].carg1, g.st[0].carg2,
                g.st[0].alphaop, g.st[0].aarg1, g.st[0].aarg2, g.st[1].colorop, g.st[1].carg1, g.st[1].carg2,
                g.st[1].alphaop, g.st[1].aarg1, g.st[1].aarg2, g.st[0].texcoord, g.st[1].texcoord, g.blend_enable,
                g.srcblend, g.destblend, g.alphatest_enable, g.alphafunc, g.alpharef, g.specular_enable, v->x, v->y, v->z,
                v->rhw, v->diffuse, v->specular, v->u0, v->v0, v->u1, v->v1);
    }
    gfx_draw(rt->rt, &g, (int)type, vbuf, (int)nv, idx ? ibuf : NULL, (int)ni);
    rt->gpu_dirty = 1;
    dev.draws++;
    return DD_OK;
}

static uint32_t dev_DrawIndexedPrimitive(HleCtx *c)
{
    return draw(ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), ARG(6));
}

static uint32_t dev_DrawPrimitive(HleCtx *c)
{
    return draw(ARG(1), ARG(2), ARG(3), ARG(4), 0, 0);
}

static uint32_t dev_GetRenderTarget(HleCtx *c)
{
    wr32(ARG(1), dev.rt_obj ? addref(dev.rt_obj) : 0);
    return DD_OK;
}

static uint32_t dev_Release(HleCtx *c)
{
    uint32_t n = com_Release(c);
    if (!n && ARG(0) == the_dev7) {
        hle_log("  Direct3D device released\n");
        the_dev7 = 0;
    }
    return n;
}

#define DEV "IDirect3DDevice7"
static const HleDef dev7_methods[] = {
    QI_ADDREF_RELEASE(DEV, com_QueryInterface, dev_Release),
    MI(DEV, "GetCaps", 8, dev_GetCaps), MI(DEV, "EnumTextureFormats", 12, dev_EnumTextureFormats),
    MI(DEV, "BeginScene", 4, dev_BeginScene), MI(DEV, "EndScene", 4, dev_EndScene), M(DEV, "GetDirect3D", 8),
    M(DEV, "SetRenderTarget", 12), MI(DEV, "GetRenderTarget", 8, dev_GetRenderTarget), MI(DEV, "Clear", 28, dev_Clear),
    MI(DEV, "SetTransform", 12, dev_SetTransform), M(DEV, "GetTransform", 12), MI(DEV, "SetViewport", 8, dev_SetViewport),
    M(DEV, "MultiplyTransform", 12), MI(DEV, "GetViewport", 8, dev_GetViewport), M(DEV, "SetMaterial", 8),
    M(DEV, "GetMaterial", 8), M(DEV, "SetLight", 12), M(DEV, "GetLight", 12),
    MI(DEV, "SetRenderState", 12, dev_SetRenderState), MI(DEV, "GetRenderState", 12, dev_GetRenderState),
    M(DEV, "BeginStateBlock", 4), M(DEV, "EndStateBlock", 8), M(DEV, "PreLoad", 8),
    MI(DEV, "DrawPrimitive", 24, dev_DrawPrimitive), MI(DEV, "DrawIndexedPrimitive", 32, dev_DrawIndexedPrimitive),
    M(DEV, "SetClipStatus", 8), M(DEV, "GetClipStatus", 8), M(DEV, "DrawPrimitiveStrided", 24),
    M(DEV, "DrawIndexedPrimitiveStrided", 32), M(DEV, "DrawPrimitiveVB", 24), M(DEV, "DrawIndexedPrimitiveVB", 32),
    M(DEV, "ComputeSphereVisibility", 24), MI(DEV, "GetTexture", 12, dev_GetTexture), MI(DEV, "SetTexture", 12, dev_SetTexture),
    MI(DEV, "GetTextureStageState", 16, dev_GetTextureStageState),
    MI(DEV, "SetTextureStageState", 16, dev_SetTextureStageState), M(DEV, "ValidateDevice", 8),
    M(DEV, "ApplyStateBlock", 8), M(DEV, "CaptureStateBlock", 8), M(DEV, "DeleteStateBlock", 8),
    M(DEV, "CreateStateBlock", 12), M(DEV, "Load", 24), M(DEV, "LightEnable", 12), M(DEV, "GetLightEnable", 12),
    M(DEV, "SetClipPlane", 12), M(DEV, "GetClipPlane", 12), M(DEV, "GetInfo", 16),
};
static ComClass cls_dev7 = { DEV, dev7_methods, NM(dev7_methods), NULL, 0 };

static uint32_t d3d_CreateDevice(HleCtx *c)
{
    uint32_t riid = ARG(1), surf = ARG(2), out = ARG(3);
    int di = -1;
    for (int i = 0; i < 3; i++)
        if (iid_is(riid, DEVICES[i].iid)) di = i;
    if (di < 0 || !surf) return DDERR_INVALIDPARAMS;
    if (PF[surfs[surf_of(surf)].pf].bpp == 8) {
        hle_log("  CreateDevice on an 8-bit surface: no device renders to 8 bits\n");
        return DDERR_INVALIDPIXELFORMAT;
    }
    if (hle_gfx_init() != 0) hle_stop("host window / GL initialisation failed");
    dev_defaults();
    const char *dv = getenv("MBR_DITHER");
    dither_allowed = !(dv && *dv == '0');
    dev.rt_surf = surf_of(surf);
    dev.rt_obj = addref(surf);
    Surf *rt = &surfs[dev.rt_surf];
    surf_make_target(rt);
    dev.vp[0] = 0; dev.vp[1] = 0; dev.vp[2] = rt->w; dev.vp[3] = rt->h;
    the_dev7 = com_new(&cls_dev7, 0);
    wr32(out, the_dev7);
    hle_log("  device \"%s\" on surface #%d (%dx%d %s), renderer %s\n", DEVICES[di].name, dev.rt_surf, rt->w, rt->h,
            PF[rt->pf].name, gfx_renderer_name());
    return DD_OK;
}

/* ------------------------------------------------------------------ present, dumps (hle_gfx.h) */
static uint32_t present_surface(int si)
{
    if (!si || !surfs[si].live) return DD_OK;
    Surf *s = &surfs[si];
    if (hle_gfx_init() != 0) return DD_OK;
    surf_make_target(s); /* a CPU-only surface gets uploaded into a target once */
    if (s->cpu_dirty) surf_sync_gpu(s);
    if (!hle_dshow_present()) gfx_present(s->rt); /* the movie's video window covers the game's */
    hle_gfx_swap();
    return DD_OK;
}

int hle_gfx_present_backbuffer(void)
{
    uint32_t obj = rd32(0x64837cu); /* back buffer: second slot of the surface table (plan §2.2) */
    if (!obj) return 0;
    present_surface(surf_of(obj));
    return 1;
}

int hle_gfx_read_target(uint8_t **rgba, int *w, int *h)
{
    int si = dev.rt_surf;
    if (!the_dev7 || !si || !surfs[si].live || !surfs[si].rt) return -1;
    Surf *s = &surfs[si];
    if (s->cpu_dirty) surf_sync_gpu(s);
    uint8_t *px = scratch((size_t)s->w * (size_t)s->h * 4);
    gfx_target_read(s->rt, px);
    *rgba = px;
    *w = s->w;
    *h = s->h;
    return 0;
}

void hle_gfx_stats(char *out, size_t n)
{
    unsigned long d, t, u;
    gfx_stats(&d, &t, &u);
    int live = 0;
    for (int i = 1; i < MAX_SURF; i++) live += surfs[i].live;
    snprintf(out, n, "surfaces created %lu, freed %lu, live %d; locks %lu; draws %lu (%lu triangles) sent in %lu lots; "
             "texture uploads %lu; keyed copies on the GPU %lu", n_surf_created, n_surf_freed, live, n_locks, d, t,
             gfx_flush_count(), u, n_gpu_blts);
}

/* ------------------------------------------------------------------ exports */
static uint32_t d_DirectDrawCreateEx(HleCtx *c)
{
    uint32_t out = ARG(1), iid = ARG(2);
    if (!iid_is(iid, IID_IDirectDraw7)) {
        char g[40];
        guid_str(iid, g);
        hle_log("  DirectDrawCreateEx for %s: only IDirectDraw7 is offered\n", g);
        return DDERR_INVALIDPARAMS;
    }
    uint32_t o = com_new(&cls_dd7, 0);
    if (!the_dd7) the_dd7 = o;
    wr32(out, o);
    return DD_OK;
}

static uint32_t d_DirectDrawCreate(HleCtx *c)
{
    wr32(ARG(1), com_new(&cls_dd1, 0));
    return DD_OK;
}

const HleDef hle_ddraw[] = {
    { "DDRAW.DLL", "DirectDrawCreateEx", -1, "xxgx", d_DirectDrawCreateEx },
    /* reached through GetProcAddress by the DirectX version probe */
    { "DDRAW.DLL", "DirectDrawCreate", 12, "xxx", d_DirectDrawCreate },
};
const size_t hle_ddraw_count = sizeof hle_ddraw / sizeof hle_ddraw[0];
