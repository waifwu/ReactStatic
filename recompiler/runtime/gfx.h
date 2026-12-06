/* Renderer for the Direct3D 7 HLE (BROWSER_PORT_PLAN.md §2.2, §4.3, §7).
 *
 * Feature level: OpenGL ES 3.0 / WebGL2. One shader program covers every draw:
 * two texture stages (the D3D7 fixed-function ops the game uses), specular add,
 * alpha-test discard; blending comes from a D3DBLEND -> GL table. The native build
 * runs it on a desktop GL 3.3+ core context with the same shader body.
 *
 * Coordinates: render targets are stored top row first (row 0 = D3D y 0), so
 * readbacks are top-down like a locked DirectDraw surface; present flips.
 * Pixel centres: D3D7 samples pixel (i, j) at screen position (i, j), GL at
 * (i + 0.5, j + 0.5), so pre-transformed positions get +0.5 in the vertex shader. */
#pragma once
#include <stdint.h>

/* D3D7 enums kept as-is; gfx_gl.c translates them. */
typedef struct GfxStage {
    int colorop, carg1, carg2;   /* D3DTOP_*, D3DTA_* */
    int alphaop, aarg1, aarg2;
    int texcoord;                /* D3DTSS_TEXCOORDINDEX (0 or 1) */
    int tex;                     /* gfx texture handle, 0 = none */
    int magfilter, minfilter;    /* D3DTFG_* / D3DTFN_* (1 point, 2 linear) */
    int addressu, addressv;      /* D3DTADDRESS_* (1 wrap, 2 mirror, 3 clamp, 4 border) */
} GfxStage;

typedef struct GfxState {
    GfxStage st[2];
    int blend_enable, srcblend, destblend;      /* D3DBLEND_* */
    int alphatest_enable, alphafunc, alpharef;  /* D3DCMP_*, 0..255 */
    int specular_enable;
    int dither_enable;                          /* D3DRENDERSTATE_DITHERENABLE (16-bit targets only) */
    uint32_t tfactor;                           /* D3DCOLOR */
    int vp_x, vp_y, vp_w, vp_h;                 /* viewport = scissor for pre-transformed vertices */
} GfxState;

/* One pre-transformed vertex (FVF XYZRHW | DIFFUSE | SPECULAR | TEX2 = 0x2C4, 40 bytes). */
typedef struct GfxVertex {
    float x, y, z, rhw;
    uint32_t diffuse, specular;  /* D3DCOLOR (0xAARRGGBB) */
    float u0, v0, u1, v1;
} GfxVertex;

enum { GFX_TRIANGLES = 4, GFX_LINES = 2, GFX_POINTS = 1, GFX_TRIANGLESTRIP = 5, GFX_TRIANGLEFAN = 6, GFX_LINESTRIP = 3 };

int gfx_init(void);                 /* after the host created a GL context; 0 on success */
const char *gfx_renderer_name(void);

int gfx_texture_new(void);
void gfx_texture_upload(int tex, int w, int h, const uint8_t *rgba);   /* RGBA8, top row first */
void gfx_texture_free(int tex);

int gfx_target_new(int w, int h);   /* RGBA8 colour target (alpha kept at 1: the game's targets are XRGB) */
/* The same with a storage format: the back buffer of a 16-bit display mode is stored at
 * 16 bits, so draws, blends and readbacks have the precision they have on a 16-bit display. */
enum { GFX_FMT_RGBA8, GFX_FMT_RGB565, GFX_FMT_RGB555 };
int gfx_target_new_fmt(int w, int h, int fmt);
void gfx_target_clear(int rt, int x0, int y0, int x1, int y1, uint32_t argb);
void gfx_target_read(int rt, uint8_t *rgba);          /* w*h*4, top row first */
void gfx_target_write(int rt, const uint8_t *rgba);
/* A draw is collected and sent with the others at the next call here that is not a draw (gfx_gl.c);
 * the vertices and the state are copied, so both may be reused at once. */
void gfx_draw(int rt, const GfxState *s, int prim, const GfxVertex *v, int nv, const uint16_t *idx, int ni);
unsigned long gfx_flush_count(void); /* times the collected draws were sent */
/* Copy w x h texels of an RGBA8 texture (top row first) from (sx, sy) to (dx, dy) of a render
 * target, skipping texels whose alpha is 0; copied pixels get alpha 1 (a colour-keyed Blt). */
void gfx_target_blit_keyed(int rt, int tex, int sx, int sy, int dx, int dy, int w, int h);
unsigned long gfx_blit_count(void);
void gfx_present(int rt);           /* scale the target into the host window; the host swaps */
void gfx_stats(unsigned long *draws, unsigned long *tris, unsigned long *uploads);
