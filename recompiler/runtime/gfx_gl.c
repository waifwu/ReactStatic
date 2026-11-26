/* GL backend of gfx.h. Uses only what OpenGL ES 3.0 / WebGL2 offer: one program,
 * VAO + streamed VBO/IBO, RGBA8 textures, sampler objects, an FBO per render target,
 * glBlitFramebuffer for present, glReadPixels for readback. */
#include "gfx.h"
#include "host.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <GLES3/gl3.h>
#define GLSL_VERSION "#version 300 es\n"
#else
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl3.h>
#define GLSL_VERSION "#version 330 core\n"
#endif

/* ------------------------------------------------------------------ shader */
static const char *VS =
    "precision highp float;\n"
    "in vec4 a_pos;\n"           /* x, y, z, rhw in render-target pixels */
    "in vec4 a_diffuse;\n"       /* D3DCOLOR bytes B,G,R,A */
    "in vec4 a_specular;\n"
    "in vec4 a_uv;\n"            /* u0 v0 u1 v1 */
    "uniform vec2 u_rt;\n"
    "out vec4 v_diffuse;\n"
    "out vec4 v_specular;\n"
    "out vec4 v_uv;\n"
    "void main() {\n"
    "  float w = a_pos.w > 0.0 ? 1.0 / a_pos.w : 1.0;\n"
    "  vec2 ndc = (a_pos.xy + 0.5) / u_rt * 2.0 - 1.0;\n" /* D3D pixel centres; row 0 = top */
    /* depth is clamped, not clipped: the game draws its fighters at z ~500 and the Wine
     * reference shows them, so it does not clip them either (WebGL2 has no depth clamp,
     * so it is done here) */
    "  gl_Position = vec4(ndc, clamp(a_pos.z * 2.0 - 1.0, -1.0, 1.0), 1.0) * w;\n"
    "  v_diffuse = a_diffuse.bgra;\n"
    "  v_specular = a_specular.bgra;\n"
    "  v_uv = a_uv;\n"
    "}\n";

static const char *FS =
    "precision highp float;\n"
    "precision highp int;\n"
    "in vec4 v_diffuse;\n"
    "in vec4 v_specular;\n"
    "in vec4 v_uv;\n"
    "uniform sampler2D u_tex0;\n"
    "uniform sampler2D u_tex1;\n"
    "uniform ivec4 u_s0a;\n"     /* colorop carg1 carg2 alphaop */
    "uniform ivec4 u_s0b;\n"     /* aarg1 aarg2 has_texture texcoordindex */
    "uniform ivec4 u_s1a;\n"
    "uniform ivec4 u_s1b;\n"
    "uniform ivec4 u_misc;\n"    /* specular_enable alphatest_enable alphafunc alpharef */
    "uniform vec4 u_tfactor;\n"
    "uniform int u_dither;\n"   /* 16-bit target with DITHERENABLE: 1 R5G6B5, 2 X1R5G5B5 */
    "out vec4 o_color;\n"
    "vec4 arg(int a, vec4 cur, vec4 tex) {\n"
    "  int s = a & 15; vec4 r;\n"
    "  if (s == 0) r = v_diffuse; else if (s == 1) r = cur; else if (s == 2) r = tex;\n"
    "  else if (s == 3) r = u_tfactor; else r = v_specular;\n"
    "  if ((a & 16) != 0) r = vec4(1.0) - r;\n"     /* D3DTA_COMPLEMENT */
    "  if ((a & 32) != 0) r = vec4(r.a);\n"         /* D3DTA_ALPHAREPLICATE */
    "  return r;\n"
    "}\n"
    "vec4 op(int o, vec4 a1, vec4 a2, vec4 cur, vec4 tex) {\n"
    "  if (o == 2) return a1;\n"                                  /* SELECTARG1 */
    "  if (o == 3) return a2;\n"                                  /* SELECTARG2 */
    "  if (o == 4) return a1 * a2;\n"                             /* MODULATE */
    "  if (o == 5) return clamp(a1 * a2 * 2.0, 0.0, 1.0);\n"      /* MODULATE2X */
    "  if (o == 6) return clamp(a1 * a2 * 4.0, 0.0, 1.0);\n"      /* MODULATE4X */
    "  if (o == 7) return clamp(a1 + a2, 0.0, 1.0);\n"            /* ADD */
    "  if (o == 8) return clamp(a1 + a2 - 0.5, 0.0, 1.0);\n"      /* ADDSIGNED */
    "  if (o == 9) return clamp((a1 + a2 - 0.5) * 2.0, 0.0, 1.0);\n"
    "  if (o == 10) return clamp(a1 - a2, 0.0, 1.0);\n"           /* SUBTRACT */
    "  if (o == 11) return clamp(a1 + a2 - a1 * a2, 0.0, 1.0);\n" /* ADDSMOOTH */
    "  if (o == 12) return mix(a2, a1, v_diffuse.a);\n"           /* BLENDDIFFUSEALPHA */
    "  if (o == 13) return mix(a2, a1, tex.a);\n"                 /* BLENDTEXTUREALPHA */
    "  if (o == 14) return mix(a2, a1, u_tfactor.a);\n"           /* BLENDFACTORALPHA */
    "  if (o == 15) return clamp(a1 + a2 * (1.0 - tex.a), 0.0, 1.0);\n"
    "  if (o == 16) return mix(a2, a1, cur.a);\n"                 /* BLENDCURRENTALPHA */
    "  return a1;\n"
    "}\n"
    "vec4 stage(ivec4 sa, ivec4 sb, vec4 cur, vec4 tex) {\n"
    "  vec3 c = op(sa.x, arg(sa.y, cur, tex), arg(sa.z, cur, tex), cur, tex).rgb;\n"
    "  float a = sa.w <= 1 ? cur.a : op(sa.w, arg(sb.x, cur, tex), arg(sb.y, cur, tex), cur, tex).a;\n"
    "  return vec4(c, a);\n"
    "}\n"
    "void main() {\n"
    "  vec4 cur = v_diffuse;\n"
    "  if (u_s0a.x > 1) {\n"
    "    vec4 t0 = u_s0b.z != 0 ? texture(u_tex0, u_s0b.w == 1 ? v_uv.zw : v_uv.xy) : vec4(1.0);\n"
    "    cur = stage(u_s0a, u_s0b, cur, t0);\n"
    "    if (u_s1a.x > 1) {\n"
    "      vec4 t1 = u_s1b.z != 0 ? texture(u_tex1, u_s1b.w == 1 ? v_uv.zw : v_uv.xy) : vec4(1.0);\n"
    "      cur = stage(u_s1a, u_s1b, cur, t1);\n"
    "    }\n"
    "  }\n"
    "  if (u_misc.x != 0) cur.rgb = clamp(cur.rgb + v_specular.rgb, 0.0, 1.0);\n"
    "  if (u_misc.y != 0) {\n"
    "    float a = cur.a, r = float(u_misc.w) / 255.0; int f = u_misc.z; bool pass;\n"
    "    if (f == 1) pass = false; else if (f == 2) pass = a < r; else if (f == 3) pass = a == r;\n"
    "    else if (f == 4) pass = a <= r; else if (f == 5) pass = a > r; else if (f == 6) pass = a != r;\n"
    "    else if (f == 7) pass = a >= r; else pass = true;\n"
    "    if (!pass) discard;\n"
    "  }\n"
    /* ordered dither before the target rounds to 5/6 bits (4x4 Bayer). Hardware dithers after
     * blending; here it comes before, so a blended draw's dither is scaled by its blend factor. */
    "  if (u_dither != 0) {\n"
    "    const int bayer[16] = int[16](0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5);\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy) & 3;\n"
    "    float t = (float(bayer[p.y * 4 + p.x]) + 0.5) / 16.0 - 0.5;\n"
    "    cur.rgb = clamp(cur.rgb + t / (u_dither == 1 ? vec3(31.0, 63.0, 31.0) : vec3(31.0)), 0.0, 1.0);\n"
    "  }\n"
    "  o_color = cur;\n"
    "}\n";

static GLuint prog, vao, vbo, ibo, white_tex; /* white_tex: bound to units a stage does not sample */
static GLint u_rt, u_s0a, u_s0b, u_s1a, u_s1b, u_misc, u_tfactor, u_dither;
static unsigned long n_draws, n_tris, n_uploads;
static char renderer_name[256];

static GLuint compile(GLenum type, const char *body)
{
    const char *src[2] = { GLSL_VERSION, body };
    GLuint s = glCreateShader(type);
    glShaderSource(s, 2, src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "shader compile failed:\n%s\n", log);
        exit(1);
    }
    return s;
}

/* ------------------------------------------------------------------ objects */
#define MAX_TEX 8192
static GLuint textures[MAX_TEX];
static uint8_t tex_used[MAX_TEX];
static int tex_w[MAX_TEX], tex_h[MAX_TEX]; /* storage size, 0 until the first upload */

typedef struct { GLuint fbo, color; int w, h, fmt; } Target;
#define MAX_RT 16
static Target rts[MAX_RT];
static int n_rt = 1; /* handle 0 = none */

typedef struct { int mag, min, u, v; GLuint s; } Sampler;
static Sampler samplers[64];
static int n_samplers;

static void blt_init(void);

int gfx_init(void)
{
    snprintf(renderer_name, sizeof renderer_name, "%s / %s", (const char *)glGetString(GL_RENDERER),
             (const char *)glGetString(GL_VERSION));
    GLuint vs = compile(GL_VERTEX_SHADER, VS), fs = compile(GL_FRAGMENT_SHADER, FS);
    prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "a_pos");
    glBindAttribLocation(prog, 1, "a_diffuse");
    glBindAttribLocation(prog, 2, "a_specular");
    glBindAttribLocation(prog, 3, "a_uv");
    glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(prog, sizeof log, NULL, log);
        fprintf(stderr, "program link failed:\n%s\n", log);
        return -1;
    }
    glUseProgram(prog);
    u_rt = glGetUniformLocation(prog, "u_rt");
    u_s0a = glGetUniformLocation(prog, "u_s0a");
    u_s0b = glGetUniformLocation(prog, "u_s0b");
    u_s1a = glGetUniformLocation(prog, "u_s1a");
    u_s1b = glGetUniformLocation(prog, "u_s1b");
    u_misc = glGetUniformLocation(prog, "u_misc");
    u_tfactor = glGetUniformLocation(prog, "u_tfactor");
    u_dither = glGetUniformLocation(prog, "u_dither");
    glUniform1i(glGetUniformLocation(prog, "u_tex0"), 0);
    glUniform1i(glGetUniformLocation(prog, "u_tex1"), 1);

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ibo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    GLsizei st = (GLsizei)sizeof(GfxVertex);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, st, (void *)offsetof(GfxVertex, x));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, st, (void *)offsetof(GfxVertex, diffuse));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, st, (void *)offsetof(GfxVertex, specular));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, st, (void *)offsetof(GfxVertex, u0));
    static const uint8_t white[4] = { 255, 255, 255, 255 };
    glGenTextures(1, &white_tex);
    glBindTexture(GL_TEXTURE_2D, white_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    blt_init();
    GLenum err = glGetError();
    if (err) fprintf(stderr, "gfx_init: GL error %04x\n", err);
    return err ? -1 : 0;
}

const char *gfx_renderer_name(void) { return renderer_name; }

int gfx_texture_new(void)
{
    for (int i = 1; i < MAX_TEX; i++)
        if (!tex_used[i]) {
            tex_used[i] = 1;
            tex_w[i] = tex_h[i] = 0;
            glGenTextures(1, &textures[i]);
            return i;
        }
    fprintf(stderr, "gfx: out of textures\n");
    exit(1);
}

void gfx_texture_upload(int t, int w, int h, const uint8_t *rgba)
{
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textures[t]);
    if (tex_w[t] == w && tex_h[t] == h) {
        /* same size: replace the pixels, keep the storage */
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        tex_w[t] = w;
        tex_h[t] = h;
    }
    n_uploads++;
}

void gfx_texture_free(int t)
{
    if (t <= 0 || t >= MAX_TEX || !tex_used[t]) return;
    glDeleteTextures(1, &textures[t]);
    tex_used[t] = 0;
}

int gfx_target_new(int w, int h) { return gfx_target_new_fmt(w, h, GFX_FMT_RGBA8); }

int gfx_target_new_fmt(int w, int h, int fmt)
{
    if (n_rt >= MAX_RT) { fprintf(stderr, "gfx: out of render targets\n"); exit(1); }
    Target *t = &rts[n_rt];
    t->w = w;
    t->h = h;
    t->fmt = fmt;
    glGenTextures(1, &t->color);
    glBindTexture(GL_TEXTURE_2D, t->color);
    if (fmt == GFX_FMT_RGB565)
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB565, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
    else if (fmt == GFX_FMT_RGB555)
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5_A1, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    else
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glGenFramebuffers(1, &t->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->color, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "gfx: framebuffer incomplete\n");
        exit(1);
    }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    return n_rt++;
}

void gfx_target_clear(int rt, int x0, int y0, int x1, int y1, uint32_t argb)
{
    Target *t = &rts[rt];
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, t->w, t->h);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > t->w) x1 = t->w;
    if (y1 > t->h) y1 = t->h;
    if (x1 <= x0 || y1 <= y0) return;
    glEnable(GL_SCISSOR_TEST);
    glScissor(x0, y0, x1 - x0, y1 - y0); /* rows are stored top-down, so D3D y == GL row */
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor((float)((argb >> 16) & 255) / 255.f, (float)((argb >> 8) & 255) / 255.f, (float)(argb & 255) / 255.f, 1.f);
    if (t->fmt != GFX_FMT_RGBA8) glDisable(GL_DITHER); /* 16-bit fills round, they are not dithered */
    glClear(GL_COLOR_BUFFER_BIT);
    if (t->fmt != GFX_FMT_RGBA8) glEnable(GL_DITHER);
    glDisable(GL_SCISSOR_TEST);
}

void gfx_target_read(int rt, uint8_t *rgba)
{
    Target *t = &rts[rt];
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glReadPixels(0, 0, t->w, t->h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}

void gfx_target_write(int rt, const uint8_t *rgba)
{
    Target *t = &rts[rt];
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, t->color);
    if (t->fmt == GFX_FMT_RGB565) {
        /* an RGB565 texture takes RGB bytes, not RGBA (OpenGL ES 3.0, table 3.2) */
        size_t n = (size_t)t->w * (size_t)t->h;
        uint8_t *rgb = malloc(n * 3);
        for (size_t i = 0; i < n; i++) memcpy(rgb + 3 * i, rgba + 4 * i, 3);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t->w, t->h, GL_RGB, GL_UNSIGNED_BYTE, rgb);
        free(rgb);
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t->w, t->h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }
    n_uploads++;
}

/* ------------------------------------------------------------------ draw */
static GLenum blend_factor(int b, int is_src)
{
    switch (b) {
    case 1: return GL_ZERO;
    case 2: return GL_ONE;
    case 3: return GL_SRC_COLOR;
    case 4: return GL_ONE_MINUS_SRC_COLOR;
    case 5: return GL_SRC_ALPHA;
    case 6: return GL_ONE_MINUS_SRC_ALPHA;
    case 7: return GL_DST_ALPHA;
    case 8: return GL_ONE_MINUS_DST_ALPHA;
    case 9: return GL_DST_COLOR;
    case 10: return GL_ONE_MINUS_DST_COLOR;
    case 11: return is_src ? GL_SRC_ALPHA_SATURATE : GL_ONE;
    default: return is_src ? GL_ONE : GL_ZERO;
    }
}

static GLuint sampler_for(const GfxStage *s)
{
    for (int i = 0; i < n_samplers; i++)
        if (samplers[i].mag == s->magfilter && samplers[i].min == s->minfilter && samplers[i].u == s->addressu &&
            samplers[i].v == s->addressv)
            return samplers[i].s;
    if (n_samplers == 64) return samplers[0].s;
    Sampler *p = &samplers[n_samplers++];
    p->mag = s->magfilter;
    p->min = s->minfilter;
    p->u = s->addressu;
    p->v = s->addressv;
    glGenSamplers(1, &p->s);
    glSamplerParameteri(p->s, GL_TEXTURE_MAG_FILTER, s->magfilter == 2 ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(p->s, GL_TEXTURE_MIN_FILTER, s->minfilter == 2 ? GL_LINEAR : GL_NEAREST);
    GLenum wrap[5] = { GL_REPEAT, GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE };
    glSamplerParameteri(p->s, GL_TEXTURE_WRAP_S, wrap[s->addressu >= 0 && s->addressu <= 4 ? s->addressu : 0]);
    glSamplerParameteri(p->s, GL_TEXTURE_WRAP_T, wrap[s->addressv >= 0 && s->addressv <= 4 ? s->addressv : 0]);
    return p->s;
}

void gfx_draw(int rt, const GfxState *s, int prim, const GfxVertex *v, int nv, const uint16_t *idx, int ni)
{
    Target *t = &rts[rt];
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, t->w, t->h);
    glUseProgram(prog);
    glBindVertexArray(vao);
    glUniform2f(u_rt, (float)t->w, (float)t->h);
    int stage_on[2] = { s->st[0].colorop > 1, s->st[0].colorop > 1 && s->st[1].colorop > 1 };
    for (int i = 0; i < 2; i++) {
        const GfxStage *g = &s->st[i];
        int has = stage_on[i] && g->tex > 0 && tex_used[g->tex];
        glUniform4i(i ? u_s1a : u_s0a, stage_on[i] ? g->colorop : 1, g->carg1, g->carg2, g->alphaop);
        glUniform4i(i ? u_s1b : u_s0b, g->aarg1, g->aarg2, has, g->texcoord);
        glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        glBindTexture(GL_TEXTURE_2D, has ? textures[g->tex] : white_tex);
        glBindSampler((GLuint)i, has ? sampler_for(g) : 0);
    }
    glUniform4i(u_misc, s->specular_enable, s->alphatest_enable, s->alphafunc, s->alpharef);
    int dither = t->fmt != GFX_FMT_RGBA8 && s->dither_enable ? (t->fmt == GFX_FMT_RGB565 ? 1 : 2) : 0;
    glUniform1i(u_dither, dither);
    if (t->fmt != GFX_FMT_RGBA8) glDisable(GL_DITHER); /* only the shader's dither, not the driver's */
    glUniform4f(u_tfactor, (float)((s->tfactor >> 16) & 255) / 255.f, (float)((s->tfactor >> 8) & 255) / 255.f,
                (float)(s->tfactor & 255) / 255.f, (float)(s->tfactor >> 24) / 255.f);
    if (s->blend_enable) {
        GLenum sf, df;
        if (s->srcblend == 12) { sf = GL_SRC_ALPHA; df = GL_ONE_MINUS_SRC_ALPHA; }      /* BOTHSRCALPHA */
        else if (s->srcblend == 13) { sf = GL_ONE_MINUS_SRC_ALPHA; df = GL_SRC_ALPHA; } /* BOTHINVSRCALPHA */
        else { sf = blend_factor(s->srcblend, 1); df = blend_factor(s->destblend, 0); }
        glEnable(GL_BLEND);
        glBlendFunc(sf, df);
    } else {
        glDisable(GL_BLEND);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE); /* X8R8G8B8 target: alpha stays 1 */
    int x0 = s->vp_x, y0 = s->vp_y, x1 = s->vp_x + s->vp_w, y1 = s->vp_y + s->vp_h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > t->w) x1 = t->w;
    if (y1 > t->h) y1 = t->h;
    glEnable(GL_SCISSOR_TEST);
    glScissor(x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(GfxVertex) * (size_t)nv), v, GL_STREAM_DRAW);
    GLenum mode = prim == GFX_LINES ? GL_LINES : prim == GFX_POINTS ? GL_POINTS : prim == GFX_LINESTRIP ? GL_LINE_STRIP
                : prim == GFX_TRIANGLESTRIP ? GL_TRIANGLE_STRIP : prim == GFX_TRIANGLEFAN ? GL_TRIANGLE_FAN : GL_TRIANGLES;
    if (idx) {
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(2 * (size_t)ni), idx, GL_STREAM_DRAW);
        glDrawElements(mode, ni, GL_UNSIGNED_SHORT, 0);
    } else {
        glDrawArrays(mode, 0, nv);
    }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (t->fmt != GFX_FMT_RGBA8) glEnable(GL_DITHER);
    n_draws++;
    if (prim == GFX_TRIANGLES) n_tris += (unsigned long)(idx ? ni : nv) / 3;
}

/* Sharp bilinear (host_present_rect mode 2). The frame is first enlarged k times with nearest
 * into an RGBA8 renderbuffer, k = the scale rounded up, then shrunk to its final size with
 * bilinear. Every source pixel becomes an even block, and only the screen pixels where two
 * blocks meet mix them: nearest at a non-integer scale gives some pixels one screen pixel
 * more than their neighbours (uneven strokes in text), plain bilinear blurs everything. */
static GLuint pre_fbo, pre_rb;
static int pre_w, pre_h, pre_failed;

static int prescale_target(int w, int h)
{
    if (pre_failed) return 0;
    if (pre_fbo && pre_w == w && pre_h == h) return 1;
    if (!pre_fbo) {
        glGenFramebuffers(1, &pre_fbo);
        glGenRenderbuffers(1, &pre_rb);
    }
    glBindRenderbuffer(GL_RENDERBUFFER, pre_rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, pre_fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, pre_rb);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "gfx: no %dx%d buffer for sharp scaling; bilinear from here on\n", w, h);
        pre_failed = 1;
        return 0;
    }
    pre_w = w;
    pre_h = h;
    return 1;
}

/* Upscale (host_present_rect mode 3): one pass from the frame's texture to the screen. Each
 * screen pixel is the Catmull-Rom interpolation of the 4 x 4 frame pixels around it, then pushed
 * away from the middle of the local range [lo, hi] (each nearby pixel's 3 x 3 minimum and maximum,
 * interpolated bilinearly, so the result is continuous) by a gain that grows with the range: up
 * to 1 + 0.5 (scale - 1) across a strong edge, so an edge that crossed one frame pixel crosses in
 * about two screen pixels and curves stay smooth, and 1 across a gradient, where the value is only
 * kept within the range (no ringing). The game's anti-aliased text keeps its stroke widths and
 * loses its staircase. Adapted from UPSCALE_FS of the author's Fate/EXTRA reconstruction
 * (web/src/ies/gpu/webgl.mjs), there per texture with alpha at whole scales, here on the finished
 * frame at any scale; that project tried xBR level 2 first, which notched anti-aliased glyphs.
 * Compiled on first use: if it fails, the frame is presented with sharp bilinear (mode 2). */
static const char *UP_VS =
    "void main() {\n"
    "  vec2 p = vec2(float((gl_VertexID & 1) << 2), float((gl_VertexID & 2) << 1)) - 1.0;\n"
    "  gl_Position = vec4(p, 0.0, 1.0);\n"
    "}\n";
static const char *UP_FS =
    "precision highp float; precision highp int;\n"
    "uniform highp sampler2D u_src;\n" /* the frame, row 0 at the top */
    "uniform vec2 u_scale;\n"          /* screen pixels per frame pixel */
    "uniform vec4 u_rect;\n"           /* x, y, w, h of the frame on the screen (GL, y up) */
    "uniform float u_gain;\n"
    "out vec4 o_color;\n"
    "ivec2 n;\n"
    "vec3 px(ivec2 p) { return texelFetch(u_src, clamp(p, ivec2(0), n - 1), 0).rgb; }\n"
    "vec4 cr(float t) {\n" /* Catmull-Rom weights of pixels -1, 0, 1, 2 at t in [0, 1) */
    "  float t2 = t * t, t3 = t2 * t;\n"
    "  return vec4(-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0, -1.5 * t3 + 2.0 * t2 + 0.5 * t, 0.5 * t3 - 0.5 * t2);\n"
    "}\n"
    "void main() {\n"
    "  n = textureSize(u_src, 0);\n"
    "  vec2 d = gl_FragCoord.xy - u_rect.xy;\n"
    "  vec2 q = vec2(d.x, u_rect.w - d.y) / u_scale - 0.5;\n" /* frame pixels, centres at whole numbers */
    "  ivec2 b = ivec2(floor(q));\n"
    "  vec2 t = q - vec2(b);\n"
    "  vec3 c[16];\n"
    "  for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) c[j * 4 + i] = px(b + ivec2(i - 1, j - 1));\n"
    "  vec4 wx = cr(t.x), wy = cr(t.y);\n"
    "  vec3 v = vec3(0.0);\n"
    "  for (int j = 0; j < 4; j++) {\n"
    "    vec3 row = vec3(0.0);\n"
    "    for (int i = 0; i < 4; i++) row += wx[i] * c[j * 4 + i];\n"
    "    v += wy[j] * row;\n"
    "  }\n"
    "  vec3 mn[4], mx[4];\n" /* 3 x 3 minimum and maximum around the four nearest pixels */
    "  for (int m = 0; m < 4; m++) {\n"
    "    int cx = 1 + (m & 1), cy = 1 + (m >> 1);\n"
    "    vec3 a = c[cy * 4 + cx], z = a;\n"
    "    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) { vec3 e = c[(cy + j) * 4 + cx + i]; a = min(a, e); z = max(z, e); }\n"
    "    mn[m] = a; mx[m] = z;\n"
    "  }\n"
    "  vec3 lo = mix(mix(mn[0], mn[1], t.x), mix(mn[2], mn[3], t.x), t.y);\n"
    "  vec3 hi = mix(mix(mx[0], mx[1], t.x), mix(mx[2], mx[3], t.x), t.y), r = hi - lo;\n"
    "  float s = 0.5 * (u_scale.x + u_scale.y);\n"
    "  vec3 g = mix(vec3(1.0), vec3(1.0 + u_gain * (s - 1.0)), smoothstep(0.08, 0.35, r));\n"
    "  vec3 x = clamp((v - lo) / max(r, vec3(1e-5)), 0.0, 1.0);\n"
    "  o_color = vec4(lo + clamp((x - 0.5) * g + 0.5, 0.0, 1.0) * r, 1.0);\n"
    "}\n";
static GLuint up_prog, up_vao;
static GLint up_u_scale, up_u_rect, up_u_gain;
static int up_state; /* 0 not tried, 1 ready, -1 failed */

static GLuint try_compile(GLenum type, const char *body)
{
    const char *src[2] = { GLSL_VERSION, body };
    GLuint s = glCreateShader(type);
    glShaderSource(s, 2, src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (ok) return s;
    char log[4096];
    glGetShaderInfoLog(s, sizeof log, NULL, log);
    fprintf(stderr, "gfx: upscale shader did not compile; sharp bilinear instead:\n%s\n", log);
    glDeleteShader(s);
    return 0;
}

static int upscale_ready(void)
{
    if (up_state) return up_state > 0;
    up_state = -1;
    GLuint vs = try_compile(GL_VERTEX_SHADER, UP_VS), fs = vs ? try_compile(GL_FRAGMENT_SHADER, UP_FS) : 0;
    if (!fs) return 0;
    up_prog = glCreateProgram();
    glAttachShader(up_prog, vs);
    glAttachShader(up_prog, fs);
    glLinkProgram(up_prog);
    GLint ok = 0;
    glGetProgramiv(up_prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(up_prog, sizeof log, NULL, log);
        fprintf(stderr, "gfx: upscale program did not link; sharp bilinear instead:\n%s\n", log);
        return 0;
    }
    glUseProgram(up_prog);
    glUniform1i(glGetUniformLocation(up_prog, "u_src"), 0);
    up_u_scale = glGetUniformLocation(up_prog, "u_scale");
    up_u_rect = glGetUniformLocation(up_prog, "u_rect");
    up_u_gain = glGetUniformLocation(up_prog, "u_gain");
    glGenVertexArrays(1, &up_vao); /* no arrays: the vertices come from gl_VertexID */
    up_state = 1;
    return 1;
}

void gfx_present(int rt)
{
    Target *t = &rts[rt];
    int dw, dh;
    host_drawable_size(&dw, &dh);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, t->fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glViewport(0, 0, dw, dh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    /* where the frame goes (aspect-fit, or integer multiples; host_display.c), flipped
     * vertically (targets are stored top row first); mode 0 nearest, 1 bilinear, 2 sharp
     * bilinear, 3 upscale */
    int x, y, w, h, mode;
    host_present_rect(t->w, t->h, dw, dh, &x, &y, &w, &h, &mode);
    if (mode == 3) {
        if (w <= t->w || h <= t->h) mode = w == t->w && h == t->h ? 0 : 1; /* not larger than the frame */
        else if (upscale_ready()) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(x, y, w, h);
            glDisable(GL_BLEND);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glUseProgram(up_prog);
            glBindVertexArray(up_vao);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, t->color);
            glBindSampler(0, 0);
            glUniform2f(up_u_scale, (float)w / (float)t->w, (float)h / (float)t->h);
            glUniform4f(up_u_rect, (float)x, (float)y, (float)w, (float)h);
            glUniform1f(up_u_gain, 0.5f);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            return;
        } else mode = 2;
    }
    if (mode == 2) {
        int k = (w + t->w - 1) / t->w, ky = (h + t->h - 1) / t->h;
        if (ky > k) k = ky;
        static GLint max_rb;
        if (!max_rb) glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &max_rb);
        while (k > 1 && (t->w * k > max_rb || t->h * k > max_rb)) k--;
        if (w == t->w * k && h == t->h * k) mode = 0; /* a whole multiple: nearest is exact */
        else if (k <= 1) mode = 1;                    /* not larger than the frame */
        else if (prescale_target(t->w * k, t->h * k)) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, t->fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, pre_fbo);
            glBlitFramebuffer(0, 0, t->w, t->h, 0, 0, pre_w, pre_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, pre_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            glBlitFramebuffer(0, 0, pre_w, pre_h, x, y + h, x + w, y, GL_COLOR_BUFFER_BIT, GL_LINEAR);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return;
        } else mode = 1;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, t->fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    }
    glBlitFramebuffer(0, 0, t->w, t->h, x, y + h, x + w, y, GL_COLOR_BUFFER_BIT, mode ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* ------------------------------------------------------------------ keyed copies */
/* A DirectDraw Blt from a surface held on the CPU into a render target, done on the GPU
 * (hle_ddraw.c, blt_on_gpu). The source comes as an RGBA8 texture whose alpha says which
 * texels to copy (255) and which the colour key skips (0). The copy goes texel for texel
 * (texelFetch at the destination pixel plus an offset: no filtering, no blending), and the
 * copied pixels get alpha 1, like everything else in an X8R8G8B8 target. It replaces reading
 * the whole target back, copying on the CPU and uploading it again. */
static const char *BLT_FS =
    "precision highp float; precision highp int;\n"
    "uniform highp sampler2D u_src;\n"
    "uniform ivec2 u_off;\n" /* source texel = destination pixel + u_off (both rows top-down) */
    "out vec4 o_color;\n"
    "void main() {\n"
    "  vec4 c = texelFetch(u_src, ivec2(gl_FragCoord.xy) + u_off, 0);\n"
    "  if (c.a < 0.5) discard;\n"
    "  o_color = vec4(c.rgb, 1.0);\n"
    "}\n";
static GLuint blt_prog, blt_vao;
static GLint blt_u_off;
static unsigned long n_blts;

/* Made at start-up (gfx_init), not at the first copy. */
static void blt_init(void)
{
    GLuint vs = compile(GL_VERTEX_SHADER, UP_VS), fs = compile(GL_FRAGMENT_SHADER, BLT_FS);
    blt_prog = glCreateProgram();
    glAttachShader(blt_prog, vs);
    glAttachShader(blt_prog, fs);
    glLinkProgram(blt_prog);
    GLint ok = 0;
    glGetProgramiv(blt_prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(blt_prog, sizeof log, NULL, log);
        fprintf(stderr, "copy program link failed:\n%s\n", log);
        exit(1);
    }
    glUseProgram(blt_prog);
    glUniform1i(glGetUniformLocation(blt_prog, "u_src"), 0);
    blt_u_off = glGetUniformLocation(blt_prog, "u_off");
    glGenVertexArrays(1, &blt_vao); /* no arrays: the vertices come from gl_VertexID */
}

void gfx_target_blit_keyed(int rt, int tex, int sx, int sy, int dx, int dy, int w, int h)
{
    Target *t = &rts[rt];
    if (!blt_prog) blt_init();
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, t->w, t->h);
    glUseProgram(blt_prog);
    glBindVertexArray(blt_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textures[tex]);
    glBindSampler(0, 0);
    glUniform2i(blt_u_off, sx - dx, sy - dy);
    glDisable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    glScissor(dx, dy, w, h); /* rows are stored top-down, so D3D y == GL row */
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_SCISSOR_TEST);
    n_blts++;
}

unsigned long gfx_blit_count(void) { return n_blts; }

void gfx_stats(unsigned long *d, unsigned long *tr, unsigned long *u)
{
    *d = n_draws;
    *tr = n_tris;
    *u = n_uploads;
}
