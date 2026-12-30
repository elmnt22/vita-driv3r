/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* d3d9gl_dev.c - IDirect3DDevice9 on OpenGL 2.1.
 *
 * Rendering always goes to framebuffer objects (the back buffer is a texture)
 * with clip-space y flipped, so row 0 of every GL image is the top row of the
 * D3D image: textures uploaded from LockRect, render targets, and viewport and
 * scissor rectangles all keep D3D's orientation. Present draws the back
 * buffer to the window the right way up. */
#include "../runtime/front_thread.h"
#include "rbcount.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d9gl_int.h"
#ifdef __vita__
int sceGxmTransferFinish(void);   /* psp2/gxm.h */
#endif

#define GL_HALF_FLOAT 0x140B
#define GL_SRC_ALPHA_SATURATE_ 0x0308
#ifndef GL_CLAMP_TO_BORDER      /* vitaGL: no border colour, nor a constant blend colour */
#define GL_CLAMP_TO_BORDER GL_CLAMP_TO_EDGE
#endif
#ifndef GL_CONSTANT_COLOR
#define GL_CONSTANT_COLOR GL_ONE
#define GL_ONE_MINUS_CONSTANT_COLOR GL_ZERO
#define D3D9GL_NO_BLEND_COLOR
#endif

static gl9_map g_shaders;    /* variant key -> gl9_shsrc */
static gl9_map g_programs;   /* (vs gl9_shsrc, ps gl9_shsrc) -> gl9_prog */
/* A shader variant: its GLSL, compiled only when a program that uses it is
 * not in the program cache (program_find) */
typedef struct gl9_shsrc {
    char* text;        /* the defines and the source */
    uint32_t hash;     /* FNV-1a of text */
    GLenum type;
    GLuint sh[3];      /* 0 until compiled; [1] a pixel shader at half precision (g_ps_half), [2] a vertex shader compiled precisely */
    int failed;        /* bit m: in compile mode m (ps_mode) */
} gl9_shsrc;

/* D3D9GL_PS_HALF: pixel shaders at half precision (vitaGL's "fast precision"),
 * vertex shaders always at full (world positions, skinning). The GPU's
 * fragment maths at twice the rate: the boat's water spray left the GPU
 * 40-120 ms behind (user run of 2026-11-03). 0 full, 1 half, 2 half with both
 * sets prepared at boot and Select+Left switching between them (an A/B).
 * gl9_ps_half_want is the switch's, g_ps_half the worker's. */
static int g_ps_half;
volatile int gl9_ps_half_want = -1;
int gl9_ps_half_ab;
/* the compiler's options for a shader (gl_vita.c glwin_shader_half): 2 = a
 * vertex shader compiled precisely */
static int ps_mode(GLenum type) {
#ifdef __vita__
    if (type == GL_VERTEX_SHADER && glwin_vs_precise()) return 2;
#endif
    return type == GL_FRAGMENT_SHADER ? g_ps_half : 0;
}
static gl9_map g_fbos;       /* attachments -> framebuffer object */

gl9_perf g9_perf;
#ifdef _WIN32
int64_t gl9_ticks(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
double gl9_ms(int64_t ticks) {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    return ticks * 1000.0 / f.QuadPart;
}
#else
#include <psp2/kernel/processmgr.h>
int64_t gl9_ticks(void) { return (int64_t)sceKernelGetProcessTimeWide(); }   /* microseconds */
double gl9_ms(int64_t ticks) { return ticks / 1000.0; }
#endif

static float dw2f(DWORD v) { float f; memcpy(&f, &v, 4); return f; }
static DWORD f2dw(float f) { DWORD v; memcpy(&v, &f, 4); return v; }

static void check_thread(gl9_dev* dev, const char* where) {
    static int once;
    static unsigned n;   /* every 256th call: pthread_self may be a system call on the Vita */
    if ((n++ & 255) == 0 && gl9_thread_id() != dev->gl_thread && !once++)
        D3D9GL_LOG("%s called on thread %lu, the GL context is on %lu\n", where, gl9_thread_id(), dev->gl_thread);
}

/* ---- state defaults ---- */
static void reset_state(gl9_dev* dev) {
    DWORD* rs = dev->rs;
    memset(rs, 0, sizeof dev->rs);
    rs[D3DRS_ZENABLE] = dev->pp.EnableAutoDepthStencil ? D3DZB_TRUE : D3DZB_FALSE;
    rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    rs[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    rs[D3DRS_ZWRITEENABLE] = TRUE;
    rs[D3DRS_LASTPIXEL] = TRUE;
    rs[D3DRS_SRCBLEND] = D3DBLEND_ONE;
    rs[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    rs[D3DRS_CULLMODE] = D3DCULL_CCW;
    rs[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
    rs[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_FOGEND] = f2dw(1.0f);
    rs[D3DRS_FOGDENSITY] = f2dw(1.0f);
    rs[D3DRS_STENCILFAIL] = rs[D3DRS_STENCILZFAIL] = rs[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    rs[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_STENCILMASK] = rs[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFF;
    rs[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFF;
    rs[D3DRS_CLIPPING] = TRUE;
    rs[D3DRS_LIGHTING] = TRUE;
    rs[D3DRS_COLORVERTEX] = TRUE;
    rs[D3DRS_LOCALVIEWER] = TRUE;
    rs[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
    rs[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    rs[D3DRS_POINTSIZE] = rs[D3DRS_POINTSIZE_MIN] = rs[D3DRS_POINTSCALE_A] = f2dw(1.0f);
    rs[D3DRS_POINTSIZE_MAX] = f2dw(64.0f);
    rs[D3DRS_MULTISAMPLEANTIALIAS] = TRUE;
    rs[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFF;
    rs[D3DRS_COLORWRITEENABLE] = rs[D3DRS_COLORWRITEENABLE1] = rs[D3DRS_COLORWRITEENABLE2] =
        rs[D3DRS_COLORWRITEENABLE3] = 0xF;
    rs[D3DRS_BLENDOP] = rs[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;
    rs[D3DRS_POSITIONDEGREE] = D3DDEGREE_CUBIC;
    rs[D3DRS_NORMALDEGREE] = D3DDEGREE_LINEAR;
    rs[D3DRS_MINTESSELLATIONLEVEL] = rs[D3DRS_MAXTESSELLATIONLEVEL] = f2dw(1.0f);
    rs[D3DRS_CCW_STENCILFAIL] = rs[D3DRS_CCW_STENCILZFAIL] = rs[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
    rs[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_BLENDFACTOR] = 0xFFFFFFFF;
    rs[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
    rs[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;
    for (int i = 0; i < 8; i++) {
        DWORD* t = dev->tss[i];
        memset(t, 0, sizeof dev->tss[i]);
        t[D3DTSS_COLOROP] = i ? D3DTOP_DISABLE : D3DTOP_MODULATE;
        t[D3DTSS_ALPHAOP] = i ? D3DTOP_DISABLE : D3DTOP_SELECTARG1;
        t[D3DTSS_COLORARG1] = t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        t[D3DTSS_COLORARG2] = t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        t[D3DTSS_TEXCOORDINDEX] = i;
        t[D3DTSS_COLORARG0] = t[D3DTSS_ALPHAARG0] = t[D3DTSS_RESULTARG] = D3DTA_CURRENT;
    }
    for (int s = 0; s < 16; s++) {
        DWORD* t = dev->ss[s];
        dev->tex_ser++;
        memset(t, 0, sizeof dev->ss[s]);
        t[D3DSAMP_ADDRESSU] = t[D3DSAMP_ADDRESSV] = t[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
        t[D3DSAMP_MAGFILTER] = t[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
        t[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
        t[D3DSAMP_MAXANISOTROPY] = 1;
    }
    for (int i = 0; i < 512; i++) {
        memset(&dev->xf[i], 0, sizeof dev->xf[i]);
        dev->xf[i]._11 = dev->xf[i]._22 = dev->xf[i]._33 = dev->xf[i]._44 = 1.0f;
    }
    dev->vp.X = dev->vp.Y = 0;
    dev->vp.Width = dev->backbuf ? dev->backbuf->w : 0;
    dev->vp.Height = dev->backbuf ? dev->backbuf->h : 0;
    dev->vp.MinZ = 0.0f;
    dev->vp.MaxZ = 1.0f;
    dev->state_dirty = 1;
    dev->prog_serial++;
    dev->lay_serial++;
    dev->fix_serial++;
    dev->vsc_serial++;
    dev->psc_serial++;
    for (int i = 0; i < 256; i++) dev->vsc_at[i] = dev->vsc_serial;
    for (int i = 0; i < 32; i++) dev->psc_at[i] = dev->psc_serial;
    for (int i = 0; i < 16; i++) dev->vsc_blk[i] = dev->vsc_serial;
    for (int i = 0; i < 2; i++) dev->psc_blk[i] = dev->psc_serial;
}

/* ---- Set calls, shared by the methods and by state block Apply ---- */
enum { SB_RS = 1, SB_TSS, SB_SS, SB_TEX, SB_VS, SB_PS, SB_DECL, SB_STREAM, SB_IB, SB_VSC, SB_PSC, SB_XF, SB_VP };

/* D3D9GL_DEFER=1: the device's draws on glq's worker. The game's device
 * (gl9_front) keeps all its state, for the Get calls and fx.c, and records
 * each change into glq's ring, where it sits in order with the GL calls the
 * game's thread still makes (buffer writes, texture uploads). The worker
 * replays the changes on a copy (g_back) through the same setters, and the
 * draws through the same methods, whose GL calls it then makes directly.
 * An object in a recorded change holds a reference until the worker has
 * taken it, so nothing the worker will still bind is freed. */
#ifdef _WIN32   /* no glq on the PC: never deferred */
typedef void (*glq_fn)(const uint32_t* a);
static uint32_t* glq_call(glq_fn fn, uint32_t nw) { (void)fn, (void)nw; abort(); }
static void glq_call_end(uint32_t nw) { (void)nw; }
#define glq_sync() ((void)0)
#endif
gl9_dev* gl9_front;
static gl9_dev* g_back;
#define P2U(p) ((uint32_t)(uintptr_t)(p))
#define U2P(u) ((void*)(uintptr_t)(u))
static void cflush(gl9_dev* dev);
gl9_dev* gl9_gl(gl9_dev* dev) {
    if (dev && dev == gl9_front) { cflush(dev); glq_sync(); return g_back; }
    return dev;
}
static uint32_t g_glerr_seen;   /* the worker's last GL error read (dv_Present) */
static void r_glerr(const uint32_t* a) {
    (void)a;
    GLenum e = glGetError();
    if (e) __atomic_store_n(&g_glerr_seen, (uint32_t)e, __ATOMIC_RELEASE);
}
static inline void rec_ref(void* p) { if (p) gl9_addref(p); }
static inline void unref(uint32_t p) { if (p) gl9_release(U2P(p)); }
static inline void rec3(glq_fn fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    uint32_t* a = glq_call(fn, 3);
    a[0] = a0, a[1] = a1, a[2] = a2;
    glq_call_end(3);
}
static inline void rec4(glq_fn fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    uint32_t* a = glq_call(fn, 4);
    a[0] = a0, a[1] = a1, a[2] = a2, a[3] = a3;
    glq_call_end(4);
}
static void rec_words(glq_fn fn, uint32_t a0, uint32_t a1, const void* v, uint32_t nw) {
    uint32_t* a = glq_call(fn, 2 + nw);
    a[0] = a0, a[1] = a1;
    memcpy(a + 2, v, nw * 4);
    glq_call_end(2 + nw);
}
/* D3D9GL_CONSTPACK (default on): the front's shader constants go with the
 * next draw (or gl9_gl) as one record, not one record a Set call. The set
 * registers are marked in vsc_dirty/psc_dirty and their values read from the
 * front's copy then, so a register set twice goes once. 0: a record a call. */
static int g_cpack = -1;
static int cpack_on(void) {
    if (g_cpack < 0) g_cpack = !getenv("D3D9GL_CONSTPACK") || atoi(getenv("D3D9GL_CONSTPACK"));
    return g_cpack;
}
static inline void dirty_mark(uint32_t* m, UINT r, UINT n) {
    while (n) {
        UINT b = r & 31, k = n < 32 - b ? n : 32 - b;
        m[r >> 5] |= (k == 32 ? ~0u : ((1u << k) - 1u)) << b;
        r += k, n -= k;
    }
}
static inline int cdirty(const gl9_dev* dev) {
    return (dev->psc_dirty | dev->vsc_dirty[0] | dev->vsc_dirty[1] | dev->vsc_dirty[2] | dev->vsc_dirty[3]
            | dev->vsc_dirty[4] | dev->vsc_dirty[5] | dev->vsc_dirty[6] | dev->vsc_dirty[7]) != 0;
}
/* the registers' new values, as the setters store them (no compare: the front compared) */
static void vsc_put(gl9_dev* dev, UINT r, UINT n, const float* v) {
    memcpy(dev->vsc[r], v, n * 16);
    dev->vsc_serial++;
    for (UINT i = 0; i < n; i++) dev->vsc_at[r + i] = dev->vsc_serial;
    for (UINT b = r >> 4; b <= (r + n - 1) >> 4; b++) dev->vsc_blk[b] = dev->vsc_serial;
}
static void psc_put(gl9_dev* dev, UINT r, UINT n, const float* v) {
    memcpy(dev->psc[r], v, n * 16);
    dev->psc_serial++;
    for (UINT i = 0; i < n; i++) dev->psc_at[r + i] = dev->psc_serial;
    for (UINT b = r >> 4; b <= (r + n - 1) >> 4; b++) dev->psc_blk[b] = dev->psc_serial;
}
/* the dirty registers as runs (first << 16 | count), VS then PS, and the
 * words the record takes: one for the counts, one a run, four a register */
typedef struct { uint16_t nv, np; uint32_t run[160]; uint32_t words; } cruns;
static void runs_of(const uint32_t* m, int nwords, uint32_t* out, uint16_t* nout, uint32_t* words) {
    int cnt = 0;
    for (int w = 0; w < nwords; w++) {
        uint32_t bits = m[w];
        while (bits) {
            int b = __builtin_ctz(bits);
            uint32_t rest = ~(bits >> b);
            int len = rest ? __builtin_ctz(rest) : 32 - b;
            uint32_t r = (uint32_t)(w * 32 + b);
            /* a run going on from the last word joins its last run */
            if (cnt && (out[cnt - 1] >> 16) + (out[cnt - 1] & 0xFFFF) == r) out[cnt - 1] += (uint32_t)len;
            else out[cnt++] = r << 16 | (uint32_t)len;
            *words += 4u * (uint32_t)len;
            bits = b + len >= 32 ? 0 : bits & ~(((1u << len) - 1u) << b);
        }
    }
    *nout = (uint16_t)cnt;
}
static int cruns_get(gl9_dev* dev, cruns* c) {
    c->words = 0;
    runs_of(dev->vsc_dirty, 8, c->run, &c->nv, &c->words);
    runs_of(&dev->psc_dirty, 1, c->run + c->nv, &c->np, &c->words);
    c->words += 1u + c->nv + c->np;
    return c->nv + c->np;
}
/* the record's words at a: the counts, then each run's header and values */
static void cruns_put(gl9_dev* dev, const cruns* c, uint32_t* a) {
    *a++ = (uint32_t)c->nv | (uint32_t)c->np << 16;
    for (int i = 0; i < c->nv + c->np; i++) {
        uint32_t r = c->run[i] >> 16, n = c->run[i] & 0xFFFF;
        *a++ = c->run[i];
        memcpy(a, i < c->nv ? dev->vsc[r] : dev->psc[r], n * 16);
        a += 4 * n;
    }
    memset(dev->vsc_dirty, 0, sizeof dev->vsc_dirty), dev->psc_dirty = 0;
}
/* the worker's side */
static void cruns_apply(gl9_dev* dev, const uint32_t* a) {
    uint32_t nv = *a & 0xFFFF, np = *a >> 16;
    a++;
    for (uint32_t i = 0; i < nv + np; i++) {
        uint32_t r = *a >> 16, n = *a & 0xFFFF;
        a++;
        if (i < nv) vsc_put(dev, r, n, (const float*)a);
        else psc_put(dev, r, n, (const float*)a);
        a += 4 * n;
    }
}
static void r_consts(const uint32_t* a) { cruns_apply(g_back, a); }
/* D3D9GL_CPACK_CHECK=1: after each draw the worker's constants hashed against the front's */
static uint32_t chash(const gl9_dev* dev) {
    const uint32_t* w = (const uint32_t*)dev->vsc;
    uint32_t h = 2166136261u;
    for (int i = 0; i < 256 * 4; i++) h = (h ^ w[i]) * 16777619u;
    w = (const uint32_t*)dev->psc;
    for (int i = 0; i < 32 * 4; i++) h = (h ^ w[i]) * 16777619u;
    return h;
}
static void r_chk(const uint32_t* a) {
    static uint32_t n, bad;
    if (chash(g_back) != a[0] && bad++ < 20) D3D9GL_LOG("cpack check: draw %u, constants differ%c", n, 10);
    if (++n % 200000 == 0) D3D9GL_LOG("cpack check: %u draws, %u differ%c", n, bad, 10);
}
static int cchk_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("D3D9GL_CPACK_CHECK") && atoi(getenv("D3D9GL_CPACK_CHECK"));
    return on;
}
/* the front's pending constants into the ring now, before anything reads g_back's */
static void cflush(gl9_dev* dev) {
    if (!cdirty(dev)) return;
    cruns c;
    cruns_get(dev, &c);
    uint32_t* a = glq_call(r_consts, c.words);
    cruns_put(dev, &c, a);
    glq_call_end(c.words);
}
static void set_shader(gl9_dev* dev, gl9_shader** slot, gl9_shader* s);
static void set_decl(gl9_dev* dev, gl9_decl* d);
static void set_stream(gl9_dev* dev, UINT i, gl9_buf* vb, UINT off, UINT stride);
static void set_indices(gl9_dev* dev, gl9_buf* ib);
static void r_rs(const uint32_t* a) { gl9_set_rs(g_back, a[0], a[1]); }
static void r_tss(const uint32_t* a) { gl9_set_tss(g_back, a[0], a[1], a[2]); }
static void r_ss(const uint32_t* a) { gl9_set_ss(g_back, a[0], a[1], a[2]); }
static void r_tex(const uint32_t* a) { gl9_set_texture(g_back, a[0], (gl9_tex*)U2P(a[1])); unref(a[1]); }
static void r_shader(const uint32_t* a) {
    set_shader(g_back, a[0] ? &g_back->ps : &g_back->vs, (gl9_shader*)U2P(a[1]));
    unref(a[1]);
}
static void r_decl(const uint32_t* a) { set_decl(g_back, (gl9_decl*)U2P(a[0])); unref(a[0]); }
static void r_stream(const uint32_t* a) { set_stream(g_back, a[0], (gl9_buf*)U2P(a[1]), a[2], a[3]); unref(a[1]); }
static void r_ib(const uint32_t* a) { set_indices(g_back, (gl9_buf*)U2P(a[0])); unref(a[0]); }
static void r_vsc(const uint32_t* a);
static void r_psc(const uint32_t* a);
static void r_xf(const uint32_t* a);
static void r_vp(const uint32_t* a);
static void r_mulxf(const uint32_t* a);
static void r_scissor(const uint32_t* a);
static void r_rt(const uint32_t* a);
static void r_ds(const uint32_t* a);
static void r_clear(const uint32_t* a);
static void r_fill(const uint32_t* a);
static void r_stretch(const uint32_t* a);

void gl9_set_rs(gl9_dev* dev, DWORD st, DWORD v) {
    if (st >= 256) return;
    if (dev == gl9_front) rec3(r_rs, st, v, 0);
    dev->rs[st] = v;
    dev->state_dirty = 1;
    if (st == D3DRS_ALPHAREF || st == D3DRS_FOGCOLOR || st == D3DRS_TEXTUREFACTOR) dev->fix_serial++;
    if (st == D3DRS_FOGENABLE || st == D3DRS_FOGTABLEMODE || st == D3DRS_ALPHATESTENABLE || st == D3DRS_ALPHAFUNC ||
        st == D3DRS_LIGHTING || st == D3DRS_SPECULARENABLE)
        dev->prog_serial++;
}
void gl9_set_tss(gl9_dev* dev, DWORD stage, DWORD t, DWORD v) {
    if (stage < 8 && t < 33 && dev->tss[stage][t] != v) {
        dev->tss[stage][t] = v, dev->prog_serial++;
        if (dev == gl9_front) rec3(r_tss, stage, t, v);
    }
}
uint32_t g9_tex_serial = 1;
void gl9_set_ss(gl9_dev* dev, DWORD smp, DWORD t, DWORD v) {
    if (smp < 16 && t < 14 && dev->ss[smp][t] != v) {
        dev->ss[smp][t] = v, dev->tex_ser++;
        if (dev == gl9_front) rec3(r_ss, smp, t, v);
    }
}
void gl9_set_texture(gl9_dev* dev, DWORD smp, gl9_tex* t) {
    if (smp >= 16) return;
    if (dev == gl9_front) rec_ref(t), rec3(r_tex, smp, P2U(t), 0);
    if ((dev->tex[smp] && dev->tex[smp]->cube) != (t && t->cube)) dev->prog_serial++;   /* all program() reads of it */
    if (t) gl9_addref(t);
    if (dev->tex[smp]) gl9_release(dev->tex[smp]);
    dev->tex[smp] = t;
    dev->tex_ser++;
}
static void set_shader(gl9_dev* dev, gl9_shader** slot, gl9_shader* s) {
    if (dev == gl9_front) rec_ref(s), rec3(r_shader, slot == &dev->ps, P2U(s), 0);
    if (s) gl9_addref(s);
    if (*slot) gl9_release(*slot);
    *slot = s;
    dev->prog_serial++;
    if (slot == &dev->vs) dev->lay_serial++;
}
static void set_decl(gl9_dev* dev, gl9_decl* d) {
    if (dev == gl9_front) rec_ref(d), rec3(r_decl, P2U(d), 0, 0);
    if (d) gl9_addref(d);
    if (dev->decl) gl9_release(dev->decl);
    dev->decl = d;
    dev->prog_serial++;
    dev->lay_serial++;
}
uint32_t g9_attr_serial = 1;
static void set_stream(gl9_dev* dev, UINT i, gl9_buf* vb, UINT off, UINT stride) {
    if (i >= 16) return;
    if (vb && (int)i >= dev->st_hi) dev->st_hi = (int)i + 1;
    if (dev->st[i].vb != vb || dev->st[i].off != off || dev->st[i].stride != stride) {
        dev->attr_ser++;
        if (dev == gl9_front) rec_ref(vb), rec4(r_stream, i, P2U(vb), off, stride);
    }
    if ((gl9_pd & PD_SHARE) && dev->st[i].vb == vb) { dev->st[i].off = off, dev->st[i].stride = stride; return; }   /* its reference held already */
    if (vb) gl9_addref(vb);
    if (dev->st[i].vb) gl9_release(dev->st[i].vb);
    dev->st[i].vb = vb;
    dev->st[i].off = off;
    dev->st[i].stride = stride;
}
static void set_indices(gl9_dev* dev, gl9_buf* ib) {
    if (dev == gl9_front) rec_ref(ib), rec3(r_ib, P2U(ib), 0, 0);
    if (ib) gl9_addref(ib);
    if (dev->ib) gl9_release(dev->ib);
    dev->ib = ib;
}

void gl9_sb_apply(gl9_sb* sb) {
    gl9_dev* dev = sb->o.dev;
    for (int i = 0; i < sb->n; i++) {
        gl9_sbop* op = &sb->ops[i];
        switch (op->what) {
        case SB_RS: gl9_set_rs(dev, op->a, op->v[0]); break;
        case SB_TSS: gl9_set_tss(dev, op->a, op->b, op->v[0]); break;
        case SB_SS: gl9_set_ss(dev, op->a, op->b, op->v[0]); break;
        case SB_TEX: gl9_set_texture(dev, op->a, (gl9_tex*)op->p); break;
        case SB_VS: set_shader(dev, &dev->vs, (gl9_shader*)op->p); break;
        case SB_PS: set_shader(dev, &dev->ps, (gl9_shader*)op->p); break;
        case SB_DECL: set_decl(dev, (gl9_decl*)op->p); break;
        case SB_STREAM: set_stream(dev, op->a, (gl9_buf*)op->p, op->v[0], op->v[1]); break;
        case SB_IB: set_indices(dev, (gl9_buf*)op->p); break;
        case SB_VSC: memcpy(dev->vsc[op->a], op->v, 16); dev->vsc_at[op->a] = dev->vsc_blk[op->a >> 4] = ++dev->vsc_serial; break;
        case SB_PSC: memcpy(dev->psc[op->a], op->v, 16); dev->psc_at[op->a] = dev->psc_blk[op->a >> 4] = ++dev->psc_serial; break;
        case SB_XF: memcpy(&dev->xf[op->a], op->v, 64); dev->fix_serial++; break;
        case SB_VP: memcpy(&dev->vp, op->v, sizeof dev->vp); dev->fix_serial++; dev->prog_serial++; dev->state_dirty = 1; break;
        }
        if (dev == gl9_front)   /* the rest recorded by their setters */
            switch (op->what) {
            case SB_VSC: rec_words(r_vsc, op->a, 1, op->v, 4); break;
            case SB_PSC: rec_words(r_psc, op->a, 1, op->v, 4); break;
            case SB_XF: rec_words(r_xf, op->a, 0, op->v, 16); break;
            case SB_VP: rec_words(r_vp, 0, 0, op->v, sizeof dev->vp / 4); break;
            }
    }
}
void gl9_sb_capture(gl9_sb* sb) {
    gl9_dev* dev = sb->o.dev;
    for (int i = 0; i < sb->n; i++) {
        gl9_sbop* op = &sb->ops[i];
        void* p = NULL;
        switch (op->what) {
        case SB_RS: op->v[0] = dev->rs[op->a]; continue;
        case SB_TSS: op->v[0] = dev->tss[op->a][op->b]; continue;
        case SB_SS: op->v[0] = dev->ss[op->a][op->b]; continue;
        case SB_VSC: memcpy(op->v, dev->vsc[op->a], 16); continue;
        case SB_PSC: memcpy(op->v, dev->psc[op->a], 16); continue;
        case SB_XF: memcpy(op->v, &dev->xf[op->a], 64); continue;
        case SB_VP: memcpy(op->v, &dev->vp, sizeof dev->vp); continue;
        case SB_STREAM: op->v[0] = dev->st[op->a].off; op->v[1] = dev->st[op->a].stride; p = dev->st[op->a].vb; break;
        case SB_TEX: p = dev->tex[op->a]; break;
        case SB_VS: p = dev->vs; break;
        case SB_PS: p = dev->ps; break;
        case SB_DECL: p = dev->decl; break;
        case SB_IB: p = dev->ib; break;
        }
        if (p) gl9_addref(p);
        if (op->p) gl9_release(op->p);
        op->p = p;
    }
}

/* ---- textures and samplers ---- */
/* Leaves unit active even when tex was bound there already: uploads and
 * glTexParameter go to the active unit's texture. */
static void bind_unit(gl9_dev* dev, int unit, GLenum target, GLuint tex) {
    if (dev->active_unit != unit) { glActiveTexture(GL_TEXTURE0 + unit); dev->active_unit = unit; }
    if (dev->unit_tex[unit] == tex && dev->unit_target[unit] == target) return;
    if (dev->unit_target[unit] && dev->unit_target[unit] != target) glBindTexture(dev->unit_target[unit], 0);
    glBindTexture(target, tex);
    dev->unit_tex[unit] = tex;
    dev->unit_target[unit] = target;
    dev->tex_ser++;   /* a binding a draw's texture pass may have made is gone */
}
/* What a stage with no texture samples: opaque white, so the game's
 * untextured quads (menu dimmers, fades) come out in their vertex colour.
 * Texture 0 was bound before, and on the Vita that sampled whatever vitaGL
 * left in it: the font atlas, full screen, behind dialogs. */
static GLuint white_tex(gl9_dev* dev, int unit) {
    static GLuint white;
    if (!white) {
        static const unsigned char px[4] = { 255, 255, 255, 255 };
        glGenTextures(1, &white);
        bind_unit(dev, unit, GL_TEXTURE_2D, white);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    return white;
}
void gl9_bind_tex_for_upload(gl9_dev* dev, gl9_tex* t) {
    bind_unit(dev, 0, t->cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D, t->gl);
#ifdef __vita__
    /* a Miami load crashed in vitaGL on a garbage texture binding; the cache
     * still goes stale now and then (3 repairs in run 359), so check the real one */
    GLint unit = -1, bound = -1;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    glGetIntegerv(t->cube ? GL_TEXTURE_BINDING_CUBE_MAP : GL_TEXTURE_BINDING_2D, &bound);
    if (unit != GL_TEXTURE0 || bound != (GLint)t->gl || !t->gl || t->gl >= 16384) {
        fprintf(stderr, "[d3d9gl] upload binding: unit 0x%X bound %d, want %u (tex %p, cached unit %d tex %u)\n",
                (unsigned)unit, (int)bound, t->gl, (void*)t, dev->active_unit, dev->unit_tex[0]);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(t->cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D, t->gl);
        dev->active_unit = 0, dev->unit_tex[0] = t->gl, dev->unit_target[0] = t->cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
        dev->tex_ser++;
    }
#endif
}

static int g_lr_line;   /* where the pass was last closed (D3D9GL_SPRAY_LOG=2) */
#define lr_end(d) (g_lr_line = __LINE__, lr_end_(d))
static void lr_end_(gl9_dev* dev);   /* the spray's small pass laid over the scene, if it is on (D3D9GL_SPRAY_LR) */
/* GL names get reused after deletion, so drop what we cached about them:
 * unit bindings, and (for render targets) every cached framebuffer. */
void gl9_forget(gl9_dev* dev, GLuint tex, int fbos) {
    if (!dev) return;
    dev = gl9_gl(dev);
    for (int u = 0; u < 16; u++)
        if (dev->unit_tex[u] == tex) dev->unit_tex[u] = 0, dev->unit_target[u] = 0;
    if (!fbos || !g_fbos.e) return;
    lr_end(dev);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    for (uint32_t i = 0; i < g_fbos.cap; i++)
        if (g_fbos.e[i].v) { GLuint f = (GLuint)(uintptr_t)g_fbos.e[i].v; glDeleteFramebuffers(1, &f); }
    free(g_fbos.e);
    memset(&g_fbos, 0, sizeof g_fbos);
    dev->fbo_bound = 0;
    dev->rt_dirty = 1;
}

/* Send a rectangle of a texture level's CPU copy to GL: whole rows, which
 * keeps the upload contiguous (and block-aligned for DXT). */
/* Like D3D's managed pool, a texture reaches GL when a draw first uses it
 * after it changed, not at UnlockRect: Driv3r writes the alpha of its car
 * paint masks through the pointer after unlocking, and D3D still shows it. */
void gl9_mark_dirty(gl9_surf* s, const RECT* r) {
    if (!s->container || !s->container->gl) return;
    if (!s->dirty_set) s->dirty = *r, s->dirty_set = 1;
    else {
        if (r->top < s->dirty.top) s->dirty.top = r->top;
        if (r->bottom > s->dirty.bottom) s->dirty.bottom = r->bottom;
    }
    s->container->dirty = 1;
    g9_tex_serial++;
}
/* Vita: as for buffers (b_Unlock), a level filled once keeps its texels in
 * GL only. A later lock gets a new copy, and the upload then sends only the
 * rows it locked (gl9_upload). */
static void evict_static(gl9_surf* s) {
#ifdef __vita__
    gl9_tex* t = s->container;
    if (s->nlocks == 1 && !s->locked && !(t->usage & (D3DUSAGE_DYNAMIC | D3DUSAGE_RENDERTARGET)) &&
        t->pool != D3DPOOL_SYSTEMMEM && t->pool != D3DPOOL_SCRATCH) {
        gl9_gfree(s->mem);
        s->mem = NULL;
        s->evicted = 1;
    }
#else
    (void)s;
#endif
}
void gl9_flush_tex(gl9_tex* t) {
    if (!t->dirty) return;
    t->dirty = 0;
    for (UINT i = 0; i < t->faces * t->levels; i++) {
        gl9_surf* s = t->surfs[i];
        if (!s->dirty_set) continue;
        s->dirty_set = 0;
        gl9_upload(s, &s->dirty);
        evict_static(s);
    }
}
/* Vita: a compressed level filled once (a texture loaded from a file) is
 * sent to GL at its unlock, not at its first draw, and its copy freed: a
 * level load creates thousands before it draws any. Uncompressed ones wait,
 * as D3DX may read a level back to filter the next. */
void gl9_settle(gl9_surf* s) {
#ifdef __vita__
    if (!s->container || !s->dirty_set || !s->f->block || s->nlocks != 1 || s->locked ||
        gl9_thread_id() != s->o.dev->gl_thread)
        return;
    s->dirty_set = 0;
    gl9_upload(s, &s->dirty);
    evict_static(s);
#else
    (void)s;
#endif
}

void gl9_upload(gl9_surf* s, const RECT* r) {
    gl9_tex* t = s->container;
    const gl9_format* f = s->f;
    if ((UINT)s->level < t->skip) return;   /* a level GL does not have (gl9_tex_new) */
    GLint glv = s->level - (GLint)t->skip;
    check_thread(s->o.dev, "texture upload");
    int64_t t0 = gl9_ticks();
#ifdef __vita__
    if (glwin_pool_full(gl9_pitch(f, s->w) * gl9_rows(f, s->h), gl9_gl(s->o.dev)->draws >= 200)) {   /* a long load (gl_vita.c) */
        gl9_dev* dev = gl9_gl(s->o.dev);
        lr_end(dev);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        dev->fbo_bound = 0;
        dev->rt_dirty = 1;
        dev->state_dirty = 1;
        dev->gls.valid = 0;
        glwin_swap_now();
        g9_perf.load_swaps++;
    }
#endif
    gl9_bind_tex_for_upload(gl9_gl(s->o.dev), t);
    GLenum target = t->cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + s->face : GL_TEXTURE_2D;
    UINT top = r->top > 0 ? (UINT)r->top : 0, bottom = r->bottom > 0 && (UINT)r->bottom < s->h ? (UINT)r->bottom : s->h;
    UINT pitch = gl9_pitch(f, s->w);
    if (f->block) {   /* whole blocks: GL refuses a partial one short of the bottom edge */
        top &= ~3u;
        bottom = (bottom + 3) & ~3u;
        if (bottom > s->h) bottom = s->h;
        UINT rows = (bottom - top + 3) / 4;
#ifdef _WIN32
        glCompressedTexSubImage2D(target, glv, 0, top, s->w, bottom - top, f->ifmt, rows * pitch,
                                  s->mem + (size_t)(top / 4) * pitch);
#else   /* vitaGL has no partial compressed upload: send the whole level */
        if (s->evicted && (top > 0 || bottom < s->h))
            D3D9GL_TODO("partial lock of a compressed level whose copy was freed (the rest is lost)");
        rows = (s->h + 3) / 4;
        /* vitaGL swizzles a level into place with a GPU transfer, queued, and
         * gives a level past the ones it has room by reallocating the
         * texture's memory: a transfer still pending into the old block then
         * writes over freed heap. So the queue is drained first. */
#ifdef __vita__
        if (glv > 0) sceGxmTransferFinish();
#endif
        glCompressedTexImage2D(target, glv, f->ifmt, s->w, s->h, 0, rows * pitch, s->mem);
#endif
        g9_perf.upload_bytes += rows * pitch;
    } else {
#ifdef __vita__
        /* vitaGL copies a texture the GPU may still be reading before a
         * glTexSubImage2D writes into it, reading the old texels back from
         * GPU memory: ~55 ms for a 1024x512 movie frame. A one-level texture
         * is given new storage with glTexImage2D instead, from the whole
         * CPU copy, so there is nothing to copy.
         * A cube's face goes the same way: vitaGL's glTexSubImage2D writes
         * face 0 whatever face it is given (the reflections' other five were
         * left as whatever their memory held). */
        int respec = t->levels == 1 && !(t->usage & D3DUSAGE_RENDERTARGET) &&
                     (!s->evicted || (r->top <= 0 && (UINT)r->bottom >= s->h));   /* the rest is only in GL */
        if (respec) top = 0, bottom = s->h;
        /* X8R8G8B8 is stored as BGRA there (d3d9gl_obj.c): its unused byte must read as opaque */
        if (f->d3d == D3DFMT_X8R8G8B8)
            for (UINT y = top; y < bottom; y++) {
                uint32_t* px = (uint32_t*)(s->mem + (size_t)y * pitch);
                for (UINT x = 0; x < s->w; x++) px[x] |= 0xFF000000u;
            }
        if (respec)
            glTexImage2D(target, 0, f->ifmt, s->w, s->h, 0, f->fmt, f->type, s->mem);
        else
#endif
        glTexSubImage2D(target, glv, 0, top, s->w, bottom - top, f->fmt, f->type, s->mem + (size_t)top * pitch);
        g9_perf.upload_bytes += (bottom - top) * pitch;
    }
    g9_perf.uploads++;
#ifdef __vita__
#endif
    g9_perf.t_upload += gl9_ticks() - t0;
}

static GLenum gl_wrap(DWORD a) {
    switch (a) {
    case D3DTADDRESS_MIRROR: case D3DTADDRESS_MIRRORONCE: return GL_MIRRORED_REPEAT;
    case D3DTADDRESS_CLAMP: return GL_CLAMP_TO_EDGE;
    case D3DTADDRESS_BORDER: return GL_CLAMP_TO_BORDER;
    default: return GL_REPEAT;
    }
}
static void apply_sampler(gl9_dev* dev, int s, gl9_tex* t) {
    const DWORD* ss = dev->ss[s];
    if (t->ss_valid && !memcmp(t->ss, ss, sizeof t->ss)) return;
    GLenum target = t->cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
#ifdef __vita__   /* vitaGL's cube maps take only clamp-to-edge and the filters: the rest set a GL error */
    int full = !t->cube;
#else
    int full = 1;
#endif
    if (full) {
    glTexParameteri(target, GL_TEXTURE_WRAP_S, gl_wrap(ss[D3DSAMP_ADDRESSU]));
    glTexParameteri(target, GL_TEXTURE_WRAP_T, gl_wrap(ss[D3DSAMP_ADDRESSV]));
    }
#ifdef GL_TEXTURE_BORDER_COLOR
    if (ss[D3DSAMP_ADDRESSU] == D3DTADDRESS_BORDER || ss[D3DSAMP_ADDRESSV] == D3DTADDRESS_BORDER) {
        DWORD c = ss[D3DSAMP_BORDERCOLOR];
        GLfloat col[4] = { ((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f, (c >> 24) / 255.0f };
        glTexParameterfv(target, GL_TEXTURE_BORDER_COLOR, col);
    }
#endif
    int lin_min = ss[D3DSAMP_MINFILTER] >= D3DTEXF_LINEAR, lin_mag = ss[D3DSAMP_MAGFILTER] >= D3DTEXF_LINEAR;
    GLenum minf;
    switch (t->levels - t->skip > 1 ? ss[D3DSAMP_MIPFILTER] : D3DTEXF_NONE) {
    case D3DTEXF_NONE: minf = lin_min ? GL_LINEAR : GL_NEAREST; break;
    case D3DTEXF_POINT: minf = lin_min ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST; break;
    default: minf = lin_min ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR; break;
    }
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, minf);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, lin_mag ? GL_LINEAR : GL_NEAREST);
    DWORD base = ss[D3DSAMP_MAXMIPLEVEL] > t->lod ? ss[D3DSAMP_MAXMIPLEVEL] : t->lod;
    base = base > t->skip ? base - t->skip : 0;
#ifdef GL_TEXTURE_BASE_LEVEL
    glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, base < t->levels - t->skip ? base : t->levels - t->skip - 1);
#else
    (void)base;
#endif
    if (full) {
    glTexParameterf(target, GL_TEXTURE_LOD_BIAS, dw2f(ss[D3DSAMP_MIPMAPLODBIAS]));
    float aniso = ss[D3DSAMP_MINFILTER] == D3DTEXF_ANISOTROPIC ? (float)(ss[D3DSAMP_MAXANISOTROPY] ? ss[D3DSAMP_MAXANISOTROPY] : 1) : 1.0f;
    glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY_EXT, aniso);
    }
    memcpy(t->ss, ss, sizeof t->ss);
    t->ss_valid = 1;
}

/* ---- programs ---- */
static GLuint compile(GLenum type, const char* text) {
    const char* parts[2] = { "#version 120\n", text };
    int64_t t0 = gl9_ticks();
#ifdef __vita__
    glwin_shader_half(ps_mode(type));   /* the compiler's precision for this one (gl_vita.c) */
#endif
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 2, parts, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        static int shown;
        char log[2048];
        glGetShaderInfoLog(sh, sizeof log, NULL, log);
        D3D9GL_LOG("%s shader does not compile:\n%s\n", type == GL_VERTEX_SHADER ? "vertex" : "pixel", log);
        if (shown++ < 3) fprintf(stderr, "%s\n", text);
        glDeleteShader(sh);   /* its programs are skipped: vitaGL would crash linking it */
        sh = 0;
    }
    g9_perf.shaders++;
    g9_perf.t_shader += gl9_ticks() - t0;
    return sh;
}

static gl9_shsrc* shsrc_new(GLenum type, const char* defs, const char* src) {
    gl9_shsrc* v = (gl9_shsrc*)calloc(1, sizeof *v);
    size_t a = strlen(defs), b = strlen(src);
    v->text = (char*)malloc(a + b + 1);
    memcpy(v->text, defs, a), memcpy(v->text + a, src, b + 1);
    uint32_t h = 2166136261u;
    for (const char* c = v->text; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    v->hash = h, v->type = type;
    return v;
}
static GLuint shsrc_compile(gl9_shsrc* v) {
    int m = ps_mode(v->type);
    if (!v->sh[m] && !(v->failed >> m & 1) && !(v->sh[m] = compile(v->type, v->text))) v->failed |= 1 << m;
    return v->sh[m];
}

static int input_location(gl9_dev* dev, const D3DVERTEXELEMENT9* e) {
    return dev->vs ? sm_shader_attr_location(&dev->vs->sm, e->Usage, e->UsageIndex)
                   : sm_attr_location(e->Usage, e->UsageIndex);
}

/* ---- the boat's spray at a sixteenth of the pixels (D3D9GL_SPRAY_LR) ----
 * The boat's spray (vertex shader 372e2206, pixel shader 667cd078 by their
 * bytecode; ids 107/106 in the runs of 2026-11-03): a run of big blended
 * quads the Vita's GPU spent 30-90 ms a frame filling. That run is drawn
 * into a 240x136 target instead and then laid over the scene. For occlusion
 * the scene's depth (vitaGL keeps it across the switch: vglFramebufferKeepDepth,
 * our vitaGL) is copied once into the target's own depth buffer, and the
 * spray tests against it in hardware (a test in the shader cost as much as
 * it saved). The target holds the colour already weighted by alpha, and in
 * its alpha how much of the scene still shows (cleared to 1): laid over,
 * scene * a + colour. Boat, ms a frame: full size 106, this 25-34, none 21.
 * D3D9GL_SPRAY_LR=0: drawn at full size. */
#define LR_W 240
#define LR_H 136
#define LR_SCENE_W 960
#define LR_SCENE_H 544
#define LR_UNIT 15
#define LR_VS 0x372e2206u
#define LR_PS 0x667cd078u
static struct { int on, active, draw, failed; GLuint fbo, tex, depth, prog, rb, dprog, scene_fbo, scene_ds, kept; } g_lr = { -1 };
static int lr_enabled(void) {
    if (g_lr.on < 0) {
        const char* e = getenv("D3D9GL_SPRAY_LR");
        g_lr.on = !e || atoi(e) != 0;
    }
    return g_lr.on;
}

static gl9_shsrc* vs_object(gl9_dev* dev) {
    uint32_t bgra = 0, k[8] = { 0 };
    if (dev->decl) for (int i = 0; i < dev->decl->n; ++i) {
        const D3DVERTEXELEMENT9* e = &dev->decl->el[i];
        int loc = input_location(dev, e);
        if (loc >= 0 && e->Type == D3DDECLTYPE_D3DCOLOR) bgra |= 1u << loc;
    }
    if (dev->vs) {
        if (!dev->vs->ok) return NULL;
        k[0] = 1; k[1] = dev->vs->id; k[2] = bgra & dev->vs->sm.attrs;
    } else {
        k[0] = 2; k[1] = dev->decl ? dev->decl->locs : 1; k[2] = bgra;
        if (dev->rs[D3DRS_LIGHTING] && (k[1] & 8)) D3D9GL_TODO("fixed-function lighting");
    }
    gl9_shsrc* v = (gl9_shsrc*)gl9_map_get(&g_shaders, k);
    if (v) return v->failed >> ps_mode(v->type) & 1 ? NULL : v;
    char defs[512] = "";
    for (int l = 0; l < 16; l++) if ((k[2] >> l) & 1) sprintf(defs + strlen(defs), "#define BGRA%d\n", l);
    if (dev->vs) {
        v = shsrc_new(GL_VERTEX_SHADER, defs, dev->vs->sm.src);
    } else {
        char* src = gl9_ff_vs(k[1]);
        v = shsrc_new(GL_VERTEX_SHADER, defs, src);
        free(src);
    }
    gl9_map_put(&g_shaders, k, v);
    return v;
}

static int atest_func(gl9_dev* dev) {
    DWORD f = dev->rs[D3DRS_ALPHATESTENABLE] ? dev->rs[D3DRS_ALPHAFUNC] : D3DCMP_ALWAYS;
    return f >= D3DCMP_NEVER && f < D3DCMP_ALWAYS ? (int)f : 0;
}

/* D3D draws nothing outside the viewport. GL clips to it only through the
 * clip volume, and the Vita's guard band lets primitives past it (vitaGL's
 * scissor doesn't stop them either): the radar's map spilled over its border.
 * Draws into a viewport smaller than the target discard outside it (VCLIP). */
static int vp_inside(const gl9_dev* dev, const D3DVIEWPORT9* vp) {
    return dev->rt && (vp->X || vp->Y || vp->X + vp->Width < dev->rt->w || vp->Y + vp->Height < dev->rt->h);
}

static gl9_shsrc* ps_object(gl9_dev* dev, uint32_t* samplers) {
    uint32_t k[8] = { 0 };
    gl9_ffkey ff;
    int ps1 = 0;
    if (dev->ps) {
        if (!dev->ps->ok) return NULL;
        *samplers = dev->ps->sm.samplers;
        k[0] = 3; k[1] = dev->ps->id;
        ps1 = dev->ps->sm.major == 1;
    } else {
        gl9_ff_ps_key(dev, &ff, samplers);
        k[0] = 4;
        uint32_t h = 2166136261u;
        for (int i = 0; i < 8; i++) h = (h ^ ff.w[i]) * 16777619u;
        k[1] = h;
        memcpy(&k[4], ff.w, 16);   /* stages 0-3; the hash covers the rest */
        ps1 = 1;
    }
    if (ps1)
        for (int s = 0; s < 16; s++)
            if (((*samplers >> s) & 1) && dev->tex[s] && dev->tex[s]->cube) k[2] |= 1u << s;
    if (dev->rs[D3DRS_FOGENABLE]) {
        k[3] = 1;
        if (dev->rs[D3DRS_FOGTABLEMODE] != D3DFOG_NONE) D3D9GL_TODO("table (pixel) fog");
    }
    k[3] |= atest_func(dev) << 1 | vp_inside(dev, &dev->vp) << 4;
    gl9_shsrc* v = (gl9_shsrc*)gl9_map_get(&g_shaders, k);
    if (v) return v->failed >> ps_mode(v->type) & 1 ? NULL : v;
    char defs[512] = "";
    for (int s = 0; s < 16; s++) if ((k[2] >> s) & 1) sprintf(defs + strlen(defs), "#define CUBE%d\n", s);
    if (k[3] & 1) strcat(defs, "#define FOG\n");
    if ((k[3] >> 1) & 7) sprintf(defs + strlen(defs), "#define ATEST %u\n", (k[3] >> 1) & 7);
    if (k[3] & 16) strcat(defs, "#define VCLIP\n");
    if (dev->ps) {
        v = shsrc_new(GL_FRAGMENT_SHADER, defs, dev->ps->sm.src);
    } else {
        char* src = gl9_ff_ps(&ff);
        v = shsrc_new(GL_FRAGMENT_SHADER, defs, src);
        free(src);
    }
    gl9_map_put(&g_shaders, k, v);
    return v;
}

/* Whether the elements of uniform array `name` (n long, at loc) have
 * consecutive locations, so a span of it can be set from loc + first. Every
 * desktop driver does this, but GL 2.1 doesn't promise it. */
static int consecutive(GLuint pr, const char* name, GLint loc, int n) {
    char e[16];
    if (loc == -1 || n < 2) return 1;
    sprintf(e, "%s[%d]", name, n - 1);
    return glGetUniformLocation(pr, e) == loc + n - 1;
}

/* ---- the program cache ----
 * The Vita compiles GLSL on the device (vitaShaRK): ~42 programs took ~28 s
 * at the first frame of driving, every launch (Vita runs 304/307). A linked
 * program is saved with glGetProgramBinary under ux0:data/driv3r_cache, named
 * by the hashes of its two sources, and restored with glProgramBinary (no
 * compile; the binary keeps the attribute bindings), as the Underground 2
 * port does. A changed shader has another name; a binary vitaGL refuses is
 * compiled again and overwritten. D3D9GL_PROGCACHE=0 turns it off. */
/* a program of two compiled shaders, the attributes at in0..in15; 0 when it does not link */
static GLuint link_pair(GLuint vs, GLuint ps) {
    GLuint pr = glCreateProgram();
    glAttachShader(pr, vs);
    glAttachShader(pr, ps);
    for (int l = 0; l < 16; l++) {
        char n[8];
        sprintf(n, "in%d", l);
        glBindAttribLocation(pr, l, n);
    }
    glLinkProgram(pr);
    GLint ok = 0;
    glGetProgramiv(pr, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(pr, sizeof log, NULL, log);
        D3D9GL_LOG("program does not link: %s\n", log);
        glDeleteProgram(pr);
        return 0;
    }
    return pr;
}

#ifdef __vita__
#include <sys/stat.h>
#define GL9_CACHE_DIR "ux0:data/driv3r_cache"
#define GL9_CACHE_VER 1u   /* bump when the binaries' meaning changes (vitaGL) */
#define GL9_PRE_MAX 512    /* programs restored at boot; vitaGL holds 1024 in all */
static int progcache_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("D3D9GL_PROGCACHE") || atoi(getenv("D3D9GL_PROGCACHE"));
    return on;
}
static void progcache_path_h(char* out, size_t n, uint32_t vs, uint32_t ps) {
#ifdef __vita__
    const char* v = glwin_vs_precise() ? "v" : "";   /* the vertex shaders' options are in the binary */
#else
    const char* v = "";
#endif
    snprintf(out, n, GL9_CACHE_DIR "/p%u%s%s_%08x%08x.bin", GL9_CACHE_VER, g_ps_half ? "h" : "", v, (unsigned)vs, (unsigned)ps);
}
static void progcache_path(char* out, size_t n, const gl9_shsrc* vs, const gl9_shsrc* ps) {
    progcache_path_h(out, n, vs->hash, ps->hash);
}
uint32_t gl9_progcache_hits, gl9_progcache_saves;
/* Programs restored at boot (gl9_prep_programs, D3D9GL_PRELOAD): a restore in
 * play took 11-20 ms of the frame (Vita run 346, frames 1269/1270/1329), the
 * shader patcher's registration more than the file. Each is handed out once,
 * at its first use; a second use of the same pair loads from the file again. */
static struct { uint32_t vs, ps; int m; GLuint pr; } g_pre[GL9_PRE_MAX];
static int g_npre;
static GLuint pre_take(uint32_t vs, uint32_t ps) {
    for (int i = 0; i < g_npre; i++)
        if (g_pre[i].pr && g_pre[i].vs == vs && g_pre[i].ps == ps && g_pre[i].m == g_ps_half) {
            GLuint pr = g_pre[i].pr;
            g_pre[i].pr = 0;
            return pr;
        }
    return 0;
}
static GLuint progcache_load_h(uint32_t vs, uint32_t ps) {
    if (!progcache_on()) return 0;
    GLuint pre = pre_take(vs, ps);
    if (pre) { gl9_progcache_hits++; return pre; }
    char path[128];
    progcache_path_h(path, sizeof path, vs, ps);
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    len -= 4;   /* the binary's format, then the binary */
    uint32_t fmt = 0;
    void* buf = len > 0 && len < (8 << 20) ? malloc((size_t)len) : NULL;
    int got = buf && fread(&fmt, 4, 1, f) == 1 && fread(buf, 1, (size_t)len, f) == (size_t)len;
    fclose(f);
    GLuint pr = 0;
    if (got) {
        pr = glCreateProgram();
        glProgramBinary(pr, (GLenum)fmt, buf, (GLsizei)len);
        GLint ok = 0;
        glGetProgramiv(pr, GL_LINK_STATUS, &ok);
        if (!ok) {
            fprintf(stderr, "[progcache] %s unusable, compiled again\n", path);
            glDeleteProgram(pr);
            pr = 0;
        }
    }
    free(buf);
    if (pr) gl9_progcache_hits++;
    return pr;
}
static GLuint progcache_load(const gl9_shsrc* vs, const gl9_shsrc* ps) { return progcache_load_h(vs->hash, ps->hash); }
static void progcache_save_h(uint32_t vs, uint32_t ps, GLuint pr) {
    if (!progcache_on()) return;
    GLint len = 0;
    glGetProgramiv(pr, GL_PROGRAM_BINARY_LENGTH, &len);
    if (len <= 0 || len >= (8 << 20)) return;
    void* buf = malloc((size_t)len);
    GLsizei got = 0;
    GLenum fmt = 0;
    if (buf) glGetProgramBinary(pr, len, &got, &fmt, buf);
    static int dir;
    if (!dir) dir = 1, mkdir(GL9_CACHE_DIR, 0777);
    char path[128];
    progcache_path_h(path, sizeof path, vs, ps);
    FILE* f;
    if (buf && got > 0 && (f = fopen(path, "wb"))) {
        uint32_t f32 = (uint32_t)fmt;
        int ok = fwrite(&f32, 4, 1, f) == 1 && fwrite(buf, 1, (size_t)got, f) == (size_t)got;
        if (fclose(f) || !ok) remove(path);   /* never a part of one */
        else gl9_progcache_saves++;
    }
    free(buf);
}
static void progcache_save(const gl9_shsrc* vs, const gl9_shsrc* ps, GLuint pr) { progcache_save_h(vs->hash, ps->hash, pr); }
/* ---- the program list, built at boot ----
 * A program met for the first time compiles on the GL worker in the middle of
 * play: 0.2-1.9 s on the Vita (the user's run of 2026-11-03), the frame held
 * until it is done. Each program a run uses is listed in pairs.txt by its two
 * sources' hashes, the sources beside it (src/<hash>.vs, .fs).
 * gl9_prep_programs, at boot before glq's worker starts, builds into the
 * program cache every listed program the cache does not hold yet, behind a
 * progress screen. app0:shaders (in the VPK, a list recorded beforehand) is
 * read as well. D3D9GL_PREP=0 skips it, =2 builds every listed one again. */
#define GL9_SHIP_DIR "app0:shaders"
#define GL9_PAIRS_MAX 4096
static uint32_t g_pairs[GL9_PAIRS_MAX][2];
static int g_npairs, g_pairs_loaded;

static int pair_known(uint32_t v, uint32_t p) {
    for (int i = 0; i < g_npairs; i++)
        if (g_pairs[i][0] == v && g_pairs[i][1] == p) return 1;
    return 0;
}
static void pair_add(uint32_t v, uint32_t p) {
    if (g_npairs < GL9_PAIRS_MAX && !pair_known(v, p)) g_pairs[g_npairs][0] = v, g_pairs[g_npairs][1] = p, g_npairs++;
}
static void pairs_read(const char* dir) {
    char path[128];
    snprintf(path, sizeof path, "%s/pairs.txt", dir);
    FILE* f = fopen(path, "r");
    if (!f) return;
    unsigned v, p;
    while (fscanf(f, "%x %x", &v, &p) == 2) pair_add(v, p);
    fclose(f);
}
static void pairs_load(void) {
    if (g_pairs_loaded) return;
    g_pairs_loaded = 1;
    pairs_read(GL9_CACHE_DIR);
    pairs_read(GL9_SHIP_DIR);
}
static void src_path(char* out, size_t n, const char* dir, uint32_t hash, GLenum type) {
    snprintf(out, n, "%s/src/%08x.%s", dir, (unsigned)hash, type == GL_VERTEX_SHADER ? "vs" : "fs");
}
static int file_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}
static void src_write(const gl9_shsrc* s) {
    char path[128], ship[128];
    src_path(path, sizeof path, GL9_CACHE_DIR, s->hash, s->type);
    src_path(ship, sizeof ship, GL9_SHIP_DIR, s->hash, s->type);
    if (file_exists(path) || file_exists(ship)) return;
    FILE* f = fopen(path, "wb");
    if (!f) return;
    size_t n = strlen(s->text);
    int ok = fwrite(s->text, 1, n, f) == n;
    if (fclose(f) || !ok) remove(path);
}
/* on the GL worker, at a program's first use in a run */
static void prog_record(const gl9_shsrc* vs, const gl9_shsrc* ps) {
    if (!progcache_on()) return;
    pairs_load();
    if (pair_known(vs->hash, ps->hash)) return;
    pair_add(vs->hash, ps->hash);
    mkdir(GL9_CACHE_DIR, 0777);
    mkdir(GL9_CACHE_DIR "/src", 0777);
    src_write(vs), src_write(ps);   /* the sources before the line that names them */
    FILE* f = fopen(GL9_CACHE_DIR "/pairs.txt", "a");
    if (f) fprintf(f, "%08x %08x\n", (unsigned)vs->hash, (unsigned)ps->hash), fclose(f);
}

static char* src_read(uint32_t hash, GLenum type) {
    const char* dirs[2] = { GL9_CACHE_DIR, GL9_SHIP_DIR };
    for (int d = 0; d < 2; d++) {
        char path[128];
        src_path(path, sizeof path, dirs[d], hash, type);
        FILE* f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        char* t = n > 0 && n < (1 << 20) ? (char*)malloc((size_t)n + 1) : NULL;
        int ok = t && fread(t, 1, (size_t)n, f) == (size_t)n;
        fclose(f);
        if (ok) { t[n] = 0; return t; }
        free(t);
    }
    return NULL;
}

/* The progress screen: blocks of colour by scissored clears, so it needs no
 * texture or program of its own. A 5x7 font for the few letters it shows. */
static const struct { char c; uint8_t row[7]; } k_glyphs[] = {
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } }, { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } }, { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } }, { 'N', { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 } },
    { 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } }, { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } }, { 'D', { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E } },
    { '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } }, { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } }, { '3', { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E } },
    { '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } }, { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
    { '6', { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E } }, { '7', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
    { '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } }, { '9', { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
    { '%', { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 } }, { '.', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } },
};
static void prep_rect(int x, int y, int w, int h, float r, float g, float b) {
    glScissor(x, 544 - y - h, w, h);   /* GL counts rows from the bottom */
    glClearColor(r, g, b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}
static void prep_text(const char* s, int x, int y, int px) {
    for (; *s; s++, x += 6 * px) {
        const uint8_t* row = NULL;
        for (size_t i = 0; i < sizeof k_glyphs / sizeof k_glyphs[0]; i++)
            if (k_glyphs[i].c == *s) row = k_glyphs[i].row;
        if (!row) continue;   /* a space */
        for (int r = 0; r < 7; r++)
            for (int c = 0; c < 5;) {   /* a run of lit pixels is one clear */
                if (!(row[r] >> (4 - c) & 1)) { c++; continue; }
                int e = c;
                while (e < 5 && row[r] >> (4 - e) & 1) e++;
                prep_rect(x + c * px, y + r * px, (e - c) * px, px, 0.9f, 0.9f, 0.9f);
                c = e;
            }
    }
}
static void prep_screen_draw(int done, int total) {
    int pct = total ? done * 100 / total : 100;
    char line[32];
    snprintf(line, sizeof line, "%d%%", pct);
    glEnable(GL_SCISSOR_TEST);
    prep_rect(0, 0, 960, 544, 0.0f, 0.0f, 0.0f);
    const char* title = "PREPARING SHADERS...";
    int px = 4, w = (int)strlen(title) * 6 * px;
    prep_text(title, (960 - w) / 2, 200, px);
    prep_rect(180, 270, 600, 24, 0.25f, 0.25f, 0.25f);
    if (pct) prep_rect(184, 274, 592 * pct / 100, 16, 0.85f, 0.65f, 0.1f);
    prep_text(line, (960 - (int)strlen(line) * 6 * px) / 2, 320, px);
    glDisable(GL_SCISSOR_TEST);
    glScissor(0, 0, 960, 544);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
}
static void prep_screen(int done, int total) {
    prep_screen_draw(done, total);
    (vglSwapBuffers)(GL_FALSE);
}

static void prep_build(const int* todo, int n, int start, int64_t t0);
static void prep_preload(void);
void gl9_prep_programs(void) {
    const char* hv = getenv("D3D9GL_PS_HALF");
    int half = hv ? atoi(hv) : 0;
    gl9_ps_half_ab = half == 2;
    g_ps_half = half ? 1 : 0;
    const char* e = getenv("D3D9GL_PREP");
    if (!progcache_on() || (e && !atoi(e))) return;
    int force = e && atoi(e) == 2;   /* D3D9GL_PREP=2: build them all again (a new vitaGL) */
    int64_t t0 = gl9_ticks();
    pairs_load();
    /* each listed program in each precision this run can use: todo = pair | mode << 16 */
    static int todo[2 * GL9_PAIRS_MAX];
    int n = 0, start = g_ps_half;
    for (int m = 0; m < 2; m++) {
        if (m != start && !gl9_ps_half_ab) continue;
        g_ps_half = m;
        for (int i = 0; i < g_npairs; i++) {
            char path[128];
            progcache_path_h(path, sizeof path, g_pairs[i][0], g_pairs[i][1]);
            if (force || !file_exists(path)) todo[n++] = i | m << 16;
        }
    }
    g_ps_half = start;
    D3D9GL_LOG("program list: %d, %d to prepare (%.0f ms to check)\n", g_npairs, n, gl9_ms(gl9_ticks() - t0));
    if (n) prep_build(todo, n, start, t0);
    prep_preload();
}
/* D3D9GL_PRELOAD=0 (default 1): restore every listed program of this run's
 * precision now, behind the progress screen, not at its first use in play */
static void prep_preload(void) {
    const char* e = getenv("D3D9GL_PRELOAD");
    if (e && !atoi(e)) return;
    int64_t t0 = gl9_ticks();
    uint32_t hits = gl9_progcache_hits;
    int failed = 0;
    for (int i = 0; i < g_npairs && g_npre < GL9_PRE_MAX; i++) {
        if (!(i & 7)) prep_screen(i, g_npairs);
        GLuint pr = progcache_load_h(g_pairs[i][0], g_pairs[i][1]);
        if (!pr) { failed++; continue; }
        g_pre[g_npre].vs = g_pairs[i][0], g_pre[g_npre].ps = g_pairs[i][1];
        g_pre[g_npre].m = g_ps_half, g_pre[g_npre].pr = pr, g_npre++;
    }
    gl9_progcache_hits = hits;   /* the "restored" counts stay those of play */
    prep_screen(g_npairs, g_npairs);
    D3D9GL_LOG("restored %d programs at boot (%d not in the cache) in %.1f s\n", g_npre, failed,
               gl9_ms(gl9_ticks() - t0) / 1000.0);
}
static void prep_build(const int* todo, int n, int start, int64_t t0) {
    /* shaders shared among the programs, compiled once each (pixel shaders once a precision) */
    static struct { uint32_t hash; GLenum type; int m; GLuint sh; } shs[4 * GL9_PAIRS_MAX];
    int nsh = 0, built = 0, failed = 0;
    for (int k = 0; k < n; k++) {
        prep_screen(k, n);
        int pi = todo[k] & 0xFFFF;
        g_ps_half = todo[k] >> 16;
        GLuint got[2] = { 0, 0 };
        for (int h = 0; h < 2; h++) {
            uint32_t hash = g_pairs[pi][h];
            GLenum type = h ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER;
            int m = ps_mode(type), j = 0;
            while (j < nsh && !(shs[j].hash == hash && shs[j].type == type && shs[j].m == m)) j++;
            if (j == nsh) {
                char* text = src_read(hash, type);
                shs[nsh].hash = hash, shs[nsh].type = type, shs[nsh].m = m;
                shs[nsh].sh = text ? compile(type, text) : 0;
                free(text);
                nsh++;
            }
            got[h] = shs[j].sh;
        }
        GLuint pr = got[0] && got[1] ? link_pair(got[0], got[1]) : 0;
        if (pr) progcache_save_h(g_pairs[pi][0], g_pairs[pi][1], pr), glDeleteProgram(pr), built++;
        else failed++;
    }
    g_ps_half = start;
    prep_screen(n, n);
    for (int j = 0; j < nsh; j++) if (shs[j].sh) glDeleteShader(shs[j].sh);
    D3D9GL_LOG("prepared %d programs (%d without sources or failed) in %.1f s\n", built, failed,
               gl9_ms(gl9_ticks() - t0) / 1000.0);
}
#else
static GLuint progcache_load(const gl9_shsrc* vs, const gl9_shsrc* ps) { (void)vs, (void)ps; return 0; }
static void progcache_save(const gl9_shsrc* vs, const gl9_shsrc* ps, GLuint pr) { (void)vs, (void)ps, (void)pr; }
static void prog_record(const gl9_shsrc* vs, const gl9_shsrc* ps) { (void)vs, (void)ps; }
#endif

static gl9_prog* program_find(gl9_dev* dev, uint32_t* samplers);
/* Most draws change nothing program() reads since the last: its answer again,
 * without rebuilding the keys (several us a draw on the Vita). */
static gl9_prog* program(gl9_dev* dev, uint32_t* samplers) {
    if (gl9_ps_half_want >= 0 && gl9_ps_half_want != g_ps_half) {   /* switched: the other set's programs from here */
        g_ps_half = gl9_ps_half_want;
        dev->memo_prog = NULL;
        D3D9GL_LOG("pixel shaders at %s precision\n", g_ps_half ? "half" : "full");
    }
    if (dev->memo_prog && dev->memo_serial == dev->prog_serial) {
        *samplers = dev->memo_samplers;
        return dev->memo_prog;
    }
    gl9_prog* p = program_find(dev, samplers);
    dev->memo_prog = p, dev->memo_serial = dev->prog_serial, dev->memo_samplers = *samplers;
    return p;
}
static gl9_prog* program_find(gl9_dev* dev, uint32_t* samplers) {
    gl9_shsrc* vsrc = vs_object(dev), * psrc = ps_object(dev, samplers);
    if (!vsrc || !psrc) return NULL;
    uint32_t k[8] = { (uint32_t)(uintptr_t)vsrc, (uint32_t)(uintptr_t)psrc, (uint32_t)g_ps_half };
    gl9_prog* p = (gl9_prog*)gl9_map_get(&g_programs, k);
    if (p) return p->prog ? p : NULL;
    p = (gl9_prog*)calloc(1, sizeof *p);
    gl9_map_put(&g_programs, k, p);
    int64_t t0 = gl9_ticks();
    g9_perf.programs++;
    GLuint pr = progcache_load(vsrc, psrc);
    if (!pr) {
        GLuint vs = shsrc_compile(vsrc), ps = shsrc_compile(psrc);
        if (!vs || !ps) { g9_perf.t_program += gl9_ticks() - t0; return NULL; }
        if (!(pr = link_pair(vs, ps))) { g9_perf.t_program += gl9_ticks() - t0; return NULL; }
        progcache_save(vsrc, psrc, pr);
    }
    prog_record(vsrc, psrc);
    p->prog = pr;
    /* -1 is "none": vitaGL's locations are negated pointers, any other value */
    p->vc = glGetUniformLocation(pr, "vc");
    p->pc = glGetUniformLocation(pr, "pc");
    p->posfix = glGetUniformLocation(pr, "u_posfix");
    p->fogcolor = glGetUniformLocation(pr, "u_fogcolor");
    p->aref = glGetUniformLocation(pr, "u_aref");
    p->vclip = glGetUniformLocation(pr, "u_vclip");
    p->wvp = glGetUniformLocation(pr, "u_wvp");
    p->tfactor = glGetUniformLocation(pr, "u_tfactor");
    p->nvc = dev->vs ? dev->vs->sm.nconst : 0;
    p->npc = dev->ps ? dev->ps->sm.nconst : 0;
#ifdef __vita__
    p->vc_span = p->pc_span = 1;   /* spans by offset (upload_consts) */
#else
    p->vc_span = consecutive(pr, "vc", p->vc, p->nvc);
    p->pc_span = consecutive(pr, "pc", p->pc, p->npc);
#endif
    glUseProgram(pr);
    dev->cur_prog = NULL;
    for (int s = 0; s < 16; s++) {
        char n[8];
        sprintf(n, "s%d", s);
        GLint loc = glGetUniformLocation(pr, n);
        if (loc != -1) glUniform1i(loc, s);
    }
    p->vc_serial = p->pc_serial = 0;   /* never uploaded */
    p->fix_serial = (uint32_t)-1;
    g9_perf.t_program += gl9_ticks() - t0;
    return p;
}

static void color4(DWORD c, float* f) {
    f[0] = ((c >> 16) & 255) / 255.0f;
    f[1] = ((c >> 8) & 255) / 255.0f;
    f[2] = (c & 255) / 255.0f;
    f[3] = (c >> 24) / 255.0f;
}
static void matmul(D3DMATRIX* o, const D3DMATRIX* a, const D3DMATRIX* b) {
    D3DMATRIX r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r.m[i][j] = a->m[i][0] * b->m[0][j] + a->m[i][1] * b->m[1][j] + a->m[i][2] * b->m[2][j] + a->m[i][3] * b->m[3][j];
    *o = r;
}

/* Uploads the registers of [0, n) that changed since the program last had
 * them (serial `since`; 0: never), as one span. The program keeps its uniform
 * values across switches, so only that span is needed. */
static void upload_consts(GLint loc, int n, const float (*c)[4], const uint32_t* at, uint32_t since) {
    int lo = 0, hi = n;
    if (since) {
        while (lo < n && at[lo] <= since) lo++;
        if (lo == n) return;
        while (at[hi - 1] <= since) hi--;
    }
#ifdef __vita__
    vglUniform4fvOffset(loc, lo, hi - lo, c[lo]);   /* locations are pointers: loc + lo is no element */
#else
    glUniform4fv(loc + lo, hi - lo, c[lo]);
#endif
}

static void upload_uniforms(gl9_dev* dev, gl9_prog* p) {
    if (p->vc != -1 && p->nvc && p->vc_serial != dev->vsc_serial) {
        upload_consts(p->vc, p->nvc, dev->vsc, dev->vsc_at, p->vc_span ? p->vc_serial : 0);
        p->vc_serial = dev->vsc_serial;
    }
    if (p->pc != -1 && p->npc && p->pc_serial != dev->psc_serial) {
        upload_consts(p->pc, p->npc, dev->psc, dev->psc_at, p->pc_span ? p->pc_serial : 0);
        p->pc_serial = dev->psc_serial;
    }
    if (p->fix_serial == dev->fix_serial) return;
    p->fix_serial = dev->fix_serial;
    float v[4];
    if (p->posfix != -1) {
        /* Direct3D 9 samples pixel k at k, GL at k + 0.5: half a pixel right and
         * down. A 64th less (as Wine), so an edge on a pixel's centre at the left
         * or top still takes that pixel. Left and up, as this was, left the last
         * row and column of the screen out of every full-screen quad. */
        v[0] = dev->vp.Width ? (63.0f / 64.0f) / dev->vp.Width : 0.0f;
        v[1] = dev->vp.Height ? -(63.0f / 64.0f) / dev->vp.Height : 0.0f;
        v[2] = -1.0f;
        v[3] = 0.0f;
        glUniform4fv(p->posfix, 1, v);
    }
    if (p->fogcolor != -1) { color4(dev->rs[D3DRS_FOGCOLOR], v); glUniform4fv(p->fogcolor, 1, v); }
    if (p->tfactor != -1) { color4(dev->rs[D3DRS_TEXTUREFACTOR], v); glUniform4fv(p->tfactor, 1, v); }
    if (p->aref != -1) {
        v[0] = (dev->rs[D3DRS_ALPHAREF] & 255) / 255.0f;
        v[1] = 0.5f / 255.0f;
        v[2] = v[3] = 0.0f;
        glUniform4fv(p->aref, 1, v);
    }
    if (p->vclip != -1) {   /* gl_FragCoord's rows run as D3D's: the targets are drawn upside down */
        v[0] = (float)dev->vp.X;
        v[1] = (float)dev->vp.Y;
        v[2] = (float)(dev->vp.X + dev->vp.Width);
        v[3] = (float)(dev->vp.Y + dev->vp.Height);
        glUniform4fv(p->vclip, 1, v);
    }
    if (p->wvp != -1) {
        D3DMATRIX m;
        matmul(&m, &dev->xf[D3DTS_WORLD], &dev->xf[D3DTS_VIEW]);
        matmul(&m, &m, &dev->xf[D3DTS_PROJECTION]);
        glUniformMatrix4fv(p->wvp, 1, GL_FALSE, &m._11);
    }
}

/* ---- render targets ---- */
static void bind_targets(gl9_dev* dev) {
    if (!dev->rt_dirty) return;
    if (g_lr.active) {   /* the same target again (the game sets it often): the pass goes on */
        if (dev->rt == dev->backbuf && dev->ds && dev->ds->rb == g_lr.scene_ds) { dev->rt_dirty = 0; return; }
        lr_end(dev);
    }
    dev->rt_dirty = 0;
    gl9_surf* rt = dev->rt;
    GLuint color = 0, depth = dev->ds ? dev->ds->rb : 0;
    GLenum target = GL_TEXTURE_2D;
    int level = 0;
    if (rt->container) {
        color = rt->container->gl;
        level = rt->level;
        if (rt->container->cube) target = GL_TEXTURE_CUBE_MAP_POSITIVE_X + rt->face;
    } else {
        color = rt->gltex;
    }
    uint32_t k[8] = { color, depth, target, (uint32_t)level };
    GLuint fbo = (GLuint)(uintptr_t)gl9_map_get(&g_fbos, k);
    if (!fbo) {
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, color, level);
        if (depth) {
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
        }
        GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (st != GL_FRAMEBUFFER_COMPLETE)
            D3D9GL_LOG("framebuffer (color %u level %d, depth %u) incomplete: 0x%X\n", color, level, depth, st);
#ifdef __vita__
        if (rt == dev->backbuf && depth && lr_enabled()) glwin_keep_depth();   /* the spray's pass copies it */
#endif
        gl9_map_put(&g_fbos, k, (void*)(uintptr_t)fbo);
    }
    if (fbo != dev->fbo_bound) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        dev->fbo_bound = fbo;
    }
}

/* ---- fixed render state ---- */
static GLenum gl_cmp(DWORD f) { return f >= 1 && f <= 8 ? GL_NEVER + (f - 1) : GL_ALWAYS; }
static GLenum gl_blend(DWORD b) {
    static const GLenum k[] = { GL_ONE, GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
                                GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR,
                                GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE_, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR };
    return b < 16 ? k[b] : GL_ONE;
}
static GLenum gl_blendop(DWORD o) {
    switch (o) {
    case D3DBLENDOP_SUBTRACT: return GL_FUNC_SUBTRACT;
    case D3DBLENDOP_REVSUBTRACT: return GL_FUNC_REVERSE_SUBTRACT;
    case D3DBLENDOP_MIN: return GL_MIN;
    case D3DBLENDOP_MAX: return GL_MAX;
    default: return GL_FUNC_ADD;
    }
}
static GLenum gl_stencilop(DWORD o) {
    static const GLenum k[] = { GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP };
    return o < 9 ? k[o] : GL_KEEP;
}
/* Each GL call only when its value changed since apply_state last set it:
 * any render state change dirties the lot, and vitaGL's setters are not free. */
enum { GL9_ON_DEPTH = 1, GL9_ON_CULL = 2, GL9_ON_BLEND = 4, GL9_ON_STENCIL = 8, GL9_ON_OFFSET = 16, GL9_ON_SCISSOR = 32 };
static void enable(struct gl9_gls* g, uint32_t bit, GLenum cap, int on) {
    if (g->valid && !!(g->on & bit) == !!on) return;
    if (on) glEnable(cap), g->on |= bit; else glDisable(cap), g->on &= ~bit;
}
#define GLS_CHANGED(field, ...) (!g->valid || memcmp(&g->field, &(__typeof__(g->field)){ __VA_ARGS__ }, sizeof g->field) ? \
                                 (memcpy(&g->field, &(__typeof__(g->field)){ __VA_ARGS__ }, sizeof g->field), 1) : 0)

static void apply_state(gl9_dev* dev) {
    if (!dev->state_dirty) return;
    dev->state_dirty = 0;
    const DWORD* rs = dev->rs;
    struct gl9_gls* g = &dev->gls;
    int rsc = dev->rt && dev->rt->w == 960 && dev->rt->h == 544;   /* D3D9GL_RES_SCALE: a smaller target on the GPU */
#define RS(v) (rsc ? gl9_rs((int)(v)) : (GLint)(v))
    if (GLS_CHANGED(vp, RS(dev->vp.X), RS(dev->vp.Y), RS(dev->vp.Width), RS(dev->vp.Height)))
        glViewport(g->vp[0], g->vp[1], g->vp[2], g->vp[3]);
    if (GLS_CHANGED(dr, dev->vp.MinZ, dev->vp.MaxZ)) glDepthRange(g->dr[0], g->dr[1]);
    enable(g, GL9_ON_DEPTH, GL_DEPTH_TEST, rs[D3DRS_ZENABLE] && dev->ds);
    if (GLS_CHANGED(zfunc, gl_cmp(rs[D3DRS_ZFUNC]))) glDepthFunc(g->zfunc);
    if (GLS_CHANGED(zmask, rs[D3DRS_ZWRITEENABLE] ? GL_TRUE : GL_FALSE)) glDepthMask(g->zmask);
    DWORD cw = rs[D3DRS_COLORWRITEENABLE];
    if (GLS_CHANGED(cw, cw & 15)) glColorMask(cw & 1, (cw >> 1) & 1, (cw >> 2) & 1, (cw >> 3) & 1);
    /* TWOSIDEDSTENCILMODE 2 (ours, render.c's merged shadow volume walks;
     * the game never sets the state): culling off, and in the stencil below
     * the side the cull would have drawn takes STENCIL*, the other CCW_* */
    const DWORD cullmode = rs[D3DRS_STENCILENABLE] && rs[D3DRS_TWOSIDEDSTENCILMODE] == 2 ? D3DCULL_NONE : rs[D3DRS_CULLMODE];
    enable(g, GL9_ON_CULL, GL_CULL_FACE, cullmode != D3DCULL_NONE);
    if (cullmode != D3DCULL_NONE && GLS_CHANGED(cull, rs[D3DRS_CULLMODE] == D3DCULL_CW ? GL_FRONT : GL_BACK)) {
        glFrontFace(GL_CCW);   /* with y flipped, D3D's clockwise is GL's counterclockwise */
        glCullFace(g->cull);
    }
    enable(g, GL9_ON_BLEND, GL_BLEND, rs[D3DRS_ALPHABLENDENABLE]);
    if (rs[D3DRS_ALPHABLENDENABLE]) {
        DWORD sb = rs[D3DRS_SRCBLEND], db = rs[D3DRS_DESTBLEND];
        if (sb == D3DBLEND_BOTHSRCALPHA) { sb = D3DBLEND_SRCALPHA; db = D3DBLEND_INVSRCALPHA; }
        if (sb == D3DBLEND_BOTHINVSRCALPHA) { sb = D3DBLEND_INVSRCALPHA; db = D3DBLEND_SRCALPHA; }
        DWORD sa = sb, da = db, oa = rs[D3DRS_BLENDOP];
        if (rs[D3DRS_SEPARATEALPHABLENDENABLE]) {
            sa = rs[D3DRS_SRCBLENDALPHA]; da = rs[D3DRS_DESTBLENDALPHA]; oa = rs[D3DRS_BLENDOPALPHA];
        }
        if (GLS_CHANGED(bf, gl_blend(sb), gl_blend(db), gl_blend(sa), gl_blend(da)))
            glBlendFuncSeparate(g->bf[0], g->bf[1], g->bf[2], g->bf[3]);
        if (GLS_CHANGED(be, gl_blendop(rs[D3DRS_BLENDOP]), gl_blendop(oa))) glBlendEquationSeparate(g->be[0], g->be[1]);
#ifndef D3D9GL_NO_BLEND_COLOR
        if (GLS_CHANGED(bcol, rs[D3DRS_BLENDFACTOR])) {
            float c[4];
            color4(rs[D3DRS_BLENDFACTOR], c);
            glBlendColor(c[0], c[1], c[2], c[3]);
        }
#endif
    }
    enable(g, GL9_ON_STENCIL, GL_STENCIL_TEST, rs[D3DRS_STENCILENABLE] && dev->ds);
    if (rs[D3DRS_STENCILENABLE]) {
        /* two-sided: D3D's clockwise triangles (GL's front here, see the cull
         * above) take STENCIL*, counterclockwise ones CCW_STENCIL* */
        const int two = rs[D3DRS_TWOSIDEDSTENCILMODE] != 0;
        const DWORD* b = two ? &rs[D3DRS_CCW_STENCILFAIL] : NULL;   /* CCW FAIL, ZFAIL, PASS, FUNC */
        /* mode 2 with the cull at CW (it drew the counterclockwise side): STENCIL* to GL's back */
        const int swap = rs[D3DRS_TWOSIDEDSTENCILMODE] == 2 && rs[D3DRS_CULLMODE] == D3DCULL_CW;
        if (GLS_CHANGED(st, (GLuint)(two | swap << 1), (GLuint)rs[D3DRS_STENCILREF], rs[D3DRS_STENCILMASK],
                        gl_cmp(rs[D3DRS_STENCILFUNC]), gl_stencilop(rs[D3DRS_STENCILFAIL]),
                        gl_stencilop(rs[D3DRS_STENCILZFAIL]), gl_stencilop(rs[D3DRS_STENCILPASS]),
                        two ? gl_cmp(b[3]) : 0, two ? gl_stencilop(b[0]) : 0, two ? gl_stencilop(b[1]) : 0,
                        two ? gl_stencilop(b[2]) : 0)) {
            if (two) {
                const GLenum f = swap ? GL_BACK : GL_FRONT, k = swap ? GL_FRONT : GL_BACK;
                glFrontFace(GL_CCW);
                glStencilFuncSeparate(f, g->st[3], (GLint)g->st[1], g->st[2]);
                glStencilFuncSeparate(k, g->st[7], (GLint)g->st[1], g->st[2]);
                glStencilOpSeparate(f, g->st[4], g->st[5], g->st[6]);
                glStencilOpSeparate(k, g->st[8], g->st[9], g->st[10]);
            } else {
                glStencilFunc(g->st[3], (GLint)g->st[1], g->st[2]);
                glStencilOp(g->st[4], g->st[5], g->st[6]);
            }
        }
        if (GLS_CHANGED(swmask, rs[D3DRS_STENCILWRITEMASK])) glStencilMask(g->swmask);
    }
    float bias = dw2f(rs[D3DRS_DEPTHBIAS]), slope = dw2f(rs[D3DRS_SLOPESCALEDEPTHBIAS]);
    enable(g, GL9_ON_OFFSET, GL_POLYGON_OFFSET_FILL, bias != 0.0f || slope != 0.0f);
    if ((bias != 0.0f || slope != 0.0f) && GLS_CHANGED(poff, slope, bias * 16777215.0f)) glPolygonOffset(g->poff[0], g->poff[1]);
    enable(g, GL9_ON_SCISSOR, GL_SCISSOR_TEST, rs[D3DRS_SCISSORTESTENABLE]);
    if (rs[D3DRS_SCISSORTESTENABLE] &&
        GLS_CHANGED(sc, RS(dev->scissor.left), RS(dev->scissor.top), RS(dev->scissor.right - dev->scissor.left),
                    RS(dev->scissor.bottom - dev->scissor.top)))
        glScissor(g->sc[0], g->sc[1], g->sc[2], g->sc[3]);
#undef RS
    if (rs[D3DRS_CLIPPLANEENABLE]) D3D9GL_TODO("user clip planes");
    g->valid = 1;
}

/* ---- draws ---- */
static int vertex_count(D3DPRIMITIVETYPE t, UINT n, GLenum* mode) {
    switch (t) {
    case D3DPT_POINTLIST: *mode = GL_POINTS; return n;
    case D3DPT_LINELIST: *mode = GL_LINES; return n * 2;
    case D3DPT_LINESTRIP: *mode = GL_LINE_STRIP; return n + 1;
    case D3DPT_TRIANGLELIST: *mode = GL_TRIANGLES; return n * 3;
    case D3DPT_TRIANGLESTRIP: *mode = GL_TRIANGLE_STRIP; return n + 2;
    case D3DPT_TRIANGLEFAN: *mode = GL_TRIANGLE_FAN; return n + 2;
    }
    return 0;
}

static void decl_type(BYTE t, GLint* n, GLenum* type, GLboolean* norm) {
    *norm = GL_FALSE;
    switch (t) {
    case D3DDECLTYPE_FLOAT1: *n = 1; *type = GL_FLOAT; return;
    case D3DDECLTYPE_FLOAT2: *n = 2; *type = GL_FLOAT; return;
    case D3DDECLTYPE_FLOAT3: *n = 3; *type = GL_FLOAT; return;
    case D3DDECLTYPE_FLOAT4: *n = 4; *type = GL_FLOAT; return;
    case D3DDECLTYPE_D3DCOLOR: *n = 4; *type = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return;
    case D3DDECLTYPE_UBYTE4: *n = 4; *type = GL_UNSIGNED_BYTE; return;
    case D3DDECLTYPE_SHORT2: *n = 2; *type = GL_SHORT; return;
    case D3DDECLTYPE_SHORT4: *n = 4; *type = GL_SHORT; return;
    case D3DDECLTYPE_UBYTE4N: *n = 4; *type = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return;
    case D3DDECLTYPE_SHORT2N: *n = 2; *type = GL_SHORT; *norm = GL_TRUE; return;
    case D3DDECLTYPE_SHORT4N: *n = 4; *type = GL_SHORT; *norm = GL_TRUE; return;
    case D3DDECLTYPE_USHORT2N: *n = 2; *type = GL_UNSIGNED_SHORT; *norm = GL_TRUE; return;
    case D3DDECLTYPE_USHORT4N: *n = 4; *type = GL_UNSIGNED_SHORT; *norm = GL_TRUE; return;
    case D3DDECLTYPE_FLOAT16_2: *n = 2; *type = GL_HALF_FLOAT; return;
    case D3DDECLTYPE_FLOAT16_4: *n = 4; *type = GL_HALF_FLOAT; return;
    }
    D3D9GL_TODO("vertex element type");
    *n = 4; *type = GL_FLOAT;
}

/* Everything a draw needs; base is the first vertex, as GL 2.1 has no base
 * vertex for indexed draws (the attribute pointers start there instead). */
/* D3D9GL_DUMP=FRAME:DIR: from that frame on, the first draw with each pixel
 * shader and texture set is written to DIR/draws.txt (shader hash, constants,
 * textures), with each texture's top level saved as DIR/tex_<id>.bmp. */
static void dump_draw(gl9_dev* dev) {
#ifdef _WIN32
    static int from = -1, n;
    static char dir[MAX_PATH];
    static uint32_t seen[512];
    if (from < 0) {
        const char* e = getenv("D3D9GL_DUMP");
        from = 0;
        if (!e || sscanf(e, "%d:%259[^\n]", &from, dir) != 2) from = -2;
    }
    if (from < 0 || dev->frames < from || !dev->ps || n >= 512) return;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < dev->ps->len * 4; i++) h = (h ^ ((const uint8_t*)dev->ps->code)[i]) * 16777619u;
    const char* only = getenv("D3D9GL_DUMP_PS");   /* hashes, as in "E09ABF1D,E968DCF8" */
    char hex[16];
    snprintf(hex, sizeof hex, "%08X", h);
    if (only && !strstr(only, hex)) return;
    uint32_t key = h;
    for (int s = 0; s < 8; s++) key = (key ^ (uint32_t)(uintptr_t)dev->tex[s]) * 16777619u;
    for (int i = 0; i < n; i++) if (seen[i] == key) return;
    seen[n++] = key;
    char path[MAX_PATH + 32];
    snprintf(path, sizeof path, "%s/draws.txt", dir);
    FILE* f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "frame %d ps %u_%u_%08X\n", dev->frames, (dev->ps->code[0] >> 8) & 0xFF, dev->ps->code[0] & 0xFF, h);
    for (int r = 0; r < 8; r++)
        fprintf(f, "  c%d %g %g %g %g\n", r, dev->psc[r][0], dev->psc[r][1], dev->psc[r][2], dev->psc[r][3]);
    for (int s = 0; s < 8; s++) {
        gl9_tex* t = dev->tex[s];
        if (!t) continue;
        fprintf(f, "  s%d tex_%u: %ux%u fmt %u levels %u%s usage 0x%lX pool %u\n", s, t->gl, t->w, t->h,
                (unsigned)t->fmt, t->levels, t->cube ? " cube" : "", (unsigned long)t->usage, (unsigned)t->pool);
        if (!t->gl) continue;
        snprintf(path, sizeof path, "%s/tex_%u.bmp", dir, t->gl);
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) continue;
        GLenum target = t->cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X : GL_TEXTURE_2D;
        unsigned char* px = malloc((size_t)t->w * t->h * 4);
        if (!px) continue;
        gl9_flush_tex(t);
        if (getenv("D3D9GL_DUMP_REUPLOAD") && t->surfs[0]->mem) {
            RECT all = { 0, 0, (LONG)t->w, (LONG)t->h };
            gl9_upload(t->surfs[0], &all);
        }
        gl9_bind_tex_for_upload(dev, t);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(target, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, px);
        {
            GLint ifmt = 0, csize = 0;
            glGetTexLevelParameteriv(target, 0, GL_TEXTURE_INTERNAL_FORMAT, &ifmt);
            glGetTexLevelParameteriv(target, 0, 0x86A0 /* GL_TEXTURE_COMPRESSED_IMAGE_SIZE */, &csize);
            fprintf(f, "    tex_%u: GL internal format 0x%X, compressed size %d\n", t->gl, (unsigned)ifmt, csize);
        }
        FILE* b = fopen(path, "wb");
        if (b) {
            BITMAPFILEHEADER fh = { 0x4D42, 0, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER) };
            BITMAPINFOHEADER ih = { sizeof ih, (LONG)t->w, -(LONG)t->h, 1, 32, BI_RGB };
            fh.bfSize = fh.bfOffBits + (DWORD)t->w * t->h * 4;
            fwrite(&fh, sizeof fh, 1, b);
            fwrite(&ih, sizeof ih, 1, b);
            fwrite(px, 4, (size_t)t->w * t->h, b);
            fclose(b);
        }
        free(px);
        if (t->f->block && t->surfs[0]->mem) {   /* and the game's own data for the top level */
            snprintf(path, sizeof path, "%s/tex_%u.raw", dir, t->gl);
            if ((b = fopen(path, "wb"))) {
                fwrite(t->surfs[0]->mem, 1, (size_t)gl9_pitch(t->f, t->w) * gl9_rows(t->f, t->h), b);
                fclose(b);
            }
        }
    }
    fclose(f);
#else
    (void)dev;
#endif
}

/* D3D9GL_PHASES=1: the "draw phases" times. A clock read is a system call on
 * the Vita (0.7 us, run 55): five a draw cost ~7 ms a frame. */
static int g_phases = -1;

#define LAYS(dev) ((dev)->lay_serial)
static int prepare(gl9_dev* dev, INT base) {
    check_thread(dev, "draw");
    dump_draw(dev);
    if (!dev->decl) { D3D9GL_TODO("draw without a vertex declaration (FVF)"); return 0; }
    if (!(dev->rs[D3DRS_COLORWRITEENABLE] & 15) && dev->rs[D3DRS_STENCILENABLE]) dev->vol_frame = dev->frames + 1;
    uint32_t tser = g9_tex_serial + dev->tex_ser, aser = g9_attr_serial + dev->attr_ser;
    /* D3D9GL_SKIP_RELC=1: leave out draws whose vertex shader indexes its
     * constants (c[a0.x + n]), to see whether those are the ones drawn wrong */
    static int skip_relc = -1;
    if (skip_relc < 0) skip_relc = getenv("D3D9GL_SKIP_RELC") ? atoi(getenv("D3D9GL_SKIP_RELC")) : 0;
    if (skip_relc && dev->vs && dev->vs->sm.relc) return 0;
    {   /* D3D9GL_GPUAB=n: every n frames the next mode of a cycle leaves out one class of draws (hitch() logs
           each mode's frame time): where a GPU-bound frame's time goes, in one run and one view (2026-11-26) */
        extern int gl9_gpuab_mode;
        if (gl9_gpuab_mode) {
            int cw = dev->rs[D3DRS_COLORWRITEENABLE] & 15, cls;
            if (!cw && dev->rs[D3DRS_STENCILENABLE]) cls = 1;          /* shadow volumes */
            else if (dev->rt != dev->backbuf) cls = 5;                /* render targets: reflections, the half pass */
            else if (dev->rs[D3DRS_ALPHABLENDENABLE]) cls = 3;        /* blended */
            else if (dev->rs[D3DRS_ALPHATESTENABLE]) cls = 2;         /* alpha-tested: foliage, fences */
            else cls = 4;                                             /* opaque */
            if (cls == gl9_gpuab_mode) return 0;
            if (gl9_gpuab_mode == 6 && cls == 4 && dev->draw_in_frame++ & 1) return 0;   /* every other opaque draw */
        }
    }
    static const char* skip_vs = (const char*)1;   /* D3D9GL_SKIP_VS=",70,": leave out those vertex shaders' draws */
    if (skip_vs == (const char*)1) skip_vs = getenv("D3D9GL_SKIP_VS");
    if (skip_vs && dev->vs) {
        char id[16];
        snprintf(id, sizeof id, ",%u,", dev->vs->id);
        if (strstr(skip_vs, id)) return 0;
    }
    uint32_t samplers = 0;
    if (g_phases < 0) g_phases = getenv("D3D9GL_PHASES") ? atoi(getenv("D3D9GL_PHASES")) : 0;
#define PHASE_TICKS() (g_phases ? gl9_ticks() : 0)
    int64_t t0 = PHASE_TICKS();
    gl9_prog* p = program(dev, &samplers);
    if (!p) return 0;
    int64_t t1 = PHASE_TICKS();
    g9_perf.t_phase[0] += t1 - t0;
    bind_targets(dev);
    apply_state(dev);
    int64_t t2 = PHASE_TICKS();
    g9_perf.t_phase[1] += t2 - t1;
    if (p != dev->cur_prog) { glUseProgram(p->prog); dev->cur_prog = p; }
    upload_uniforms(dev, p);
    int64_t t3 = PHASE_TICKS();
    g9_perf.t_phase[2] += t3 - t2;
    /* nothing the pass reads changed since the last draw's: its bindings
     * and sampler settings stand (most draws of a material in a row) */
    if (tser != dev->tex_seen || samplers != dev->smp_seen) {
        uint32_t own = dev->tex_ser;
        if (dev != g_back)   /* the worker's: the game's thread sent them before the draw (front_draw) */
            for (int s = 0; s < 16; s++)
                if (((samplers >> s) & 1) && dev->tex[s] && dev->tex[s]->gl) gl9_flush_tex(dev->tex[s]);
        for (int s = 0; s < 16; s++) {
            if (!((samplers >> s) & 1)) continue;
            gl9_tex* t = dev->tex[s];
            if (!t || !t->gl) { bind_unit(dev, s, GL_TEXTURE_2D, white_tex(dev, s)); continue; }
            bind_unit(dev, s, t->cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D, t->gl);
            apply_sampler(dev, s, t);
        }
        dev->tex_seen = tser + (dev->tex_ser - own), dev->smp_seen = samplers;   /* its own bindings counted */
    }
    int64_t t4 = PHASE_TICKS();
    g9_perf.t_phase[3] += t4 - t3;
    /* the same streams, declaration, shader and base vertex as the last
     * draw's attribute pass: its pointers stand */
    if (dev->ael_ok && dev->ael_serial == LAYS(dev) && dev->attr_seen == aser && dev->base_seen == base) {
        g9_perf.t_phase[4] += PHASE_TICKS() - t4;
        return 1;
    }
    uint32_t want = 0;
    GLuint bound = (GLuint)-1;
    if (!dev->ael_ok || dev->ael_serial != LAYS(dev)) {   /* a new declaration or shader */
        dev->ael_n = 0;
        for (int i = 0; i < dev->decl->n && i < 64; i++) {
            const D3DVERTEXELEMENT9* e = &dev->decl->el[i];
            int loc = input_location(dev, e);
            if (loc < 0 || e->Stream >= 16) continue;   /* declaration element unused by this shader */
            struct gl9_ael* a = &dev->ael[dev->ael_n++];
            GLint n;
            decl_type(e->Type, &n, &a->type, &a->norm);
            a->loc = (uint8_t)loc, a->stream = (uint8_t)e->Stream, a->n = (uint8_t)n, a->off = e->Offset;
        }
        dev->ael_ok = 1, dev->ael_serial = LAYS(dev);
    }
    for (int i = 0; i < dev->ael_n; i++) {
        const struct gl9_ael* e = &dev->ael[i];
        gl9_buf* vb = dev->st[e->stream].vb;
        if (!vb) continue;
        int loc = e->loc;
        GLint n = e->n; GLenum type = e->type; GLboolean norm = e->norm;
        UINT stride = dev->st[e->stream].stride;
        intptr_t off = (intptr_t)dev->st[e->stream].off + (intptr_t)base * stride + e->off;
        if (off < 0) { D3D9GL_TODO("negative base vertex"); return 0; }
        want |= 1u << loc;
        /* most draws repeat the previous draw's pointers */
        struct gl9_attr* a = &dev->attr[loc];
        if (a->buf == vb->gl && a->off == off && a->stride == stride && a->type == type && a->n == n &&
            a->norm == norm)
            continue;
        if (vb->gl != bound) glBindBuffer(GL_ARRAY_BUFFER, bound = vb->gl);
        glVertexAttribPointer(loc, n, type, norm, stride, (const void*)off);
        a->buf = vb->gl; a->n = n; a->type = type; a->norm = norm; a->stride = stride; a->off = off;
    }
    uint32_t diff = want ^ dev->attrs_on;
    for (int l = 0; l < 16; l++) {
        if (!((diff >> l) & 1)) continue;
        if ((want >> l) & 1) glEnableVertexAttribArray(l); else glDisableVertexAttribArray(l);
    }
    dev->attrs_on = want;
    dev->attr_seen = aser, dev->base_seen = base;
    g9_perf.t_phase[4] += PHASE_TICKS() - t4;
#undef PHASE_TICKS
    return 1;
}

/* ---- the device methods ---- */
#define DEV gl9_dev* dev = (gl9_dev*)self
#define RECORD(what, a, b, v, nw, p) if (dev->recording) { gl9_sb_add(dev->recording, what, a, b, v, nw, p); return D3D_OK; }

static HRESULT WINAPI dv_QueryInterface(void* self, REFIID iid, void** out) {
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDirect3DDevice9)) {
        gl9_addref(self);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI dv_AddRef(void* self) { return gl9_addref(self); }
static ULONG WINAPI dv_Release(void* self) { return gl9_release(self); }
static HRESULT WINAPI dv_TestCooperativeLevel(void* self) { (void)self; return D3D_OK; }
static UINT WINAPI dv_GetAvailableTextureMem(void* self) { (void)self; return 256u << 20; }
static HRESULT WINAPI dv_EvictManagedResources(void* self) { (void)self; return D3D_OK; }
static HRESULT WINAPI dv_GetDirect3D(void* self, void** out) {
    DEV;
    gl9_addref(dev->d3d);
    *out = dev->d3d;
    return D3D_OK;
}
void gl9_fill_caps(D3DCAPS9* c);
static HRESULT WINAPI dv_GetDeviceCaps(void* self, D3DCAPS9* c) { RBC("dv_GetDeviceCaps"); (void)self; gl9_fill_caps(c); return D3D_OK; }
static HRESULT WINAPI dv_GetDisplayMode(void* self, UINT sc, D3DDISPLAYMODE* m) { RBC("dv_GetDisplayMode");
    DEV;
    if (sc) return D3DERR_INVALIDCALL;
    m->Width = dev->pp.BackBufferWidth;
    m->Height = dev->pp.BackBufferHeight;
    m->RefreshRate = 60;
    m->Format = dev->pp.BackBufferFormat;
    return D3D_OK;
}
static HRESULT WINAPI dv_GetCreationParameters(void* self, D3DDEVICE_CREATION_PARAMETERS* p) { RBC("dv_GetCreationParameters");
    DEV;
    *p = dev->cp;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetCursorProperties(void* self, UINT x, UINT y, void* s) { RBC("+dv_SetCursorProperties");
    (void)self; (void)x; (void)y; (void)s;
    D3D9GL_TODO("SetCursorProperties");
    return D3D_OK;
}
static void WINAPI dv_SetCursorPosition(void* self, int x, int y, DWORD f) { (void)self; (void)x; (void)y; (void)f; }
static BOOL WINAPI dv_ShowCursor(void* self, BOOL show) { (void)self; (void)show; return FALSE; }
static HRESULT WINAPI dv_CreateAdditionalSwapChain(void* self, D3DPRESENT_PARAMETERS* pp, void** out) { RBC("dv_CreateAdditionalSwapChain");
    (void)self; (void)pp; (void)out;
    D3D9GL_TODO("CreateAdditionalSwapChain");
    return D3DERR_INVALIDCALL;
}
static HRESULT WINAPI dv_GetSwapChain(void* self, UINT i, void** out) { RBC("dv_GetSwapChain");
    (void)self; (void)i; (void)out;
    D3D9GL_TODO("GetSwapChain");
    return D3DERR_INVALIDCALL;
}
static UINT WINAPI dv_GetNumberOfSwapChains(void* self) { (void)self; return 1; }

static void create_backbuffer(gl9_dev* dev) {
    D3DPRESENT_PARAMETERS* pp = &dev->pp;
    /* Windowed, the game sizes its viewport from the window, not from the mode
     * it asked for (Reset to 1280x1024 then SetViewport 640x480), so the back
     * buffer follows the window. */
    if (!pp->BackBufferWidth || !pp->BackBufferHeight || pp->Windowed) {
        int w, h;
        UINT mw, mh;
        if (d3d9gl_get_mode(&mw, &mh)) glwin_set_client_size((int)mw, (int)mh);
        glwin_client_size(&w, &h);
        pp->BackBufferWidth = w > 0 ? w : 640;
        pp->BackBufferHeight = h > 0 ? h : 480;
    }
    if (pp->BackBufferFormat == D3DFMT_UNKNOWN) pp->BackBufferFormat = D3DFMT_X8R8G8B8;
#ifndef _WIN32
    if (gl9_rs_pct < 0) {   /* D3D9GL_RES_SCALE (TEST): percent of 960x544 the GPU renders at */
        const char* e = getenv("D3D9GL_RES_SCALE");
        gl9_rs_pct = e && atoi(e) >= 50 && atoi(e) < 100 ? atoi(e) : 0;
        if (gl9_rs_pct) D3D9GL_LOG("[d3d9gl] TEST D3D9GL_RES_SCALE: 960x544 targets at %dx%d%c", gl9_rs(960), gl9_rs(544), 10);
    }
#endif
    if (!pp->BackBufferCount) pp->BackBufferCount = 1;
    dev->backbuf = gl9_surf_new(dev, pp->BackBufferWidth, pp->BackBufferHeight, D3DFMT_A8R8G8B8,
                                D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT);
    dev->backbuf->fmt = pp->BackBufferFormat;
    dev->autodepth = pp->EnableAutoDepthStencil
        ? gl9_surf_new(dev, pp->BackBufferWidth, pp->BackBufferHeight, pp->AutoDepthStencilFormat,
                       D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT)
        : NULL;
    gl9_addref(dev->rt = dev->backbuf);
    if ((dev->ds = dev->autodepth)) gl9_addref(dev->ds);
    dev->rt_dirty = 1;
}
static void drop(void** p) { if (*p) { gl9_release(*p); *p = NULL; } }

static void r_reset(const uint32_t* a);
static HRESULT WINAPI dv_Reset(void* self, D3DPRESENT_PARAMETERS* pp) {
    DEV;
    check_thread(dev, "Reset");
    for (int i = 0; i < 16; i++) { drop((void**)&dev->tex[i]); drop((void**)&dev->st[i].vb); }
    drop((void**)&dev->ib); drop((void**)&dev->vs); drop((void**)&dev->ps); drop((void**)&dev->decl);
    drop((void**)&dev->rt); drop((void**)&dev->ds); drop((void**)&dev->backbuf); drop((void**)&dev->autodepth);
    dev->pp = *pp;
    create_backbuffer(dev);
    *pp = dev->pp;
    reset_state(dev);
    if (dev == gl9_front) {
        uint32_t nw = 2 + sizeof dev->pp / 4;
        uint32_t* a = glq_call(r_reset, nw);
        rec_ref(dev->backbuf), rec_ref(dev->autodepth);
        a[0] = P2U(dev->backbuf), a[1] = P2U(dev->autodepth);
        memcpy(a + 2, &dev->pp, sizeof dev->pp);
        glq_call_end(nw);
    }
    D3D9GL_LOG("Reset: %ux%u fmt %u windowed %d window %p\n", pp->BackBufferWidth, pp->BackBufferHeight,
               pp->BackBufferFormat, pp->Windowed, (void*)pp->hDeviceWindow);
    return D3D_OK;
}

static void blit_init(gl9_dev* dev) {
    static const char* vs =
        "attribute vec4 in0;\nvarying vec2 uv;\n"
        "void main() { uv = in0.zw; gl_Position = vec4(in0.xy, 0.0, 1.0); }\n";
    static const char* ps =
        "uniform sampler2D s0;\nvarying vec2 uv;\n"
        "void main() { gl_FragColor = vec4(texture2D(s0, uv).rgb, 1.0); }\n";
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, ps);
    if (!v || !f) return;   /* no blit: Present shows nothing rather than crash */
    dev->blit_prog = glCreateProgram();
    glAttachShader(dev->blit_prog, v);
    glAttachShader(dev->blit_prog, f);
    glBindAttribLocation(dev->blit_prog, 0, "in0");
    glLinkProgram(dev->blit_prog);
    glUseProgram(dev->blit_prog);
    glUniform1i(glGetUniformLocation(dev->blit_prog, "s0"), 0);
    /* the back buffer's row 0 is the top of the picture */
    static const float quad[16] = { -1, -1, 0, 1,  1, -1, 1, 1,  -1, 1, 0, 0,  1, 1, 1, 0 };
    glGenBuffers(1, &dev->blit_vb);
    glBindBuffer(GL_ARRAY_BUFFER, dev->blit_vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
}

/* Shadows done cheaply (render.c): the game's stencil volumes and alpha mask
 * stand, but in place of its second, shadowed pass over the whole scene one
 * quad over the target scales its colour by tint wherever the device's
 * stencil test (the game's, as set for that pass) passes. */
static GLuint g_dark_prog;
static GLint g_dark_col;
static GLuint lr_link(const char* vs, const char* ps, int unit);
static void r_darken(const uint32_t* a);
static void x_darken(const ft_w* a);
void gl9_shadow_darken(void* self, float r, float g, float b) {
    gl9_dev* dev = (gl9_dev*)self;
    if (ft_role == 1) {   /* R with the front thread: X records it */
        ft_w* a = ft_begin(x_darken, 4);
        a[0] = (ft_w)self, a[1] = f2dw(r), a[2] = f2dw(g), a[3] = f2dw(b);
        ft_end();
        return;
    }
    if (dev == gl9_front) { rec3(r_darken, f2dw(r), f2dw(g), f2dw(b)); dev->draws++; return; }
#ifdef __vita__
#endif
    if (!g_dark_prog) {
        static const char* vs = "attribute vec4 in0;\nvoid main() { gl_Position = vec4(in0.xy, 0.0, 1.0); }\n";
        static const char* ps = "uniform vec4 col;\nvoid main() { gl_FragColor = col; }\n";
        /* through the program cache: two compiles were ~390 ms on the first frame of play */
        if (!dev->blit_vb || !(g_dark_prog = lr_link(vs, ps, -1))) return;
        g_dark_col = glGetUniformLocation(g_dark_prog, "col");
    }
    lr_end(dev);
    bind_targets(dev);
    dev->state_dirty = 1;
    apply_state(dev);   /* the game's stencil test and viewport; the rest is the quad's */
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ZERO, GL_ONE);
    glColorMask(1, 1, 1, 0);
    glDepthMask(GL_FALSE);
    glUseProgram(g_dark_prog);
    dev->cur_prog = NULL;
    const GLfloat col[4] = { r, g, b, 1.0f };
    glUniform4fv(g_dark_col, 1, col);
    glBindBuffer(GL_ARRAY_BUFFER, dev->blit_vb);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 16, 0);
    dev->attr[0].buf = 0;
    dev->attr_ser++;
    for (int l = 1; l < 16; l++) if ((dev->attrs_on >> l) & 1) glDisableVertexAttribArray(l);
    glEnableVertexAttribArray(0);
    dev->attrs_on = 1;
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    dev->draws++;
    dev->state_dirty = 1;
    dev->gls.valid = 0;
}
/* the device as the shadowed pass leaves it: colour without alpha, the
 * stencil test "ref <= stencil" (the volumes' count or the blobs') */
static int g_mframes, g_mvol;   /* R's copies with the front thread (gl9_ft_mirror) */
static DWORD g_mrs[256];
static void x_darken(const ft_w* a) {
    float c[3];
    for (int i = 0; i < 3; i++) { uint32_t w = (uint32_t)a[1 + i]; memcpy(&c[i], &w, 4); }
    gl9_shadow_darken((void*)a[0], c[0], c[1], c[2]);
}
int gl9_frames(void* self) { return ft_role == 1 ? g_mframes : ((const gl9_dev*)self)->frames; }
int gl9_shadow_pass(void* self) {
    const gl9_dev* dev = (const gl9_dev*)self;
    if (ft_role == 1)
        return (g_mrs[D3DRS_COLORWRITEENABLE] & 15) == 7 && g_mrs[D3DRS_STENCILENABLE]
            && g_mrs[D3DRS_STENCILFUNC] == D3DCMP_LESSEQUAL && g_mvol == g_mframes + 1;
    return (dev->rs[D3DRS_COLORWRITEENABLE] & 15) == 7 && dev->rs[D3DRS_STENCILENABLE]
        && dev->rs[D3DRS_STENCILFUNC] == D3DCMP_LESSEQUAL
        && dev->vol_frame == dev->frames + 1;   /* not the last frame's state at this frame's volumes */
}

/* D3D9GL_SHOT=N:DIR saves every Nth presented frame as DIR/shot_FRAME.bmp, for
 * checking a run's picture without watching it. */
#ifndef _WIN32
static char g_shot_dir[200];
static int g_shot_every;
static int64_t g_shot_last;
#endif
#ifndef _WIN32
/* the bound target, half size, 24-bit, as a BMP */
static int g_shot_alpha;   /* D3D9GL_STEPSHOT=2 saves the alpha channel as grey */
/* px: the w x h RGBA readback, bottom row first, as a BMP wants */
static void write_half_bmp(const char* path, const unsigned char* px, int w, int h, int alpha) {
    int ow = w / 2, oh = h / 2, row = (ow * 3 + 3) & ~3;
    unsigned char* out = malloc((size_t)row * oh);
    if (out) {
        for (int y = 0; y < oh; y++)
            for (int x = 0; x < ow; x++) {
                const unsigned char* p = px + ((size_t)(2 * y) * w + 2 * x) * 4;
                unsigned char* o = out + (size_t)y * row + x * 3;
                if (alpha) o[0] = o[1] = o[2] = p[3]; else
                o[0] = p[2], o[1] = p[1], o[2] = p[0];
            }
        FILE* f = fopen(path, "wb");
        if (f) {
            unsigned char hd[54] = { 'B', 'M' };
            uint32_t v[] = { 54u + (uint32_t)row * oh, 0, 54, 40, (uint32_t)ow, (uint32_t)oh };
            memcpy(hd + 2, v, sizeof v);
            hd[26] = 1, hd[28] = 24;
            fwrite(hd, 1, sizeof hd, f);
            fwrite(out, 1, (size_t)row * oh, f);
            fclose(f);
        }
    }
    free(out);
}
static void save_half_bmp(const char* path, int w, int h) {
    unsigned char* px = malloc((size_t)w * h * 4);
    if (px) {
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
        write_half_bmp(path, px, w, h, g_shot_alpha);
    }
    free(px);
}
/* a scripted run's shots: only the readback on the frame; the halving, the
 * memory card's write and the oldest shot's delete (~200 ms a shot, every
 * 5 s, all of it in the tests' averages until run 289) on a thread of their
 * own, at a low priority. old: the shot to delete, or "" */
#ifdef DRV_SIM_PRE_H   /* the sim: on the frame, as before */
static int save_half_bmp_async(const char* path, const char* old, int w, int h) {
    if (*old) remove(old);
    save_half_bmp(path, w, h);
    return 1;
}
#else
#include <psp2/kernel/threadmgr.h>
#include <pthread.h>
static struct { char path[256], old[256]; unsigned char* px; int w, h; } g_shot_job;
volatile int g_shot_busy;   /* vita_main.c card_note names it */
static SceUID g_shot_sema = -1;
int drv_ok(const char* what, int r);   /* vita_main.c */
static void* shot_writer(void* arg) {   /* one thread for the run, woken for each shot */
    (void)arg;
    drv_ok("the shots' priority", sceKernelChangeThreadPriority(0, 0x10000100 + 31));   /* below the game's threads; +60, as it was, is refused */
    for (;;) {
        sceKernelWaitSema(g_shot_sema, 1, NULL);
        if (*g_shot_job.old) remove(g_shot_job.old);
        write_half_bmp(g_shot_job.path, g_shot_job.px, g_shot_job.w, g_shot_job.h, 0);
        g_shot_busy = 0;
    }
    return NULL;
}
static int shot_writer_up(void) {
    static int tried;
    if (!tried) {
        tried = 1;
        g_shot_sema = sceKernelCreateSema("d3d9gl_shot", 0, 0, 1, NULL);
        /* a pthread, as glq's and the draw's are: sceKernelStartThread of a
         * sceKernelCreateThread one returned -1 here (run 288) */
        pthread_t th;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 0x10000);
        int r = g_shot_sema < 0 ? -1 : pthread_create(&th, &at, shot_writer, NULL);
        pthread_attr_destroy(&at);
        if (r) {
            fprintf(stderr, "[shot] no writer thread (sema 0x%X, pthread_create %d): shots written on the frame\n", g_shot_sema, r);
            g_shot_sema = -1;
        }
        else pthread_detach(th);
    }
    return g_shot_sema >= 0;
}
/* 0 when the last shot is still being written: this one is skipped */
static int save_half_bmp_async(const char* path, const char* old, int w, int h) {
    static unsigned char* px;   /* the readback, kept: the writer is done with it when g_shot_busy is 0 */
    static size_t px_size;
    if (g_shot_busy) return 0;
    if (px_size < (size_t)w * h * 4) {
        free(px);
        px_size = (size_t)w * h * 4;
        px = malloc(px_size);
        if (!px) { px_size = 0; return 0; }
    }
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);   /* ~15 ms for the GL queue, ~38 to read (run 287) */
    snprintf(g_shot_job.path, sizeof g_shot_job.path, "%s", path);
    snprintf(g_shot_job.old, sizeof g_shot_job.old, "%s", old);
    g_shot_job.px = px, g_shot_job.w = w, g_shot_job.h = h;
    g_shot_busy = 1;
    if (!shot_writer_up() || sceKernelSignalSema(g_shot_sema, 1) < 0) {
        if (*old) remove(old);
        write_half_bmp(path, px, w, h, 0);   /* no thread: as before */
        g_shot_busy = 0;
    }
    return 1;
}
#endif
#endif
static void shot(int frame, int w, int h) {
#ifdef _WIN32
    static int every = -1;
    static char dir[MAX_PATH];
    if (every < 0) {
        const char* e = getenv("D3D9GL_SHOT");
        every = 0;
        if (e && sscanf(e, "%d:%259[^\n]", &every, dir) != 2) every = 0;
    }
    if (every <= 0 || frame % every || w <= 0 || h <= 0) return;
    unsigned char* px = malloc((size_t)w * h * 4);
    if (!px) return;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_BGRA_EXT, GL_UNSIGNED_BYTE, px);
    char path[MAX_PATH + 32];
    snprintf(path, sizeof path, "%s/shot_%05d.bmp", dir, frame);
    FILE* f = fopen(path, "wb");
    if (f) {
        BITMAPFILEHEADER fh = { 0x4D42, 0, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER) };
        BITMAPINFOHEADER ih = { sizeof ih, w, h, 1, 32, BI_RGB };
        fh.bfSize = fh.bfOffBits + (DWORD)w * h * 4;
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&ih, sizeof ih, 1, f);
        fwrite(px, 4, (size_t)w * h, f);
        fclose(f);
    }
    free(px);
#else   /* the Vita: d3d9gl_set_shots, every so many ms, half size, 24-bit */
    if (g_shot_every <= 0 || w <= 0 || h <= 0) return;
    int64_t now = gl9_ticks();
    if (g_shot_last && gl9_ms(now - g_shot_last) < g_shot_every) return;
    g_shot_last = now;
    char path[256];
    snprintf(path, sizeof path, "%s/shot_%05d.bmp", g_shot_dir, frame);
    /* the newest 20 only: hundreds of them, fetched and deleted one by
     * one over FTP, have taken the Vita's FTP plugin down */
    static int kept[20], nkept;
    char old[256] = "";
#ifdef DRV_SIM_PRE_H   /* the sim keeps every one: no FTP */
    if (0)
#else
    if (nkept >= 20)
#endif
        snprintf(old, sizeof old, "%s/shot_%05d.bmp", g_shot_dir, kept[nkept % 20]);
    if (!save_half_bmp_async(path, old, w, h)) return;
    kept[nkept++ % 20] = frame;
#endif
}
#ifndef _WIN32
void d3d9gl_set_shots(const char* dir, int every_ms) {
    snprintf(g_shot_dir, sizeof g_shot_dir, "%s", dir);
    g_shot_every = every_ms;
}
#endif

/* D3D9GL_HITCH=ms: log each frame longer than that with what the device did
 * in it, and every 600 frames the average and worst. "game" is the time
 * outside everything counted: the game's own work, or waiting in a driver. */
static int64_t g_t_present;   /* dv_Present's start: its own time is the swap's start less this */
static int64_t g_t_blit;      /* of which the back buffer's blit (its draw call) */
int gl9_gpuab_mode;   /* D3D9GL_GPUAB's current class (prepare) */
static void hitch(gl9_dev* dev, int64_t t_swap) {
    static int init;
    static double limit, sum, worst;
    static int64_t last;
    static int slow, n;
    static int64_t ph[6];
    if (!init) {
        const char* e = getenv("D3D9GL_HITCH");
        init = 1;
        limit = e ? atof(e) : 0;
        if (limit > 0) D3D9GL_LOG("logging frames over %.1f ms\n", limit);
    }
    int64_t now = gl9_ticks();
    gl9_perf p = g9_perf;
    memset(&g9_perf, 0, sizeof g9_perf);
    {   /* D3D9GL_GPUAB (prepare, above): modes 0,1,0,2,...,0,6; each logs its frames' average and worst */
        static int every = -1, seg, step, segn;
        static int64_t seg_t0;
        static double seg_worst;
        static int64_t prevt;
        static const int seq[] = { 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6 };
        if (every < 0) every = getenv("D3D9GL_GPUAB") ? atoi(getenv("D3D9GL_GPUAB")) : 0;
        if (every > 0) {
            dev->draw_in_frame = 0;
            double f = prevt ? gl9_ms(now - prevt) : 0;
            prevt = now;
            if (seg++ >= 10) {   /* the first 10 frames of a mode settle */
                if (!segn) seg_t0 = now;
                else if (f > seg_worst) seg_worst = f;
                segn++;
            }
            if (seg >= every + 10) {
                if (segn > 1) D3D9GL_LOG("[gpuab] mode %d: %.2f ms a frame, worst %.1f, %d draws\n", seq[step],
                                         gl9_ms(now - seg_t0) / (segn - 1), seg_worst, dev->draws);
                step = (step + 1) % (int)(sizeof seq / sizeof seq[0]);
                gl9_gpuab_mode = seq[step];
                seg = segn = 0, seg_worst = 0;
            }
        }
    }
    if (limit <= 0) return;
    if (!last) { last = now; return; }
    double frame = gl9_ms(now - last), swap = gl9_ms(now - t_swap);
    last = now;
    double sh = gl9_ms(p.t_shader), pr = gl9_ms(p.t_program), up = gl9_ms(p.t_upload);
    double tn = gl9_ms(p.t_tex_new), ul = gl9_ms(p.t_unlock);
    double dr = gl9_ms(p.t_draw) - sh - pr - up;    /* compiles and uploads happen inside draws */
    if (dr < 0) dr = 0;
    sum += frame;
    n++;
    for (int i = 0; i < 5; i++) ph[i] += p.t_phase[i];
    ph[5] += p.t_draw;
    if (frame > worst) worst = frame;
    {   /* play frames (>= 400 draws, not a load's 250+ ms): run totals with a 0.5 ms histogram for percentiles */
        static int ph_n, ph_over, ph_hist[200];
        static double ph_sum;
        if (dev->draws >= 400 && frame < 250) {
            ph_n++, ph_sum += frame, ph_over += frame > 33.4;
            int b = (int)(frame * 2);
            ph_hist[b < 199 ? b : 199]++;
        }
        if (n == 599 && ph_n) {
            int pc[3] = { 50, 90, 99 }, v[3], acc = 0, k = 0;
            for (int b = 0; b < 200 && k < 3; b++) {
                acc += ph_hist[b];
                while (k < 3 && acc * 100LL >= (long long)pc[k] * ph_n) v[k++] = b;
            }
            while (k < 3) v[k++] = 199;
            D3D9GL_LOG("[play] %d frames: %.2f ms average, p50 %.1f p90 %.1f p99 %.1f, %d over 33.4 (%.1f%%)\n", ph_n,
                       ph_sum / ph_n, v[0] * 0.5 + 0.5, v[1] * 0.5 + 0.5, v[2] * 0.5 + 0.5, ph_over, 100.0 * ph_over / ph_n);
        }
    }
    if (frame > limit) {
        slow++;
        D3D9GL_LOG("frame %d took %.1f ms: present %.1f (blit %.1f), swap %.1f, %d shaders %.1f, %d programs %.1f, "
                   "%d uploads %lld KB %.1f, %d new textures %.1f, %d unlocks %lld KB %.1f, %d draws %.1f; game %.1f\n",
                   dev->frames + 1, frame, gl9_ms(t_swap - g_t_present), gl9_ms(g_t_blit), swap, p.shaders, sh, p.programs, pr, p.uploads, p.upload_bytes >> 10, up,
                   p.tex_new, tn, p.unlocks, p.unlock_bytes >> 10, ul, dev->draws, dr,
                   frame - swap - sh - pr - up - tn - ul - dr);
        if (p.load_swaps) D3D9GL_LOG("  %d swaps in it for room for uploads\n", p.load_swaps);
#ifdef __vita__
        static uint32_t seen_h, seen_s;
        if (gl9_progcache_hits != seen_h || gl9_progcache_saves != seen_s)
            D3D9GL_LOG("  program cache: %u restored, %u saved (in all %u, %u)\n", gl9_progcache_hits - seen_h,
                       gl9_progcache_saves - seen_s, gl9_progcache_hits, gl9_progcache_saves);
        seen_h = gl9_progcache_hits, seen_s = gl9_progcache_saves;
#endif
        if (g_phases > 0 && dev->draws >= 1000)   /* play: where the draws' own time went (the 600-frame summary rarely comes) */
            D3D9GL_LOG("  draw phases: program %.1f, state %.1f, uniforms %.1f, textures %.1f, attributes %.1f\n",
                       gl9_ms(p.t_phase[0]), gl9_ms(p.t_phase[1]), gl9_ms(p.t_phase[2]), gl9_ms(p.t_phase[3]),
                       gl9_ms(p.t_phase[4]));
    }
    if (n == 600) {
        if (g_phases > 0) D3D9GL_LOG("draw phases over 600 frames, ms/frame: program %.2f, state %.2f, uniforms %.2f, "
                   "textures %.2f, attributes %.2f, total in draws %.2f\n",
                   gl9_ms(ph[0]) / n, gl9_ms(ph[1]) / n, gl9_ms(ph[2]) / n, gl9_ms(ph[3]) / n, gl9_ms(ph[4]) / n,
                   gl9_ms(ph[5]) / n);
        memset(ph, 0, sizeof ph);
        D3D9GL_LOG("last 600 frames: %.2f ms average, worst %.1f, %d over %.1f ms\n", sum / n, worst, slow, limit);
        sum = worst = 0;
        n = slow = 0;
    }
}

int gl9_frame_draws;
volatile uint32_t gl9_pd;
int gl9_pd_check, gl9_prof;
int gl9_front_draws(void) { return gl9_front ? gl9_front->draws : 0; }   /* rthread.c DRV_PD_AB */
int gl9_front_frames(void) { return gl9_front ? gl9_front->frames : 0; }   /* vita_main.c log_writer */

static void drawstat_dump(gl9_dev* dev);   /* D3D9GL_DRAWSTATS, below */
static void drawseq_note(gl9_dev* dev, const char* what, uint32_t a);
/* ---- the spray's small pass (D3D9GL_SPRAY_LR, above vs_object) ---- */
#ifdef __vita__
static uint32_t lr_hash(const char* t) {   /* FNV-1a, salted apart from the game's shader hashes */
    uint32_t h = 0x811C9DC5u ^ 0x4C52u;
    while (*t) h = (h ^ (uint8_t)*t++) * 0x01000193u;
    return h;
}
/* from the program cache when it is there: a compile is ~200 ms each, on the first frame of play */
static GLuint lr_link(const char* vs, const char* ps, int unit) {
    uint32_t hv = lr_hash(vs), hp = lr_hash(ps);
    GLuint pr = progcache_load_h(hv, hp);
    if (!pr) {
        GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, ps);
        if (!v || !f) return 0;
        pr = glCreateProgram();
        glAttachShader(pr, v);
        glAttachShader(pr, f);
        glBindAttribLocation(pr, 0, "in0");
        glLinkProgram(pr);
        GLint ok = 0;
        glGetProgramiv(pr, GL_LINK_STATUS, &ok);
        if (!ok) { glDeleteProgram(pr); return 0; }
        progcache_save_h(hv, hp, pr);
    }
    glUseProgram(pr);
    if (unit >= 0) glUniform1i(glGetUniformLocation(pr, "s0"), unit);   /* -1: no sampler */
    return pr;
}
/* the small target over the scene */
static GLuint lr_program(void) {
    return lr_link("attribute vec4 in0;\nvarying vec2 uv;\n"
                   "void main() { uv = in0.xy * 0.5 + 0.5; gl_Position = vec4(in0.xy, 0.0, 1.0); }\n",
                   "uniform sampler2D s0;\nvarying vec2 uv;\n"
                   "void main() { gl_FragColor = texture2D(s0, uv); }\n", 0);
}
/* the scene's depth (the texture on LR_UNIT) into the target's own depth
 * buffer, for the hardware depth test: one layer, colour masked off */
static GLuint lr_depth_program(void) {
    return lr_link("attribute vec4 in0;\nvarying vec2 uv;\n"
                   "void main() { uv = in0.xy * 0.5 + 0.5; gl_Position = vec4(in0.xy, 0.0, 1.0); }\n",
                   "uniform sampler2D s0;\nvarying vec2 uv;\n"
                   "void main() { gl_FragColor = vec4(0.0); gl_FragDepth = texture2D(s0, uv).x; }\n", LR_UNIT);
}
static int lr_init(gl9_dev* dev) {
    if (!dev->blit_vb || !(g_lr.prog = lr_program()) || !(g_lr.dprog = lr_depth_program())) {
        dev->cur_prog = NULL;
        D3D9GL_LOG("the spray's small pass is off: %s\n", dev->blit_vb ? "its programs did not build" : "no blit quad");
        return 0;
    }
    dev->cur_prog = NULL;
    glGenTextures(1, &g_lr.tex);
    bind_unit(dev, LR_UNIT, GL_TEXTURE_2D, g_lr.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, LR_W, LR_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenTextures(1, &g_lr.depth);
    glGenFramebuffers(1, &g_lr.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_lr.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_lr.tex, 0);
    glGenRenderbuffers(1, &g_lr.rb);   /* the target's own depth, a copy of the scene's */
    glBindRenderbuffer(GL_RENDERBUFFER, g_lr.rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, LR_W, LR_H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_lr.rb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_lr.rb);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, dev->fbo_bound);
    if (st != GL_FRAMEBUFFER_COMPLETE) { D3D9GL_LOG("the spray's small target is incomplete: 0x%X\n", st); return 0; }
    D3D9GL_LOG("the spray's small target: %dx%d\n", LR_W, LR_H);
    return 1;
}
/* blit_vb's quad on attribute 0, the rest off, drawn with the bound program */
static void lr_quad(gl9_dev* dev) {
    glBindBuffer(GL_ARRAY_BUFFER, dev->blit_vb);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 16, 0);
    dev->attr[0].buf = 0;
    dev->attr_ser++;
    for (int l = 1; l < 16; l++) if ((dev->attrs_on >> l) & 1) glDisableVertexAttribArray(l);
    glEnableVertexAttribArray(0);
    dev->attrs_on = 1;
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    dev->cur_prog = NULL;
    dev->state_dirty = 1;
    dev->gls.valid = 0;
}
static int lr_begin(gl9_dev* dev) {
    bind_targets(dev);   /* the scene's framebuffer, whose depth the pass copies */
    if (!g_lr.fbo && !lr_init(dev)) { g_lr.failed = 1; return 0; }
    g_lr.scene_fbo = dev->fbo_bound, g_lr.scene_ds = dev->ds->rb;
    if (g_lr.kept != g_lr.scene_fbo) glwin_keep_depth(), g_lr.kept = g_lr.scene_fbo;
    bind_unit(dev, LR_UNIT, GL_TEXTURE_2D, g_lr.depth);
    glwin_depth_texture((int)dev->rt->w, (int)dev->rt->h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, g_lr.fbo);
    dev->fbo_bound = g_lr.fbo;
    glViewport(0, 0, LR_W, LR_H);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);   /* nothing drawn: all of the scene shows */
    glClear(GL_COLOR_BUFFER_BIT);
    glDepthRange(0.0, 1.0);   /* the scene's depth into the target's, once */
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glDepthMask(GL_TRUE);
    glDisable(GL_STENCIL_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(0, 0, 0, 0);
    glUseProgram(g_lr.dprog);
    lr_quad(dev);
    glColorMask(1, 1, 1, 1);
    g_lr.active = 1;
#ifdef __vita__
#endif
    return 1;
}
/* after prepare: the draw's state as the pass wants it */
static void lr_state(gl9_dev* dev) {
    glViewport(0, 0, LR_W, LR_H);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    if (dev->rs[D3DRS_DESTBLEND] == D3DBLEND_ONE) glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
    else glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
    glColorMask(1, 1, 1, 1);
    dev->state_dirty = 1;
    dev->gls.valid = 0;   /* the next draw sets its own again */
}
/* the small target laid over the scene */
static void lr_end_(gl9_dev* dev) {
    if (!g_lr.active) return;
    g_lr.active = 0, g_lr.draw = 0;
    glBindFramebuffer(GL_FRAMEBUFFER, g_lr.scene_fbo);
    dev->fbo_bound = g_lr.scene_fbo;
    glViewport(0, 0, gl9_rs(LR_SCENE_W), gl9_rs(LR_SCENE_H));
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_POLYGON_OFFSET_FILL);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFuncSeparate(GL_ONE, GL_SRC_ALPHA, GL_ZERO, GL_ONE);
    glColorMask(1, 1, 1, 0);
    glUseProgram(g_lr.prog);
    bind_unit(dev, 0, GL_TEXTURE_2D, g_lr.tex);
    lr_quad(dev);
}
/* An explosion lays smoke (over) and fire (added) by turns, 21 stretches a
 * picture: with the fire left out each change closed the pass and the next
 * smoke opened it again, 11 passes, 24 scenes on the chip and 40 ms a
 * picture (Vita, 2026-12-27). The fire goes along while the pass is open:
 * colour added, what shows of the scene untouched, so the sum laid over is
 * the same in the same order. By itself it stays at full size.
 * D3D9GL_SPRAY_ADD=0: left out, as before. */
#ifdef DRV_SIM_PRE_H
static int g_tri_way = -1;   /* the simulator's comparison below */
#endif
static int lr_add(void) {
    static int on = -1;
#ifdef DRV_SIM_PRE_H
    if (g_tri_way >= 0) return g_tri_way == 1;
#endif
    if (on < 0) { const char* e = getenv("D3D9GL_SPRAY_ADD"); on = !e || atoi(e) != 0; }
    return on;
}
/* a spray draw onto the scene, in states the pass reproduces */
static int lr_wants(gl9_dev* dev) {
#ifdef DRV_SIM_PRE_H
    if (g_tri_way == 3) return 0;
#endif
    if (!lr_enabled() || g_lr.failed || !dev->vs || !dev->ps || dev->vs->chash != LR_VS || dev->ps->chash != LR_PS) return 0;
    const DWORD* rs = dev->rs;
    return dev->rt && dev->rt == dev->backbuf && dev->rt->w == LR_SCENE_W && dev->rt->h == LR_SCENE_H && dev->ds && rs[D3DRS_ZENABLE]
        && (rs[D3DRS_ZFUNC] == D3DCMP_LESSEQUAL || rs[D3DRS_ZFUNC] == 2 /* LESS */)
        && rs[D3DRS_ALPHABLENDENABLE] && rs[D3DRS_SRCBLEND] == D3DBLEND_SRCALPHA
        && (rs[D3DRS_DESTBLEND] == D3DBLEND_INVSRCALPHA || (rs[D3DRS_DESTBLEND] == D3DBLEND_ONE && g_lr.active && lr_add()))
        && rs[D3DRS_BLENDOP] == D3DBLENDOP_ADD && !rs[D3DRS_SEPARATEALPHABLENDENABLE] && !rs[D3DRS_STENCILENABLE]
        && !rs[D3DRS_SCISSORTESTENABLE] && (rs[D3DRS_COLORWRITEENABLE] & 7) == 7 && !vp_inside(dev, &dev->vp);
}
/* before a draw on the device that draws: into the pass or not */
static void lr_route(gl9_dev* dev) {
    int want = lr_wants(dev);
    {   /* D3D9GL_SPRAY_LOG=1: passes opened a picture, and the states of the shader's draws left out. =2: only pictures with more than one pass, and what closed them */
        static int log = -1, frame = -1, opened, left, nw; static DWORD ls, ld; static struct { int line; uint32_t vs, ps; } why[6], shut;
        if (log < 0) log = getenv("D3D9GL_SPRAY_LOG") ? atoi(getenv("D3D9GL_SPRAY_LOG")) : 0;
        if (log == 2 && !want && g_lr.active) shut.vs = dev->vs ? (uint32_t)dev->vs->chash : 0, shut.ps = dev->ps ? (uint32_t)dev->ps->chash : 0, shut.line = -1;
        if (log && dev->vs && dev->ps && dev->vs->chash == LR_VS && dev->ps->chash == LR_PS) {
            if (frame != dev->frames) {
                if (log == 1 ? opened + left : opened > 1) {
                    char w[256]; int k = 0; w[0] = 0;
                    if (log == 2) for (int q = 0; q < nw; q++) k += snprintf(w + k, sizeof w - k, " %d:%08X/%08X", why[q].line, (unsigned)why[q].vs, (unsigned)why[q].ps);
                    fprintf(stderr, "[spray] picture %d: %d passes, %d left out (last: src %u dst %u)%s%s\n", frame, opened, left, (unsigned)ls, (unsigned)ld, k ? " closed by" : "", w);
                }
                frame = dev->frames, opened = left = nw = 0;
            }
            if (want && !g_lr.active) { if (opened && nw < 6) { why[nw] = shut; if (shut.line != -1) why[nw].line = g_lr_line, why[nw].vs = why[nw].ps = 0; nw++; } opened++; shut.line = 0; }
            if (!want) left++, ls = dev->rs[D3DRS_SRCBLEND], ld = dev->rs[D3DRS_DESTBLEND];
        }
    }
    if (!want && g_lr.active) lr_end(dev);
    if (want && !g_lr.active && !lr_begin(dev)) want = 0;
    g_lr.draw = want;
}
#else
static void lr_end_(gl9_dev* dev) { (void)dev; }
static void lr_route(gl9_dev* dev) { (void)dev; }
static void lr_state(gl9_dev* dev) { (void)dev; }
#endif

/* DRV_OCCQ (occq.h): the boxes the traversal kept, drawn at the present
 * against the frame's finished depth with a query each (colour and depth
 * writes off); an earlier slot's answers read once the GPU has them. Runs
 * where present_blit runs (the GL thread). The view-projection is the one
 * most of the frame's depth-writing back-buffer draws used (vc0-3). */
#include "occq.h"
oq_slot oq_slots[OQ_SLOTS];
volatile uint32_t oq_seq;
uint32_t oq_hid[2][OQ_MAX];
volatile int oq_hidn[2];
int oq_on(void) { static int on = -1; if (on < 0) on = !getenv("DRV_OCCQ") || atoi(getenv("DRV_OCCQ")); return on; }
static float g_oq_vp[4][16]; static int g_oq_vpn[4], g_oq_nvp;
static void oq_draw(gl9_dev* dev) {
    if (!oq_on() || dev->rt != dev->backbuf || !dev->rs[D3DRS_ZENABLE] || !dev->rs[D3DRS_ZWRITEENABLE]) return;
    const float* m = &dev->vsc[0][0];
    int i;
    for (i = 0; i < g_oq_nvp && memcmp(g_oq_vp[i], m, 64); i++) {}
    if (i == g_oq_nvp) { if (i == 4) return; memcpy(g_oq_vp[i], m, 64), g_oq_vpn[i] = 0, g_oq_nvp++; }
    g_oq_vpn[i]++;
}
#ifndef GL_ANY_SAMPLES_PASSED
#define GL_ANY_SAMPLES_PASSED 0x8C2F
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif
#if defined(_WIN32) || defined(DRV_SIM_PRE_H)   /* Windows and the sim: GL 1.5 / 3.3 entry points through SDL */
void* SDL_GL_GetProcAddress(const char* name);
#if defined(__i386__) || defined(_M_IX86)
#define OQ_CC __stdcall
#else
#define OQ_CC
#endif
static void (OQ_CC* oq_gen)(GLsizei, GLuint*);
static void (OQ_CC* oq_begin)(GLenum, GLuint);
static void (OQ_CC* oq_end)(GLenum);
static void (OQ_CC* oq_get)(GLuint, GLenum, GLuint*);
static int oq_load(void) {
    *(void**)&oq_gen = SDL_GL_GetProcAddress("glGenQueries"), *(void**)&oq_begin = SDL_GL_GetProcAddress("glBeginQuery");
    *(void**)&oq_end = SDL_GL_GetProcAddress("glEndQuery"), *(void**)&oq_get = SDL_GL_GetProcAddress("glGetQueryObjectuiv");
    return oq_gen && oq_begin && oq_end && oq_get;
}
#else
#define oq_gen glGenQueries
#define oq_begin glBeginQuery
#define oq_end glEndQuery
#define oq_get glGetQueryObjectuiv
static int oq_load(void) { return 1; }
#endif
static int oq_kcmp(const void* a, const void* b) { uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b; return x < y ? -1 : x > y; }
static void oq_present(gl9_dev* dev) {
    if (!oq_on()) return;
    static int init;
    static GLuint prog, ib, vb[OQ_SLOTS], q[OQ_SLOTS][OQ_MAX];
    static GLint l_vp = -1, l_fix = -1;
    static uint32_t issued[OQ_SLOTS];
    static GLuint qc[OQ_SLOTS], vbc;   /* the spot that must show if there is depth */
    if (!init) {
        init = -1;
        static const char* vs =
            "attribute vec3 in0;\nuniform mat4 u_vp;\nuniform vec4 u_posfix;\n"
            "void main() {\n  vec4 p = u_vp * vec4(in0, 1.0);\n  gl_Position = p;\n"
            "  gl_Position.xy += u_posfix.xy * p.w;\n  gl_Position.y *= u_posfix.z;\n  gl_Position.z = p.z * 2.0 - p.w;\n}\n";
        static const char* ps = "void main() { gl_FragColor = vec4(0.0); }\n";
        GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, ps);
        if (!v || !f || !oq_load()) { D3D9GL_LOG("[occq] no shaders or queries: off\n"); return; }
        prog = glCreateProgram();
        glAttachShader(prog, v), glAttachShader(prog, f);
        glBindAttribLocation(prog, 0, "in0");
        glLinkProgram(prog);
        l_vp = glGetUniformLocation(prog, "u_vp"), l_fix = glGetUniformLocation(prog, "u_posfix");
        static const uint8_t face[36] = { 0,2,1, 1,2,3, 4,5,6, 5,7,6, 0,1,4, 1,5,4, 2,6,3, 3,6,7, 0,4,2, 2,4,6, 1,3,5, 3,7,5 };
        uint16_t* ix = (uint16_t*)malloc(OQ_MAX * 36 * 2);
        if (!ix) return;
        for (int i = 0; i < OQ_MAX; i++) for (int k = 0; k < 36; k++) ix[i * 36 + k] = (uint16_t)(i * 8 + face[k]);
        glGenBuffers(1, &ib);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, OQ_MAX * 36 * 2, ix, GL_STATIC_DRAW);
        free(ix);
        glGenBuffers(OQ_SLOTS, vb);
        for (int s = 0; s < OQ_SLOTS; s++) oq_gen(OQ_MAX, q[s]);
        oq_gen(OQ_SLOTS, qc);
        {   /* two triangles in the middle of the screen, just behind the near plane */
            static const float spot[18] = { -0.125f,-0.125f,0.001f, 0.125f,-0.125f,0.001f, -0.125f,0.125f,0.001f, 0.125f,-0.125f,0.001f, 0.125f,0.125f,0.001f, -0.125f,0.125f,0.001f };
            glGenBuffers(1, &vbc), glBindBuffer(GL_ARRAY_BUFFER, vbc), glBufferData(GL_ARRAY_BUFFER, sizeof spot, spot, GL_STATIC_DRAW);
        }
        init = 1;
        D3D9GL_LOG("[occq] on: %d slots of %d boxes\n", OQ_SLOTS, OQ_MAX);
    }
    if (init < 0) return;
    /* the answers, oldest slot first */
    for (;;) {
        int s = -1;
        for (int k = 0; k < OQ_SLOTS; k++)
            if (oq_slots[k].state == 3 && (s < 0 || (int32_t)(oq_slots[k].frame - oq_slots[s].frame) < 0)) s = k;
        if (s < 0) break;
        uint32_t n = issued[s];
        GLuint av = 1;
        if (n) oq_get(qc[s], GL_QUERY_RESULT_AVAILABLE, &av);   /* the last one asked */
        if (!av) break;
        static uint32_t hk[OQ_MAX];
        int h = 0;
        int np = 0, hp = 0;   /* the boxes not hidden before: what says whether there was depth to test against */
        for (uint32_t i = 0; i < n; i++) {
            GLuint r = 1; oq_get(q[s][i], GL_QUERY_RESULT, &r);
            int w = oq_slots[s].was[i];
            np += !w;
            if (!r) hk[h++] = oq_slots[s].key[i], hp += !w;
        }
        /* nearly all newly hidden: no depth to test against, or a wall in front of the camera. The spot tells: with depth it
         * shows. Believing none at a wall left every box drawn, so all were new again at the next answers, for as long as
         * the wall was there (simulator, Nice: 1547 draws a picture, 393 and 460 with the spot before and after). */
        if (np >= 16 && hp * 10 > np * 9) {
            GLuint spot = 0;
            oq_get(qc[s], GL_QUERY_RESULT, &spot);
            static int wall = -1;   /* DRV_OCCQ_WALL=0: the rule before, believe none at a wall either */
            if (wall < 0) wall = !getenv("DRV_OCCQ_WALL") || atoi(getenv("DRV_OCCQ_WALL")), D3D9GL_LOG("[occq] at a wall: %s\n", wall ? "stays skipped" : "the old rule");
            if (!spot || !wall) h = 0;
            static uint32_t seen, none;
            if (spot) seen++; else none++;
            if (((seen + none) & (seen + none - 1)) == 0) D3D9GL_LOG("[occq] nearly all newly hidden, %u times with depth (a wall), %u without\n", seen, none);
        }
        qsort(hk, h, 4, oq_kcmp);
        __atomic_add_fetch(&oq_seq, 1, __ATOMIC_ACQ_REL);
        memcpy(oq_hid[1], oq_hid[0], oq_hidn[0] * 4), oq_hidn[1] = oq_hidn[0];
        memcpy(oq_hid[0], hk, h * 4), oq_hidn[0] = h;
        __atomic_add_fetch(&oq_seq, 1, __ATOMIC_ACQ_REL);
        __atomic_store_n(&oq_slots[s].state, 0, __ATOMIC_RELEASE);
    }
    /* the newest full slot (older full ones dropped) */
    int b = -1;
    for (int k = 0; k < OQ_SLOTS; k++)
        if (__atomic_load_n(&oq_slots[k].state, __ATOMIC_ACQUIRE) == 2 && (b < 0 || (int32_t)(oq_slots[k].frame - oq_slots[b].frame) > 0)) b = k;
    for (int k = 0; k < OQ_SLOTS; k++) if (k != b && oq_slots[k].state == 2) __atomic_store_n(&oq_slots[k].state, 0, __ATOMIC_RELEASE);
    if (b < 0 || !g_oq_nvp) { g_oq_nvp = 0; return; }
    int best = 0;
    for (int i = 1; i < g_oq_nvp; i++) if (g_oq_vpn[i] > g_oq_vpn[best]) best = i;
    float C[16]; memcpy(C, g_oq_vp[best], 64);
    g_oq_nvp = 0;
    oq_slot* S = &oq_slots[b];
    uint32_t n = S->n;
    if (!n) { __atomic_store_n(&S->state, 0, __ATOMIC_RELEASE); return; }
    gl9_surf* rt = dev->rt;
    dev->rt = dev->backbuf; dev->rt_dirty = 1; bind_targets(dev);
    int W = dev->backbuf->w, H = dev->backbuf->h;
    glViewport(0, 0, W, H);
    glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST); glDisable(GL_POLYGON_OFFSET_FILL);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDepthMask(GL_FALSE); glColorMask(0, 0, 0, 0);
    glUseProgram(prog);
    dev->cur_prog = NULL;
    const float fix[4] = { (63.0f / 64.0f) / W, -(63.0f / 64.0f) / H, -1.0f, 0.0f };   /* as the draws' u_posfix */
    glUniformMatrix4fv(l_vp, 1, GL_FALSE, C);
    glUniform4fv(l_fix, 1, fix);
    glBindBuffer(GL_ARRAY_BUFFER, vb[b]);
    glBufferData(GL_ARRAY_BUFFER, n * 96, S->v, GL_STREAM_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 12, 0);
    dev->attr[0].buf = 0;
    dev->attr_ser++;
    for (int l = 1; l < 16; l++) if ((dev->attrs_on >> l) & 1) glDisableVertexAttribArray(l);
    glEnableVertexAttribArray(0);
    dev->attrs_on = 1;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
    for (uint32_t i = 0; i < n; i++) {
        oq_begin(GL_ANY_SAMPLES_PASSED, q[b][i]);
        glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, (const void*)(uintptr_t)(i * 72));
        oq_end(GL_ANY_SAMPLES_PASSED);
    }
    {   /* the spot, with the boxes' own states and shader */
        static const float one[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 }, nofix[4] = { 0, 0, -1.0f, 0 };
        glUniformMatrix4fv(l_vp, 1, GL_FALSE, one), glUniform4fv(l_fix, 1, nofix);
        glBindBuffer(GL_ARRAY_BUFFER, vbc);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 12, 0);
        oq_begin(GL_ANY_SAMPLES_PASSED, qc[b]);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        oq_end(GL_ANY_SAMPLES_PASSED);
    }
    issued[b] = n;
    __atomic_store_n(&S->state, 3, __ATOMIC_RELEASE);
    glColorMask(1, 1, 1, 1); glDepthMask(GL_TRUE);
    dev->rt = rt; dev->rt_dirty = 1;
    dev->state_dirty = 1;
    dev->gls.valid = 0;
}

/* the back buffer onto the window */
static void present_blit(gl9_dev* dev, int w, int h) {
    oq_present(dev);
    lr_end(dev);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    dev->fbo_bound = 0;
    dev->rt_dirty = 1;
    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(1, 1, 1, 1);
    glUseProgram(dev->blit_prog);
    dev->cur_prog = NULL;
    bind_unit(dev, 0, GL_TEXTURE_2D, dev->backbuf->gltex);
    glBindBuffer(GL_ARRAY_BUFFER, dev->blit_vb);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 16, 0);
    dev->attr[0].buf = 0;
    dev->attr_ser++;
    for (int l = 1; l < 16; l++) if ((dev->attrs_on >> l) & 1) glDisableVertexAttribArray(l);
    glEnableVertexAttribArray(0);
    dev->attrs_on = 1;
    int64_t t_blit = gl9_ticks();
    if (dev->blit_prog) glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    g_t_blit = gl9_ticks() - t_blit;
    dev->state_dirty = 1;
    dev->gls.valid = 0;   /* the blit's viewport and enables */
}
static void r_present(const uint32_t* a) {
    present_blit(g_back, (int)a[0], (int)a[1]);
    g_back->frames++;
    g_back->draws = g_back->draws_skipped = g_back->clears = 0;
}
volatile int gl9_presented;   /* rthread.c DRV_EPRESENT: 1 the next Present is the early one, 2 it was done */
static HRESULT WINAPI dv_Present(void* self,const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    DEV;
    if (gl9_presented == 1) gl9_presented = 2;
    else if (gl9_presented == 2) {
        static uint32_t again;
        gl9_presented = 0;
        if (!dev->draws && !dev->clears) return D3D_OK;   /* nothing new since */
        if (++again <= 5) D3D9GL_LOG("frame %d: %d draws after the early present\n", dev->frames, dev->draws);
    }
    (void)src; (void)dst; (void)wnd; (void)dirty;
    g_t_present = gl9_ticks();
    check_thread(dev, "Present");
    drawstat_dump(dev);
    int w, h;
    glwin_client_size(&w, &h);
    if (dev == gl9_front) rec3(r_present, (uint32_t)w, (uint32_t)h, 0);
    else present_blit(dev, w, h);
    shot(dev->frames + 1, w, h);
    gl9_frame_draws = dev->draws;
    int64_t t_swap = gl9_ticks();
    glwin_swap(dev->pp.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE ? 0 : 1);
    hitch(dev, t_swap);
    if (++dev->frames == 1 || (dev->frames % 600) == 0) {
        /* the game's device: glGetError here would wait for the worker to
         * drain the whole queue (a 60-95 ms hitch every 600 frames, runs
         * 362/363), so the worker reads it in order and this logs what the
         * previous check found */
        GLenum e;
        if (dev == gl9_front) {
            e = (GLenum)__atomic_exchange_n(&g_glerr_seen, 0, __ATOMIC_ACQ_REL);
            glq_call(r_glerr, 0);
            glq_call_end(0);
        } else e = glGetError();
        D3D9GL_LOG("frame %d presented (%dx%d): %d draws, %d skipped, %d clears, GL error 0x%X\n", dev->frames, w, h,
                   dev->draws, dev->draws_skipped, dev->clears, e);
    }
    dev->draws = dev->draws_skipped = dev->clears = 0;
    if (dev == gl9_front) gl9_reap();   /* what the worker let go */
    return D3D_OK;
}
static HRESULT WINAPI dv_GetBackBuffer(void* self, UINT sc, UINT i, D3DBACKBUFFER_TYPE t, void** out) { RBC("dv_GetBackBuffer");
    DEV;
    (void)t;
    if (sc || i) return D3DERR_INVALIDCALL;
    gl9_addref(dev->backbuf);
    *out = dev->backbuf;
    return D3D_OK;
}
static HRESULT WINAPI dv_GetRasterStatus(void* self, UINT sc, D3DRASTER_STATUS* r) { RBC("dv_GetRasterStatus");
    (void)self; (void)sc;
    r->InVBlank = TRUE;
    r->ScanLine = 0;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetDialogBoxMode(void* self, BOOL on) { RBC("+dv_SetDialogBoxMode"); (void)self; (void)on; return D3D_OK; }
static void WINAPI dv_SetGammaRamp(void* self, UINT sc, DWORD f, const D3DGAMMARAMP* r) { (void)self; (void)sc; (void)f; (void)r; }
static void WINAPI dv_GetGammaRamp(void* self, UINT sc, D3DGAMMARAMP* r) {
    (void)self; (void)sc;
    for (int i = 0; i < 256; i++) r->red[i] = r->green[i] = r->blue[i] = (WORD)(i * 257);
}
static HRESULT WINAPI dv_CreateTexture(void* self, UINT w, UINT h, UINT lv, DWORD use, D3DFORMAT fmt, D3DPOOL pool,
                                       void** out, HANDLE* sh) {
    DEV;
    (void)sh;
    check_thread(dev, "CreateTexture");
    return gl9_tex_new(dev, 0, w, h, lv, use, fmt, pool, (gl9_tex**)out);
}
static HRESULT WINAPI dv_CreateVolumeTexture(void* self, UINT w, UINT h, UINT d, UINT lv, DWORD use, D3DFORMAT fmt,
                                             D3DPOOL pool, void** out, HANDLE* sh) {
    (void)self; (void)w; (void)h; (void)d; (void)lv; (void)use; (void)fmt; (void)pool; (void)out; (void)sh;
    D3D9GL_TODO("CreateVolumeTexture");
    return D3DERR_INVALIDCALL;
}
static HRESULT WINAPI dv_CreateCubeTexture(void* self, UINT e, UINT lv, DWORD use, D3DFORMAT fmt, D3DPOOL pool,
                                           void** out, HANDLE* sh) {
    DEV;
    (void)sh;
    return gl9_tex_new(dev, 1, e, e, lv, use, fmt, pool, (gl9_tex**)out);
}
static HRESULT WINAPI dv_CreateVertexBuffer(void* self, UINT len, DWORD use, DWORD fvf, D3DPOOL pool, void** out, HANDLE* sh) { RBC("dv_CreateVertexBuffer");
    DEV;
    (void)sh;
    return gl9_buf_new(dev, 0, len, use, fvf, pool, (gl9_buf**)out);
}
static HRESULT WINAPI dv_CreateIndexBuffer(void* self, UINT len, DWORD use, D3DFORMAT fmt, D3DPOOL pool, void** out, HANDLE* sh) { RBC("dv_CreateIndexBuffer");
    DEV;
    (void)sh;
    return gl9_buf_new(dev, 1, len, use, fmt, pool, (gl9_buf**)out);
}
static HRESULT WINAPI dv_CreateRenderTarget(void* self, UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD q,
                                            BOOL lockable, void** out, HANDLE* sh) {
    DEV;
    (void)ms; (void)q; (void)lockable; (void)sh;
    gl9_surf* s = gl9_surf_new(dev, w, h, fmt, D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT);
    if (!s) return D3DERR_INVALIDCALL;
    *out = s;
    return D3D_OK;
}
static HRESULT WINAPI dv_CreateDepthStencilSurface(void* self, UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms,
                                                   DWORD q, BOOL discard, void** out, HANDLE* sh) {
    DEV;
    (void)ms; (void)q; (void)discard; (void)sh;
    gl9_surf* s = gl9_surf_new(dev, w, h, fmt, D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT);
    if (!s) return D3DERR_INVALIDCALL;
    *out = s;
    return D3D_OK;
}
/* copy rows from a CPU surface into another surface's CPU copy, then to GL */
static HRESULT copy_surface(gl9_surf* src, const RECT* sr, gl9_surf* dst, const POINT* dp) {
    if (!src->mem || src->fmt != dst->fmt || !dst->f || dst->rb || dst->gltex) return D3DERR_INVALIDCALL;
    RECT r = { 0, 0, (LONG)src->w, (LONG)src->h };
    if (sr) r = *sr;
    POINT p = { r.left, r.top };
    if (dp) p = *dp;
    const gl9_format* f = src->f;
    UINT div = f->block ? 4 : 1, unit = f->bits / 8;
    UINT sp = gl9_pitch(f, src->w), dpi = gl9_pitch(f, dst->w);
    if (!dst->mem) dst->mem = (uint8_t*)gl9_galloc((size_t)dpi * gl9_rows(f, dst->h));
    dst->nlocks++;
    UINT rows = (r.bottom - r.top + div - 1) / div, bytes = (r.right - r.left + div - 1) / div * unit;
    for (UINT y = 0; y < rows; y++)
        memcpy(dst->mem + (size_t)(p.y / div + y) * dpi + (p.x / div) * unit,
               src->mem + (size_t)(r.top / div + y) * sp + (r.left / div) * unit, bytes);
    RECT dr = { p.x, p.y, p.x + (r.right - r.left), p.y + (r.bottom - r.top) };
    gl9_mark_dirty(dst, &dr);
    gl9_settle(dst);
    return D3D_OK;
}
static HRESULT WINAPI dv_UpdateSurface(void* self, void* src, const RECT* sr, void* dst, const POINT* dp) {
    (void)self;
    return copy_surface((gl9_surf*)src, sr, (gl9_surf*)dst, dp);
}
static HRESULT WINAPI dv_UpdateTexture(void* self, void* src, void* dst) {
    (void)self;
    gl9_tex* s = (gl9_tex*)src;
    gl9_tex* d = (gl9_tex*)dst;
    if (s->faces != d->faces) return D3DERR_INVALIDCALL;
    for (UINT f = 0; f < s->faces; f++)
        for (UINT lv = 0; lv < s->levels && lv < d->levels; lv++) {
            gl9_surf* a = s->surfs[f * s->levels + lv];
            if (a->mem) copy_surface(a, NULL, d->surfs[f * d->levels + lv], NULL);
        }
    return D3D_OK;
}
static HRESULT WINAPI dv_GetRenderTargetData(void* self, void* rt, void* dst) { RBC("dv_GetRenderTargetData");
    DEV;
    if (dev == gl9_front) dev = gl9_gl(dev);   /* the worker stopped: its copy's binding, from here */
    gl9_surf* s = (gl9_surf*)rt;
    gl9_surf* d = (gl9_surf*)dst;
    if (!d->f || d->f->bits != 32) return D3DERR_INVALIDCALL;
    gl9_surf* old = dev->rt;
    dev->rt = s;
    dev->rt_dirty = 1;
    bind_targets(dev);
    if (!d->mem) d->mem = (uint8_t*)gl9_galloc((size_t)d->w * d->h * 4);
    glReadPixels(0, 0, d->w, d->h, GL_BGRA, GL_UNSIGNED_BYTE, d->mem);
    dev->rt = old;
    dev->rt_dirty = 1;
    return D3D_OK;
}
static HRESULT WINAPI dv_GetFrontBufferData(void* self, UINT sc, void* dst) { RBC("dv_GetFrontBufferData");
    (void)self; (void)sc; (void)dst;
    D3D9GL_TODO("GetFrontBufferData");
    return D3DERR_INVALIDCALL;
}
/* A colour surface's picture into a render target, scaled to fit: one quad.
 * The pause menu copies the back buffer this way once, for the game view it
 * keeps in the map's corner (a black box while this did nothing). */
static HRESULT WINAPI dv_StretchRect(void* self, void* src, const RECT* sr, void* dst, const RECT* dr, D3DTEXTUREFILTERTYPE f) {
    DEV;
    gl9_surf *s = (gl9_surf*)src, *d = (gl9_surf*)dst;
    if (!s || !d) return D3DERR_INVALIDCALL;
    /* what the game locked and filled before (black, for the pause menu's) goes
     * up first: left to the next draw that samples it, it wiped the copy */
    if (s->container && s->container->dirty && s->container->gl) gl9_flush_tex(s->container);
    if (d->container && d->container->dirty && d->container->gl) gl9_flush_tex(d->container);
    if (dev == gl9_front) {
        uint32_t* a = glq_call(r_stretch, 13);
        rec_ref(src), rec_ref(dst);
        a[0] = P2U(src), a[1] = P2U(dst), a[2] = sr != NULL, a[7] = dr != NULL, a[12] = f;
        if (sr) memcpy(a + 3, sr, 16);
        if (dr) memcpy(a + 8, dr, 16);
        glq_call_end(13);
        return D3D_OK;
    }
    (void)f;   /* the textures' own filter: linear, and a 1:1 copy meets the texels' centres */
    GLuint tex = s->container ? s->container->gl : s->gltex;
    if (!tex || s->level || (s->container && (s->container->cube || s->container == d->container)) ||
        (!d->gltex && !(d->container && (d->usage & D3DUSAGE_RENDERTARGET)))) {
        D3D9GL_TODO("StretchRect between these surfaces");
        return D3D_OK;
    }
    static GLuint prog;
    static GLint l_uv, l_a;
    if (!prog) {
        if (!dev->blit_vb || !(prog = lr_link("attribute vec4 in0;\nuniform vec4 r;\nvarying vec2 uv;\n"
                "void main() { uv = (in0.xy * 0.5 + 0.5) * r.xy + r.zw; gl_Position = vec4(in0.xy, 0.0, 1.0); }\n",
                "uniform sampler2D s0;\nuniform vec4 a;\nvarying vec2 uv;\n"
                "void main() { vec4 c = texture2D(s0, uv); gl_FragColor = vec4(c.rgb, max(c.a, a.x)); }\n", 0))) return D3D_OK;
        l_uv = glGetUniformLocation(prog, "r"), l_a = glGetUniformLocation(prog, "a");
    }
    lr_end(dev);
    gl9_surf *old = dev->rt, *ods = dev->ds;
    dev->rt = d, dev->ds = NULL;   /* another size than the scene's depth, perhaps */
    dev->rt_dirty = 1;
    bind_targets(dev);
    RECT a = { 0, 0, (LONG)s->w, (LONG)s->h }, b = { 0, 0, (LONG)d->w, (LONG)d->h };
    if (sr) a = *sr;
    if (dr) b = *dr;
    int rsc = d->w == 960 && d->h == 544 && d == dev->backbuf;   /* D3D9GL_RES_SCALE */
#define RS(v) (rsc ? gl9_rs((int)(v)) : (GLint)(v))
    glViewport(RS(b.left), RS(b.top), RS(b.right - b.left), RS(b.bottom - b.top));   /* row 0 is the top in both */
#undef RS
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(1, 1, 1, 1);
    glUseProgram(prog);
    const GLfloat uv[4] = { (float)(a.right - a.left) / s->w, (float)(a.bottom - a.top) / s->h, (float)a.left / s->w, (float)a.top / s->h };
    const GLfloat al[4] = { d->fmt == D3DFMT_A8R8G8B8 && s->fmt == D3DFMT_A8R8G8B8 ? 0.0f : 1.0f, 0, 0, 0 };
    glUniform4fv(l_uv, 1, uv);
    glUniform4fv(l_a, 1, al);
    bind_unit(dev, 0, GL_TEXTURE_2D, tex);
    lr_quad(dev);
    dev->rt = old, dev->ds = ods;
    dev->rt_dirty = 1;
    return D3D_OK;
}
static void clear_rects(gl9_dev* dev, DWORD n, const D3DRECT* r, GLbitfield bits) {
    glEnable(GL_SCISSOR_TEST);
    int rsc = dev->rt && dev->rt->w == 960 && dev->rt->h == 544;   /* D3D9GL_RES_SCALE */
#define RS(v) (rsc ? gl9_rs((int)(v)) : (GLint)(v))
    if (!n) {
        glScissor(RS(dev->vp.X), RS(dev->vp.Y), RS(dev->vp.Width), RS(dev->vp.Height));
        glClear(bits);
    }
    for (DWORD i = 0; i < n; i++) {
        glScissor(RS(r[i].x1), RS(r[i].y1), RS(r[i].x2 - r[i].x1), RS(r[i].y2 - r[i].y1));
#undef RS
        glClear(bits);
    }
    dev->state_dirty = 1;
    dev->gls.valid = 0;   /* the masks, the scissor */
}
static HRESULT WINAPI dv_ColorFill(void* self, void* surf, const RECT* r, D3DCOLOR c) {
    DEV;
    if (dev == gl9_front) {
        uint32_t* a = glq_call(r_fill, 7);
        rec_ref(surf);
        a[0] = P2U(surf), a[1] = r != NULL, a[6] = c;
        if (r) memcpy(a + 2, r, 16);
        glq_call_end(7);
        return D3D_OK;
    }
    gl9_surf* old = dev->rt;
    dev->rt = (gl9_surf*)surf;
    drawseq_note(dev, "colorfill", dev->rt->w << 16 | dev->rt->h);
    dev->rt_dirty = 1;
    bind_targets(dev);
    float f[4];
    color4(c, f);
    glClearColor(f[0], f[1], f[2], f[3]);
    glColorMask(1, 1, 1, 1);
    D3DRECT dr;
    if (r) { dr.x1 = r->left; dr.y1 = r->top; dr.x2 = r->right; dr.y2 = r->bottom; }
    else { dr.x1 = dr.y1 = 0; dr.x2 = dev->rt->w; dr.y2 = dev->rt->h; }
    clear_rects(dev, 1, &dr, GL_COLOR_BUFFER_BIT);
    dev->rt = old;
    dev->rt_dirty = 1;
    return D3D_OK;
}
static HRESULT WINAPI dv_CreateOffscreenPlainSurface(void* self, UINT w, UINT h, D3DFORMAT fmt, D3DPOOL pool,
                                                     void** out, HANDLE* sh) {
    DEV;
    (void)sh;
    gl9_surf* s = gl9_surf_new(dev, w, h, fmt, 0, pool);
    if (!s) return D3DERR_INVALIDCALL;
    *out = s;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetRenderTarget(void* self, DWORD i, void* surf) { RBC("+dv_SetRenderTarget");
    DEV;
    if (i) { D3D9GL_TODO("multiple render targets"); return surf ? D3DERR_INVALIDCALL : D3D_OK; }
    if (!surf) return D3DERR_INVALIDCALL;
    if (dev == gl9_front) rec_ref(surf), rec3(r_rt, P2U(surf), 0, 0);
    gl9_addref(surf);
    gl9_release(dev->rt);
    dev->rt = (gl9_surf*)surf;
    drawseq_note(dev, "rendertarget", dev->rt->w << 16 | dev->rt->h);
    dev->rt_dirty = 1;
    dev->vp.X = dev->vp.Y = 0;
    dev->vp.Width = dev->rt->w;
    dev->vp.Height = dev->rt->h;
    dev->vp.MinZ = 0.0f;
    dev->vp.MaxZ = 1.0f;
    dev->state_dirty = 1;
    dev->fix_serial++;
    dev->prog_serial++;   /* VCLIP */
    return D3D_OK;
}
static HRESULT WINAPI dv_GetRenderTarget(void* self, DWORD i, void** out) { RBC("dv_GetRenderTarget");
    DEV;
    if (i || !dev->rt) { *out = NULL; return D3DERR_NOTFOUND; }
    gl9_addref(dev->rt);
    *out = dev->rt;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetDepthStencilSurface(void* self, void* surf) { RBC("+dv_SetDepthStencilSurface");
    DEV;
    if (dev == gl9_front) rec_ref(surf), rec3(r_ds, P2U(surf), 0, 0);
    if (surf) gl9_addref(surf);
    if (dev->ds) gl9_release(dev->ds);
    dev->ds = (gl9_surf*)surf;
    dev->rt_dirty = 1;
    dev->state_dirty = 1;
    return D3D_OK;
}
static HRESULT WINAPI dv_GetDepthStencilSurface(void* self, void** out) { RBC("dv_GetDepthStencilSurface");
    DEV;
    if (!dev->ds) { *out = NULL; return D3DERR_NOTFOUND; }
    gl9_addref(dev->ds);
    *out = dev->ds;
    return D3D_OK;
}
static HRESULT WINAPI dv_BeginScene(void* self) { RBC("+dv_BeginScene"); (void)self; return D3D_OK; }
static HRESULT WINAPI dv_EndScene(void* self) { RBC("+dv_EndScene"); (void)self; return D3D_OK; }
static HRESULT WINAPI dv_Clear(void* self, DWORD n, const D3DRECT* r, DWORD flags, D3DCOLOR c, float z, DWORD s) { RBC("+dv_Clear");
    DEV;
    check_thread(dev, "Clear");
    if (dev == gl9_front) {
        DWORD m = r ? n : 0;
        uint32_t* a = glq_call(r_clear, 5 + 4 * m);
        a[0] = m, a[1] = flags, a[2] = c, a[3] = f2dw(z), a[4] = s;
        memcpy(a + 5, r, 16 * m);
        glq_call_end(5 + 4 * m);
        dev->clears++;
        return D3D_OK;
    }
    lr_end(dev);
    bind_targets(dev);
    GLbitfield bits = 0;
    if (flags & D3DCLEAR_TARGET) {
        float f[4];
        color4(c, f);
        glClearColor(f[0], f[1], f[2], f[3]);
        glColorMask(1, 1, 1, 1);
        bits |= GL_COLOR_BUFFER_BIT;
    }
    if ((flags & D3DCLEAR_ZBUFFER) && dev->ds) {
        glClearDepth(z);
        glDepthMask(GL_TRUE);
        bits |= GL_DEPTH_BUFFER_BIT;
    }
    if ((flags & D3DCLEAR_STENCIL) && dev->ds) {
        glClearStencil(s);
        glStencilMask(0xFFFFFFFF);
        bits |= GL_STENCIL_BUFFER_BIT;
    }
    if (bits) clear_rects(dev, r ? n : 0, r, bits), dev->clears++, drawseq_note(dev, "clear", flags);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetTransform(void* self, D3DTRANSFORMSTATETYPE t, const D3DMATRIX* m) { RBC("+dv_SetTransform");
    DEV;
    if ((UINT)t >= 512) return D3DERR_INVALIDCALL;
    RECORD(SB_XF, t, 0, m, 16, NULL);
    if (dev == gl9_front) rec_words(r_xf, t, 0, m, 16);
    dev->xf[t] = *m;
    dev->fix_serial++;
    return D3D_OK;
}
static HRESULT WINAPI dv_GetTransform(void* self, D3DTRANSFORMSTATETYPE t, D3DMATRIX* m) { RBC("dv_GetTransform");
    DEV;
    if ((UINT)t >= 512) return D3DERR_INVALIDCALL;
    *m = dev->xf[t];
    return D3D_OK;
}
static HRESULT WINAPI dv_MultiplyTransform(void* self, D3DTRANSFORMSTATETYPE t, const D3DMATRIX* m) { RBC("+dv_MultiplyTransform");
    DEV;
    if ((UINT)t >= 512) return D3DERR_INVALIDCALL;
    if (dev == gl9_front) rec_words(r_mulxf, t, 0, m, 16);
    matmul(&dev->xf[t], m, &dev->xf[t]);
    dev->fix_serial++;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetViewport(void* self, const D3DVIEWPORT9* vp) { RBC("+dv_SetViewport");
    DEV;
    RECORD(SB_VP, 0, 0, vp, sizeof *vp / 4, NULL);
    if (dev == gl9_front) rec_words(r_vp, 0, 0, vp, sizeof *vp / 4);
    { static int shown; if (shown < 12 && (vp->Width != dev->vp.Width || vp->Height != dev->vp.Height))
        shown++, D3D9GL_LOG("SetViewport %lu,%lu %lux%lu (rt %ux%u)\n", vp->X, vp->Y, vp->Width, vp->Height, dev->rt->w, dev->rt->h); }
    if (vp_inside(dev, vp) != vp_inside(dev, &dev->vp)) dev->prog_serial++;   /* VCLIP */
    dev->vp = *vp;
    dev->state_dirty = 1;
    dev->fix_serial++;
    return D3D_OK;
}
static HRESULT WINAPI dv_GetViewport(void* self, D3DVIEWPORT9* vp) { RBC("dv_GetViewport"); DEV; *vp = dev->vp; return D3D_OK; }
static HRESULT WINAPI dv_SetMaterial(void* self, const D3DMATERIAL9* m) { RBC("+dv_SetMaterial"); DEV; dev->material = *m; return D3D_OK; }
static HRESULT WINAPI dv_GetMaterial(void* self, D3DMATERIAL9* m) { RBC("dv_GetMaterial"); DEV; *m = dev->material; return D3D_OK; }
static HRESULT WINAPI dv_SetLight(void* self, DWORD i, const D3DLIGHT9* l) { RBC("+dv_SetLight"); (void)self; (void)i; (void)l; return D3D_OK; }
static HRESULT WINAPI dv_GetLight(void* self, DWORD i, D3DLIGHT9* l) { RBC("dv_GetLight"); (void)self; (void)i; (void)l; return D3DERR_INVALIDCALL; }
static HRESULT WINAPI dv_LightEnable(void* self, DWORD i, BOOL on) { RBC("+dv_LightEnable"); (void)self; (void)i; (void)on; return D3D_OK; }
static HRESULT WINAPI dv_GetLightEnable(void* self, DWORD i, BOOL* on) { RBC("dv_GetLightEnable"); (void)self; (void)i; *on = FALSE; return D3D_OK; }
static HRESULT WINAPI dv_SetClipPlane(void* self, DWORD i, const float* p) { RBC("+dv_SetClipPlane"); (void)self; (void)i; (void)p; return D3D_OK; }
static HRESULT WINAPI dv_GetClipPlane(void* self, DWORD i, float* p) { RBC("dv_GetClipPlane"); (void)self; (void)i; memset(p, 0, 16); return D3D_OK; }
static HRESULT WINAPI dv_SetRenderState(void* self, D3DRENDERSTATETYPE st, DWORD v) { RBC("+dv_SetRenderState");
    DEV;
    RECORD(SB_RS, st, 0, &v, 1, NULL);
    if ((UINT)st < 256 && dev->rs[st] != v) gl9_set_rs(dev, st, v);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetRenderState(void* self, D3DRENDERSTATETYPE st, DWORD* v) { RBC("dv_GetRenderState");
    DEV;
    *v = (UINT)st < 256 ? dev->rs[st] : 0;
    return D3D_OK;
}
static HRESULT WINAPI dv_CreateStateBlock(void* self, D3DSTATEBLOCKTYPE t, void** out) { RBC("dv_CreateStateBlock");
    DEV;
    gl9_sb* sb = gl9_sb_new(dev);
    if (t == D3DSBT_ALL || t == D3DSBT_PIXELSTATE || t == D3DSBT_VERTEXSTATE) {
        for (DWORD s = 0; s < 256; s++) gl9_sb_add(sb, SB_RS, s, 0, &dev->rs[s], 1, NULL);
        for (DWORD i = 0; i < 8; i++) for (DWORD k = 0; k < 33; k++) gl9_sb_add(sb, SB_TSS, i, k, &dev->tss[i][k], 1, NULL);
        for (DWORD i = 0; i < 16; i++) for (DWORD k = 0; k < 14; k++) gl9_sb_add(sb, SB_SS, i, k, &dev->ss[i][k], 1, NULL);
    }
    if (t == D3DSBT_ALL) {
        for (DWORD i = 0; i < 16; i++) gl9_sb_add(sb, SB_TEX, i, 0, NULL, 0, NULL);
        gl9_sb_add(sb, SB_VS, 0, 0, NULL, 0, NULL);
        gl9_sb_add(sb, SB_PS, 0, 0, NULL, 0, NULL);
        gl9_sb_add(sb, SB_DECL, 0, 0, NULL, 0, NULL);
        gl9_sb_add(sb, SB_IB, 0, 0, NULL, 0, NULL);
        gl9_sb_add(sb, SB_VP, 0, 0, &dev->vp, sizeof dev->vp / 4, NULL);
        gl9_sb_capture(sb);
    }
    *out = sb;
    return D3D_OK;
}
static HRESULT WINAPI dv_BeginStateBlock(void* self) {
    DEV;
    if (dev->recording) return D3DERR_INVALIDCALL;
    dev->recording = gl9_sb_new(dev);
    return D3D_OK;
}
static HRESULT WINAPI dv_EndStateBlock(void* self, void** out) {
    DEV;
    if (!dev->recording) return D3DERR_INVALIDCALL;
    *out = dev->recording;
    dev->recording = NULL;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetClipStatus(void* self, const D3DCLIPSTATUS9* s) { RBC("+dv_SetClipStatus"); (void)self; (void)s; return D3D_OK; }
static HRESULT WINAPI dv_GetClipStatus(void* self, D3DCLIPSTATUS9* s) { RBC("dv_GetClipStatus"); (void)self; memset(s, 0, sizeof *s); return D3D_OK; }
static HRESULT WINAPI dv_GetTexture(void* self, DWORD s, void** out) { RBC("dv_GetTexture");
    DEV;
    *out = s < 16 ? dev->tex[s] : NULL;
    if (*out) gl9_addref(*out);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetTexture(void* self, DWORD s, void* t) { RBC("+dv_SetTexture");
    DEV;
    if (s >= 16) { if (t) D3D9GL_TODO("vertex texture"); return D3D_OK; }
    RECORD(SB_TEX, s, 0, NULL, 0, t);
    if (dev->tex[s] != t) gl9_set_texture(dev, s, (gl9_tex*)t);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetTextureStageState(void* self, DWORD st, D3DTEXTURESTAGESTATETYPE t, DWORD* v) { RBC("dv_GetTextureStageState");
    DEV;
    *v = st < 8 && t < 33 ? dev->tss[st][t] : 0;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetTextureStageState(void* self, DWORD st, D3DTEXTURESTAGESTATETYPE t, DWORD v) { RBC("+dv_SetTextureStageState");
    DEV;
    RECORD(SB_TSS, st, t, &v, 1, NULL);
    gl9_set_tss(dev, st, t, v);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetSamplerState(void* self, DWORD s, D3DSAMPLERSTATETYPE t, DWORD* v) { RBC("dv_GetSamplerState");
    DEV;
    *v = s < 16 && t < 14 ? dev->ss[s][t] : 0;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetSamplerState(void* self, DWORD s, D3DSAMPLERSTATETYPE t, DWORD v) { RBC("+dv_SetSamplerState");
    DEV;
    RECORD(SB_SS, s, t, &v, 1, NULL);
    gl9_set_ss(dev, s, t, v);
    return D3D_OK;
}
static HRESULT WINAPI dv_ValidateDevice(void* self, DWORD* passes) { (void)self; *passes = 1; return D3D_OK; }
static HRESULT WINAPI dv_SetPaletteEntries(void* self, UINT n, const PALETTEENTRY* e) { RBC("+dv_SetPaletteEntries"); (void)self; (void)n; (void)e; return D3D_OK; }
static HRESULT WINAPI dv_GetPaletteEntries(void* self, UINT n, PALETTEENTRY* e) { RBC("dv_GetPaletteEntries"); (void)self; (void)n; (void)e; return D3DERR_INVALIDCALL; }
static HRESULT WINAPI dv_SetCurrentTexturePalette(void* self, UINT n) { RBC("+dv_SetCurrentTexturePalette"); (void)self; (void)n; return D3D_OK; }
static HRESULT WINAPI dv_GetCurrentTexturePalette(void* self, UINT* n) { RBC("dv_GetCurrentTexturePalette"); (void)self; *n = 0; return D3D_OK; }
static HRESULT WINAPI dv_SetScissorRect(void* self, const RECT* r) { RBC("+dv_SetScissorRect");
    DEV;
    if (dev == gl9_front) rec_words(r_scissor, 0, 0, r, 4);
    dev->scissor = *r;
    dev->state_dirty = 1;
    return D3D_OK;
}
static HRESULT WINAPI dv_GetScissorRect(void* self, RECT* r) { RBC("dv_GetScissorRect"); DEV; *r = dev->scissor; return D3D_OK; }
static HRESULT WINAPI dv_SetSoftwareVertexProcessing(void* self, BOOL on) { RBC("+dv_SetSoftwareVertexProcessing"); (void)self; (void)on; return D3D_OK; }
static BOOL WINAPI dv_GetSoftwareVertexProcessing(void* self) { (void)self; return FALSE; }
static HRESULT WINAPI dv_SetNPatchMode(void* self, float n) { RBC("+dv_SetNPatchMode"); (void)self; (void)n; return D3D_OK; }
static float WINAPI dv_GetNPatchMode(void* self) { (void)self; return 0.0f; }

/* D3D9GL_DRAWSTATS=n: at frame n, the draws grouped by shader pair and
 * colour/Z writes (draws, triangles, the first texture's size), to see what
 * a frame is made of. */
static struct { uint32_t vs, ps, draws, tris, tw, th, rw, rh, cw, zw, zt, ab; const char *vsrc, *psrc;
                float vc[20][4], pc[4][4]; } g_ds[256];   /* the constants of its first draw */
static int g_ds_n, g_ds_frame = -2;
/* and the frame's draws in order, a line per run of the same state */
static struct { uint32_t vs, ps, cw, zw, ab, sb, db, n, st[6]; D3DVIEWPORT9 vp; void* rt; } g_dq;
static void drawseq_flush(void) {
    if (g_dq.n) {
        static int step;
        D3D9GL_LOG("[drawseq] %d: vs %3u ps %3u cw %x zw %u ab %u (%u,%u) vp %lu,%lu %lux%lu rt %p: %u draws\n", step, g_dq.vs, g_dq.ps,
                   g_dq.cw, g_dq.zw, g_dq.ab, g_dq.sb, g_dq.db, g_dq.vp.X, g_dq.vp.Y, g_dq.vp.Width, g_dq.vp.Height, g_dq.rt, g_dq.n);
        if (g_dq.st[0]) D3D9GL_LOG("[drawseq]   stencil func %u ref %u mask %x pass %u zfail %u fail %u\n", g_dq.st[1], g_dq.st[2], g_dq.st[3], g_dq.st[4], g_dq.st[5], g_dq.st[0] >> 8);
#ifndef _WIN32
        /* D3D9GL_STEPSHOT=1: the target as each run of draws leaves it, as
         * shots/step_NN.bmp (the first 30): which draws turn the picture wrong */
        static int on = -1;
        if (on < 0) on = getenv("D3D9GL_STEPSHOT") ? atoi(getenv("D3D9GL_STEPSHOT")) : 0;
        if (on && step < 48 && g_shot_dir[0] && g_dq.rt) {
            char path[256];
            snprintf(path, sizeof path, "%s/step_%02d.bmp", g_shot_dir, step);
            save_half_bmp(path, (int)((gl9_surf*)g_dq.rt)->w, (int)((gl9_surf*)g_dq.rt)->h);
            if (on == 2) {
                g_shot_alpha = 1;
                snprintf(path, sizeof path, "%s/step_%02d_a.bmp", g_shot_dir, step);
                save_half_bmp(path, (int)((gl9_surf*)g_dq.rt)->w, (int)((gl9_surf*)g_dq.rt)->h);
                g_shot_alpha = 0;
            }
        }
#endif
        step++;
    }
    g_dq.n = 0;
}
static void drawseq_note(gl9_dev* dev, const char* what, uint32_t a) {
    if (g_ds_frame < 0 || dev->frames != g_ds_frame) return;
    drawseq_flush();
    D3D9GL_LOG("[drawseq] %s %x\n", what, a);
}
static void drawstat(gl9_dev* dev, UINT count) {
    if (g_ds_frame == -2) g_ds_frame = getenv("D3D9GL_DRAWSTATS") ? atoi(getenv("D3D9GL_DRAWSTATS")) : -1;
    if (g_ds_frame < 0 || dev->frames != g_ds_frame) return;
    uint32_t vs = dev->vs ? dev->vs->id : 0, ps = dev->ps ? dev->ps->id : 0;
    uint32_t cw = dev->rs[D3DRS_COLORWRITEENABLE], zw = dev->rs[D3DRS_ZWRITEENABLE];
    uint32_t ab = dev->rs[D3DRS_ALPHABLENDENABLE];
    uint32_t sb = ab ? dev->rs[D3DRS_SRCBLEND] : 0, db = ab ? dev->rs[D3DRS_DESTBLEND] : 0;
    if (g_dq.n && (g_dq.vs != vs || g_dq.ps != ps || g_dq.cw != cw || g_dq.zw != zw || g_dq.ab != ab || g_dq.sb != sb || g_dq.db != db || g_dq.rt != dev->rt
                   || memcmp(&g_dq.vp, &dev->vp, sizeof dev->vp)))
        drawseq_flush();
    if (!g_dq.n) {
        g_dq.vs = vs, g_dq.ps = ps, g_dq.cw = cw, g_dq.zw = zw, g_dq.ab = ab, g_dq.sb = sb, g_dq.db = db, g_dq.rt = dev->rt, g_dq.vp = dev->vp;
        g_dq.st[0] = dev->rs[D3DRS_STENCILENABLE] ? 1u | (dev->rs[D3DRS_STENCILFAIL] << 8) : 0;
        g_dq.st[1] = dev->rs[D3DRS_STENCILFUNC], g_dq.st[2] = dev->rs[D3DRS_STENCILREF], g_dq.st[3] = dev->rs[D3DRS_STENCILMASK];
        g_dq.st[4] = dev->rs[D3DRS_STENCILPASS], g_dq.st[5] = dev->rs[D3DRS_STENCILZFAIL];
    }
    g_dq.n++;
    int i;
    for (i = 0; i < g_ds_n; i++) if (g_ds[i].vs == vs && g_ds[i].ps == ps && g_ds[i].cw == cw && g_ds[i].zw == zw) break;
    if (i == g_ds_n) {
        if (g_ds_n == 256) return;
        g_ds_n++;
        g_ds[i].vs = vs, g_ds[i].ps = ps;
        if (dev->tex[0]) g_ds[i].tw = dev->tex[0]->w, g_ds[i].th = dev->tex[0]->h;
        g_ds[i].rw = dev->rt ? dev->rt->w : 0, g_ds[i].rh = dev->rt ? dev->rt->h : 0;
        g_ds[i].cw = cw, g_ds[i].zw = zw;
        g_ds[i].zt = dev->rs[D3DRS_ZENABLE], g_ds[i].ab = dev->rs[D3DRS_ALPHABLENDENABLE];
        g_ds[i].vsrc = dev->vs ? dev->vs->sm.src : NULL, g_ds[i].psrc = dev->ps ? dev->ps->sm.src : NULL;
        memcpy(g_ds[i].vc, dev->vsc, sizeof g_ds[i].vc), memcpy(g_ds[i].pc, dev->psc, sizeof g_ds[i].pc);
        const char* want = getenv("D3D9GL_DS_SRC");   /* and its declaration and streams */
        char id[16];
        snprintf(id, sizeof id, ",%u,", vs);
        if (want && strstr(want, id) && dev->decl)
            for (int e = 0; e < dev->decl->n; e++) {
                const D3DVERTEXELEMENT9* el = &dev->decl->el[e];
                if (el->Stream >= 16) break;
                gl9_buf* vb = dev->st[el->Stream].vb;
                D3D9GL_LOG("[drawstats] vs %u el %d: stream %u off %u type %u usage %u/%u loc %d; stream off %u stride %u vb %p size %u\n",
                           vs, e, el->Stream, el->Offset, el->Type, el->Usage, el->UsageIndex, input_location(dev, el),
                           dev->st[el->Stream].off, dev->st[el->Stream].stride, (void*)vb, vb ? vb->size : 0);
            }
        if (want && strstr(want, id))
            for (int s = 0; s < 4; s++) {
                gl9_tex* t = dev->tex[s];
                if (t) D3D9GL_LOG("[drawstats] vs %u tex%d: %ux%u cube %d fmt %08lx levels %u skip %u usage %lx pool %u gl %u\n", vs, s,
                                  t->w, t->h, t->cube, (unsigned long)t->fmt, t->levels, t->skip, (unsigned long)t->usage, (unsigned)t->pool, t->gl);
            }
    }
#ifdef __vita__
    {   /* D3D9GL_DS_SRC's shaders: each first texture they draw with whose
         * memory in GL starts with 256 zero bytes (an upload lost) */
        static GLuint seen[256];
        static int nseen, nzero;
        const char* want = getenv("D3D9GL_DS_SRC");
        char id[16];
        snprintf(id, sizeof id, ",%u,", vs);
        gl9_tex* t = dev->tex[0];
        int k;
        if (want && strstr(want, id) && t && t->gl && !t->cube) {
            for (k = 0; k < nseen && seen[k] != t->gl; k++) {}
            if (k == nseen && nseen < 256) {
                seen[nseen++] = t->gl;
                bind_unit(dev, 0, GL_TEXTURE_2D, t->gl);
                const uint8_t* m = (const uint8_t*)vglGetTexDataPointer(GL_TEXTURE_2D);
                int zero = 1;
                if (m) for (int b = 0; b < 256; b++) if (m[b]) { zero = 0; break; }
                if (zero) nzero++;
                if (zero || !m)
                    D3D9GL_LOG("[drawstats] vs %u tex0 gl %u %ux%u fmt %08lx levels %u skip %u: data %p all zero (%d of %d)\n",
                               vs, t->gl, t->w, t->h, (unsigned long)t->fmt, t->levels, t->skip, (const void*)m, nzero, nseen);
            }
        }
    }
#endif
    {   /* D3D9GL_DS_SRC's shaders: each stream 0 buffer they draw from, scanned for
         * floats that are not finite or huge, by offset in the vertex */
        static void* seen[16];
        static int nseen;
        const char* want = getenv("D3D9GL_DS_SRC");
        char id[16];
        snprintf(id, sizeof id, ",%u,", vs);
        gl9_buf* vb = dev->st[0].vb;
        UINT stride = dev->st[0].stride;
        int k;
        for (k = 0; k < nseen && seen[k] != vb; k++) {}
        if (want && strstr(want, id) && vb && stride && stride <= 128 && k == nseen && nseen < 16) {
            seen[nseen++] = vb;
            const uint8_t* src = vb->mem;
#ifdef __vita__
            if (!src) {
                glBindBuffer(GL_ARRAY_BUFFER, vb->gl);
                src = (const uint8_t*)glMapBufferRange(GL_ARRAY_BUFFER, 0, vb->size, GL_MAP_READ_BIT);
            }
#endif
            uint32_t bad[32] = { 0 }, big[32] = { 0 };
            if ((uintptr_t)src >= 4096)
                for (UINT v = dev->st[0].off; v + stride <= vb->size; v += stride)
                    for (UINT o = 0; o < stride; o += 4) {
                        float f;
                        memcpy(&f, src + v + o, 4);
                        if (f != f || f - f != 0.0f) bad[o / 4]++;
                        else if (f > 1e6f || f < -1e6f) big[o / 4]++;
                    }
#ifdef __vita__
            if (!vb->mem) glUnmapBuffer(GL_ARRAY_BUFFER);
#endif
            char line[512] = "";
            for (UINT o = 0; o < stride / 4; o++)
                if (bad[o] || big[o]) snprintf(line + strlen(line), sizeof line - strlen(line), " @%u: %u bad %u big;", o * 4, bad[o], big[o]);
            D3D9GL_LOG("[drawstats] vs %u vb %p size %u stride %u read %d:%s\n", vs, (void*)vb, vb->size, stride, (uintptr_t)src >= 4096, line);
        }
    }
    g_ds[i].draws++, g_ds[i].tris += count;
}
static void drawstat_dump(gl9_dev* dev) {
    if (g_ds_frame < 0 || dev->frames != g_ds_frame || !g_ds_n) return;
    drawseq_flush();
    D3D9GL_LOG("[drawstats] frame %d: %d shader pairs\n", g_ds_frame, g_ds_n);
    for (int k = 0; k < g_ds_n; k++) {   /* most draws first */
        int best = k;
        for (int j = k + 1; j < g_ds_n; j++) if (g_ds[j].draws > g_ds[best].draws) best = j;
        if (best != k) { __typeof__(g_ds[0]) t = g_ds[k]; g_ds[k] = g_ds[best]; g_ds[best] = t; }
        D3D9GL_LOG("[drawstats] vs %4u ps %4u: %4u draws, %6u tris, tex0 %ux%u, rt %ux%u, cw %x zw %u zt %u ab %u\n",
                   g_ds[k].vs, g_ds[k].ps, g_ds[k].draws, g_ds[k].tris, g_ds[k].tw, g_ds[k].th,
                   g_ds[k].rw, g_ds[k].rh, g_ds[k].cw, g_ds[k].zw, g_ds[k].zt, g_ds[k].ab);
        if (k < 12) {
            for (int r = 8; r < 20; r++)
                D3D9GL_LOG("[drawstats]   vc%d %g %g %g %g\n", r, g_ds[k].vc[r][0], g_ds[k].vc[r][1], g_ds[k].vc[r][2], g_ds[k].vc[r][3]);
            for (int r = 0; r < 4; r++)
                D3D9GL_LOG("[drawstats]   pc%d %g %g %g %g\n", r, g_ds[k].pc[r][0], g_ds[k].pc[r][1], g_ds[k].pc[r][2], g_ds[k].pc[r][3]);
        }
    }
    const char* want = getenv("D3D9GL_DS_SRC");   /* ",70,62,": those vertex shaders' pairs too */
    for (int k = 0; k < g_ds_n; k++) {
        char id[16];
        snprintf(id, sizeof id, ",%u,", g_ds[k].vs);
        if (k >= 2 && !(want && strstr(want, id))) continue;
        D3D9GL_LOG("[drawstats] vs %u:\n%s\n[drawstats] ps %u:\n%s\n", g_ds[k].vs,
                   g_ds[k].vsrc ? g_ds[k].vsrc : "(none)", g_ds[k].ps, g_ds[k].psrc ? g_ds[k].psrc : "(none)");
    }
}

/* the draws' time from one draw in eight: a clock read is a system call on
 * the Vita, and two a draw are ~2300 a frame */
static unsigned g_draw_n;
#define DRAW_T0() int64_t t0 = (g_draw_n++ & 7) ? 0 : gl9_ticks()
#define DRAW_T1() (t0 ? (void)(g9_perf.t_draw += (gl9_ticks() - t0) * 8) : (void)0)

/* the buffers a draw read: a plain lock of one now must keep its bytes for it (b_Lock) */
static void mark_used(gl9_dev* dev) {
    if (dev == g_back) return;   /* the game's device did, when it recorded the draw */
    for (int s = 0, e = (gl9_pd & PD_FRONT) ? dev->st_hi : 16; s < e; s++)
        if (dev->st[s].vb && (!(gl9_pd & PD_SHARE) || !dev->st[s].vb->used)) dev->st[s].vb->used = 1;
}
static HRESULT front_draw(gl9_dev* dev, int indexed, D3DPRIMITIVETYPE t, INT base, UINT start, UINT count);
/* the profiler's marks on the Vita (render.c; DRV_PROFILE samples them) */
#ifdef __vita__
uint32_t drv_prof_mark(uint32_t v);
#define PMARK(v) (((gl9_pd & PD_FRONT) && !gl9_prof) ? 0u : drv_prof_mark(v))
#else
#define PMARK(v) 0u
#endif
/* The game's thread, before a draw is recorded: the dynamic buffers' bytes
 * it reads, vertices [v0, v1) (an indexed draw: all of them, its range
 * unchecked). b_Lock's new stores (d3d9gl_obj.c) hold only the bytes draws
 * had read till then; the rest goes up here, in order, before a draw needs it. */
static void vb_reads(gl9_dev* dev, uint32_t v0, uint32_t v1, int all) {
#ifdef __vita__
    (void)v0;
    for (int q = 0; q < 4; q++) {
        gl9_buf* b = dev->st[q].vb;
        if (!b || !(b->usage & D3DUSAGE_DYNAMIC) || !b->mem) continue;
        uint64_t e = all ? b->size : (uint64_t)dev->st[q].off + (uint64_t)v1 * dev->st[q].stride;
        if (e > b->size) e = b->size;
        if (e > b->dw) b->dw = (UINT)e;
        if (e > b->valid) {
            glq_buffer_write(GL_ARRAY_BUFFER, b->gl, b->size, 0, b->valid, (uint32_t)e - b->valid, b->mem + b->valid);
            b->valid = (UINT)e;
        }
    }
#else
    (void)dev, (void)v0, (void)v1, (void)all;
#endif
}
#if defined(DRV_SIM_PRE_H) && defined(__vita__)
/* D3D9GL_SPRAY_TRI=n (simulator only): in n pictures with smoke and fire by
 * turns the shader's draws are kept and, before the next other draw, drawn
 * again over the same scene: 0 as before, 1 the fire in the small target,
 * 2 the small target first and the fire after it at full size, 3 all at full
 * size (the game's own look). Each way to hand_tri_PICTURE_WAY.raw. The
 * draws write no depth, so the colour alone is put back. */
typedef struct { int ix; D3DPRIMITIVETYPE t; INT base; UINT start, count; DWORD rs[256], ss[16][14]; gl9_tex* tex[16]; D3DVIEWPORT9 vp;
    float vsc[256][4], psc[32][4]; gl9_shader *vs, *ps; gl9_decl* decl; gl9_buf* ib; char st[sizeof ((gl9_dev*)0)->st]; } tri_item;
static tri_item* g_tri; static int g_tri_n, g_tri_on = -1, g_tri_busy, g_tri_pic = -1, g_tri_alt, g_tri_last, g_tri_arm; static uint8_t *g_tri_px, *g_tri_now;
static HRESULT WINAPI dv_DrawPrimitive(void* self, D3DPRIMITIVETYPE t, UINT start, UINT count);
static HRESULT WINAPI dv_DrawIndexedPrimitive(void* self, D3DPRIMITIVETYPE t, INT base, UINT minv, UINT nv, UINT start, UINT count);
static void tri_keep(gl9_dev* d, tri_item* i) {
    memcpy(i->rs, d->rs, sizeof i->rs); memcpy(i->ss, d->ss, sizeof i->ss); memcpy(i->tex, d->tex, sizeof i->tex); i->vp = d->vp;
    memcpy(i->vsc, d->vsc, sizeof i->vsc); memcpy(i->psc, d->psc, sizeof i->psc); i->vs = d->vs, i->ps = d->ps, i->decl = d->decl, i->ib = d->ib; memcpy(i->st, d->st, sizeof d->st);
}
static void tri_set(gl9_dev* d, const tri_item* i) {
    memcpy(d->rs, i->rs, sizeof i->rs); memcpy(d->ss, i->ss, sizeof i->ss); memcpy(d->tex, i->tex, sizeof i->tex); d->vp = i->vp;
    vsc_put(d, 0, 256, &i->vsc[0][0]); psc_put(d, 0, 32, &i->psc[0][0]); d->vs = i->vs, d->ps = i->ps, d->decl = i->decl, d->ib = i->ib; memcpy(d->st, i->st, sizeof d->st);
    d->fix_serial++, d->prog_serial++, d->lay_serial++, d->tex_ser++, d->attr_ser++, d->state_dirty = 1, d->gls.valid = 0, d->ael_ok = 0;
}
static void tri_read(gl9_dev* d, uint8_t* px) { lr_end(d); bind_targets(d); glReadPixels(0, 0, 960, 544, GL_RGBA, GL_UNSIGNED_BYTE, px); }
static void tri_put(gl9_dev* d, const uint8_t* px) {
    static GLuint tex; bind_targets(d);
    if (!tex) glGenTextures(1, &tex);
    bind_unit(d, 0, GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 960, 544, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glViewport(0, 0, 960, 544); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND);
    glDepthMask(GL_FALSE); glColorMask(1, 1, 1, 1); glUseProgram(g_lr.prog); lr_quad(d);
    d->tex_ser++;
}
static void tri_draws(gl9_dev* d, int which) {   /* -1 all, 0 the smoke, 1 the fire */
    for (int i = 0; i < g_tri_n; i++) {
        tri_item* k = &g_tri[i];
        if (which >= 0 && which != (k->rs[D3DRS_DESTBLEND] == D3DBLEND_ONE)) continue;
        tri_set(d, k);
        if (k->ix) dv_DrawIndexedPrimitive(d, k->t, k->base, 0, 0, k->start, k->count); else dv_DrawPrimitive(d, k->t, k->start, k->count);
    }
}
static void tri(gl9_dev* d, int ix, D3DPRIMITIVETYPE t, INT base, UINT start, UINT count) {
    if (g_tri_on < 0) { const char* e = getenv("D3D9GL_SPRAY_TRI"); g_tri_on = e ? atoi(e) : 0; if (g_tri_on) g_tri = malloc(sizeof *g_tri * 257), g_tri_px = malloc(960 * 544 * 4), g_tri_now = malloc(960 * 544 * 4); }
    if (g_tri_on <= 0 || g_tri_busy) return;
    int mine = d->vs && d->ps && d->vs->chash == LR_VS && d->ps->chash == LR_PS && d->rt == d->backbuf;
    if (mine) {
        if (g_tri_pic != d->frames) { if (g_tri_alt >= 5) g_tri_arm++; else g_tri_arm = 0; g_tri_pic = d->frames, g_tri_alt = 0, g_tri_n = 0, g_tri_last = -1; }
        int add = d->rs[D3DRS_DESTBLEND] == D3DBLEND_ONE;
        if (g_tri_last >= 0 && add != g_tri_last) g_tri_alt++;
        g_tri_last = add;
        if (g_tri_arm % 5 != 1 || g_tri_n >= 256) return;   /* every fifth of such pictures */
        if (!g_tri_n) { g_tri_busy = 1; tri_read(d, g_tri_px); g_tri_busy = 0; d->state_dirty = 1; }
        tri_item* k = &g_tri[g_tri_n++]; tri_keep(d, k); k->ix = ix, k->t = t, k->base = base, k->start = start, k->count = count;
        return;
    }
    if (!g_tri_n || g_tri_pic != d->frames || !g_lr.prog) return;
    g_tri_busy = 1; g_tri_on--;
    tri_item* here = &g_tri[256]; tri_keep(d, here);
    tri_read(d, g_tri_now);
    for (int w = 0; w < 4; w++) {
        g_tri_way = w; tri_put(d, g_tri_px);
        if (w == 2) tri_draws(d, 0), tri_draws(d, 1); else tri_draws(d, -1);
        uint8_t* px = malloc(960 * 544 * 4); tri_read(d, px);
        char n[96]; snprintf(n, sizeof n, "ux0:data/driv3r/hand_tri_%05d_%d.raw", d->frames, w);
        FILE* f = fopen(n, "wb"); if (f) fwrite(px, 1, 960 * 544 * 4, f), fclose(f);
        if (w == !!(getenv("D3D9GL_SPRAY_ADD") ? atoi(getenv("D3D9GL_SPRAY_ADD")) : 1)) { int m = 0; for (int i = 0; i < 960 * 544 * 4; i++) if ((i & 3) != 3) { int e = px[i] - g_tri_now[i]; if (e < 0) e = -e; if (e > m) m = e; }
            fprintf(stderr, "[spray] tri picture %d: %d draws, %d changes; drawn again against drawn: largest difference %d of 255\n", d->frames, g_tri_n, g_tri_alt, m); }
        free(px);
    }
    g_tri_way = -1; tri_put(d, g_tri_now); tri_set(d, here); g_tri_n = 0; g_tri_busy = 0;
}
#else
#define tri(d, ix, t, base, start, count) ((void)0)
#endif
static HRESULT WINAPI dv_DrawPrimitive(void* self, D3DPRIMITIVETYPE t, UINT start, UINT count) { RBC("+dv_DrawPrimitive");
    DEV;
    if (dev == gl9_front) {
        { GLenum m; vb_reads(dev, start, start + (uint32_t)vertex_count(t, count, &m), 0); }
        return front_draw(dev, 0, t, 0, start, count);
    }
    GLenum mode;
    int n = vertex_count(t, count, &mode);
    DRAW_T0();
    tri(dev, 0, t, 0, start, count);
    lr_route(dev);
    if (n && prepare(dev, 0)) { if (g_lr.draw) lr_state(dev); glDrawArrays(mode, start, n), dev->draws++, drawstat(dev, count), mark_used(dev); }
    else dev->draws_skipped++;
    DRAW_T1();
    return D3D_OK;
}
static HRESULT WINAPI dv_DrawIndexedPrimitive(void* self, D3DPRIMITIVETYPE t, INT base, UINT minv, UINT nv,
                                              UINT start, UINT count) {
    DEV;
    if (dev == gl9_front) {
        uint32_t c = PMARK(0x00F20020u);   /* profiler mark: the dynamic buffers' reads */
        vb_reads(dev, 0, 0, 1);
        HRESULT r = front_draw(dev, 1, t, base, start, count);
        PMARK(c);
        return r;
    }
    gl9_capture_draw(dev, t, base, minv, nv, start, count);
    GLenum mode;
    int n = vertex_count(t, count, &mode);
    DRAW_T0();
    /* D3D9GL_BASEVERTEX=1: the base vertex to the draw (vitaGL's
     * glDrawElementsBaseVertex), not into every attribute's pointer: draws
     * from one buffer at different bases keep their pointers */
    static int bv = -1;
    if (bv < 0) bv = getenv("D3D9GL_BASEVERTEX") && atoi(getenv("D3D9GL_BASEVERTEX"));
#ifdef __vita__
    int by_draw = bv && base > 0;
#else
    const int by_draw = 0;   /* desktop GL here: the loader has no glDrawElementsBaseVertex */
#endif
    tri(dev, 1, t, base, start, count);
    lr_route(dev);
    if (!n || !dev->ib || !prepare(dev, by_draw ? 0 : base)) { dev->draws_skipped++; DRAW_T1(); return D3D_OK; }
    if (g_lr.draw) lr_state(dev);
    dev->draws++;
    oq_draw(dev);
    drawstat(dev, count);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, dev->ib->gl);
#ifdef __vita__
    if (by_draw) glDrawElementsBaseVertex(mode, n, GL_UNSIGNED_SHORT, (const void*)(uintptr_t)(start * 2), base);
    else
#endif
    glDrawElements(mode, n, GL_UNSIGNED_SHORT, (const void*)(uintptr_t)(start * 2));
    mark_used(dev);
    if (dev != g_back) dev->ib->used = 1;
    DRAW_T1();
    return D3D_OK;
}
static HRESULT WINAPI dv_DrawPrimitiveUP(void* self, D3DPRIMITIVETYPE t, UINT count, const void* data, UINT stride) { RBC("+dv_DrawPrimitiveUP");
    (void)self; (void)t; (void)count; (void)data; (void)stride;
    D3D9GL_TODO("DrawPrimitiveUP");
    return D3D_OK;
}
static HRESULT WINAPI dv_DrawIndexedPrimitiveUP(void* self, D3DPRIMITIVETYPE t, UINT minv, UINT nv, UINT count,
                                                const void* idx, D3DFORMAT ifmt, const void* data, UINT stride) {
    (void)self; (void)t; (void)minv; (void)nv; (void)count; (void)idx; (void)ifmt; (void)data; (void)stride;
    D3D9GL_TODO("DrawIndexedPrimitiveUP");
    return D3D_OK;
}
static HRESULT WINAPI dv_ProcessVertices(void* self, UINT a, UINT b, UINT c, void* d, void* e, DWORD f) {
    (void)self; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f;
    D3D9GL_TODO("ProcessVertices");
    return D3DERR_INVALIDCALL;
}
static HRESULT WINAPI dv_CreateVertexDeclaration(void* self, const D3DVERTEXELEMENT9* el, void** out) { RBC("dv_CreateVertexDeclaration");
    DEV;
    *out = gl9_decl_new(dev, el);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetVertexDeclaration(void* self, void* d) { RBC("+dv_SetVertexDeclaration");
    DEV;
    RECORD(SB_DECL, 0, 0, NULL, 0, d);
    if (dev->decl != d) set_decl(dev, (gl9_decl*)d);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetVertexDeclaration(void* self, void** out) { RBC("dv_GetVertexDeclaration");
    DEV;
    *out = dev->decl;
    if (*out) gl9_addref(*out);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetFVF(void* self, DWORD fvf) { RBC("+dv_SetFVF");
    DEV;
    dev->fvf = fvf;
    D3D9GL_TODO("SetFVF");
    return D3D_OK;
}
static HRESULT WINAPI dv_GetFVF(void* self, DWORD* fvf) { RBC("dv_GetFVF"); DEV; *fvf = dev->fvf; return D3D_OK; }
static HRESULT WINAPI dv_CreateVertexShader(void* self, const DWORD* code, void** out) { RBC("dv_CreateVertexShader");
    DEV;
    *out = gl9_shader_new(dev, 0, code);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetVertexShader(void* self, void* s) { RBC("+dv_SetVertexShader");
    DEV;
    RECORD(SB_VS, 0, 0, NULL, 0, s);
    if (dev->vs != s) set_shader(dev, &dev->vs, (gl9_shader*)s);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetVertexShader(void* self, void** out) { RBC("dv_GetVertexShader");
    DEV;
    *out = dev->vs;
    if (*out) gl9_addref(*out);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetVertexShaderConstantF(void* self, UINT r, const float* v, UINT n) { RBC("+dv_SetVertexShaderConstantF");
    DEV;
    if (r + n > 256) return D3DERR_INVALIDCALL;
    if (dev->recording) {
        for (UINT i = 0; i < n; i++) gl9_sb_add(dev->recording, SB_VSC, r + i, 0, v + 4 * i, 4, NULL);
        return D3D_OK;
    }
    if (n && memcmp(dev->vsc[r], v, n * 16)) {
        if (dev == gl9_front) {
            if (cpack_on()) dirty_mark(dev->vsc_dirty, r, n);
            else rec_words(r_vsc, r, n, v, 4 * n);
        }
        vsc_put(dev, r, n, v);
    }
    return D3D_OK;
}
static HRESULT WINAPI dv_GetVertexShaderConstantF(void* self, UINT r, float* v, UINT n) { RBC("dv_GetVertexShaderConstantF");
    DEV;
    if (r + n > 256) return D3DERR_INVALIDCALL;
    memcpy(v, dev->vsc[r], n * 16);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetVertexShaderConstantI(void* self, UINT r, const int* v, UINT n) { RBC("+dv_SetVertexShaderConstantI");
    DEV;
    if (r + n > 16) return D3DERR_INVALIDCALL;
    memcpy(dev->vsi[r], v, n * 16);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetVertexShaderConstantI(void* self, UINT r, int* v, UINT n) { RBC("dv_GetVertexShaderConstantI");
    DEV;
    if (r + n > 16) return D3DERR_INVALIDCALL;
    memcpy(v, dev->vsi[r], n * 16);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetVertexShaderConstantB(void* self, UINT r, const BOOL* v, UINT n) { RBC("+dv_SetVertexShaderConstantB");
    DEV;
    if (r + n > 16) return D3DERR_INVALIDCALL;
    memcpy(&dev->vsb[r], v, n * sizeof(BOOL));
    return D3D_OK;
}
static HRESULT WINAPI dv_GetVertexShaderConstantB(void* self, UINT r, BOOL* v, UINT n) { RBC("dv_GetVertexShaderConstantB");
    DEV;
    if (r + n > 16) return D3DERR_INVALIDCALL;
    memcpy(v, &dev->vsb[r], n * sizeof(BOOL));
    return D3D_OK;
}
static HRESULT WINAPI dv_SetStreamSource(void* self, UINT i, void* vb, UINT off, UINT stride) { RBC("+dv_SetStreamSource");
    DEV;
    if (i >= 16) return D3DERR_INVALIDCALL;
    if (dev->recording) {
        uint32_t v[2] = { off, stride };
        gl9_sb_add(dev->recording, SB_STREAM, i, 0, v, 2, vb);
        return D3D_OK;
    }
    set_stream(dev, i, (gl9_buf*)vb, off, stride);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetStreamSource(void* self, UINT i, void** vb, UINT* off, UINT* stride) { RBC("dv_GetStreamSource");
    DEV;
    if (i >= 16) return D3DERR_INVALIDCALL;
    *vb = dev->st[i].vb;
    if (*vb) gl9_addref(*vb);
    *off = dev->st[i].off;
    *stride = dev->st[i].stride;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetStreamSourceFreq(void* self, UINT i, UINT f) { RBC("+dv_SetStreamSourceFreq");
    DEV;
    if (i >= 16) return D3DERR_INVALIDCALL;
    if (f != 1) D3D9GL_TODO("instancing (SetStreamSourceFreq)");
    dev->st[i].freq = f;
    return D3D_OK;
}
static HRESULT WINAPI dv_GetStreamSourceFreq(void* self, UINT i, UINT* f) { RBC("dv_GetStreamSourceFreq");
    DEV;
    *f = i < 16 && dev->st[i].freq ? dev->st[i].freq : 1;
    return D3D_OK;
}
static HRESULT WINAPI dv_SetIndices(void* self, void* ib) { RBC("+dv_SetIndices");
    DEV;
    RECORD(SB_IB, 0, 0, NULL, 0, ib);
    if (dev->ib != ib) set_indices(dev, (gl9_buf*)ib);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetIndices(void* self, void** out) { RBC("dv_GetIndices");
    DEV;
    *out = dev->ib;
    if (*out) gl9_addref(*out);
    return D3D_OK;
}
static HRESULT WINAPI dv_CreatePixelShader(void* self, const DWORD* code, void** out) { RBC("dv_CreatePixelShader");
    DEV;
    *out = gl9_shader_new(dev, 1, code);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetPixelShader(void* self, void* s) { RBC("+dv_SetPixelShader");
    DEV;
    RECORD(SB_PS, 0, 0, NULL, 0, s);
    if (dev->ps != s) set_shader(dev, &dev->ps, (gl9_shader*)s);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetPixelShader(void* self, void** out) { RBC("dv_GetPixelShader");
    DEV;
    *out = dev->ps;
    if (*out) gl9_addref(*out);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetPixelShaderConstantF(void* self, UINT r, const float* v, UINT n) { RBC("+dv_SetPixelShaderConstantF");
    DEV;
    if (r + n > 32) return D3DERR_INVALIDCALL;
    if (dev->recording) {
        for (UINT i = 0; i < n; i++) gl9_sb_add(dev->recording, SB_PSC, r + i, 0, v + 4 * i, 4, NULL);
        return D3D_OK;
    }
    if (n && memcmp(dev->psc[r], v, n * 16)) {
        if (dev == gl9_front) {
            if (cpack_on()) dirty_mark(&dev->psc_dirty, r, n);
            else rec_words(r_psc, r, n, v, 4 * n);
        }
        psc_put(dev, r, n, v);
    }
    return D3D_OK;
}
static HRESULT WINAPI dv_GetPixelShaderConstantF(void* self, UINT r, float* v, UINT n) { RBC("dv_GetPixelShaderConstantF");
    DEV;
    if (r + n > 32) return D3DERR_INVALIDCALL;
    memcpy(v, dev->psc[r], n * 16);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetPixelShaderConstantI(void* self, UINT r, const int* v, UINT n) { RBC("+dv_SetPixelShaderConstantI");
    DEV;
    if (r + n > 16) return D3DERR_INVALIDCALL;
    memcpy(dev->psi[r], v, n * 16);
    return D3D_OK;
}
static HRESULT WINAPI dv_GetPixelShaderConstantI(void* self, UINT r, int* v, UINT n) { RBC("dv_GetPixelShaderConstantI");
    DEV;
    if (r + n > 16) return D3DERR_INVALIDCALL;
    memcpy(v, dev->psi[r], n * 16);
    return D3D_OK;
}
static HRESULT WINAPI dv_SetPixelShaderConstantB(void* self, UINT r, const BOOL* v, UINT n) { RBC("+dv_SetPixelShaderConstantB");
    DEV;
    if (r + n > 16) return D3DERR_INVALIDCALL;
    memcpy(&dev->psb[r], v, n * sizeof(BOOL));
    return D3D_OK;
}
static HRESULT WINAPI dv_GetPixelShaderConstantB(void* self, UINT r, BOOL* v, UINT n) { RBC("dv_GetPixelShaderConstantB");
    DEV;
    if (r + n > 16) return D3DERR_INVALIDCALL;
    memcpy(v, &dev->psb[r], n * sizeof(BOOL));
    return D3D_OK;
}
static HRESULT WINAPI dv_DrawRectPatch(void* self, UINT h, const float* s, const D3DRECTPATCH_INFO* i) { RBC("+dv_DrawRectPatch");
    (void)self; (void)h; (void)s; (void)i;
    D3D9GL_TODO("DrawRectPatch");
    return D3DERR_INVALIDCALL;
}
static HRESULT WINAPI dv_DrawTriPatch(void* self, UINT h, const float* s, const D3DTRIPATCH_INFO* i) { RBC("+dv_DrawTriPatch");
    (void)self; (void)h; (void)s; (void)i;
    D3D9GL_TODO("DrawTriPatch");
    return D3DERR_INVALIDCALL;
}
static HRESULT WINAPI dv_DeletePatch(void* self, UINT h) { (void)self; (void)h; return D3D_OK; }
static HRESULT WINAPI dv_CreateQuery(void* self, D3DQUERYTYPE t, void** out) { RBC("dv_CreateQuery");
    DEV;
    if (t != D3DQUERYTYPE_EVENT) return D3DERR_NOTAVAILABLE;
    if (out) *out = gl9_query_new(dev, t);
    return D3D_OK;
}

/* ---- D3D9GL_DEFER: the worker's side, and the game's draws ---- */
static void r_vsc(const uint32_t* a) { dv_SetVertexShaderConstantF(g_back, a[0], (const float*)(a + 2), a[1]); }
static void r_psc(const uint32_t* a) { dv_SetPixelShaderConstantF(g_back, a[0], (const float*)(a + 2), a[1]); }
static void r_xf(const uint32_t* a) { dv_SetTransform(g_back, (D3DTRANSFORMSTATETYPE)a[0], (const D3DMATRIX*)(a + 2)); }
static void r_mulxf(const uint32_t* a) { dv_MultiplyTransform(g_back, (D3DTRANSFORMSTATETYPE)a[0], (const D3DMATRIX*)(a + 2)); }
static void r_vp(const uint32_t* a) { dv_SetViewport(g_back, (const D3DVIEWPORT9*)(a + 2)); }
static void r_scissor(const uint32_t* a) { dv_SetScissorRect(g_back, (const RECT*)(a + 2)); }
static void r_rt(const uint32_t* a) { dv_SetRenderTarget(g_back, 0, U2P(a[0])); unref(a[0]); }
static void r_ds(const uint32_t* a) { dv_SetDepthStencilSurface(g_back, U2P(a[0])); unref(a[0]); }
static void r_clear(const uint32_t* a) {
    dv_Clear(g_back, a[0], a[0] ? (const D3DRECT*)(a + 5) : NULL, a[1], a[2], dw2f(a[3]), a[4]);
}
static void r_stretch(const uint32_t* a) {
    dv_StretchRect(g_back, U2P(a[0]), a[2] ? (const RECT*)(a + 3) : NULL, U2P(a[1]), a[7] ? (const RECT*)(a + 8) : NULL, (D3DTEXTUREFILTERTYPE)a[12]);
    unref(a[0]), unref(a[1]);
}
static void r_fill(const uint32_t* a) { dv_ColorFill(g_back, U2P(a[0]), a[1] ? (const RECT*)(a + 2) : NULL, a[6]); unref(a[0]); }
static void r_darken(const uint32_t* a) { gl9_shadow_darken(g_back, dw2f(a[0]), dw2f(a[1]), dw2f(a[2])); }
static void r_draw(const uint32_t* a) {
    if (a[0]) dv_DrawIndexedPrimitive(g_back, (D3DPRIMITIVETYPE)a[1], (INT)a[2], 0, 0, a[3], a[4]);
    else dv_DrawPrimitive(g_back, (D3DPRIMITIVETYPE)a[1], a[3], a[4]);
}
static void r_drawc(const uint32_t* a) {   /* the constants set since the last record, then the draw */
    cruns_apply(g_back, a + 5);
    r_draw(a);
}
static void r_reset(const uint32_t* a) {
    gl9_dev* dev = g_back;
    for (int i = 0; i < 16; i++) { drop((void**)&dev->tex[i]); drop((void**)&dev->st[i].vb); }
    drop((void**)&dev->ib); drop((void**)&dev->vs); drop((void**)&dev->ps); drop((void**)&dev->decl);
    drop((void**)&dev->rt); drop((void**)&dev->ds); drop((void**)&dev->backbuf); drop((void**)&dev->autodepth);
    memcpy(&dev->pp, a + 2, sizeof dev->pp);
    dev->backbuf = (gl9_surf*)U2P(a[0]), dev->autodepth = (gl9_surf*)U2P(a[1]);   /* the call's references */
    if (dev->backbuf) gl9_addref(dev->rt = dev->backbuf);
    if ((dev->ds = dev->autodepth)) gl9_addref(dev->ds);
    dev->rt_dirty = 1;
    reset_state(dev);
}
static void r_hello(const uint32_t* a) { (void)a; g_back->gl_thread = gl9_thread_id(); }
/* A draw, recorded. What the worker cannot do for it is done now: the
 * textures' new texels go to GL from this thread, before the game can
 * change them again, and the buffers are marked as drawn from (b_Lock). */
/* D3D9GL_DRAWCOST=1 (2026-11-11): the render thread's time by draw class.
 * The time from one draw to the next is the game's work for the later one
 * (its walk, fx commit, params, binds, these calls); it goes to that draw's
 * shader pair (and shadow-volume or not). Gaps over 2 ms (waits, a frame's
 * edges) are left out. Every 300 frames: the 10 dearest classes, ms a frame. */
static void drawcost(gl9_dev* dev, UINT count) {
    static int on = -1;
    if (on < 0) on = getenv("D3D9GL_DRAWCOST") && atoi(getenv("D3D9GL_DRAWCOST"));
    if (!on) return;
    enum { N = 256 };
    static struct { uint32_t k, n, tris; uint64_t us; } c[N];
    static int cn;
    static int64_t last;
    static uint32_t frame0, lastf, nofit;
    static uint64_t all_us, all_n, left_us;
    int64_t now = gl9_ticks();
    if (!frame0) frame0 = dev->frames;
    int vol = !(dev->rs[D3DRS_COLORWRITEENABLE] & 15);
    uint32_t k = ((dev->vs ? dev->vs->id : 0) << 16) ^ ((dev->ps ? dev->ps->id : 0) << 1) ^ (uint32_t)vol;
    int64_t dt = dev->frames == lastf ? now - last : -1;
    last = now, lastf = dev->frames;
    if (dt >= 0 && dt <= 2000) {
        int i = 0;
        while (i < cn && c[i].k != k) i++;
        if (i == cn && cn < N) c[cn].k = k, c[cn].n = c[cn].tris = 0, c[cn].us = 0, cn++;
        if (i < cn) c[i].n++, c[i].tris += count, c[i].us += (uint64_t)dt;
        else nofit++;
        all_us += (uint64_t)dt, all_n++;
    } else if (dt > 2000) left_us += (uint64_t)dt;
    uint32_t fr = dev->frames - frame0;
    if (fr < 300) return;
    D3D9GL_LOG("drawcost over %u frames: %.1f draws, %.2f ms a frame between draws (%.1f us each), %.2f ms in gaps over 2 ms, %u unclassed\n",
               fr, all_n / (double)fr, all_us / 1e3 / fr, all_n ? (double)all_us / all_n : 0.0, left_us / 1e3 / fr, nofit);
    for (int r = 0; r < 10; r++) {
        int b = -1;
        for (int i = 0; i < cn; i++) if (c[i].n && (b < 0 || c[i].us > c[b].us)) b = i;
        if (b < 0) break;
        D3D9GL_LOG("drawcost   vs %u ps %u%s: %.1f draws %.2f ms a frame (%.1f us each, %.0f prims each)\n",
                   c[b].k >> 16, (c[b].k & 0xFFFF) >> 1, c[b].k & 1 ? " volume" : "", c[b].n / (double)fr, c[b].us / 1e3 / fr,
                   (double)c[b].us / c[b].n, (double)c[b].tris / c[b].n);
        c[b].n = 0;
    }
    cn = 0, frame0 = dev->frames, all_us = all_n = left_us = 0, nofit = 0;
}
static HRESULT front_draw_x(gl9_dev* dev, int indexed, D3DPRIMITIVETYPE t, INT base, UINT start, UINT count, const cruns* pre);
static HRESULT front_draw(gl9_dev* dev, int indexed, D3DPRIMITIVETYPE t, INT base, UINT start, UINT count) {
    return front_draw_x(dev, indexed, t, base, start, count, NULL);
}
/* The native draw (render.c, plan 2026-12-05 Phase 1, DRV_PD bit PD_ND1): four
 * VS registers and the draw in one. With no other constants pending, the
 * record's constants are this one run, built here (no compare against the
 * dirty mask, no scan of it); else the usual calls. v NULL: the draw alone. */
HRESULT gl9_nd_draw4(gl9_dev* dev, UINT reg, const float* v, int indexed, D3DPRIMITIVETYPE t, INT base, UINT start, UINT count) {
    if (dev != gl9_front || dev->recording || !cpack_on() || reg > 252 || cdirty(dev)) {
        if (v) dv_SetVertexShaderConstantF(dev, reg, v, 4);
        return indexed ? dv_DrawIndexedPrimitive(dev, t, base, 0, 0, start, count) : dv_DrawPrimitive(dev, t, start, count);
    }
    cruns c;
    const cruns* pc = NULL;
    if (v) {
        if (memcmp(dev->vsc[reg], v, 64)) {
            vsc_put(dev, reg, 4, v);
            c.nv = 1, c.np = 0, c.run[0] = reg << 16 | 4u, c.words = 1 + 1 + 16;
            pc = &c;
        }
    }
    if (indexed) vb_reads(dev, 0, 0, 1);
    else { GLenum m; vb_reads(dev, start, start + (uint32_t)vertex_count(t, count, &m), 0); }
    return front_draw_x(dev, indexed, t, base, start, count, pc);
}
static HRESULT front_draw_x(gl9_dev* dev, int indexed, D3DPRIMITIVETYPE t, INT base, UINT start, UINT count, const cruns* pre) {
    GLenum mode;
    PMARK(0x00F20021u);   /* profiler mark: the draw's checks, textures */
    if (!vertex_count(t, count, &mode) || !dev->decl || (indexed && !dev->ib)) { dev->draws_skipped++; return D3D_OK; }
    drawcost(dev, count);
    if (!(dev->rs[D3DRS_COLORWRITEENABLE] & 15) && dev->rs[D3DRS_STENCILENABLE]) dev->vol_frame = dev->frames + 1;
    /* no texture marked dirty or bound since the last draw: nothing to send
     * (gl9_mark_dirty and the setters move the serials; Fable's review) */
    uint32_t tser = g9_tex_serial + dev->tex_ser;
    if (tser != dev->front_tseen) {
        for (int s = 0; s < 16; s++) {
            gl9_tex* x = dev->tex[s];
            if (x && x->dirty && x->gl) gl9_flush_tex(x);
        }
        dev->front_tseen = tser;
    }
    PMARK(0x00F20022u);   /* profiler mark: its record, with the constants */
    cruns c;
    const cruns* cp = pre;
    uint32_t nw = 5;
    if (cp) nw += cp->words;
    else if (cdirty(dev) && cruns_get(dev, &c)) nw += c.words, cp = &c;
    uint32_t* a = glq_call(nw == 5 ? r_draw : r_drawc, nw);
    a[0] = (uint32_t)indexed, a[1] = (uint32_t)t, a[2] = (uint32_t)base, a[3] = start, a[4] = count;
    if (nw > 5) cruns_put(dev, cp, a + 5);
    glq_call_end(nw);
    PMARK(0x00F20023u);   /* profiler mark: after */
    if (cchk_on()) { uint32_t* k = glq_call(r_chk, 1); k[0] = chash(dev); glq_call_end(1); }
    dev->draws++;
    mark_used(dev);
    if (indexed && (!(gl9_pd & PD_SHARE) || !dev->ib->used)) dev->ib->used = 1;
    return D3D_OK;
}
#ifndef _WIN32
/* D3D9GL_DEFER=1 (with glq's worker): from here the worker draws */
static void defer_start(gl9_dev* dev) {
    const char* e = getenv("D3D9GL_DEFER");
    if (!e || !atoi(e) || !glq_on || glq_worker_tp == glq_tp()) return;
    glq_sync();
    g_back = (gl9_dev*)malloc(sizeof *dev);
    memcpy(g_back, dev, sizeof *dev);   /* with the GL bindings as this thread left them */
    g_back->recording = NULL;
    void* held[] = { dev->backbuf, dev->autodepth, dev->rt, dev->ds, dev->ib, dev->vs, dev->ps, dev->decl };
    for (unsigned i = 0; i < sizeof held / sizeof *held; i++) rec_ref(held[i]);
    for (int i = 0; i < 16; i++) rec_ref(dev->tex[i]), rec_ref(dev->st[i].vb);
    gl9_defer_free = 1;   /* the worker's last references go at a Present (gl9_reap) */
    gl9_front = dev;
    rec3(r_hello, 0, 0, 0);
    D3D9GL_LOG("draws replayed on glq's worker (D3D9GL_DEFER)%c", 10);
}
#endif

static void* const k_dev_vt[] = {
    dv_QueryInterface, dv_AddRef, dv_Release, dv_TestCooperativeLevel, dv_GetAvailableTextureMem,
    dv_EvictManagedResources, dv_GetDirect3D, dv_GetDeviceCaps, dv_GetDisplayMode, dv_GetCreationParameters,
    dv_SetCursorProperties, dv_SetCursorPosition, dv_ShowCursor, dv_CreateAdditionalSwapChain, dv_GetSwapChain,
    dv_GetNumberOfSwapChains, dv_Reset, dv_Present, dv_GetBackBuffer, dv_GetRasterStatus, dv_SetDialogBoxMode,
    dv_SetGammaRamp, dv_GetGammaRamp, dv_CreateTexture, dv_CreateVolumeTexture, dv_CreateCubeTexture,
    dv_CreateVertexBuffer, dv_CreateIndexBuffer, dv_CreateRenderTarget, dv_CreateDepthStencilSurface,
    dv_UpdateSurface, dv_UpdateTexture, dv_GetRenderTargetData, dv_GetFrontBufferData, dv_StretchRect,
    dv_ColorFill, dv_CreateOffscreenPlainSurface, dv_SetRenderTarget, dv_GetRenderTarget,
    dv_SetDepthStencilSurface, dv_GetDepthStencilSurface, dv_BeginScene, dv_EndScene, dv_Clear, dv_SetTransform,
    dv_GetTransform, dv_MultiplyTransform, dv_SetViewport, dv_GetViewport, dv_SetMaterial, dv_GetMaterial,
    dv_SetLight, dv_GetLight, dv_LightEnable, dv_GetLightEnable, dv_SetClipPlane, dv_GetClipPlane,
    dv_SetRenderState, dv_GetRenderState, dv_CreateStateBlock, dv_BeginStateBlock, dv_EndStateBlock,
    dv_SetClipStatus, dv_GetClipStatus, dv_GetTexture, dv_SetTexture, dv_GetTextureStageState,
    dv_SetTextureStageState, dv_GetSamplerState, dv_SetSamplerState, dv_ValidateDevice, dv_SetPaletteEntries,
    dv_GetPaletteEntries, dv_SetCurrentTexturePalette, dv_GetCurrentTexturePalette, dv_SetScissorRect,
    dv_GetScissorRect, dv_SetSoftwareVertexProcessing, dv_GetSoftwareVertexProcessing, dv_SetNPatchMode,
    dv_GetNPatchMode, dv_DrawPrimitive, dv_DrawIndexedPrimitive, dv_DrawPrimitiveUP, dv_DrawIndexedPrimitiveUP,
    dv_ProcessVertices, dv_CreateVertexDeclaration, dv_SetVertexDeclaration, dv_GetVertexDeclaration, dv_SetFVF,
    dv_GetFVF, dv_CreateVertexShader, dv_SetVertexShader, dv_GetVertexShader, dv_SetVertexShaderConstantF,
    dv_GetVertexShaderConstantF, dv_SetVertexShaderConstantI, dv_GetVertexShaderConstantI,
    dv_SetVertexShaderConstantB, dv_GetVertexShaderConstantB, dv_SetStreamSource, dv_GetStreamSource,
    dv_SetStreamSourceFreq, dv_GetStreamSourceFreq, dv_SetIndices, dv_GetIndices, dv_CreatePixelShader,
    dv_SetPixelShader, dv_GetPixelShader, dv_SetPixelShaderConstantF, dv_GetPixelShaderConstantF,
    dv_SetPixelShaderConstantI, dv_GetPixelShaderConstantI, dv_SetPixelShaderConstantB,
    dv_GetPixelShaderConstantB, dv_DrawRectPatch, dv_DrawTriPatch, dv_DeletePatch, dv_CreateQuery,
};
typedef char k_dev_vt_has_119_slots[sizeof k_dev_vt / sizeof k_dev_vt[0] == 119 ? 1 : -1];
/* ---- the front thread's stand-ins (runtime/front_thread.h) ----
 * On the render thread, with DRV_FRONT_THREAD, the device's methods the
 * render walk calls become entries the front thread runs in order: their
 * arguments copied (a pointer's data with it), the objects they name held
 * until then. The render states, the frame count and the shadow volumes'
 * frame the walk reads back come from R's copies (gl9_ft_mirror at the
 * block's start, then R's own calls). */
void gl9_ft_mirror(void) {
    gl9_dev* d = gl9_front;
    if (!d) return;
    memcpy(g_mrs, d->rs, sizeof g_mrs);
    g_mframes = d->frames, g_mvol = d->vol_frame;
}
#define PXA(fn, nw) ft_w* a = ft_begin(fn, (nw))
#define PXEND() ft_end(); return D3D_OK
static void hold(void* o) { if (o) gl9_addref(o); }
static void let(ft_w o) { if (o) gl9_release((void*)o); }
#define S(i) ((void*)a[i])
static void x_rs(const ft_w* a) { dv_SetRenderState(S(0), (D3DRENDERSTATETYPE)a[1], (DWORD)a[2]); }
static HRESULT WINAPI px_SetRenderState(void* self, D3DRENDERSTATETYPE st, DWORD v) {
    if ((UINT)st < 256) g_mrs[st] = v;
    PXA(x_rs, 3); a[0] = (ft_w)self, a[1] = st, a[2] = v; PXEND();
}
static HRESULT WINAPI px_GetRenderState(void* self, D3DRENDERSTATETYPE st, DWORD* v) {
    (void)self;
    *v = (UINT)st < 256 ? g_mrs[st] : 0;
    return D3D_OK;
}
static void x_ss(const ft_w* a) { dv_SetSamplerState(S(0), (DWORD)a[1], (D3DSAMPLERSTATETYPE)a[2], (DWORD)a[3]); }
static HRESULT WINAPI px_SetSamplerState(void* self, DWORD s, D3DSAMPLERSTATETYPE t, DWORD v) {
    PXA(x_ss, 4); a[0] = (ft_w)self, a[1] = s, a[2] = t, a[3] = v; PXEND();
}
static void x_tss(const ft_w* a) { dv_SetTextureStageState(S(0), (DWORD)a[1], (D3DTEXTURESTAGESTATETYPE)a[2], (DWORD)a[3]); }
static HRESULT WINAPI px_SetTextureStageState(void* self, DWORD st, D3DTEXTURESTAGESTATETYPE t, DWORD v) {
    PXA(x_tss, 4); a[0] = (ft_w)self, a[1] = st, a[2] = t, a[3] = v; PXEND();
}
static void x_clear(const ft_w* a) {
    float z; uint32_t zb = (uint32_t)a[4]; memcpy(&z, &zb, 4);
    dv_Clear(S(0), (DWORD)a[1], a[1] ? (const D3DRECT*)&a[6] : NULL, (DWORD)a[2], (D3DCOLOR)a[3], z, (DWORD)a[5]);
}
static HRESULT WINAPI px_Clear(void* self, DWORD n, const D3DRECT* r, DWORD flags, D3DCOLOR c, float z, DWORD s) {
    if (!r) n = 0;
    uint32_t zb; memcpy(&zb, &z, 4);
    PXA(x_clear, 6 + FT_NW(n * sizeof(D3DRECT)));
    a[0] = (ft_w)self, a[1] = n, a[2] = flags, a[3] = c, a[4] = zb, a[5] = s;
    if (n) memcpy(&a[6], r, n * sizeof(D3DRECT));
    PXEND();
}
/* an object set: held until the front thread has set it */
#define PX_OBJ(name, call)                                                              \
    static void x_##name(const ft_w* a) { call; let(a[1]); }                          \
    static HRESULT WINAPI px_##name(void* self, void* o) { hold(o); PXA(x_##name, 2); a[0] = (ft_w)self, a[1] = (ft_w)o; PXEND(); }
PX_OBJ(SetPixelShader, dv_SetPixelShader(S(0), S(1)))
PX_OBJ(SetVertexShader, dv_SetVertexShader(S(0), S(1)))
PX_OBJ(SetVertexDeclaration, dv_SetVertexDeclaration(S(0), S(1)))
PX_OBJ(SetIndices, dv_SetIndices(S(0), S(1)))
static void x_tex(const ft_w* a) { dv_SetTexture(S(0), (DWORD)a[2], S(1)); let(a[1]); }
static HRESULT WINAPI px_SetTexture(void* self, DWORD s, void* t) {
    hold(t); PXA(x_tex, 3); a[0] = (ft_w)self, a[1] = (ft_w)t, a[2] = s; PXEND();
}
static void x_stream(const ft_w* a) { dv_SetStreamSource(S(0), (UINT)a[2], S(1), (UINT)a[3], (UINT)a[4]); let(a[1]); }
static HRESULT WINAPI px_SetStreamSource(void* self, UINT i, void* vb, UINT off, UINT stride) {
    hold(vb); PXA(x_stream, 5); a[0] = (ft_w)self, a[1] = (ft_w)vb, a[2] = i, a[3] = off, a[4] = stride; PXEND();
}
static void x_vp(const ft_w* a) { dv_SetViewport(S(0), (const D3DVIEWPORT9*)&a[1]); }
static HRESULT WINAPI px_SetViewport(void* self, const D3DVIEWPORT9* vp) {
    if (!vp) return D3DERR_INVALIDCALL;
    PXA(x_vp, 1 + FT_NW(sizeof *vp)); a[0] = (ft_w)self; memcpy(&a[1], vp, sizeof *vp); PXEND();
}
static void x_scissor(const ft_w* a) { dv_SetScissorRect(S(0), (const RECT*)&a[1]); }
static HRESULT WINAPI px_SetScissorRect(void* self, const RECT* r) {
    if (!r) return D3DERR_INVALIDCALL;
    PXA(x_scissor, 1 + FT_NW(sizeof *r)); a[0] = (ft_w)self; memcpy(&a[1], r, sizeof *r); PXEND();
}
static void x_begin(const ft_w* a) { dv_BeginScene(S(0)); }
static HRESULT WINAPI px_BeginScene(void* self) { PXA(x_begin, 1); a[0] = (ft_w)self; PXEND(); }
static void x_end(const ft_w* a) { dv_EndScene(S(0)); }
static HRESULT WINAPI px_EndScene(void* self) { PXA(x_end, 1); a[0] = (ft_w)self; PXEND(); }
static void x_present(const ft_w* a) { dv_Present(S(0), NULL, NULL, 0, NULL); }
static HRESULT WINAPI px_Present(void* self, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty);
static void mvol(void) {   /* as front_draw_x marks a shadow volume's frame */
    if (!(g_mrs[D3DRS_COLORWRITEENABLE] & 15) && g_mrs[D3DRS_STENCILENABLE]) g_mvol = g_mframes + 1;
}
static void x_dp(const ft_w* a) { dv_DrawPrimitive(S(0), (D3DPRIMITIVETYPE)a[1], (UINT)a[2], (UINT)a[3]); }
static HRESULT WINAPI px_DrawPrimitive(void* self, D3DPRIMITIVETYPE t, UINT start, UINT count) {
    mvol();
    PXA(x_dp, 4); a[0] = (ft_w)self, a[1] = t, a[2] = start, a[3] = count; PXEND();
}
static void x_dip(const ft_w* a) {
    dv_DrawIndexedPrimitive(S(0), (D3DPRIMITIVETYPE)a[1], (INT)(int32_t)a[2], (UINT)a[3], (UINT)a[4], (UINT)a[5], (UINT)a[6]);
}
static HRESULT WINAPI px_DrawIndexedPrimitive(void* self, D3DPRIMITIVETYPE t, INT base, UINT minv, UINT nv, UINT start, UINT count) {
    mvol();
    PXA(x_dip, 7);
    a[0] = (ft_w)self, a[1] = t, a[2] = (ft_w)(uint32_t)base, a[3] = minv, a[4] = nv, a[5] = start, a[6] = count;
    PXEND();
}
/* constants: n registers of 16 bytes (B: 4) */
#define PX_CONST(name, T, unit)                                                                       \
    static void x_##name(const ft_w* a) { dv_##name(S(0), (UINT)a[1], (const T*)&a[3], (UINT)a[2]); } \
    static HRESULT WINAPI px_##name(void* self, UINT r, const T* v, UINT n) {                         \
        if (!v) return D3DERR_INVALIDCALL;                                                             \
        PXA(x_##name, 3 + FT_NW(n * (unit)));                                                          \
        a[0] = (ft_w)self, a[1] = r, a[2] = n;                                                         \
        memcpy(&a[3], v, n * (unit));                                                                  \
        PXEND();                                                                                       \
    }
PX_CONST(SetVertexShaderConstantF, float, 16)
PX_CONST(SetPixelShaderConstantF, float, 16)
PX_CONST(SetVertexShaderConstantI, int, 16)
PX_CONST(SetPixelShaderConstantI, int, 16)
PX_CONST(SetVertexShaderConstantB, BOOL, 4)
PX_CONST(SetPixelShaderConstantB, BOOL, 4)
static void x_xf(const ft_w* a) { dv_SetTransform(S(0), (D3DTRANSFORMSTATETYPE)a[1], (const D3DMATRIX*)&a[2]); }
static HRESULT WINAPI px_SetTransform(void* self, D3DTRANSFORMSTATETYPE t, const D3DMATRIX* m) {
    if (!m) return D3DERR_INVALIDCALL;
    PXA(x_xf, 2 + FT_NW(sizeof *m)); a[0] = (ft_w)self, a[1] = t; memcpy(&a[2], m, sizeof *m); PXEND();
}
static void x_fvf(const ft_w* a) { dv_SetFVF(S(0), (DWORD)a[1]); }
static HRESULT WINAPI px_SetFVF(void* self, DWORD fvf) { PXA(x_fvf, 2); a[0] = (ft_w)self, a[1] = fvf; PXEND(); }
static void x_freq(const ft_w* a) { dv_SetStreamSourceFreq(S(0), (UINT)a[1], (UINT)a[2]); }
static HRESULT WINAPI px_SetStreamSourceFreq(void* self, UINT i, UINT f) { PXA(x_freq, 3); a[0] = (ft_w)self, a[1] = i, a[2] = f; PXEND(); }
static HRESULT WINAPI px_Present(void* self, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    (void)src, (void)dst, (void)wnd, (void)dirty;   /* the game's are all NULL */
    g_mframes++;
    PXA(x_present, 1); a[0] = (ft_w)self; PXEND();
}
#undef S
/* R's table (gl9_dev_methods there); a slot without a stand-in keeps the method, which guest COM runs on X */
static void* g_dev_px[119];
static void* g_dev_pxfull[119];
static void px_init(void) {
    static int done;
    if (done) return;
    static const struct { int slot; void* fn; } k[] = {
        { 17, px_Present }, { 41, px_BeginScene }, { 42, px_EndScene }, { 43, px_Clear }, { 44, px_SetTransform },
        { 47, px_SetViewport }, { 57, px_SetRenderState }, { 58, px_GetRenderState }, { 65, px_SetTexture },
        { 67, px_SetTextureStageState }, { 69, px_SetSamplerState }, { 75, px_SetScissorRect },
        { 81, px_DrawPrimitive }, { 82, px_DrawIndexedPrimitive }, { 87, px_SetVertexDeclaration }, { 89, px_SetFVF },
        { 92, px_SetVertexShader }, { 94, px_SetVertexShaderConstantF }, { 96, px_SetVertexShaderConstantI },
        { 98, px_SetVertexShaderConstantB }, { 100, px_SetStreamSource }, { 102, px_SetStreamSourceFreq },
        { 104, px_SetIndices }, { 107, px_SetPixelShader }, { 109, px_SetPixelShaderConstantF },
        { 111, px_SetPixelShaderConstantI }, { 113, px_SetPixelShaderConstantB },
    };
    static const void* const want[] = {   /* the slots above, as k_dev_vt has them (a check) */
        dv_Present, dv_BeginScene, dv_EndScene, dv_Clear, dv_SetTransform, dv_SetViewport, dv_SetRenderState,
        dv_GetRenderState, dv_SetTexture, dv_SetTextureStageState, dv_SetSamplerState, dv_SetScissorRect,
        dv_DrawPrimitive, dv_DrawIndexedPrimitive, dv_SetVertexDeclaration, dv_SetFVF, dv_SetVertexShader,
        dv_SetVertexShaderConstantF, dv_SetVertexShaderConstantI, dv_SetVertexShaderConstantB, dv_SetStreamSource,
        dv_SetStreamSourceFreq, dv_SetIndices, dv_SetPixelShader, dv_SetPixelShaderConstantF,
        dv_SetPixelShaderConstantI, dv_SetPixelShaderConstantB,
    };
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) {
        if (k_dev_vt[k[i].slot] != want[i]) { fprintf(stderr, "[front] device slot %d is not what it should be\n", k[i].slot); abort(); }
        g_dev_px[k[i].slot] = k[i].fn;
    }
    for (int i = 0; i < 119; i++) g_dev_pxfull[i] = g_dev_px[i] ? g_dev_px[i] : k_dev_vt[i];
    done = 1;
}
void* const* gl9_dev_methods(void) {
    if (ft_role == 1) { px_init(); return g_dev_pxfull; }
    return k_dev_vt;
}
/* guest_com.c: a method's stand-in on R (front_thread.h's kinds) */
int gl9_obj_refs_fn(const void* fn);
const void* gl9_px_of(const void* fn, int* kind) {
    px_init();
    for (int i = 0; i < 119; i++)
        if (k_dev_vt[i] == fn) {
            if (i == 1 || i == 2) { *kind = 3; return fn; }   /* AddRef, Release: atomic */
            if (g_dev_px[i]) { *kind = 1; return g_dev_px[i]; }
            *kind = 2;
            return fn;
        }
    *kind = gl9_obj_refs_fn(fn) ? 3 : 2;   /* an object's: its AddRef and Release as they are, the rest on X */
    return fn;
}
void gl9_dev_each_method(void (*add)(const void* fn)) {
    for (size_t i = 0; i < sizeof k_dev_vt / sizeof k_dev_vt[0]; i++)
        if (k_dev_vt[i] != (void*)dv_Present && k_dev_vt[i] != (void*)dv_Reset) add(k_dev_vt[i]);
}

HRESULT gl9_device_new(gl9_d3d* d3d, HWND wnd, DWORD flags, D3DPRESENT_PARAMETERS* pp, gl9_dev** out) {
    HWND target = pp->hDeviceWindow ? pp->hDeviceWindow : wnd;
    if (!glwin_create(target)) return D3DERR_NOTAVAILABLE;
    gl9_dev* dev = (gl9_dev*)gl9_new(sizeof *dev, K_DEV, GL9_VT(k_dev_vt), NULL);
    dev->o.dev = dev;
    dev->d3d = d3d;
    gl9_addref(d3d);
    dev->wnd = target;
    dev->gl_thread = gl9_thread_id();
    dev->pp = *pp;
    dev->cp.AdapterOrdinal = 0;
    dev->cp.DeviceType = D3DDEVTYPE_HAL;
    dev->cp.hFocusWindow = wnd;
    dev->cp.BehaviorFlags = flags;
#ifndef __vita__   /* vitaGL packs rows tightly and has only GL_UNPACK_ROW_LENGTH: these set GL_INVALID_ENUM */
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
#endif
    create_backbuffer(dev);
    *pp = dev->pp;
    reset_state(dev);
    blit_init(dev);
#ifndef _WIN32
    defer_start(dev);
#endif
    D3D9GL_LOG("device: %ux%u back buffer, depth %s, window %p\n", pp->BackBufferWidth, pp->BackBufferHeight,
               dev->autodepth ? "yes" : "no", (void*)target);
    *out = dev;
    return D3D_OK;
}

/* ---- guest calling signatures ---- */
#define D3D9GL_SIGS_DEV
#include "d3d9gl_sigs.inc"
const char* gl9_sig_dev(const void* fn) {
    for (const gl9_sig* s = k_sigs_dev; s->fn; s++)
        if (s->fn == fn) return s->sig;
    return NULL;
}
