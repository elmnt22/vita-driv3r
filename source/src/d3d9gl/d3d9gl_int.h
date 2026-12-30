/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* d3d9gl_int.h - Direct3D 9 on OpenGL 2.1: the objects behind the interfaces.
 *
 * Every object starts like a COM object (vtable, then our fields), so the
 * game calls straight into the methods. Scope comes from docs/d3d9_census.md:
 * what Driv3r uses is implemented, the rest answers D3DERR_INVALIDCALL and
 * says so once on stderr. */
#pragma once
#include <stdint.h>
#ifdef _WIN32
#include <d3d9.h>
#define gl9_thread_id() ((unsigned long)GetCurrentThreadId())
#define gl9_atomic_inc(p) InterlockedIncrement(p)
#define gl9_atomic_dec(p) InterlockedDecrement(p)
#define gl9_xchg(p, v) InterlockedExchange((volatile LONG*)(p), (v))
#else
#include "d3d9_portable.h"
#include <pthread.h>
#define gl9_thread_id() ((unsigned long)(uintptr_t)pthread_self())
/* reference counts: a taker needs no ordering, a dropper releases and the
 * last one acquires before it frees (__sync_* had a dmb each side of each, on
 * a line two cores share: Fable's review 2026-11-20) */
#define gl9_atomic_inc(p) __atomic_add_fetch((p), 1, __ATOMIC_RELAXED)
static inline long gl9_atomic_dec_(volatile long* p) {
    long n = __atomic_sub_fetch(p, 1, __ATOMIC_RELEASE);
    if (n == 0) __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return n;
}
#define gl9_atomic_dec(p) gl9_atomic_dec_((volatile long*)(p))
#define gl9_xchg(p, v) __atomic_exchange_n((p), (v), __ATOMIC_ACQ_REL)
#endif

#include "gl_api.h"
#include "shader.h"

#define D3D9GL_LOG(...) fprintf(stderr, "[d3d9gl] " __VA_ARGS__)
/* report an unimplemented method the first time it is called */
#define D3D9GL_TODO(name) do { static int once_; if (!once_++) D3D9GL_LOG("unimplemented: %s\n", name); } while (0)

/* D3D9GL_HITCH=ms: what the device did in each frame, to explain the slow ones */
typedef struct {
    int shaders, programs, uploads, tex_new, unlocks, load_swaps;
    int64_t upload_bytes, unlock_bytes;
    int64_t t_shader, t_program, t_upload, t_tex_new, t_unlock, t_draw;
    int64_t t_phase[5];   /* prepare: program, state, uniforms, textures, attributes */   /* in gl9_ticks */
} gl9_perf;
extern gl9_perf g9_perf;
/* bumped by any change a draw's texture pass reads (prepare): a texture or
 * sampler state set, texels changed, a texture's LOD */
extern uint32_t g9_tex_serial;
/* the same for the attribute pass: streams, attribute pointers set elsewhere */
extern uint32_t g9_attr_serial;
int64_t gl9_ticks(void);
double gl9_ms(int64_t ticks);

enum { K_D3D9 = 1, K_DEV, K_TEX, K_CUBE, K_SURF, K_VB, K_IB, K_DECL, K_VS, K_PS, K_QUERY, K_SB };

typedef struct gl9_dev gl9_dev;
void gl9_capture_draw(gl9_dev* dev, D3DPRIMITIVETYPE prim, INT base,
                      UINT minv, UINT nv, UINT start, UINT count);

typedef struct gl9_priv {      /* SetPrivateData */
    struct gl9_priv* next;
    GUID guid;
    DWORD size, flags;
    uint8_t data[1];
} gl9_priv;

typedef struct {
    void* const* vt;
    volatile LONG refs;
    int kind;
    gl9_dev* dev;
    gl9_priv* priv;
    DWORD priority;
    void* zlink;            /* gl9_reap's list */
    volatile LONG zombie;   /* on it */
} gl9_obj;

typedef struct {               /* a D3DFORMAT we can store */
    D3DFORMAT d3d;
    int bits;                  /* per pixel, or per 4x4 block for DXT */
    int block;                 /* 1: DXT */
    GLenum ifmt, fmt, type;    /* GL internal format, upload format and type */
    int rt, depth;             /* usable as render target / depth-stencil */
} gl9_format;

typedef struct gl9_tex gl9_tex;

typedef struct {
    gl9_obj o;
    gl9_tex* container;        /* texture level, or NULL for a standalone surface */
    int level, face;
    UINT w, h;
    D3DFORMAT fmt;
    const gl9_format* f;
    DWORD usage;
    D3DPOOL pool;
    GLuint rb, gltex;          /* standalone: depth renderbuffer, or color texture (back buffer) */
    uint8_t* mem;              /* CPU copy: sysmem/scratch pool, or kept after the first lock */
    RECT lockrect;
    int locked;
    RECT dirty;                /* rows written since the last upload, if dirty_set */
    int dirty_set;
    int nlocks;                /* times filled (locks, copies): once means a static asset */
    int evicted;               /* mem was freed after an upload (gl9_evict_surf): GL has the texels */
} gl9_surf;

struct gl9_tex {
    gl9_obj o;
    int cube;
    UINT w, h, levels, faces;
    D3DFORMAT fmt;
    const gl9_format* f;
    DWORD usage;
    D3DPOOL pool;
    GLuint gl;
    gl9_surf** surfs;          /* [face * levels + level] */
    UINT skip;                 /* top levels not given to GL (Vita: memory); GL level = level - skip */
    DWORD lod;
    DWORD ss[14];              /* sampler state last applied to the GL texture */
    int ss_valid;
    int dirty;                 /* some level has rows to upload (gl9_flush_tex) */
};

typedef struct {
    gl9_obj o;
    UINT size;
    DWORD usage, fvf;
    D3DFORMAT fmt;             /* index buffers */
    D3DPOOL pool;
    GLuint gl;
    uint8_t* mem;
    UINT lo, hi;               /* dirty range while locked */
    int locked, discard;       /* discard 1: a new store; 2: written in order with the draws (b_Lock) */
    int nlocks;                /* writing locks so far: mem is freed after the first (Vita) */
    int used;                  /* drawn from since its last write */
    UINT dw;                   /* dynamic: the end of the bytes draws have read (d3d9gl_dev.c vb_reads) */
    UINT valid;                /* dynamic: GL's store holds mem's [0, valid) (less after b_Lock's new store) */
    int orphan;                /* this lock: b_Lock's own new store, refilled from mem */
} gl9_buf;

typedef struct {
    gl9_obj o;
    D3DVERTEXELEMENT9 el[64];
    int n;
    uint32_t locs, bgra;       /* attribute locations fed, and those holding D3DCOLOR */
} gl9_decl;

typedef struct {
    gl9_obj o;
    uint32_t* code;
    uint32_t len;
    sm_shader sm;
    int ok;
    uint32_t id;               /* GL caches key on this, never on the address */
    uint32_t chash;            /* FNV-1a of the bytecode: the same shader in every run */
} gl9_shader;

typedef struct {
    gl9_obj o;
    D3DQUERYTYPE type;
} gl9_query;

/* state blocks: the Set calls recorded, replayed by Apply */
typedef struct { int what; DWORD a, b; uint32_t v[16]; void* p; } gl9_sbop;
typedef struct {
    gl9_obj o;
    gl9_sbop* ops;
    int n, cap;
} gl9_sb;

typedef struct {
    gl9_obj o;
} gl9_d3d;

typedef struct {
    GLuint prog;
    GLint vc, pc, posfix, fogcolor, aref, vclip, wvp, tfactor, smp[16];
    int nvc, npc;
    int vc_span, pc_span;       /* the arrays can be set in part */
    uint32_t vc_serial, pc_serial, fix_serial;
} gl9_prog;

struct gl9_dev {
    gl9_obj o;
    gl9_d3d* d3d;
    HWND wnd;
    DWORD gl_thread;
    D3DPRESENT_PARAMETERS pp;
    D3DDEVICE_CREATION_PARAMETERS cp;

    gl9_surf* backbuf;
    gl9_surf* autodepth;
    gl9_surf* rt;
    gl9_surf* ds;
    GLuint fbo_bound;
    int rt_dirty;

    DWORD rs[256];
    DWORD tss[8][33];
    DWORD ss[16][14];
    gl9_tex* tex[16];
    D3DMATRIX xf[512];
    D3DVIEWPORT9 vp;
    RECT scissor;
    D3DMATERIAL9 material;
    float vsc[256][4], psc[32][4];
    int vsi[16][4], psi[16][4];
    BOOL vsb[16], psb[16];
    gl9_shader* vs;
    gl9_shader* ps;
    gl9_decl* decl;
    DWORD fvf;
    struct { gl9_buf* vb; UINT off, stride, freq; } st[16];
    int st_hi;                   /* 1 + the highest stream ever set with a buffer (mark_used's loop, DRV_PD bit 8) */
    gl9_buf* ib;
    gl9_sb* recording;

    uint32_t vsc_serial, psc_serial, fix_serial;
    uint32_t vsc_at[256], psc_at[32];   /* the serial at which each register last changed */
    uint32_t vsc_blk[16], psc_blk[2];   /* and the last change in each 16 of them (fx.c's checks) */
    uint32_t vsc_dirty[8], psc_dirty;   /* the front's registers set since its last draw record (D3D9GL_CONSTPACK) */
    int state_dirty;
    uint32_t attrs_on;          /* GL attribute arrays enabled */
    struct gl9_attr { GLuint buf; GLint n; GLenum type; GLboolean norm; UINT stride; intptr_t off; } attr[16];
                                /* each location's last glVertexAttribPointer (buf 0: unknown) */
    gl9_prog* cur_prog;
    struct gl9_gls {            /* the GL state apply_state last set (valid 0: unknown, set it all) */
        int valid;
        uint32_t on;            /* GL9_ON_* enables */
        GLint vp[4], sc[4];
        float dr[2], poff[2];
        GLenum zfunc, cull, bf[4], be[2];
        GLboolean zmask;
        DWORD cw, bcol;
        GLuint st[11];          /* stencil: two-sided, ref, mask, front func + 3 ops, back func + 3 ops */
        GLuint swmask;
    } gls;
    uint32_t prog_serial;       /* bumped by any change program() reads: shaders, decl, stages, textures, a few states */
    uint32_t lay_serial;        /* bumped by what the attribute layout reads: the vertex shader, the declaration */
    uint32_t tex_ser, attr_ser; /* this device's part of g9_tex_serial and g9_attr_serial: its own setters' and
                                   GL bindings' (the worker's copy keeps its own, D3D9GL_DEFER) */
    uint32_t tex_seen, smp_seen; /* g9_tex_serial + tex_ser and the program's samplers at the last texture pass (prepare) */
    uint32_t front_tseen;        /* g9_tex_serial + tex_ser when front_draw last sent its bound textures */
    uint32_t attr_seen; INT base_seen; /* g9_attr_serial + attr_ser and the base vertex at the last attribute pass */
    uint32_t memo_serial;       /* ...as of memo_prog, program()'s last answer, and its samplers */
    gl9_prog* memo_prog;
    uint32_t memo_samplers;
    int ael_ok, ael_n;          /* the declaration's elements this shader reads, as of ael_serial (a prog_serial) */
    uint32_t ael_serial;
    struct gl9_ael { uint8_t loc, stream, n; GLboolean norm; GLenum type; uint32_t off; } ael[64];
    GLuint unit_tex[16];        /* texture bound to each unit, as far as we know */
    GLenum unit_target[16];
    int active_unit;            /* glActiveTexture's, as set by bind_unit (GL starts at 0) */

    GLuint blit_prog, blit_vb;
    int frames;
    int vol_frame;   /* frames + 1 once a stencil shadow volume is drawn (gl9_shadow_pass) */
    int draws, draws_skipped, clears, draw_in_frame;   /* this frame */
};

/* formats.c-ish helpers in d3d9gl_obj.c */
const gl9_format* gl9_format_of(D3DFORMAT f);
UINT gl9_pitch(const gl9_format* f, UINT w);
UINT gl9_rows(const gl9_format* f, UINT h);

/* objects */
void* gl9_galloc(size_t n);    /* zeroed, in memory the game can address (d3d9gl_obj.c) */
void gl9_gfree(void* p);
extern void* (*gl9_guest_alloc)(size_t n);   /* the host's guest heap, when it has one */
extern void (*gl9_guest_free)(void* p);
/* vt is the method table, nvt its length: GL9_VT(k_x_vt) gives both */
#define GL9_N(vt) ((int)(sizeof(vt) / sizeof *(vt)))
#define GL9_VT(vt) vt, GL9_N(vt)
void* gl9_new(size_t size, int kind, void* const* vt, int nvt, gl9_dev* dev);
/* A host whose game cannot call host functions directly (the Vita) builds a
 * vtable of call adapters in guest memory and returns its guest address. */
extern uint32_t (*gl9_guest_vt)(void* const* vt, int nvt);
/* a method's guest calling signature (tools/gen_d3d9gl_sigs.py), NULL if unknown */
typedef struct { const void* fn; const char* sig; } gl9_sig;
const char* gl9_sig_of(const void* fn);
const char* gl9_sig_dev(const void* fn);
ULONG gl9_addref(void* obj);
ULONG gl9_release(void* obj);
/* gl9_defer_free set (the draw on a thread of its own): an object whose count
 * reaches zero waits for gl9_reap, as the other thread may still be binding it */
extern volatile int gl9_defer_free;
void gl9_reap(void);
gl9_d3d* gl9_d3d_new(void);
HRESULT gl9_device_new(gl9_d3d* d3d, HWND wnd, DWORD flags, D3DPRESENT_PARAMETERS* pp, gl9_dev** out);
/* D3D9GL_RES_SCALE=pct (TEST, perf, Vita): 960x544 render targets and depth buffers are made this much
 * smaller on the GPU; the game still sees 960x544, viewports and scissors are scaled (d3d9gl_obj.c) */
extern int gl9_rs_pct;
int gl9_rs(int v);
gl9_surf* gl9_surf_new(gl9_dev* dev, UINT w, UINT h, D3DFORMAT fmt, DWORD usage, D3DPOOL pool);
HRESULT gl9_tex_new(gl9_dev* dev, int cube, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt,
                    D3DPOOL pool, gl9_tex** out);
HRESULT gl9_buf_new(gl9_dev* dev, int index, UINT size, DWORD usage, DWORD fvf_or_fmt, D3DPOOL pool, gl9_buf** out);
gl9_decl* gl9_decl_new(gl9_dev* dev, const D3DVERTEXELEMENT9* el);
gl9_shader* gl9_shader_new(gl9_dev* dev, int ps, const DWORD* code);
gl9_query* gl9_query_new(gl9_dev* dev, D3DQUERYTYPE type);
gl9_sb* gl9_sb_new(gl9_dev* dev);
void gl9_sb_add(gl9_sb* sb, int what, DWORD a, DWORD b, const void* v, int nwords, void* p);
void gl9_sb_apply(gl9_sb* sb);
void gl9_sb_capture(gl9_sb* sb);

/* the device, d3d9gl_dev.c */
void gl9_bind_tex_for_upload(gl9_dev* dev, gl9_tex* t);
void gl9_upload(gl9_surf* s, const RECT* r);
void gl9_mark_dirty(gl9_surf* s, const RECT* r);
void gl9_flush_tex(gl9_tex* t);
void gl9_settle(gl9_surf* s);
void gl9_set_rs(gl9_dev* dev, DWORD st, DWORD v);
void gl9_set_tss(gl9_dev* dev, DWORD stage, DWORD t, DWORD v);
void gl9_set_ss(gl9_dev* dev, DWORD smp, DWORD t, DWORD v);
void gl9_set_texture(gl9_dev* dev, DWORD smp, gl9_tex* t);
void gl9_forget(gl9_dev* dev, GLuint tex, int fbos);   /* before deleting GL objects */
/* D3D9GL_DEFER=1: the game's device records its state and draws, and a copy
 * of it on glq's worker replays them (d3d9gl_dev.c). gl9_gl(dev) is the
 * device whose GL bindings the game's thread may change, the worker stopped
 * (glq_sync): the copy, for the game's device. */
extern gl9_dev* gl9_front;
/* DRV_PD (per-draw plan, 2026-11-30): the per-draw cuts on, by bit; rthread.c
 * sets it each block (DRV_PD_AB=1: on and off by turns of 300 blocks) */
enum { PD_COMMIT = 1, PD_DIRECT = 2, PD_MAT = 4, PD_FRONT = 8, PD_RING = 16, PD_PF2 = 32, PD_PKF = 0x40, PD_RING2 = 0x2000,
       PD_SHARE = 0x80000,   /* the lines other cores own: no stores that change nothing */
       PD_FXD = 0x200000, PD_ND1 = 0x400000, PD_NSA = 0x800000, PD_NBT = 0x4000000, PD_NANIM = 0x8000000, PD_FRX = 0x10000000,
       PD_PK = 0x20000000, PD_B40 = 0x40000000, PD_NDX = 0x80000000u };
HRESULT gl9_nd_draw4(gl9_dev* dev, UINT reg, const float* v, int indexed, D3DPRIMITIVETYPE t, INT base, UINT start, UINT count);
extern volatile uint32_t gl9_pd;
extern int gl9_pd_check;   /* DRV_PD_CHECK=1: the cuts that can, done both ways and compared */
extern int gl9_prof;       /* DRV_PROFILE is on: the profiler marks are wanted */
gl9_dev* gl9_gl(gl9_dev* dev);

/* fixed function, ff.c */
typedef struct { uint32_t w[8]; } gl9_ffkey;
char* gl9_ff_vs(uint32_t locs);
char* gl9_ff_ps(const gl9_ffkey* k);
void gl9_ff_ps_key(gl9_dev* dev, gl9_ffkey* k, uint32_t* samplers);

/* small hash map, keys of 8 words */
typedef struct { uint32_t k[8]; void* v; } gl9_ent;
typedef struct { gl9_ent* e; uint32_t n, cap; } gl9_map;
void* gl9_map_get(gl9_map* m, const uint32_t k[8]);
void gl9_map_put(gl9_map* m, const uint32_t k[8], void* v);

/* the entry point the host's Direct3DCreate9 shim returns */
void* d3d9gl_create(UINT sdk);
void d3d9gl_set_mode(UINT w, UINT h);
void d3d9gl_set_shots(const char* dir, int every_ms);   /* not Windows: screenshots every so often */
int d3d9gl_get_mode(UINT* w, UINT* h);
void d3d9gl_each_method(void (*add)(const void* fn));
void gl9_dev_each_method(void (*add)(const void* fn));
/* the device's methods by IDirect3DDevice9 slot, for host callers (src/runtime/fx.c) */
void* const* gl9_dev_methods(void);
