/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* fx.c - D3DX's effects (ID3DXEffect, ID3DXEffectPool) done natively, on
 * d3d9gl (run_lift.py REPLACES D3DXCreateEffect and D3DXCreateEffectPool).
 *
 * The exe links an old static d3dx9 (about 2004). Lifted, its effect code was
 * a tenth of the Vita's play samples: every Set of a pool parameter walked
 * the ~45 effects sharing it. What Driv3r asks of it is small:
 *  - 47 compiled fx_2_0 effects, from .rdata, into one pool;
 *  - techniques of one pass, which hold a vertex and a pixel shader, in four
 *    effects also Sampler[i] = <sampler> and PixelShaderConstant[i] = <a
 *    one-instruction expression copying a parameter>; no render states, no
 *    preshaders;
 *  - float parameters, textures and samplers (Texture = <parameter>, filters);
 *  - Begin(DONOTSAVESTATE), BeginPass(0), Set*, CommitChanges, EndPass, End.
 * A parameter keeps a version, bumped by a Set that changes it; a pool
 * parameter's lives in the pool. A pass's constants and samplers come from
 * its shaders' constant tables, as D3DX does it (Wine's set_constants): all of
 * them at BeginPass, those whose version moved at CommitChanges.
 *
 * The game reaches the objects through guest vtables (guest_com) laid out as
 * this d3dx9 has them: ID3DXBaseEffect still holds Set/GetPixelShader and
 * Set/GetVertexShader (slots 54-57), and ID3DXEffect has no
 * DeleteParameterBlock or SetRawValue, 79 slots in all. Handles are small
 * numbers of our own; one above 0xFFFF is a name, as D3DX allows. */
#include "../d3d9gl/rbcount.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win32hle.h"
#include "guest_com.h"
#include "front_thread.h"
#include "../d3d9gl/d3d9gl_int.h"

#define FX_LOG(...) fprintf(stderr, "[fx] " __VA_ARGS__)
#define E_NOTIMPL_ 0x80004001u
#define E_FAIL_ 0x80004005u
#define INVALID 0x8876086Cu   /* D3DERR_INVALIDCALL */

enum { PT_VOID, PT_BOOL, PT_INT, PT_FLOAT, PT_STRING, PT_TEXTURE, PT_TEXTURE1D, PT_TEXTURE2D, PT_TEXTURE3D,
       PT_TEXTURECUBE, PT_SAMPLER, PT_SAMPLER1D, PT_SAMPLER2D, PT_SAMPLER3D, PT_SAMPLERCUBE,
       PT_PIXELSHADER, PT_VERTEXSHADER };
enum { PC_SCALAR, PC_VECTOR, PC_MATRIX_ROWS, PC_MATRIX_COLUMNS, PC_OBJECT, PC_STRUCT };
/* state operations (Wine's state_table) */
enum { OP_VERTEXSHADER = 146, OP_PIXELSHADER = 147, OP_VSCONST_FIRST = 148, OP_PSCONSTF = 156,
       OP_PSCONST_LAST = 163, OP_TEXTURE = 164, OP_SAMPLERSTATE_FIRST = 165, OP_SAMPLERSTATE_LAST = 177,
       OP_SETSAMPLER = 178 };

static int is_texture(uint32_t t) { return t >= PT_TEXTURE && t <= PT_TEXTURECUBE; }
static int is_sampler(uint32_t t) { return t >= PT_SAMPLER && t <= PT_SAMPLERCUBE; }

typedef struct fx_param fx_param;
typedef struct fx_effect fx_effect;

typedef struct {
    uint32_t op, index;
    uint32_t type, value;      /* the value's type, and its first word (a number, or an object id) */
    fx_param* ref;             /* usage 1: the parameter named */
    gl9_shader* sh;            /* a shader state's shader (NULL: none) */
    fx_param* copy;            /* an expression that copies a parameter */
} fx_state;

struct fx_param {
    const char* name;
    const char* sem;
    uint32_t type, cls, rows, cols, elems, flags, bytes;
    uint32_t* data;            /* the values: floats, or a texture's guest address */
    uint32_t* rdata;           /* the same as the render thread sees them, with the front thread (front_thread.h) */
    uint32_t* ver;             /* bumped by a change; a pool parameter's is the pool's */
    uint32_t own_ver;
    fx_param* elem;            /* elems of them, in data */
    fx_state* ss;              /* a sampler's states */
    uint32_t nss;
    fx_effect* fx;
    uint32_t handle;
};

/* a register range a pass uploads: a constant (from a constant table or an
 * expression) or a sampler */
typedef struct {
    fx_param* p;               /* the parameter, or the sampler */
    fx_param* tex;             /* a sampler's Texture */
    uint32_t seen;             /* the version uploaded */
    uint32_t at;               /* the device's constant serial after the upload */
    const uint32_t* key;       /* the version it follows (the parameter's, or a sampler's texture's) */
    void* bound;               /* a sampler's: the texture it set */
    uint16_t reg, nreg;
    uint8_t ps, sampler, cls;  /* cls: the constant table's class */
} fx_slot;

typedef struct {
    const char* name;
    fx_state* st;
    uint32_t nst;
    int has_vs, has_ps;
    gl9_shader *vs, *ps;
    fx_slot* slot;
    uint32_t nslot;
    uint32_t handle;
    /* after its last apply: the device's constant serials and g_ver (apply_pass) */
    uint32_t vs_after, ps_after, ver_after;
    uint8_t stamped, overlaps;
    /* DRV_PD bit 1: the slots' keys in a row, and what each is (0 a constant,
     * 1 a sampler under 16, 2 one at 16 or more); the device's texture serial
     * after its last apply */
    const uint32_t** keys;
    uint8_t* kind;
    uint32_t kn, tex_after;
    /* the native draw (fx_nd_short): the world matrix's parameter and its one
     * slot, found once (nd_slot 0 not looked yet, -1 not this way, else slot+1) */
    fx_param* nd_p;
    int nd_slot;
    struct fx_pk* pk;          /* R2 packets (fx_pk_begin): made at the pass's first run */
} fx_pass;

typedef struct {
    const char* name;
    fx_pass* pass;
    uint32_t npass;
    uint32_t handle;
} fx_tech;

typedef struct { uint32_t vt; void* impl; } fx_com;   /* the guest's view: vtable, then us */

typedef struct fx_shared {
    struct fx_shared* next;
    char* name;
    uint32_t type, bytes;
    uint32_t* data, *rdata;
    uint32_t ver;
} fx_shared;

typedef struct {
    fx_com* com;
    int refs;
    fx_shared* shared;
} fx_pool;

struct fx_effect {
    fx_com* com;
    int refs;
    gl9_dev* dev;
    fx_pool* pool;
    const uint8_t* base;       /* the blob, past its tag */
    uint32_t size;
    fx_param* param;
    uint32_t nparam;
    fx_tech* tech;
    uint32_t ntech;
    fx_tech* cur;
    fx_pass* pass;             /* between BeginPass and EndPass */
    struct { const uint8_t* data; uint32_t size; } *obj;
    uint32_t nobj;
    uint8_t pk_fresh;          /* a BeginPass since the last EndPass or fx_pk_begin */
    uint32_t pk_ver;           /* g_ver after that BeginPass */
};

/* R2 packets (native plan 2026-12-08, DRV_PD bit PD_PK; fx_pk_begin below) */
#define PK_MAXE 32
#define PK_MAXS 8
typedef struct {
    uint32_t h;
    fx_param* p;               /* NULL: no such parameter */
    uint32_t n;                /* its words */
    uint32_t v[16];            /* what the parameter would hold */
    uint32_t r[16];            /* what its registers / samplers were last given */
    uint8_t used, dirty, ns, wide;
    uint16_t slot[PK_MAXS];    /* the pass's slots it feeds */
} fx_pke;
typedef struct fx_pk {
    fx_effect* fx;
    fx_pass* ps;
    uint32_t ne, nu;
    fx_pke e[PK_MAXE];
    uint8_t u[PK_MAXE];        /* the entries in use this run */
    uint8_t dl[PK_MAXE], ndl;  /* the dirty ones */
    uint8_t hx[64];            /* handle -> entry + 1 */
    int foreign, check, quiet, ok, verify;
    uint32_t vs_at, ps_at, tex_at;   /* the device's serials as the packets last left it */
    uint32_t gver;             /* g_ver as the packets last saw it: a move since, from any thread, a full commit */
    void* bound[16];           /* the pass's samplers' textures as the packets last left them */
    float (*sh_vsc)[4], (*sh_psc)[4];   /* DRV_PK_CHECK: the registers as the packets would leave them */
    void* sh_tex[16];
} fx_pk;
static __thread fx_pk* g_pkx;   /* the run's, on the thread drawing it */
static void pk_bumped(fx_pk* pk, const uint32_t* ver);
static void pk_other(fx_pk* pk);

/* ---- handles: one table for every effect ---- */
enum { H_PARAM = 1, H_TECH, H_PASS };
static struct { void* p; int kind; } *g_h;
static uint32_t g_nh, g_caph;
static uint32_t g_ver;         /* parameter versions come from here */
static const uint32_t* g_chg[64];   /* the version word each of the last 64 bumps went to, by g_ver & 63 */
static inline void bump(uint32_t* ver) { *ver = ++g_ver; g_chg[g_ver & 63] = ver; if (g_pkx) pk_bumped(g_pkx, ver); }
uint32_t fx_ver_now(void) { return g_ver; }   /* DRV_ANIM_CHECK (render.c, sim): whether a setter changed anything */

static uint32_t new_handle(void* p, int kind) {
    if (g_nh == g_caph) {
        g_caph = g_caph ? g_caph * 2 : 4096;
        g_h = realloc(g_h, g_caph * sizeof *g_h);
    }
    g_h[g_nh].p = p, g_h[g_nh].kind = kind;
    if (++g_nh > 0xFFFF) hle_fatal("[fx] out of handles");
    /* handles are never reused (65535 in a run): how fast a city change spends them (Codex 2026-11-20) */
    if (!(g_nh & 4095)) fprintf(stderr, "[fx] %u handles made so far\n", (unsigned)g_nh);
    return g_nh;
}

/* ---- the device: d3d9gl's methods, called directly ---- */
typedef HRESULT (WINAPI* f_create_sh)(void*, const DWORD*, void**);
typedef HRESULT (WINAPI* f_set_sh)(void*, void*);
typedef HRESULT (WINAPI* f_set_c)(void*, UINT, const float*, UINT);
typedef HRESULT (WINAPI* f_set_tex)(void*, DWORD, void*);
typedef HRESULT (WINAPI* f_set_ss)(void*, DWORD, DWORD, DWORD);
typedef HRESULT (WINAPI* f_caps)(void*, D3DCAPS9*);
#define DVM(i) (gl9_dev_methods()[i])
enum { DV_GETDEVICECAPS = 7, DV_SETTEXTURE = 65, DV_SETSAMPLERSTATE = 69, DV_CREATEVS = 91, DV_SETVS = 92,
       DV_SETVSCONSTF = 94, DV_CREATEPS = 106, DV_SETPS = 107, DV_SETPSCONSTF = 109 };

/* ---- parsing (the layout Wine's d3dx_parse_effect reads) ---- */
static uint32_t rd(fx_effect* fx, uint32_t off) {
    if (off + 4 > fx->size) hle_fatal("[fx] effect read past its end (%#x)", off);
    uint32_t v;
    memcpy(&v, fx->base + off, 4);
    return v;
}
static const char* name_at(fx_effect* fx, uint32_t off) {   /* a length, then the string */
    return rd(fx, off) ? (const char*)fx->base + off + 4 : NULL;
}

static void parse_type(fx_effect* fx, fx_param* p, uint32_t off, const fx_param* parent) {
    if (parent) {
        p->type = parent->type, p->cls = parent->cls, p->name = parent->name, p->sem = parent->sem;
        p->rows = parent->rows, p->cols = parent->cols, p->elems = 0;
        p->bytes = parent->elems ? parent->bytes / parent->elems : parent->bytes;
        return;
    }
    p->type = rd(fx, off), p->cls = rd(fx, off + 4);
    p->name = name_at(fx, rd(fx, off + 8)), p->sem = name_at(fx, rd(fx, off + 12));
    p->elems = rd(fx, off + 16);
    switch (p->cls) {
    case PC_VECTOR: p->cols = rd(fx, off + 20), p->rows = rd(fx, off + 24); break;
    case PC_SCALAR: case PC_MATRIX_ROWS: case PC_MATRIX_COLUMNS:
        p->rows = rd(fx, off + 20), p->cols = rd(fx, off + 24); break;
    case PC_OBJECT: p->rows = p->cols = 1; break;
    default: hle_fatal("[fx] parameter %s: class %u", p->name ? p->name : "?", p->cls);
    }
    p->bytes = p->cls == PC_OBJECT ? (is_sampler(p->type) ? 0 : 4) : 4 * p->rows * p->cols;
    if (p->elems) p->bytes *= p->elems;
}

static uint32_t parse_state(fx_effect* fx, fx_state* s, uint32_t at) {
    s->op = rd(fx, at), s->index = rd(fx, at + 4);
    uint32_t t = rd(fx, at + 8), v = rd(fx, at + 12);
    s->type = rd(fx, t);
    s->value = rd(fx, v);
    return at + 16;
}

/* a parameter's value: numbers, an object id, or a sampler's states */
static uint32_t parse_value(fx_effect* fx, fx_param* p, uint32_t at) {
    if (p->elems) {
        for (uint32_t i = 0; i < p->elems; i++) at = parse_value(fx, &p->elem[i], at);
        return at;
    }
    if (is_sampler(p->type)) {
        p->nss = rd(fx, at);
        at += 4;
        p->ss = calloc(p->nss ? p->nss : 1, sizeof *p->ss);
        for (uint32_t i = 0; i < p->nss; i++) at = parse_state(fx, &p->ss[i], at);
        return at;
    }
    if (p->cls == PC_OBJECT) return at + 4;   /* an object id: textures start empty */
    for (uint32_t i = 0; i < p->bytes / 4; i++) p->data[i] = rd(fx, at + 4 * i);
    return at + p->bytes;
}

static fx_param* find_param(fx_effect* fx, const char* name) {
    for (uint32_t i = 0; i < fx->nparam; i++)
        if (fx->param[i].name && !strcmp(fx->param[i].name, name)) return &fx->param[i];
    return NULL;
}

static void init_param(fx_effect* fx, fx_param* p) {
    p->fx = fx;
    p->ver = &p->own_ver;
    p->handle = new_handle(p, H_PARAM);
    if (p->elems) {
        p->elem = calloc(p->elems, sizeof *p->elem);
        for (uint32_t i = 0; i < p->elems; i++) {
            fx_param* e = &p->elem[i];
            parse_type(fx, e, 0, p);
            e->data = p->data + i * (e->bytes / 4);
            e->fx = fx;
            e->ver = p->ver;
            e->handle = new_handle(e, H_PARAM);
        }
    }
}

/* a comment block of a shader or expression ('CTAB', 'FXLC', ...): its words */
static const uint32_t* comment(const uint32_t* code, uint32_t nwords, uint32_t fourcc, uint32_t* len) {
    for (uint32_t i = 1; i < nwords;) {
        uint32_t tok = code[i];
        if ((tok & 0xFFFF) != 0xFFFE) break;
        uint32_t n = (tok >> 16) & 0x7FFF;
        if (n && code[i + 1] == fourcc) { *len = (n - 1) * 4; return code + i + 2; }
        i += 1 + n;
    }
    return NULL;
}
#define FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

/* D3DXSHADER_CONSTANTTABLE: Size, Creator, Version, Constants, ConstantInfo, ...;
 * each D3DXSHADER_CONSTANTINFO: Name, RegisterSet:16, RegisterIndex:16,
 * RegisterCount:16, Reserved:16, TypeInfo, DefaultValue; each TYPEINFO: Class:16,
 * Type:16, Rows:16, Columns:16, Elements:16, StructMembers:16, StructMemberInfo */
typedef struct { const char* name; uint32_t set, reg, nreg, cls, rows, cols, elems; } fx_ctab;
static uint32_t ctab_read(const uint8_t* c, uint32_t len, fx_ctab* out, uint32_t max) {
    uint32_t n, ci;
    if (len < 28) return 0;
    memcpy(&n, c + 12, 4), memcpy(&ci, c + 16, 4);
    uint32_t k = 0;
    for (uint32_t i = 0; i < n && k < max; i++) {
        const uint8_t* e = c + ci + 20 * i;
        if (ci + 20 * i + 20 > len) break;
        uint32_t no, ti;
        uint16_t h[4], t[5];
        memcpy(&no, e, 4), memcpy(h, e + 4, 8), memcpy(&ti, e + 12, 4);
        if (ti + 10 > len || no >= len) continue;
        memcpy(t, c + ti, 10);
        out[k].name = (const char*)c + no;
        out[k].set = h[0], out[k].reg = h[1], out[k].nreg = h[2];
        out[k].cls = t[0], out[k].rows = t[2], out[k].cols = t[3], out[k].elems = t[4];
        k++;
    }
    return k;
}

static void add_slot(fx_pass* ps, const fx_slot* s) {
    ps->slot = realloc(ps->slot, (ps->nslot + 1) * sizeof *ps->slot);
    ps->slot[ps->nslot++] = *s;
}
static fx_param* sampler_texture(fx_param* smp) {
    for (uint32_t i = 0; i < smp->nss; i++)
        if (smp->ss[i].op == OP_TEXTURE) return smp->ss[i].ref;
    return NULL;
}

/* the shader's constant table -> the pass's slots */
static void shader_slots(fx_effect* fx, fx_pass* pass, gl9_shader* sh, int ps) {
    if (!sh) return;
    uint32_t len;
    const uint8_t* c = (const uint8_t*)comment(sh->code, sh->len, FOURCC('C', 'T', 'A', 'B'), &len);
    if (!c) return;   /* ps_1_1 without one: the pass's own Sampler and constant states */
    fx_ctab ct[128];
    uint32_t n = ctab_read(c, len, ct, 128);
    for (uint32_t i = 0; i < n; i++) {
        fx_param* p = find_param(fx, ct[i].name);
        if (!p) { FX_LOG("%s: no parameter %s\n", pass->name ? pass->name : "pass", ct[i].name); continue; }
        fx_slot s = { 0 };
        s.p = p, s.reg = (uint16_t)ct[i].reg, s.nreg = (uint16_t)ct[i].nreg, s.ps = (uint8_t)ps, s.cls = (uint8_t)ct[i].cls;
        s.seen = *p->ver - 1;
        if (ct[i].set == 3) {   /* D3DXRS_SAMPLER */
            if (!is_sampler(p->type) || p->elems) { FX_LOG("sampler %s: not a lone sampler\n", p->name); continue; }
            s.sampler = 1;
            s.tex = sampler_texture(p);
            s.seen = s.tex ? *s.tex->ver - 1 : 0;
            add_slot(pass, &s);
        } else if (ct[i].set == 2) {   /* D3DXRS_FLOAT4 */
            if (p->cls == PC_OBJECT) { FX_LOG("%s: an object in float registers\n", p->name); continue; }
            add_slot(pass, &s);
        } else FX_LOG("%s: register set %u not done\n", p->name, ct[i].set);
    }
}

/* an expression (fx_2_0 FXLC): only a single mov of one parameter is done */
static fx_param* expression_copy(fx_effect* fx, const uint8_t* data, uint32_t size) {
    uint32_t nw = size / 4, len, flen;
    uint32_t* w = malloc(size + 4);
    memcpy(w, data, size);
    fx_param* r = NULL;
    const uint8_t* c = (const uint8_t*)comment(w, nw, FOURCC('C', 'T', 'A', 'B'), &len);
    const uint32_t* f = comment(w, nw, FOURCC('F', 'X', 'L', 'C'), &flen);
    fx_ctab ct[4];
    if (c && f && flen >= 8 && f[0] == 1 && ((f[1] >> 20) & 0x7FF) == 0x100 && ctab_read(c, len, ct, 4) == 1)
        r = find_param(fx, ct[0].name);
    if (!r) FX_LOG("an expression that is not a copy of one parameter: left out\n");
    free(w);
    return r;
}

static void parse(fx_effect* fx) {
    uint32_t at;
    memcpy(&at, fx->base - 4, 4);   /* the header's second word: where the counts are */
    fx->nparam = rd(fx, at), fx->ntech = rd(fx, at + 4);
    fx->nobj = rd(fx, at + 12);
    at += 16;
    fx->param = calloc(fx->nparam ? fx->nparam : 1, sizeof *fx->param);
    fx->tech = calloc(fx->ntech ? fx->ntech : 1, sizeof *fx->tech);
    fx->obj = calloc(fx->nobj ? fx->nobj : 1, sizeof *fx->obj);
    for (uint32_t i = 0; i < fx->nparam; i++) {
        fx_param* p = &fx->param[i];
        uint32_t t = rd(fx, at), v = rd(fx, at + 4);
        p->flags = rd(fx, at + 8);
        uint32_t nanno = rd(fx, at + 12);
        at += 16 + 8 * nanno;
        parse_type(fx, p, t, NULL);
        p->data = calloc(1, p->bytes ? p->bytes : 4);
        init_param(fx, p);
        parse_value(fx, p, v);
    }
    for (uint32_t i = 0; i < fx->ntech; i++) {
        fx_tech* t = &fx->tech[i];
        t->name = name_at(fx, rd(fx, at));
        uint32_t nanno = rd(fx, at + 4);
        t->npass = rd(fx, at + 8);
        at += 12 + 8 * nanno;
        t->handle = new_handle(t, H_TECH);
        t->pass = calloc(t->npass ? t->npass : 1, sizeof *t->pass);
        for (uint32_t k = 0; k < t->npass; k++) {
            fx_pass* ps = &t->pass[k];
            ps->name = name_at(fx, rd(fx, at));
            uint32_t pa = rd(fx, at + 4);
            ps->nst = rd(fx, at + 8);
            at += 12 + 8 * pa;
            ps->handle = new_handle(ps, H_PASS);
            ps->st = calloc(ps->nst ? ps->nst : 1, sizeof *ps->st);
            for (uint32_t s = 0; s < ps->nst; s++) at = parse_state(fx, &ps->st[s], at);
        }
    }
    /* strings and resources: objects' data, given to the states that use them */
    uint32_t nstr = rd(fx, at), nres = rd(fx, at + 4);
    at += 8;
    for (uint32_t i = 0; i < nstr; i++) {
        uint32_t id = rd(fx, at), sz = rd(fx, at + 4);
        if (id < fx->nobj) fx->obj[id].data = fx->base + at + 8, fx->obj[id].size = sz;
        at += 8 + ((sz + 3) & ~3u);
    }
    for (uint32_t i = 0; i < nres; i++) {
        uint32_t ti = rd(fx, at), index = rd(fx, at + 4), ei = rd(fx, at + 8), si = rd(fx, at + 12);
        uint32_t usage = rd(fx, at + 16), sz = rd(fx, at + 20);
        const uint8_t* data = fx->base + at + 24;
        at += 24 + ((sz + 3) & ~3u);
        fx_state* st = NULL;
        if (ti == 0xFFFFFFFFu) {   /* a sampler parameter's state */
            if (index >= fx->nparam) continue;
            fx_param* p = &fx->param[index];
            if (ei != 0xFFFFFFFFu && p->elems) p = ei < p->elems ? &p->elem[ei] : NULL;
            if (p && si < p->nss) st = &p->ss[si];
        } else if (ti < fx->ntech && index < fx->tech[ti].npass && si < fx->tech[ti].pass[index].nst) {
            st = &fx->tech[ti].pass[index].st[si];
        }
        if (!st) { FX_LOG("a resource for no state (%u %u %u %u)\n", ti, index, ei, si); continue; }
        if (usage == 1) {
            st->ref = find_param(fx, (const char*)data);
            if (!st->ref) FX_LOG("no parameter %s\n", (const char*)data);
        } else if (usage == 0 && (st->type == PT_VERTEXSHADER || st->type == PT_PIXELSHADER)) {
            if (sz >= 4) {
                uint32_t* code = malloc(sz);
                memcpy(code, data, sz);
                void* sh = NULL;
                int ps = st->type == PT_PIXELSHADER;
                guest_com_dev_lock();
                ((f_create_sh)DVM(ps ? DV_CREATEPS : DV_CREATEVS))(fx->dev, (const DWORD*)code, &sh);
                guest_com_dev_unlock();
                st->sh = (gl9_shader*)sh;
                free(code);
            }
        } else if (usage == 0 && st->type == PT_FLOAT) {
            st->copy = expression_copy(fx, data, sz);
        } else FX_LOG("resource usage %u, type %u: not done\n", usage, st->type);
    }
}

/* pool parameters: one copy of each, in the pool */
static void share(fx_effect* fx) {
    if (!fx->pool) return;
    for (uint32_t i = 0; i < fx->nparam; i++) {
        fx_param* p = &fx->param[i];
        if (!(p->flags & 1) || !p->name) continue;   /* D3DX_PARAMETER_SHARED */
        fx_shared* s = fx->pool->shared;
        while (s && strcmp(s->name, p->name)) s = s->next;
        if (s && (s->type != p->type || s->bytes != p->bytes)) {
            FX_LOG("pool parameter %s: a different type here, kept apart\n", p->name);
            continue;
        }
        if (!s) {
            s = calloc(1, sizeof *s);
            /* its own copy: p->name is in this effect's data, freed with it, and the
             * next level's effects then found their shared parameters by garbage
             * (lights swapped around on the Vita: pink cars and windows) */
            s->name = strdup(p->name), s->type = p->type, s->bytes = p->bytes;
            s->data = calloc(1, p->bytes ? p->bytes : 4);
            memcpy(s->data, p->data, p->bytes ? p->bytes : 4);
            bump(&s->ver);
            s->next = fx->pool->shared;
            fx->pool->shared = s;
        }
        free(p->data);
        p->data = s->data;
        p->ver = &s->ver;
        for (uint32_t e = 0; e < p->elems; e++) {
            p->elem[e].data = s->data + e * (p->elem[e].bytes / 4);
            p->elem[e].ver = &s->ver;
        }
    }
}

/* each parameter's copy for the render thread (rdata), its elements' within it */
static void rcopy(fx_effect* fx) {
    for (uint32_t i = 0; i < fx->nparam; i++) {
        fx_param* p = &fx->param[i];
        size_t b = p->bytes ? p->bytes : 4;
        if (p->ver == &p->own_ver) {
            p->rdata = malloc(b);
            memcpy(p->rdata, p->data, b);
        } else {
            fx_shared* s = fx->pool->shared;
            while (s && s->data != p->data) s = s->next;
            if (!s) { fprintf(stderr, "[fx] a pool parameter without its pool's: %s\n", p->name ? p->name : "?"); abort(); }
            if (!s->rdata) {
                s->rdata = malloc(b);
                memcpy(s->rdata, s->data, b);
            }
            p->rdata = s->rdata;
        }
        for (uint32_t e = 0; e < p->elems; e++) p->elem[e].rdata = p->rdata + e * (p->elem[e].bytes / 4);
    }
}

static void build_passes(fx_effect* fx) {
    for (uint32_t i = 0; i < fx->ntech; i++)
        for (uint32_t k = 0; k < fx->tech[i].npass; k++) {
            fx_pass* ps = &fx->tech[i].pass[k];
            for (uint32_t s = 0; s < ps->nst; s++) {
                fx_state* st = &ps->st[s];
                fx_slot sl = { 0 };
                if (st->op == OP_VERTEXSHADER) ps->has_vs = 1, ps->vs = st->sh;
                else if (st->op == OP_PIXELSHADER) ps->has_ps = 1, ps->ps = st->sh;
                else if (st->op == OP_SETSAMPLER && st->ref && is_sampler(st->ref->type)) {
                    sl.p = st->ref, sl.reg = (uint16_t)st->index, sl.nreg = 1, sl.sampler = 1;
                    sl.tex = sampler_texture(st->ref);
                    sl.seen = sl.tex ? *sl.tex->ver - 1 : 0;
                    add_slot(ps, &sl);
                } else if (st->op >= OP_VSCONST_FIRST && st->op <= OP_PSCONST_LAST && st->copy &&
                           st->op != 149 && st->op != 150 && st->op != 157 && st->op != 158) {   /* not B or I */
                    sl.p = st->copy, sl.reg = (uint16_t)st->index, sl.nreg = 1, sl.cls = PC_VECTOR;
                    sl.ps = st->op >= OP_PSCONSTF;
                    sl.seen = *sl.p->ver - 1;
                    add_slot(ps, &sl);
                } else FX_LOG("pass %s: state %u not done\n", ps->name ? ps->name : "?", st->op);
            }
            shader_slots(fx, ps, ps->vs, 0);
            shader_slots(fx, ps, ps->ps, 1);
            /* each slot's version word; constants that share a register can't
             * take apply_pass's quick way (an upload would undo another's) */
            for (uint32_t a = 0; a < ps->nslot; a++) {
                fx_slot* x = &ps->slot[a];
                x->key = x->sampler ? (x->tex ? x->tex->ver : NULL) : x->p->ver;
                for (uint32_t b = 0; b < a; b++) {
                    const fx_slot* y = &ps->slot[b];
                    if (x->sampler == y->sampler && x->ps == y->ps && x->reg < y->reg + y->nreg && y->reg < x->reg + x->nreg)
                        ps->overlaps = 1;
                }
            }
            if (ps->overlaps) FX_LOG("pass %s: slots share registers: checked in full\n", ps->name ? ps->name : "?");
        }
}

/* ---- uploads ---- */
static float g_regs[256][4];
/* Effects lay their shared parameters out differently (the lights at c74 in
 * one, c75 or c78 in the next, an env map matrix over them in a third), and
 * the game sets registers itself too, so a slot whose value has not changed
 * is still uploaded again once anything else has written over its registers
 * (the second ride's pink cars and windows: the env map effect's matrix read
 * as the lights). The device stamps each register with a serial when it
 * changes. */
static int intact(fx_effect* fx, const fx_slot* s) {
    gl9_dev* d = fx->dev;
    if (s->sampler) {
        const fx_param* t = s->tex;
        return s->reg < 16 && d->tex[s->reg] == (t ? hle_ptr(t->data[0]) : NULL);
    }
    const uint32_t* at = s->ps ? d->psc_at : d->vsc_at;
    const uint32_t* blk = s->ps ? d->psc_blk : d->vsc_blk;
    uint32_t lim = s->ps ? 32 : 256, end = s->reg + s->nreg;
    if (end > lim) return 0;
    /* a block of 16 untouched since the upload is checked in one look */
    for (uint32_t r = s->reg; r < end;) {
        uint32_t next = (r | 15) + 1;
        if (next > end) next = end;
        if (blk[r >> 4] > s->at)
            for (; r < next; r++) if (at[r] > s->at) return 0;
        r = next;
    }
    return 1;
}
/* a constant's registers from values d of its parameter (the parameter's own,
 * or a packet's copy), as Wine's set_constants shapes them: d itself when laid
 * out as the registers already, else g_regs; NULL for none */
static const float* const_regs(const fx_slot* s, const float* d) {
    const fx_param* p = s->p;
    uint32_t nreg = s->nreg, elems = p->elems ? p->elems : 1;
    if (!nreg || nreg > 256) return NULL;
    /* laid out as the registers already (a float4 or float4x4 of nreg rows): from the parameter itself */
    if (elems == 1 && p->type == PT_FLOAT && p->cols == 4 && p->rows == nreg &&
        s->cls == p->cls && (s->cls == PC_VECTOR || s->cls == PC_MATRIX_ROWS))
        return d;
    /* the registers as the parameter fills them, the rest zero: only what the
     * copy leaves is cleared (a whole-buffer memset first was ~3% of the sim's
     * render thread, the arrays being long) */
    if (s->cls == PC_SCALAR || s->cls == PC_VECTOR) {
        uint32_t count = p->rows > p->cols ? p->rows : p->cols;
        if (count >= 4) {
            uint32_t n = count * elems;
            if (n > nreg * 4) n = nreg * 4;
            memcpy(g_regs, d, n * 4);
            memset((float*)g_regs + n, 0, (nreg * 4 - n) * 4);
        } else {
            uint32_t e = 0;
            for (; e < elems && e < nreg; e++) {
                memcpy(g_regs[e], d + e * count, count * 4);
                for (uint32_t j = count; j < 4; j++) g_regs[e][j] = 0;
            }
            memset(g_regs[e], 0, (nreg - e) * 16);
        }
    } else if (elems == 1 && nreg == 4 && p->rows == 4 && p->cols == 4 && p->type == PT_FLOAT) {
        /* the common one, a whole 4x4: transposed when the classes differ */
        if ((s->cls == PC_MATRIX_COLUMNS) != (p->cls == PC_MATRIX_COLUMNS))
            for (int i = 0; i < 4; i++)
                g_regs[i][0] = d[i], g_regs[i][1] = d[i + 4], g_regs[i][2] = d[i + 8], g_regs[i][3] = d[i + 12];
        else memcpy(g_regs, d, 64);
    } else {
        int columns = s->cls == PC_MATRIX_COLUMNS;
        int transpose = columns != (p->cls == PC_MATRIX_COLUMNS);
        uint32_t major = columns ? p->cols : p->rows, minor = columns ? p->rows : p->cols;
        uint32_t r = 0, lanes = minor < 4 ? minor : 4;
        for (uint32_t e = 0; e < elems && r < nreg; e++, d += p->rows * p->cols)
            for (uint32_t i = 0; i < major && r < nreg; i++, r++) {
                for (uint32_t j = 0; j < lanes; j++)
                    g_regs[r][j] = transpose ? d[i + j * major] : d[i * minor + j];
                for (uint32_t j = lanes; j < 4; j++) g_regs[r][j] = 0;
            }
        memset(g_regs[r], 0, (nreg - r) * 16);
    }
    return &g_regs[0][0];
}
static void upload_const(fx_effect* fx, fx_slot* s) {
    const float* d = (const float*)s->p->data, *r = const_regs(s, d);
    if (!r) return;
    uint32_t c = g_cur_func; g_cur_func = r == d ? 0x00F0006Cu : 0x00F00068u;   /* profiler marks: straight from the parameter, or shaped */
    ((f_set_c)DVM(s->ps ? DV_SETPSCONSTF : DV_SETVSCONSTF))(fx->dev, s->reg, r, s->nreg);
    g_cur_func = c;
}

static void upload_sampler(fx_effect* fx, fx_slot* s, int all) {
    fx_param* smp = s->p;
    for (uint32_t i = 0; i < smp->nss; i++) {
        fx_state* st = &smp->ss[i];
        if (st->op == OP_TEXTURE) {
            uint32_t t = st->ref ? st->ref->data[0] : 0;
            ((f_set_tex)DVM(DV_SETTEXTURE))(fx->dev, s->reg, hle_ptr(t));
        } else if (all && st->op >= OP_SAMPLERSTATE_FIRST && st->op <= OP_SAMPLERSTATE_LAST)
            ((f_set_ss)DVM(DV_SETSAMPLERSTATE))(fx->dev, s->reg, st->op - OP_TEXTURE, st->value);
    }
}

static void upload(fx_effect* fx, fx_slot* s, uint32_t v, int all) {
    s->seen = v;
    if (s->sampler) {
        uint32_t c = g_cur_func; g_cur_func = 0x00F00069u;   /* profiler mark */
        upload_sampler(fx, s, all);
        g_cur_func = c;
        s->bound = s->reg < 16 ? (void*)fx->dev->tex[s->reg] : NULL;
    } else {
        upload_const(fx, s);
        s->at = s->ps ? fx->dev->psc_serial : fx->dev->vsc_serial;
    }
}
/* A commit after the pass's last, with nothing else having written the
 * constants since (the device's serials as it left them) and fewer than 64
 * parameter changes in between, looks only at the slots whose version word
 * one of those changes went to, and at the samplers' bindings: no reading of
 * every parameter's version, scattered over the heap (~4 us a commit, 12
 * slots, ~1 of them changed). Otherwise every slot as before. */
/* DRV_FXSTATS=1: commits by the way they went, uploads, every 20000 commits */
static int fxstats(void) {
    static int on = -1;
    if (on < 0) on = getenv("DRV_FXSTATS") && atoi(getenv("DRV_FXSTATS"));
    return on;
}
static uint32_t g_fs[8];   /* quick, full: serials moved, versions >64, unstamped; slots; vs, ps serial moved */
static void pass_keys(fx_pass* ps) {
    ps->keys = realloc(ps->keys, ps->nslot * sizeof *ps->keys + 1);
    ps->kind = realloc(ps->kind, ps->nslot + 1);
    for (uint32_t i = 0; i < ps->nslot; i++) {
        const fx_slot* s = &ps->slot[i];
        ps->keys[i] = s->key;
        ps->kind[i] = !s->sampler ? 0 : s->reg < 16 ? 1 : 2;
    }
    ps->kn = ps->nslot;
}
/* the quick commit's uploads, decided from the keys alone: what the slot
 * loop below would upload. With no texture set on the device since this
 * pass's last apply (its serial), every sampler's binding is as that apply
 * left it (bound: the quick way needs the samplers' registers apart) */
static uint32_t quick_plan(fx_pass* ps, gl9_dev* d, const uint32_t* const* chg, uint32_t n, uint16_t* out) {
    if (ps->kn != ps->nslot) pass_keys(ps);
    int tex_ok = d->tex_ser == ps->tex_after;
    uint32_t m = 0;
    for (uint32_t i = 0; i < ps->nslot; i++) {
        const uint32_t* k = ps->keys[i];
        uint32_t j = 0;
        while (j < n && chg[j] != k) j++;
        uint8_t kind = ps->kind[i];
        if (j < n && *k != ps->slot[i].seen) { out[m++] = (uint16_t)i; if (kind) tex_ok = 0; continue; }
        if (kind == 2 || (kind == 1 && !tex_ok && (void*)d->tex[ps->slot[i].reg] != ps->slot[i].bound)) out[m++] = (uint16_t)(i | 0x8000u);
    }
    return m;
}
static void apply_pass(fx_effect* fx, fx_pass* ps, int all) {
    gl9_dev* d = fx->dev;
    if (!all && fxstats()) {
        int quick = ps->stamped && !ps->overlaps && g_ver - ps->ver_after <= 64 && d->vsc_serial == ps->vs_after && d->psc_serial == ps->ps_after;
        g_fs[quick ? 0 : 1]++;
        if (!quick) g_fs[!ps->stamped ? 4 : g_ver - ps->ver_after > 64 ? 3 : 2]++;
        else g_fs[2] += g_ver - ps->ver_after;   /* quick: the changes it looks through */
        g_fs[5] += ps->nslot;
        if ((g_fs[0] + g_fs[1]) % 20000 == 0)
            FX_LOG("commits: %u quick (changes looked through %u), %u full (serials moved: vs %u ps %u, %u versions, %u new); %u slots%c",
                   g_fs[0], g_fs[2], g_fs[1], g_fs[6], g_fs[7], g_fs[3], g_fs[4], g_fs[5], 10);
        if (!quick && ps->stamped && g_ver - ps->ver_after <= 64) { if (d->vsc_serial != ps->vs_after) g_fs[6]++; if (d->psc_serial != ps->ps_after) g_fs[7]++; }
    }
    if (all) {
        if (ps->has_vs) ((f_set_sh)DVM(DV_SETVS))(d, ps->vs);
        if (ps->has_ps) ((f_set_sh)DVM(DV_SETPS))(d, ps->ps);
    }
    if (!all && ps->stamped && !ps->overlaps && g_ver - ps->ver_after <= 64 &&
        d->vsc_serial == ps->vs_after && d->psc_serial == ps->ps_after) {
        const uint32_t* chg[64];
        uint32_t n = 0;
        for (uint32_t v = ps->ver_after; v != g_ver;) chg[n++] = g_chg[++v & 63];
        if ((gl9_pd & PD_COMMIT) && !gl9_pd_check && ps->nslot <= 256) {
            uint16_t up[256];
            uint32_t m = quick_plan(ps, d, chg, n, up);
            for (uint32_t q = 0; q < m; q++) {
                fx_slot* s = &ps->slot[up[q] & 0x7FFF];
                upload(fx, s, (up[q] & 0x8000) ? (s->key ? *s->key : 0) : *s->key, 0);
            }
        } else {
            uint16_t plan[256], got[256];
            uint32_t np = 0, ng = 0;
            int chk = gl9_pd_check && ps->nslot <= 256;
            if (chk) np = quick_plan(ps, d, chg, n, plan);
            for (uint32_t i = 0; i < ps->nslot; i++) {
                fx_slot* s = &ps->slot[i];
                const uint32_t* k = s->key;
                uint32_t j = 0;
                while (j < n && chg[j] != k) j++;
                if (j < n && *k != s->seen) { if (chk) got[ng++] = (uint16_t)i; upload(fx, s, *k, 0); continue; }
                if (s->sampler && (s->reg >= 16 || (void*)d->tex[s->reg] != s->bound)) { if (chk) got[ng++] = (uint16_t)(i | 0x8000u); upload(fx, s, k ? *k : 0, 0); }
            }
            if (chk) {   /* DRV_PD_CHECK (sim) */
                static uint32_t nchk, bad;
                if (np != ng || memcmp(plan, got, ng * sizeof *got)) { if (bad++ < 20) FX_LOG("[pdcheck] commit plan differs: %u vs %u uploads%c", np, ng, 10); }
                if (++nchk % 200000 == 0) FX_LOG("[pdcheck] %u quick commits checked, %u differ%c", nchk, bad, 10);
            }
        }
    } else
        for (uint32_t i = 0; i < ps->nslot; i++) {
            fx_slot* s = &ps->slot[i];
            uint32_t v = s->key ? *s->key : 0;
            if (!all && v == s->seen && intact(fx, s)) continue;
            upload(fx, s, v, all);
        }
    ps->vs_after = d->vsc_serial, ps->ps_after = d->psc_serial, ps->ver_after = g_ver, ps->stamped = 1;
    ps->tex_after = d->tex_ser;
}

/* the device's lock while the pass goes in: the render thread's draw and the
 * main thread's device calls are one caller at a time */
static void apply(fx_effect* fx, fx_pass* ps, int all) {
    uint32_t c = g_cur_func; g_cur_func = 0x00F0006Au;   /* profiler mark */
    guest_com_dev_lock();
    g_cur_func = c;
    apply_pass(fx, ps, all);
    g_cur_func = 0x00F0006Bu;   /* profiler mark: the unlock */
    guest_com_dev_unlock();
    g_cur_func = c;
}

/* ---- handles to things ---- */
static fx_param* param_of(fx_effect* fx, uint32_t h) {
    if (h > 0xFFFF) return find_param(fx, (const char*)hle_ptr(h));
    if (!h || h > g_nh || g_h[h - 1].kind != H_PARAM) return NULL;
    return (fx_param*)g_h[h - 1].p;
}
static fx_tech* tech_of(fx_effect* fx, uint32_t h) {
    if (h > 0xFFFF) {
        const char* n = (const char*)hle_ptr(h);
        for (uint32_t i = 0; i < fx->ntech; i++)
            if (fx->tech[i].name && !strcmp(fx->tech[i].name, n)) return &fx->tech[i];
        return NULL;
    }
    if (!h || h > g_nh || g_h[h - 1].kind != H_TECH) return NULL;
    return (fx_tech*)g_h[h - 1].p;
}

/* a parameter's words from src, its version bumped if they changed */
static void put(fx_param* p, uint32_t word, const void* src, uint32_t nwords) {
    int role = ft_role;   /* R writes its copy, X the values; another thread both */
    if (role == 1) { memcpy(p->rdata + word, src, nwords * 4); return; }
    if (DRV_FT_BUILD && !role) memcpy(p->rdata + word, src, nwords * 4);   /* always: effects made before the front thread starts */
    if (!memcmp(p->data + word, src, nwords * 4)) return;
    memcpy(p->data + word, src, nwords * 4);
    bump(p->ver);
}
#define PD(p) (ft_role == 1 ? (p)->rdata : (p)->data)   /* a getter's values: R's own on R */
static int numeric(const fx_param* p) { return p->cls <= PC_MATRIX_COLUMNS; }

/* ---- ID3DXEffect ---- */
#define FXP fx_effect* fx = (fx_effect*)((fx_com*)self)->impl
/* any call but the packets' own (fx_SetFloat.. below) on a run's effect: the packets' values back first */
#define FX FXP; if (g_pkx && g_pkx->fx == fx) pk_other(g_pkx)
typedef uint32_t U;

static U fx_QueryInterface(void* self, U iid, U out) {
    (void)self, (void)iid;
    FX_LOG("QueryInterface: not done\n");
    if (out) *(U*)hle_ptr(out) = 0;
    return 0x80004002u;   /* E_NOINTERFACE */
}
static U fx_AddRef(void* self) { FX; return (U)++fx->refs; }
static void pool_release(fx_pool* pool);
static void release_obj(U va) { if (va) gl9_release(hle_ptr(va)); }
static U fx_Release(void* self) {
    FX;
    if (--fx->refs > 0) return (U)fx->refs;
    for (uint32_t i = 0; i < fx->ntech; i++) {
        for (uint32_t k = 0; k < fx->tech[i].npass; k++) {
            fx_pass* ps = &fx->tech[i].pass[k];
            for (uint32_t s = 0; s < ps->nst; s++) if (ps->st[s].sh) gl9_release(ps->st[s].sh);
            free(ps->st), free(ps->slot);
            if (ps->pk) free(ps->pk->sh_vsc), free(ps->pk->sh_psc), free(ps->pk);
            g_h[ps->handle - 1].kind = 0;
        }
        free(fx->tech[i].pass);
        g_h[fx->tech[i].handle - 1].kind = 0;
    }
    for (uint32_t i = 0; i < fx->nparam; i++) {
        fx_param* p = &fx->param[i];
        int own = p->ver == &p->own_ver;
        if (own && is_texture(p->type)) for (uint32_t e = 0; e < (p->elems ? p->elems : 1); e++) release_obj(p->data[e]);
        for (uint32_t e = 0; e < p->elems; e++) { free(p->elem[e].ss); g_h[p->elem[e].handle - 1].kind = 0; }
        free(p->elem), free(p->ss);
        if (own) free(p->data), free(p->rdata);
        g_h[p->handle - 1].kind = 0;
    }
    free(fx->param), free(fx->tech), free(fx->obj);
    if (fx->pool) pool_release(fx->pool);
    if (fx->base) hle_heap_free((void*)(fx->base - 8));
    gl9_release(fx->dev);
    hle_heap_free(fx->com);
    free(fx);
    return 0;
}
static U fx_unimplemented(void* self) {
    (void)self;
    static int once;
    if (!once++) FX_LOG("a method that is not done was called\n");
    return E_NOTIMPL_;
}
static U fx_GetParameter(void* self, U parent, U index) { RBC("fx_GetParameter");
    FX;
    if (parent) { fx_param* p = param_of(fx, parent); return p && index < p->elems ? p->elem[index].handle : 0; }
    return index < fx->nparam ? fx->param[index].handle : 0;
}
static U fx_GetParameterByName(void* self, U parent, const char* name) { RBC("fx_GetParameterByName");
    FX;
    if (!name) return 0;
    if (parent) { FX_LOG("GetParameterByName(%s) in a parameter: not done\n", name); return 0; }
    const char* br = strchr(name, '[');
    if (br) {   /* "name[i]" */
        char base[128];
        size_t n = (size_t)(br - name);
        if (n >= sizeof base) return 0;
        memcpy(base, name, n), base[n] = 0;
        fx_param* p = find_param(fx, base);
        uint32_t i = (uint32_t)strtoul(br + 1, NULL, 10);
        return p && i < p->elems ? p->elem[i].handle : 0;
    }
    fx_param* p = find_param(fx, name);
    return p ? p->handle : 0;
}
static int same_ci(const char* a, const char* b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return *a == *b;
}
static U fx_GetParameterBySemantic(void* self, U parent, const char* sem) { RBC("fx_GetParameterBySemantic");
    FX;
    if (!sem || parent) return 0;
    for (uint32_t i = 0; i < fx->nparam; i++)
        if (fx->param[i].sem && same_ci(fx->param[i].sem, sem)) return fx->param[i].handle;
    return 0;
}
static U fx_GetParameterElement(void* self, U h, U index) { RBC("fx_GetParameterElement");
    FX;
    fx_param* p = param_of(fx, h);
    return p && index < p->elems ? p->elem[index].handle : 0;
}
static U fx_GetTechnique(void* self, U index) { RBC("fx_GetTechnique"); FX; return index < fx->ntech ? fx->tech[index].handle : 0; }
static U fx_GetTechniqueByName(void* self, U name) { RBC("fx_GetTechniqueByName"); FX; fx_tech* t = name ? tech_of(fx, name) : NULL; return t ? t->handle : 0; }
static U fx_GetPass(void* self, U th, U index) { RBC("fx_GetPass");
    FX;
    fx_tech* t = tech_of(fx, th);
    return t && index < t->npass ? t->pass[index].handle : 0;
}
static U fx_GetPassByName(void* self, U th, const char* name) { RBC("fx_GetPassByName");
    FX;
    fx_tech* t = tech_of(fx, th);
    for (uint32_t i = 0; t && name && i < t->npass; i++)
        if (t->pass[i].name && !strcmp(t->pass[i].name, name)) return t->pass[i].handle;
    return 0;
}
static U fx_GetAnnotation(void* self, U h, U i) { RBC("fx_GetAnnotation"); (void)self, (void)h, (void)i; return 0; }
static U fx_GetFunction(void* self, U i) { RBC("fx_GetFunction"); (void)self, (void)i; return 0; }

static U fx_SetValue(void* self, U h, const void* data, U bytes) { RBC("+fx_SetValue");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !data) return INVALID;
    if (is_texture(p->type)) {
        U t;
        memcpy(&t, data, 4);
        if (ft_role == 1) { p->rdata[0] = t; return 0; }
        if (DRV_FT_BUILD && !ft_role) p->rdata[0] = t;
        if (t != p->data[0]) {
            if (t) gl9_addref(hle_ptr(t));
            release_obj(p->data[0]);
            p->data[0] = t;
            bump(p->ver);
        }
        return 0;
    }
    if (!numeric(p) || bytes > p->bytes) return INVALID;
    put(p, 0, data, bytes / 4);
    return 0;
}
static U fx_GetValue(void* self, U h, void* data, U bytes) { RBC("fx_GetValue");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !data || bytes < p->bytes) return INVALID;
    const U* d = PD(p);
    memcpy(data, d, p->bytes);
    if (is_texture(p->type) && d[0]) gl9_addref(hle_ptr(d[0]));
    return 0;
}
static float as_float(const fx_param* p, U w) {   /* a word of p as a float (D3DX's set_number) */
    float f;
    if (p->type == PT_FLOAT) memcpy(&f, &w, 4);
    else if (p->type == PT_BOOL) f = w ? 1.0f : 0.0f;
    else f = (float)(int32_t)w;
    return f;
}
static U from_float(const fx_param* p, float f) {
    U w;
    if (p->type == PT_FLOAT) memcpy(&w, &f, 4);
    else if (p->type == PT_BOOL) w = f != 0.0f;
    else w = (U)(int32_t)f;
    return w;
}
static U fx_SetFloat_(void* self, U h, U bits) { RBC("+fx_SetFloat");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || p->elems || p->rows != 1 || p->cols != 1 || !numeric(p)) return INVALID;
    float f;
    memcpy(&f, &bits, 4);
    U w = from_float(p, f);
    put(p, 0, &w, 1);
    return 0;
}
static U fx_GetFloat(void* self, U h, float* out) { RBC("fx_GetFloat");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !out || p->elems || p->rows != 1 || p->cols != 1 || !numeric(p)) return INVALID;
    *out = as_float(p, PD(p)[0]);
    return 0;
}
static U fx_SetInt(void* self, U h, U v) { RBC("+fx_SetInt");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || p->elems || p->rows != 1 || p->cols != 1 || !numeric(p)) return INVALID;
    U w = p->type == PT_FLOAT ? from_float(p, (float)(int32_t)v) : p->type == PT_BOOL ? v != 0 : v;
    put(p, 0, &w, 1);
    return 0;
}
static U fx_GetInt(void* self, U h, int32_t* out) { RBC("fx_GetInt");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !out || p->elems || !numeric(p)) return INVALID;
    *out = p->type == PT_FLOAT ? (int32_t)as_float(p, PD(p)[0]) : (int32_t)PD(p)[0];
    return 0;
}
static U fx_SetBool(void* self, U h, U v) { RBC("+fx_SetBool"); return fx_SetInt(self, h, v != 0); }
static U fx_GetBool(void* self, U h, int32_t* out) { RBC("fx_GetBool");
    U r = fx_GetInt(self, h, out);
    if (!r) *out = *out != 0;
    return r;
}
static U fx_SetFloatArray(void* self, U h, const float* f, U count) { RBC("+fx_SetFloatArray");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !f || !numeric(p)) return INVALID;
    U n = count < p->bytes / 4 ? count : p->bytes / 4;
    if (p->type == PT_FLOAT) { put(p, 0, f, n); return 0; }
    for (U i = 0; i < n; i++) { U w = from_float(p, f[i]); put(p, i, &w, 1); }
    return 0;
}
static U fx_GetFloatArray(void* self, U h, float* f, U count) { RBC("fx_GetFloatArray");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !f || !numeric(p)) return INVALID;
    U n = count < p->bytes / 4 ? count : p->bytes / 4;
    for (U i = 0; i < n; i++) f[i] = as_float(p, PD(p)[i]);
    return 0;
}
static U fx_SetIntArray(void* self, U h, const int32_t* v, U count) { RBC("+fx_SetIntArray");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !v || !numeric(p)) return INVALID;
    U n = count < p->bytes / 4 ? count : p->bytes / 4;
    for (U i = 0; i < n; i++) { U w = p->type == PT_FLOAT ? from_float(p, (float)v[i]) : (U)v[i]; put(p, i, &w, 1); }
    return 0;
}
static U fx_SetVector_(void* self, U h, const float* v) { RBC("+fx_SetVector");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !v || p->elems || (p->cls != PC_SCALAR && p->cls != PC_VECTOR)) return INVALID;
    if (p->type == PT_FLOAT) { put(p, 0, v, p->cols); return 0; }
    for (U i = 0; i < p->cols; i++) { U w = from_float(p, v[i]); put(p, i, &w, 1); }
    return 0;
}
static U fx_GetVector_(void* self, U h, float* v) { RBC("fx_GetVector");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !v || p->elems || (p->cls != PC_SCALAR && p->cls != PC_VECTOR)) return INVALID;
    for (U i = 0; i < 4; i++) v[i] = i < p->cols ? as_float(p, PD(p)[i]) : 0.0f;
    return 0;
}
static U fx_SetVectorArray(void* self, U h, const float* v, U count) { RBC("+fx_SetVectorArray");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !v || !p->elems || count > p->elems || p->cls != PC_VECTOR) return INVALID;
    for (U i = 0; i < count; i++) put(p, i * p->cols, v + 4 * i, p->cols);
    return 0;
}
static U fx_GetVectorArray(void* self, U h, float* v, U count) { RBC("fx_GetVectorArray");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !v || !p->elems || count > p->elems || p->cls != PC_VECTOR) return INVALID;
    for (U i = 0; i < count; i++)
        for (U k = 0; k < 4; k++) v[4 * i + k] = k < p->cols ? as_float(p, PD(p)[i * p->cols + k]) : 0.0f;
    return 0;
}
/* m into element e of p (Wine's set_matrix / set_matrix_transpose) */
static void set_matrix(fx_param* p, U e, const float* m, int transpose) {
    U w[16], n = p->rows * p->cols;
    if (n == 16 && !transpose && p->type == PT_FLOAT) { put(p, e * 16, m, 16); return; }   /* the common 4x4: as it is */
    for (U i = 0; i < p->rows; i++)
        for (U k = 0; k < p->cols; k++) {
            float f = transpose ? m[k * 4 + i] : m[i * 4 + k];
            w[i * p->cols + k] = from_float(p, f);
        }
    put(p, e * n, w, n);
}
static void get_matrix(const fx_param* p, U e, float* m, int transpose) {
    const U* d = PD(p) + e * p->rows * p->cols;
    for (U i = 0; i < 4; i++)
        for (U k = 0; k < 4; k++)
            m[transpose ? k * 4 + i : i * 4 + k] = i < p->rows && k < p->cols ? as_float(p, d[i * p->cols + k]) : 0.0f;
}
static int is_matrix(const fx_param* p) { return p->cls == PC_MATRIX_ROWS || p->cls == PC_MATRIX_COLUMNS; }
static U set_m(void* self, U h, const float* m, int transpose) {
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !m || p->elems || !is_matrix(p)) return INVALID;
    set_matrix(p, 0, m, transpose);
    return 0;
}
static U get_m(void* self, U h, float* m, int transpose) {
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !m || p->elems || !is_matrix(p)) return INVALID;
    get_matrix(p, 0, m, transpose);
    return 0;
}
static U set_ma(void* self, U h, const float* m, U count, int transpose, int pointers) {
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !m || !p->elems || count > p->elems || !is_matrix(p)) return INVALID;
    for (U i = 0; i < count; i++)
        set_matrix(p, i, pointers ? (const float*)hle_ptr(((const U*)m)[i]) : m + 16 * i, transpose);
    return 0;
}
static U get_ma(void* self, U h, float* m, U count, int transpose, int pointers) {
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !m || !p->elems || count > p->elems || !is_matrix(p)) return INVALID;
    for (U i = 0; i < count; i++)
        get_matrix(p, i, pointers ? (float*)hle_ptr(((const U*)m)[i]) : m + 16 * i, transpose);
    return 0;
}
static U fx_SetMatrix_(void* self, U h, const float* m) { RBC("+fx_SetMatrix"); return set_m(self, h, m, 0); }
static U fx_GetMatrix(void* self, U h, float* m) { RBC("fx_GetMatrix"); return get_m(self, h, m, 0); }
static U fx_SetMatrixTranspose(void* self, U h, const float* m) { RBC("+fx_SetMatrixTranspose"); return set_m(self, h, m, 1); }
static U fx_GetMatrixTranspose(void* self, U h, float* m) { RBC("fx_GetMatrixTranspose"); return get_m(self, h, m, 1); }
static U fx_SetMatrixArray(void* self, U h, const float* m, U n) { RBC("+fx_SetMatrixArray"); return set_ma(self, h, m, n, 0, 0); }
static U fx_GetMatrixArray(void* self, U h, float* m, U n) { RBC("fx_GetMatrixArray"); return get_ma(self, h, m, n, 0, 0); }
static U fx_SetMatrixPointerArray(void* self, U h, const float* m, U n) { RBC("+fx_SetMatrixPointerArray"); return set_ma(self, h, m, n, 0, 1); }
static U fx_GetMatrixPointerArray(void* self, U h, float* m, U n) { RBC("fx_GetMatrixPointerArray"); return get_ma(self, h, m, n, 0, 1); }
static U fx_SetMatrixTransposeArray(void* self, U h, const float* m, U n) { RBC("+fx_SetMatrixTransposeArray"); return set_ma(self, h, m, n, 1, 0); }
static U fx_GetMatrixTransposeArray(void* self, U h, float* m, U n) { RBC("fx_GetMatrixTransposeArray"); return get_ma(self, h, m, n, 1, 0); }
static U fx_SetMatrixTransposePointerArray(void* self, U h, const float* m, U n) { RBC("+fx_SetMatrixTransposePointerArray"); return set_ma(self, h, m, n, 1, 1); }
static U fx_GetMatrixTransposePointerArray(void* self, U h, float* m, U n) { RBC("fx_GetMatrixTransposePointerArray"); return get_ma(self, h, m, n, 1, 1); }
static U fx_SetTexture_(void* self, U h, U tex) { RBC("+fx_SetTexture");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || p->elems || !is_texture(p->type)) return INVALID;
    if (ft_role == 1) { p->rdata[0] = tex; return 0; }
    if (DRV_FT_BUILD && !ft_role) p->rdata[0] = tex;
    if (tex != p->data[0]) {
        if (tex) gl9_addref(hle_ptr(tex));
        release_obj(p->data[0]);
        p->data[0] = tex;
        bump(p->ver);
    }
    return 0;
}
static U fx_GetTexture(void* self, U h, U* out) { RBC("fx_GetTexture");
    FX;
    fx_param* p = param_of(fx, h);
    if (!p || !out || p->elems || !is_texture(p->type)) return INVALID;
    *out = PD(p)[0];
    if (*out) gl9_addref(hle_ptr(*out));
    return 0;
}

static U fx_GetPool(void* self, U* out) { RBC("fx_GetPool");
    FX;
    if (!out) return INVALID;
    *out = fx->pool ? hle_va(fx->pool->com) : 0;
    if (fx->pool) fx->pool->refs++;
    return 0;
}
static U fx_SetTechnique(void* self, U h) { RBC("+fx_SetTechnique");
    FX;
    fx_tech* t = tech_of(fx, h);
    if (!t) return INVALID;
    fx->cur = t;
    return 0;
}
static U fx_GetCurrentTechnique(void* self) { RBC("fx_GetCurrentTechnique"); FX; return fx->cur ? fx->cur->handle : 0; }
static int valid(fx_effect* fx, const fx_tech* t) {
    D3DCAPS9 caps;
    memset(&caps, 0, sizeof caps);
    guest_com_dev_lock();
    ((f_caps)DVM(DV_GETDEVICECAPS))(fx->dev, &caps);
    guest_com_dev_unlock();
    for (uint32_t k = 0; k < t->npass; k++) {
        const fx_pass* ps = &t->pass[k];
        for (uint32_t s = 0; s < ps->nst; s++) {
            const gl9_shader* sh = ps->st[s].sh;
            if (!sh) continue;
            DWORD have = ps->st[s].type == PT_PIXELSHADER ? caps.PixelShaderVersion : caps.VertexShaderVersion;
            if ((sh->code[0] & 0xFFFF) > (have & 0xFFFF)) return 0;
            if (!sh->ok) return 0;
        }
    }
    return 1;
}
static U fx_ValidateTechnique(void* self, U h) {
    FX;
    fx_tech* t = tech_of(fx, h);
    if (!t) return INVALID;
    return valid(fx, t) ? 0 : E_FAIL_;
}
static U fx_FindNextValidTechnique(void* self, U h, U* out) {
    FX;
    uint32_t i = 0;
    if (h) {
        fx_tech* t = tech_of(fx, h);
        if (!t) return INVALID;
        i = (uint32_t)(t - fx->tech) + 1;
    }
    for (; i < fx->ntech; i++)
        if (valid(fx, &fx->tech[i])) { if (out) *out = fx->tech[i].handle; return 0; }
    if (out) *out = 0;
    return 1;   /* S_FALSE */
}
static U fx_IsParameterUsed(void* self, U h, U th) { (void)self, (void)h, (void)th; return 1; }
static U fx_Begin(void* self, U* passes, U flags) { RBC("+fx_Begin");
    FX;
    static int said;
    if (!(flags & 1) && !said++) FX_LOG("Begin without D3DXFX_DONOTSAVESTATE: the state is not saved\n");
    if (!fx->cur) return INVALID;
    if (passes) *passes = fx->cur->npass;
    return 0;
}
static U fx_BeginPass(void* self, U i) { RBC("+fx_BeginPass");
    FX;
    if (!fx->cur || i >= fx->cur->npass) return INVALID;
    uint32_t c = g_cur_func; g_cur_func = 0x00F00066u;   /* profiler: our BeginPass */
    fx->pass = &fx->cur->pass[i];
    apply(fx, fx->pass, 1);
    fx->pk_fresh = 1, fx->pk_ver = g_ver;
    g_cur_func = c;
    return 0;
}
static U fx_CommitChanges_(void* self) { RBC("+fx_CommitChanges");
    FX;
    uint32_t c = g_cur_func; g_cur_func = 0x00F00067u;   /* profiler: our CommitChanges */
    if (fx->pass) apply(fx, fx->pass, 0);
    g_cur_func = c;
    return 0;
}
static U fx_EndPass(void* self) { RBC("+fx_EndPass"); FX; fx->pass = NULL; fx->pk_fresh = 0; return 0; }
static U fx_End(void* self) { RBC("+fx_End"); FX; fx->pass = NULL; return 0; }
static U fx_GetDevice(void* self, U* out) { RBC("fx_GetDevice");
    FX;
    if (!out) return INVALID;
    *out = hle_va(fx->dev);
    gl9_addref(fx->dev);
    return 0;
}
static U fx_OnDevice(void* self) { (void)self; return 0; }   /* OnLostDevice, OnResetDevice */

/* the exe's ID3DXEffect, slot by slot, with its arguments (this included) */
/* ---- R2 packets (native plan 2026-12-08, DRV_PD bit PD_PK) ----
 * Inside one shader run (render.c shader_run: a one-pass technique, from its
 * BeginPass to its EndPass) the effect's per-draw calls (SetFloat, SetVector,
 * GetVector, SetMatrix, SetTexture, CommitChanges) work on a copy of each
 * parameter they touch: v, what the parameter would hold, and r, what its
 * registers and samplers were last given. A commit uploads the copies whose v
 * moved from r, through the pass's slots found once for the parameter (no
 * version scan, no slot planning). The parameters get the values back at the
 * run's end (fx_pk_end), before the next BeginPass uploads every slot from
 * them. Any other call on the effect writes the copies back first (pk_other);
 * a parameter changed from outside (a version bump while the run is on) makes
 * the next commit a full one from the parameters (pk_commit), so the device
 * ends as the old calls leave it either way.
 * DRV_PK_CHECK=1 (sim): the old calls run as well and decide; the packets keep
 * shadow registers, compared with the device's (every slot of the pass) and
 * their copies with the parameters at each commit. */
static uint32_t g_pks[10];   /* runs, commits, slot uploads, full commits, write-backs (other calls), outside bumps, check commits, check differ, set calls, entries made */
static int pk_dump(void) {
    static int on = -1;
    if (on < 0) on = getenv("DRV_PK_STATS") ? atoi(getenv("DRV_PK_STATS")) : 1;
    return on;
}
static void pk_use(fx_pk* pk, fx_pke* e) {
    e->used = 1;
    pk->u[pk->nu++] = (uint8_t)(e - pk->e);
    if (e->p) {
        memcpy(e->v, e->p->data, e->n * 4);
        memcpy(e->r, e->v, e->n * 4);
    }
    e->dirty = 0;
}
/* the entry for handle h, in use for this run; NULL: not one the packets take
 * (the call goes the old way after a write-back) */
static inline uint32_t pk_hash(uint32_t h) { return (h ^ h >> 6 ^ h >> 12) & 63; }
static fx_pke* pk_ent(fx_pk* pk, uint32_t h) {
    uint32_t x = pk_hash(h);
    for (; pk->hx[x]; x = (x + 1) & 63) {
        fx_pke* e = &pk->e[pk->hx[x] - 1];
        if (e->h != h) continue;
        if (e->wide) return NULL;
        if (!e->used) pk_use(pk, e);
        return e;
    }
    if (pk->ne == PK_MAXE) return NULL;
    pk->hx[x] = (uint8_t)(pk->ne + 1);
    fx_pke* e = &pk->e[pk->ne++];
    memset(e, 0, sizeof *e);
    e->h = h;
    g_pks[9]++;
    fx_param* p = param_of(pk->fx, h);
    if (p) {
        if (p->elems || !p->data || (is_texture(p->type) ? p->bytes != 4 : (!numeric(p) || !p->bytes || p->bytes > 64))) {
            e->wide = 1;
            return NULL;
        }
        e->p = p, e->n = p->bytes / 4;
        const fx_pass* ps = pk->ps;
        for (uint32_t i = 0; i < ps->nslot; i++) {
            const fx_slot* s = &ps->slot[i];
            if (s->sampler ? s->tex && s->tex->ver == p->ver : s->p->ver == p->ver) {   /* as the commits key them: a pool's shared parameter is one ver */
                if (e->ns == PK_MAXS) { e->wide = 1; return NULL; }
                e->slot[e->ns++] = (uint16_t)i;
            }
        }
    }
    pk_use(pk, e);
    return e;
}
/* dirty: v may differ from r (the uploads look) */
static inline void pk_mark(fx_pk* pk, fx_pke* e) {
    if (!e->dirty) e->dirty = 1, pk->dl[pk->ndl++] = (uint8_t)(e - pk->e);
}
static inline void pk_put(fx_pk* pk, fx_pke* e, uint32_t word, const void* src, uint32_t nw) {
    if (!memcmp(e->v + word, src, nw * 4)) return;
    memcpy(e->v + word, src, nw * 4);
    pk_mark(pk, e);
}
static void pk_upload(fx_pk* pk, fx_pke* e, int shadow);
/* the dirty entries' slots that moved, to the device or (check) the shadow */
static void pk_drain(fx_pk* pk, int shadow) {
    for (uint32_t k = 0; k < pk->ndl; k++) {
        fx_pke* e = &pk->e[pk->dl[k]];
        if (memcmp(e->v, e->r, e->n * 4)) pk_upload(pk, e, shadow), memcpy(e->r, e->v, e->n * 4);
        e->dirty = 0;
    }
    pk->ndl = 0;
}
/* every copy's r its v (after a full commit, from the parameters the copies went back to) */
static void pk_settle(fx_pk* pk) {
    for (uint32_t k = 0; k < pk->nu; k++) {
        fx_pke* e = &pk->e[pk->u[k]];
        if (e->p) memcpy(e->r, e->v, e->n * 4);
        e->dirty = 0;
    }
    pk->ndl = 0;
}
/* the copies back into their parameters, as the old Set calls would have left them */
static void pk_flush(fx_pk* pk) {
    pk->quiet = 1;
    for (uint32_t k = 0; k < pk->nu; k++) {
        fx_pke* e = &pk->e[pk->u[k]];
        fx_param* p = e->p;
        if (!p || !memcmp(p->data, e->v, e->n * 4)) continue;
        if (is_texture(p->type)) {   /* fx_SetTexture's */
            uint32_t t = e->v[0];
            if (t) gl9_addref(hle_ptr(t));
            release_obj(p->data[0]);
            p->data[0] = t;
            bump(p->ver);
        } else put(p, 0, e->v, e->n);
    }
    pk->quiet = 0;
}
static void pk_bumped(fx_pk* pk, const uint32_t* ver) {
    if (pk->quiet) return;
    pk->foreign = 1;
    g_pks[5]++;
    for (uint32_t k = 0; k < pk->nu; k++) {   /* a later value for a copy: take it */
        fx_pke* e = &pk->e[pk->u[k]];
        if (e->p && e->p->ver == ver) {
            memcpy(e->v, e->p->data, e->n * 4);
            pk_mark(pk, e);
        }
    }
}
static void pk_other(fx_pk* pk) {
    if (pk->check) return;
    g_pks[4]++;
    int seen = g_ver == pk->gver;
    pk_flush(pk);
    if (seen) pk->gver = g_ver;   /* its own write-back's bumps */
}
/* an entry's slots from its copy: to the device, or (check) the shadow registers */
static void pk_upload(fx_pk* pk, fx_pke* e, int shadow) {
    fx_effect* fx = pk->fx;
    for (uint32_t j = 0; j < e->ns; j++) {
        fx_slot* s = &pk->ps->slot[e->slot[j]];
        g_pks[2]++;
        if (s->sampler) {
            if (shadow) pk->sh_tex[s->reg] = hle_ptr(e->v[0]);
            else ((f_set_tex)DVM(DV_SETTEXTURE))(fx->dev, s->reg, pk->bound[s->reg] = hle_ptr(e->v[0]));
            continue;
        }
        const float* r = const_regs(s, (const float*)e->v);
        if (!r) continue;
        if (shadow) memcpy(s->ps ? pk->sh_psc[s->reg] : pk->sh_vsc[s->reg], r, s->nreg * 16u);
        else ((f_set_c)DVM(s->ps ? DV_SETPSCONSTF : DV_SETVSCONSTF))(fx->dev, s->reg, r, s->nreg);
    }
}
/* DRV_PK_CHECK: after the old commit, the shadow's slots against the device's, the copies against the parameters */
static void pk_check(fx_pk* pk, const char* where) {
    gl9_dev* d = pk->fx->dev;
    const fx_pass* ps = pk->ps;
    int bad = 0;
    for (uint32_t i = 0; i < ps->nslot && !bad; i++) {
        const fx_slot* s = &ps->slot[i];
        if (s->sampler) {
            if ((void*)d->tex[s->reg] != pk->sh_tex[s->reg]) {
                bad = 1;
                if (g_pks[7] < 20) FX_LOG("[pkcheck] %s: pass %s sampler %u: device %p, packets %p, parameter %s %p, sampler %s states %u%c", where, ps->name ? ps->name : "?", s->reg,
                                          (void*)d->tex[s->reg], pk->sh_tex[s->reg], s->tex && s->tex->name ? s->tex->name : "?",
                                          s->tex ? hle_ptr(s->tex->data[0]) : NULL, s->p->name ? s->p->name : "?", s->p->nss, 10);
            }
        } else if (memcmp(s->ps ? d->psc[s->reg] : d->vsc[s->reg], s->ps ? pk->sh_psc[s->reg] : pk->sh_vsc[s->reg], s->nreg * 16u)) {
            bad = 1;
            if (g_pks[7] < 20) FX_LOG("[pkcheck] %s: pass %s %s c%u x%u (%s) differs%c", where, ps->name ? ps->name : "?", s->ps ? "ps" : "vs",
                                      s->reg, s->nreg, s->p->name ? s->p->name : "?", 10);
        }
    }
    for (uint32_t k = 0; k < pk->nu && !bad; k++) {
        const fx_pke* e = &pk->e[pk->u[k]];
        if (e->p && memcmp(e->p->data, e->v, e->n * 4)) {
            bad = 1;
            if (g_pks[7] < 20) FX_LOG("[pkcheck] %s: parameter %s: copy differs%c", where, e->p->name ? e->p->name : "?", 10);
        }
    }
    g_pks[6]++;
    if (bad) g_pks[7]++;
}
/* DRV_PK_CHECK=2 (sim), the packets for real: after each of their commits,
 * under the lock, every slot of the pass as the old commit leaves it (its
 * parameter's value, the packets' copy where they hold one) */
static void pk_verify(fx_pk* pk, const char* where) {
    const gl9_dev* d = pk->fx->dev;
    const fx_pass* ps = pk->ps;
    int bad = 0;
    for (uint32_t i = 0; i < ps->nslot && !bad; i++) {
        const fx_slot* s = &ps->slot[i];
        const fx_param* q = s->sampler ? s->tex : s->p;
        const uint32_t* val = q ? q->data : NULL;
        for (uint32_t k = 0; k < pk->nu && q; k++) {
            const fx_pke* e = &pk->e[pk->u[k]];
            if (e->p && e->p->ver == q->ver) val = e->v;
        }
        if (s->sampler) {
            if ((void*)d->tex[s->reg] != (val ? hle_ptr(val[0]) : NULL)) {
                bad = 1;
                if (g_pks[7] < 20) FX_LOG("[pkverify] %s: pass %s sampler %u stale%c", where, ps->name ? ps->name : "?", s->reg, 10);
            }
            continue;
        }
        const float* r = const_regs(s, (const float*)val);
        if (r && memcmp(s->ps ? d->psc[s->reg] : d->vsc[s->reg], r, s->nreg * 16u)) {
            bad = 1;
            if (g_pks[7] < 20) FX_LOG("[pkverify] %s: pass %s %s c%u x%u (%s) stale%c", where, ps->name ? ps->name : "?", s->ps ? "ps" : "vs",
                                      s->reg, s->nreg, s->p->name ? s->p->name : "?", 10);
        }
    }
    g_pks[6]++;
    if (bad) g_pks[7]++;
}
/* under the device's lock: whether the copies' r are still the registers and
 * samplers (no parameter changed from outside, nothing else written to the
 * device's constants or textures since: the old quick commit's test) */
static inline int pk_quick(fx_pk* pk) {
    gl9_dev* d = pk->fx->dev;
    if (pk->foreign || g_ver != pk->gver) return 0;
    if (d->vsc_serial != pk->vs_at || d->psc_serial != pk->ps_at) return 0;
    if (d->tex_ser != pk->tex_at) {   /* a texture set since: the pass's samplers bound again where it moved them (as the old quick commit) */
        const fx_pass* ps = pk->ps;
        for (uint32_t i = 0; i < ps->nslot; i++) {
            const fx_slot* s = &ps->slot[i];
            if (s->sampler && (void*)d->tex[s->reg] != pk->bound[s->reg])
                ((f_set_tex)DVM(DV_SETTEXTURE))(d, s->reg, pk->bound[s->reg]);
        }
    }
    return 1;
}
static inline void pk_stamp(fx_pk* pk) {
    const gl9_dev* d = pk->fx->dev;
    pk->gver = g_ver;
    pk->vs_at = d->vsc_serial, pk->ps_at = d->psc_serial, pk->tex_at = d->tex_ser;
}
static void pk_bind_all(fx_pk* pk) {   /* the samplers as the device has them (after a full commit, or the BeginPass) */
    const gl9_dev* d = pk->fx->dev;
    for (uint32_t i = 0; i < pk->ps->nslot; i++)
        if (pk->ps->slot[i].sampler) pk->bound[pk->ps->slot[i].reg] = (void*)d->tex[pk->ps->slot[i].reg];
}
/* under the lock: the copies back, then every slot as a full commit sees it */
static void pk_full(fx_pk* pk) {
    pk_flush(pk);
    pk->ps->stamped = 0;
    apply_pass(pk->fx, pk->ps, 0);
    pk_bind_all(pk);
    pk_settle(pk);
    pk->foreign = 0;
    g_pks[3]++;
}
static U pk_commit(fx_pk* pk) {
    fx_effect* fx = pk->fx;
    if (fx->pass != pk->ps) { pk_other(pk); if (fx->pass) apply(fx, fx->pass, 0); return 0; }
    g_pks[1]++;
    uint32_t c = g_cur_func;
    g_cur_func = 0x00F00070u;   /* profiler mark: the packets' commit */
    guest_com_dev_lock();
    if (!pk_quick(pk)) pk_full(pk);
    else pk_drain(pk, 0);
    pk_stamp(pk);
    if (pk->verify) pk_verify(pk, "commit");
    guest_com_dev_unlock();
    g_cur_func = c;
    return 0;
}
/* the old calls' checks and value shaping, on the copy */
static U pk_set_float(fx_pk* pk, fx_pke* e, U bits) {
    fx_param* p = e->p;
    if (!p || p->rows != 1 || p->cols != 1 || !numeric(p)) return INVALID;
    float f;
    memcpy(&f, &bits, 4);
    U w = from_float(p, f);
    pk_put(pk, e, 0, &w, 1);
    return 0;
}
static U pk_set_vector(fx_pk* pk, fx_pke* e, const float* v) {
    fx_param* p = e->p;
    if (!p || !v || (p->cls != PC_SCALAR && p->cls != PC_VECTOR)) return INVALID;
    if (p->type == PT_FLOAT) { pk_put(pk, e, 0, v, p->cols); return 0; }
    for (U i = 0; i < p->cols; i++) { U w = from_float(p, v[i]); pk_put(pk, e, i, &w, 1); }
    return 0;
}
static U pk_get_vector(fx_pk* pk, fx_pke* e, float* v) {
    fx_param* p = e->p;
    if (!p || !v || (p->cls != PC_SCALAR && p->cls != PC_VECTOR)) return INVALID;
    for (U i = 0; i < 4; i++) v[i] = i < p->cols ? as_float(p, e->v[i]) : 0.0f;
    return 0;
}
static U pk_set_matrix(fx_pk* pk, fx_pke* e, const float* m) {
    fx_param* p = e->p;
    if (!p || !m || !is_matrix(p)) return INVALID;
    U n = p->rows * p->cols;
    if (n == 16 && p->type == PT_FLOAT) { pk_put(pk, e, 0, m, 16); return 0; }   /* set_matrix's */
    U w[16];
    for (U i = 0; i < p->rows; i++)
        for (U k = 0; k < p->cols; k++) w[i * p->cols + k] = from_float(p, m[i * 4 + k]);
    pk_put(pk, e, 0, w, n);
    return 0;
}
static U pk_set_texture(fx_pk* pk, fx_pke* e, U tex) {
    fx_param* p = e->p;
    if (!p || !is_texture(p->type)) return INVALID;
    pk_put(pk, e, 0, &tex, 1);
    return 0;
}
/* the run's calls: the packets', or (no entry) the old way after a write-back;
 * with the check, the old way decides and the packets follow */
#define PK_CALL(old, pkcall, ...) do {                                             \
        fx_pk* pk = g_pkx;                                                         \
        g_pks[8]++;                                                                \
        if (pk->check) {                                                           \
            fx_pke* e = pk_ent(pk, h);                                             \
            pk->quiet = 1; U want = old(self, h, __VA_ARGS__); pk->quiet = 0; \
            if (e) {                                                               \
                U got = pkcall(pk, e, __VA_ARGS__);                                \
                if (got != want && g_pks[7]++ < 20) FX_LOG("[pkcheck] " #old " result %08X, packets %08X%c", want, got, 10); \
            }                                                                      \
            return want;                                                           \
        }                                                                          \
        fx_pke* e = pk_ent(pk, h);                                                 \
        if (e) return pkcall(pk, e, __VA_ARGS__);                                  \
        pk_other(pk);                                                              \
        return old(self, h, __VA_ARGS__);                                          \
    } while (0)
/* DRV_PD bit PD_PKF (render.c fx_call): a run's setter straight to its
 * packet entry, past the effect's method table; 0: not taken (no run on
 * this effect, the check, the front thread, or no entry: the usual call) */
uint32_t fx_vt_va(void);
int fx_pk_set(uint32_t eff, int slot, uint32_t h, uint32_t v, uint32_t* r) {
    fx_pk* pk = g_pkx;
    if (!pk || pk->check || ft_role) return 0;
    fx_com* com = (fx_com*)hle_ptr(eff);
    if ((fx_effect*)com->impl != pk->fx || MEM32(eff) != fx_vt_va()) return 0;
    fx_pke* e = pk_ent(pk, h);
    if (!e) return 0;
    g_pks[8]++;
    switch (slot) {
    case 30: *r = pk_set_float(pk, e, v); return 1;                              /* SetFloat */
    case 34: *r = pk_set_vector(pk, e, (const float*)hle_ptr(v)); return 1;      /* SetVector */
    case 38: *r = pk_set_matrix(pk, e, (const float*)hle_ptr(v)); return 1;      /* SetMatrix */
    case 52: *r = pk_set_texture(pk, e, v); return 1;                            /* SetTexture */
    }
    return 0;
}
static U fx_SetFloat(void* self, U h, U bits) { FXP; if (g_pkx && g_pkx->fx == fx) PK_CALL(fx_SetFloat_, pk_set_float, bits); return fx_SetFloat_(self, h, bits); }
static U fx_SetVector(void* self, U h, const float* v) { FXP; if (g_pkx && g_pkx->fx == fx) PK_CALL(fx_SetVector_, pk_set_vector, v); return fx_SetVector_(self, h, v); }
static U fx_SetMatrix(void* self, U h, const float* m) { FXP; if (g_pkx && g_pkx->fx == fx) PK_CALL(fx_SetMatrix_, pk_set_matrix, m); return fx_SetMatrix_(self, h, m); }
static U fx_SetTexture(void* self, U h, U tex) { FXP; if (g_pkx && g_pkx->fx == fx) PK_CALL(fx_SetTexture_, pk_set_texture, tex); return fx_SetTexture_(self, h, tex); }
static U fx_GetVector(void* self, U h, float* v) {
    FXP;
    if (g_pkx && g_pkx->fx == fx) {
        fx_pk* pk = g_pkx;
        if (pk->check) {
            fx_pke* e = pk_ent(pk, h);
            U want = fx_GetVector_(self, h, v);
            float mine[4];
            if (e && (pk_get_vector(pk, e, v ? mine : NULL) != want || (!want && memcmp(mine, v, 16))) && g_pks[7]++ < 20)
                FX_LOG("[pkcheck] GetVector differs%c", 10);
            return want;
        }
        fx_pke* e = pk_ent(pk, h);
        if (e) return pk_get_vector(pk, e, v);
        pk_other(pk);
    }
    return fx_GetVector_(self, h, v);
}
static U fx_CommitChanges(void* self) {
    FXP;
    if (g_pkx && g_pkx->fx == fx) {
        fx_pk* pk = g_pkx;
        if (!pk->check) return pk_commit(pk);
        U want = fx_CommitChanges_(self);
        if (fx->pass == pk->ps && pk->foreign) {   /* the full commit pk_commit would make: every slot from its parameter */
            gl9_dev* d = fx->dev;
            for (uint32_t i = 0; i < pk->ps->nslot; i++) {
                const fx_slot* s = &pk->ps->slot[i];
                if (s->sampler) { pk->sh_tex[s->reg] = s->tex ? hle_ptr(s->tex->data[0]) : NULL; continue; }
                const float* r = const_regs(s, (const float*)s->p->data);
                if (r) memcpy(s->ps ? pk->sh_psc[s->reg] : pk->sh_vsc[s->reg], r, s->nreg * 16u);
            }
            (void)d;
            pk_settle(pk);
            pk->foreign = 0;
            g_pks[3]++;
        } else if (fx->pass == pk->ps) {
            pk_drain(pk, 1);
            pk_check(pk, "commit");
        }
        return want;
    }
    return fx_CommitChanges_(self);
}
uint32_t fx_vt_va(void);
/* render.c, a run's start (after its BeginPass) and end (before its EndPass) */
fx_pk* fx_pk_begin(uint32_t eff) {
    if (ft_role || g_pkx || MEM32(eff) != fx_vt_va()) return NULL;
    fx_effect* fx = (fx_effect*)((fx_com*)hle_ptr(eff))->impl;
    fx_pass* ps = fx->pass;
    if (!ps || !fx->pk_fresh) return NULL;
    fx->pk_fresh = 0;
    fx_pk* pk = ps->pk;
    if (!pk) {
        int ok = !ps->overlaps && ps->nslot <= 256;
        for (uint32_t i = 0; i < ps->nslot; i++) {
            const fx_slot* s = &ps->slot[i];
            if (s->sampler ? s->reg >= 16 : s->reg + s->nreg > (s->ps ? 32u : 256u)) ok = 0;
        }
        pk = ps->pk = (fx_pk*)calloc(1, sizeof *pk);
        pk->fx = fx, pk->ps = ps, pk->ok = ok;
        if (!ok) FX_LOG("pass %s: no packets (slots overlap or out of range)%c", ps->name ? ps->name : "?", 10);
    }
    if (!pk->ok) return NULL;
    static int chk = -1;
    if (chk < 0) chk = getenv("DRV_PK_CHECK") ? atoi(getenv("DRV_PK_CHECK")) : 0;
    /* a parameter set since the BeginPass (the shader's own begin): the first commit a full one */
    pk->verify = chk == 2, pk->check = chk == 1, pk->foreign = g_ver != fx->pk_ver, pk->quiet = 0, pk->nu = 0, pk->ndl = 0;
    pk_stamp(pk);
    pk_bind_all(pk);
    for (uint32_t i = 0; i < pk->ne; i++) pk->e[i].used = 0;
    if (pk->check) {
        gl9_dev* d = fx->dev;
        if (!pk->sh_vsc) pk->sh_vsc = malloc(sizeof d->vsc), pk->sh_psc = malloc(sizeof d->psc);
        memcpy(pk->sh_vsc, d->vsc, sizeof d->vsc), memcpy(pk->sh_psc, d->psc, sizeof d->psc);
        for (int i = 0; i < 16; i++) pk->sh_tex[i] = (void*)d->tex[i];
    }
    g_pkx = pk;
    g_pks[0]++;
    return pk;
}
void fx_pk_end(fx_pk* pk) {
    if (!pk) return;
    if (pk->check) pk_check(pk, "end");
    else pk_flush(pk);
    g_pkx = NULL;
    if (pk_dump() && g_pks[0] % 20000 == 0)
        FX_LOG("[pk] %u runs: %u commits (%u full), %u slot uploads, %u calls, %u write-backs, %u outside bumps, %u entries; check %u commits, %u differ%c",
               g_pks[0], g_pks[1], g_pks[3], g_pks[2], g_pks[8], g_pks[4], g_pks[5], g_pks[9], g_pks[6], g_pks[7], 10);
}
static void* const k_fx_vt[79] = {
    fx_QueryInterface, fx_AddRef, fx_Release,
    fx_unimplemented /* GetDesc */, fx_unimplemented /* GetParameterDesc */, fx_unimplemented /* GetTechniqueDesc */,
    fx_unimplemented /* GetPassDesc */, fx_unimplemented /* GetFunctionDesc */,
    fx_GetParameter, fx_GetParameterByName, fx_GetParameterBySemantic, fx_GetParameterElement,
    fx_GetTechnique, fx_GetTechniqueByName, fx_GetPass, fx_GetPassByName, fx_GetFunction, fx_GetFunction,
    fx_GetAnnotation, fx_GetAnnotation,
    fx_SetValue, fx_GetValue, fx_SetBool, fx_GetBool, fx_unimplemented /* SetBoolArray */,
    fx_unimplemented /* GetBoolArray */, fx_SetInt, fx_GetInt, fx_SetIntArray, fx_unimplemented /* GetIntArray */,
    fx_SetFloat, fx_GetFloat, fx_SetFloatArray, fx_GetFloatArray, fx_SetVector, fx_GetVector,
    fx_SetVectorArray, fx_GetVectorArray, fx_SetMatrix, fx_GetMatrix, fx_SetMatrixArray, fx_GetMatrixArray,
    fx_SetMatrixPointerArray, fx_GetMatrixPointerArray, fx_SetMatrixTranspose, fx_GetMatrixTranspose,
    fx_SetMatrixTransposeArray, fx_GetMatrixTransposeArray, fx_SetMatrixTransposePointerArray,
    fx_GetMatrixTransposePointerArray, fx_unimplemented /* SetString */, fx_unimplemented /* GetString */,
    fx_SetTexture, fx_GetTexture,
    fx_unimplemented /* SetPixelShader */, fx_unimplemented /* GetPixelShader */,
    fx_unimplemented /* SetVertexShader */, fx_unimplemented /* GetVertexShader */,
    fx_unimplemented /* SetArrayRange */,
    fx_GetPool, fx_SetTechnique, fx_GetCurrentTechnique, fx_ValidateTechnique, fx_FindNextValidTechnique,
    fx_IsParameterUsed, fx_Begin, fx_BeginPass, fx_CommitChanges, fx_EndPass, fx_End, fx_GetDevice,
    fx_OnDevice, fx_OnDevice, fx_unimplemented /* SetStateManager */, fx_unimplemented /* GetStateManager */,
    fx_unimplemented /* BeginParameterBlock */, fx_unimplemented /* EndParameterBlock */,
    fx_unimplemented /* ApplyParameterBlock */, fx_unimplemented /* CloneEffect */,
};
/* each slot's arguments after this: w a word, p a pointer (guest_com.h) */
static const char* const k_fx_args[79] = {
    "ww", "", "",  "w", "ww", "ww", "ww", "ww",  "ww", "wp", "wp", "ww",  "w", "w", "ww", "wp", "w", "w",
    "ww", "ww",
    "wpw", "wpw", "ww", "wp", "wpw", "wpw", "ww", "wp", "wpw", "wpw",
    "ww", "wp", "wpw", "wpw", "wp", "wp", "wpw", "wpw", "wp", "wp", "wpw", "wpw", "wpw", "wpw",
    "wp", "wp", "wpw", "wpw", "wpw", "wpw",
    "wp", "wp", "ww", "wp",  "ww", "wp", "ww", "wp",  "www",
    "p", "w", "", "w", "wp", "ww", "pw", "w", "", "", "", "p", "", "", "w", "p", "", "", "w", "ww",
};
typedef char k_fx_args_has_79[sizeof k_fx_args / sizeof *k_fx_args == 79 ? 1 : -1];

static uint32_t fx_vtable(void) {
    static const char* sigs[79];
    static char buf[79][8];
    for (int i = 0; i < 79; i++) {   /* returns a word; this is a pointer */
        snprintf(buf[i], sizeof buf[i], "hp%s", k_fx_args[i]);
        sigs[i] = buf[i];
    }
    return guest_com_vtable_own(k_fx_vt, sigs, 79);
}
/* for render.c: an effect of ours is one with this vtable; its methods
 * take host pointers, by slot */
uint32_t fx_vt_va(void) {
    static uint32_t va;
    if (!va) va = fx_vtable();
    return va;
}
/* ---- the front thread's stand-ins (front_thread.h) ----
 * On the render thread, with DRV_FRONT_THREAD: a setter runs here on R's
 * copies (rdata: what R's getters read, checked as ever), and then, as an
 * entry, on the front thread, which keeps the values the commits upload, and
 * their versions. The passes and the commits are the front thread's alone. */
typedef U (*fx_f2)(void*, U, U);
typedef U (*fx_fp)(void*, U, const void*);
typedef U (*fx_fpn)(void*, U, const void*, U);
static void x_fx0(const ft_w* a) { ((U (*)(void*))k_fx_vt[a[0]])((void*)a[1]); }
static void x_fx1(const ft_w* a) { ((U (*)(void*, U))k_fx_vt[a[0]])((void*)a[1], (U)a[2]); }
static void x_fx2(const ft_w* a) { ((fx_f2)k_fx_vt[a[0]])((void*)a[1], (U)a[2], (U)a[3]); }
static void x_fxp(const ft_w* a) { ((fx_fp)k_fx_vt[a[0]])((void*)a[1], (U)a[2], &a[3]); }
static void x_fxpn(const ft_w* a) { ((fx_fpn)k_fx_vt[a[0]])((void*)a[1], (U)a[2], &a[4], (U)a[3]); }
static void x_fxtex(const ft_w* a) { fx_SetTexture((void*)a[1], (U)a[2], (U)a[3]); release_obj((U)a[3]); }
static void lg0(int slot, void* self) { ft_w* a = ft_begin(x_fx0, 2); a[0] = (ft_w)slot, a[1] = (ft_w)self; ft_end(); }
static void lg2(int slot, void* self, U h, U v) {
    ft_w* a = ft_begin(x_fx2, 4); a[0] = (ft_w)slot, a[1] = (ft_w)self, a[2] = h, a[3] = v; ft_end();
}
static void lgp(int slot, void* self, U h, const void* d, uint32_t bytes) {
    ft_w* a = ft_begin(x_fxp, 3 + FT_NW(bytes)); a[0] = (ft_w)slot, a[1] = (ft_w)self, a[2] = h; memcpy(&a[3], d, bytes); ft_end();
}
static void lgpn(int slot, void* self, U h, const void* d, U n, uint32_t bytes) {
    ft_w* a = ft_begin(x_fxpn, 4 + FT_NW(bytes));
    a[0] = (ft_w)slot, a[1] = (ft_w)self, a[2] = h, a[3] = n;
    memcpy(&a[4], d, bytes);
    ft_end();
}
static void lgtex(void* self, U h, U tex) {
    if (tex) gl9_addref(hle_ptr(tex));   /* held until the front thread has it */
    ft_w* a = ft_begin(x_fxtex, 4); a[0] = 52, a[1] = (ft_w)self, a[2] = h, a[3] = tex; ft_end();
}
static U px_SetValue(void* self, U h, const void* d, U bytes) {
    U r = fx_SetValue(self, h, d, bytes);
    if (r) return r;
    FX;
    fx_param* p = param_of(fx, h);
    if (is_texture(p->type)) { U t; memcpy(&t, d, 4); lgtex(self, h, t); }   /* SetValue's texture: as SetTexture */
    else lgpn(20, self, h, d, bytes, bytes & ~3u);
    return 0;
}
#define PX2(name, slot) static U px_##name(void* self, U h, U v) { U r = fx_##name(self, h, v); if (!r) lg2(slot, self, h, v); return r; }
PX2(SetBool, 22)
PX2(SetInt, 26)
PX2(SetFloat, 30)
static U px_SetTexture(void* self, U h, U tex) { U r = fx_SetTexture(self, h, tex); if (!r) lgtex(self, h, tex); return r; }
#define PXP(name, slot, bytes) \
    static U px_##name(void* self, U h, const float* v) { U r = fx_##name(self, h, v); if (!r) lgp(slot, self, h, v, bytes); return r; }
PXP(SetVector, 34, 16)
PXP(SetMatrix, 38, 64)
PXP(SetMatrixTranspose, 44, 64)
/* arrays: count elements of unit bytes (the floats and ints no more than the parameter holds) */
#define PXN(name, slot, T, unit, capped)                                              \
    static U px_##name(void* self, U h, const T* v, U n) {                            \
        U r = fx_##name(self, h, v, n);                                               \
        if (r) return r;                                                              \
        if (capped) { FX; fx_param* p = param_of(fx, h); if (n > p->bytes / 4) n = p->bytes / 4; } \
        lgpn(slot, self, h, v, n, n * (unit));                                        \
        return 0;                                                                     \
    }
PXN(SetIntArray, 28, int32_t, 4, 1)
PXN(SetFloatArray, 32, float, 4, 1)
PXN(SetVectorArray, 36, float, 16, 0)
PXN(SetMatrixArray, 40, float, 64, 0)
PXN(SetMatrixTransposeArray, 46, float, 64, 0)
static U px_BeginPass(void* self, U i) {
    FX;
    if (!fx->cur || i >= fx->cur->npass) return INVALID;
    ft_w* a = ft_begin(x_fx1, 3); a[0] = 66, a[1] = (ft_w)self, a[2] = i; ft_end();
    return 0;
}
static U px_CommitChanges(void* self) { lg0(67, self); return 0; }
static U px_EndPass(void* self) { lg0(68, self); return 0; }
static U px_End(void* self) { lg0(69, self); return 0; }

static void* g_fx_px[79];
static void* g_fx_pxfull[79];
static uint8_t g_fx_kind[79];   /* front_thread.h's kinds: 1 a stand-in, 2 on X, 3 as it is */
static void fx_px_init(void) {
    static int done;
    if (done) return;
    static const struct { int slot; void* px; const void* fn; } k[] = {
        { 20, px_SetValue, fx_SetValue }, { 22, px_SetBool, fx_SetBool }, { 26, px_SetInt, fx_SetInt },
        { 28, px_SetIntArray, fx_SetIntArray }, { 30, px_SetFloat, fx_SetFloat }, { 32, px_SetFloatArray, fx_SetFloatArray },
        { 34, px_SetVector, fx_SetVector }, { 36, px_SetVectorArray, fx_SetVectorArray }, { 38, px_SetMatrix, fx_SetMatrix },
        { 40, px_SetMatrixArray, fx_SetMatrixArray }, { 44, px_SetMatrixTranspose, fx_SetMatrixTranspose },
        { 46, px_SetMatrixTransposeArray, fx_SetMatrixTransposeArray }, { 52, px_SetTexture, fx_SetTexture },
        { 66, px_BeginPass, fx_BeginPass }, { 67, px_CommitChanges, fx_CommitChanges }, { 68, px_EndPass, fx_EndPass },
        { 69, px_End, fx_End },
    };
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) {
        if (k_fx_vt[k[i].slot] != k[i].fn) { fprintf(stderr, "[front] effect slot %d is not what it should be\n", k[i].slot); abort(); }
        g_fx_px[k[i].slot] = k[i].px;
    }
    /* as they are on R: the lookups, the getters (R's copies), Begin (the pass count) */
    static const int direct[] = { 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 21, 23, 27, 31, 33, 35, 37, 39, 41, 43,
                                   45, 47, 49, 53, 59, 61, 64, 65, 70 };
    for (int i = 0; i < 79; i++) g_fx_kind[i] = g_fx_px[i] ? 1 : 2;
    for (size_t i = 0; i < sizeof direct / sizeof *direct; i++) g_fx_kind[direct[i]] = 3;
    for (int i = 0; i < 79; i++) g_fx_pxfull[i] = g_fx_px[i] ? g_fx_px[i] : k_fx_vt[i];
    done = 1;
}
void* const* fx_methods(void) {
    if (ft_role == 1) { fx_px_init(); return g_fx_pxfull; }
    return k_fx_vt;
}
const void* fx_px_of(const void* fn, int* kind) {
    fx_px_init();
    for (int i = 0; i < 79; i++)
        if (k_fx_vt[i] == fn) {
            *kind = g_fx_kind[i];
            return g_fx_px[i] ? g_fx_px[i] : fn;
        }
    *kind = 3;   /* the pool's, DirectSound's, DirectInput's: as they are */
    return fn;
}

/* The direct lane (render.c's short way, 2026-12-05): SetMatrix(h, m) and
 * CommitChanges in one, when the commit would be the quick one with this
 * matrix's version the only change since the pass's last apply: then it
 * uploads just this parameter's one slot, laid out as the registers (a float
 * 4x4 of 4 rows), as upload_const's straight way does. The same words to the
 * device, the same stamps after. 1 done; 0 not taken (nothing changed: the
 * caller sets and commits the usual way). DRV_FXD_CHECK=1: after each,
 * every slot looked at as a full commit would. */
static int fxd_check(void) {
    static int on = -1;
    if (on < 0) on = getenv("DRV_FXD_CHECK") && atoi(getenv("DRV_FXD_CHECK"));
    return on;
}
/* The native draw (plan 2026-12-05 Phase 1): fx_direct_matrix and the draw
 * in one. pm is the world matrix as SetMatrix(h) gets it; the draw is d3d9gl's
 * (gl9_nd_draw4) with the slot's registers, under one lock. 1 drawn (*hr its
 * result); 0 not taken, nothing changed (the caller goes the usual way). */
typedef struct { int indexed; uint32_t type, base, start, count; } fx_nd_args;
static int nd_find(fx_effect* fx, fx_pass* ps, uint32_t h) {
    fx_param* p = param_of(fx, h);
    if (!p || p->elems || p->type != PT_FLOAT || p->rows != 4 || p->cols != 4 || !is_matrix(p) || ps->nslot > 256) return -1;
    if (ps->kn != ps->nslot) pass_keys(ps);
    int found = -1;
    for (uint32_t i = 0; i < ps->nslot; i++) {
        if (ps->kind[i] == 2) return -1;   /* a sampler at 16 or more: the quick commit sets it each time */
        if (ps->keys[i] == p->ver) {
            fx_slot* x = &ps->slot[i];
            if (found >= 0 || ps->kind[i] || x->p != p || x->ps || x->nreg != 4 ||
                (x->cls != PC_MATRIX_ROWS && x->cls != PC_MATRIX_COLUMNS))
                return -1;
            found = (int)i;
        }
    }
    if (found >= 0) ps->nd_p = p;
    return found;
}
/* fx_nd_short in a packet run: SetMatrix(h, pm), CommitChanges and the draw
 * as the packets make them, the commit and the draw under one lock when the
 * matrix is all there is to upload (one 4-register vertex slot). 0: not taken,
 * nothing changed */
static int pk_nd_short(fx_pk* pk, uint32_t eff, uint32_t h, const float* pm, const fx_nd_args* a, void* dev, uint32_t* hr) {
    fx_effect* fx = (fx_effect*)((fx_com*)hle_ptr(eff))->impl;
    if (pk->check || pk->fx != fx || fx->pass != pk->ps || (void*)fx->dev != dev) return 0;
    fx_pke* e = pk_ent(pk, h);
    if (!e || !e->p || e->ns != 1) return 0;
    const fx_param* p = e->p;
    const fx_slot* x = &pk->ps->slot[e->slot[0]];
    if (p->type != PT_FLOAT || p->rows != 4 || p->cols != 4 || !is_matrix(p) || x->sampler || x->ps || x->nreg != 4) return 0;
    /* more than the matrix to upload: DRV_PD bit PD_NDX takes it all the same,
     * the others drained first (a texture or a float with the matrix) */
    if (!(gl9_pd & PD_NDX) && (pk->ndl > 1 || (pk->ndl == 1 && !e->dirty))) return 0;
    pk_put(pk, e, 0, pm, 16);
    g_pks[8]++, g_pks[1]++;
    uint32_t c = g_cur_func;
    g_cur_func = 0x00F20000u;   /* profiler mark: as draw() */
    guest_com_dev_lock();
    const float* regs = NULL;
    if (!pk_quick(pk)) pk_full(pk);
    else {
        int ed = e->dirty;
        if (pk->ndl > (uint32_t)ed) {   /* PD_NDX: the others to the device, the matrix kept for the draw */
            for (uint32_t k = 0; k < pk->ndl; k++) {
                fx_pke* o = &pk->e[pk->dl[k]];
                if (o == e) continue;
                if (memcmp(o->v, o->r, o->n * 4)) pk_upload(pk, o, 0), memcpy(o->r, o->v, o->n * 4);
                o->dirty = 0;
            }
        }
        pk->ndl = 0;
        if (ed && memcmp(e->v, e->r, 64)) {
            regs = const_regs(x, (const float*)e->v);
            memcpy(e->r, e->v, 64);
            g_pks[2]++;
        }
        e->dirty = 0, pk->ndl = 0;
    }
    *hr = (uint32_t)gl9_nd_draw4(fx->dev, x->reg, regs, a->indexed, (D3DPRIMITIVETYPE)a->type, (INT)a->base, a->start, a->count);
    pk_stamp(pk);
    if (pk->verify) pk_verify(pk, "draw");
    guest_com_dev_unlock();
    g_cur_func = c;
    return 1;
}
int fx_nd_short(uint32_t eff, uint32_t h, const float* pm, const fx_nd_args* a, void* dev, uint32_t* hr) {
    if (g_pkx) return pk_nd_short(g_pkx, eff, h, pm, a, dev, hr);
    if (ft_role == 1 || MEM32(eff) != fx_vt_va()) return 0;   /* R with the front thread: the usual calls */
    fx_effect* fx = (fx_effect*)((fx_com*)hle_ptr(eff))->impl;
    fx_pass* ps = fx->pass;
    gl9_dev* d = fx->dev;
    if (!ps || (void*)d != dev) return 0;
    if (!ps->nd_slot) { int k = nd_find(fx, ps, h); ps->nd_slot = k < 0 ? -1 : k + 1; }
    if (ps->nd_slot < 0) return 0;
    fx_param* p = ps->nd_p;
    if (p->handle != h && param_of(fx, h) != p) return 0;
    if (!ps->stamped || ps->overlaps || g_ver != ps->ver_after || d->vsc_serial != ps->vs_after ||
        d->psc_serial != ps->ps_after || d->tex_ser != ps->tex_after)
        return 0;
    fx_slot* x = &ps->slot[ps->nd_slot - 1];
    const float* regs = NULL;
    float r[16];
    if (memcmp(p->data, pm, 64)) {
        memcpy(p->data, pm, 64);
        bump(p->ver);
        if ((x->cls == PC_MATRIX_COLUMNS) != (p->cls == PC_MATRIX_COLUMNS))
            for (int i = 0; i < 4; i++) r[4 * i] = pm[i], r[4 * i + 1] = pm[i + 4], r[4 * i + 2] = pm[i + 8], r[4 * i + 3] = pm[i + 12];
        else memcpy(r, pm, 64);
        regs = r;
    }
    uint32_t c = g_cur_func;
    g_cur_func = 0x00F20000u;   /* profiler mark: as draw() */
    guest_com_dev_lock();
    *hr = (uint32_t)gl9_nd_draw4(d, x->reg, regs, a->indexed, (D3DPRIMITIVETYPE)a->type, (INT)a->base, a->start, a->count);
    if (regs) {
        x->seen = *p->ver, x->at = d->vsc_serial;
        ps->vs_after = d->vsc_serial, ps->ps_after = d->psc_serial, ps->ver_after = g_ver, ps->tex_after = d->tex_ser;
    }
    if (fxd_check()) {   /* DRV_FXD_CHECK (sim): every slot as a full commit would see it, and the registers */
        static uint32_t n, bad;
        float want[16];
        if ((x->cls == PC_MATRIX_COLUMNS) != (p->cls == PC_MATRIX_COLUMNS)) {
            const float* q = (const float*)p->data;
            for (int i = 0; i < 4; i++) want[4 * i] = q[i], want[4 * i + 1] = q[i + 4], want[4 * i + 2] = q[i + 8], want[4 * i + 3] = q[i + 12];
        } else memcpy(want, p->data, 64);
        if (memcmp(d->vsc[x->reg], want, 64) && bad++ < 20) FX_LOG("[ndcheck] pass %s reg %u != parameter%c", ps->name ? ps->name : "?", x->reg, 10);
        for (uint32_t i = 0; i < ps->nslot; i++) {
            fx_slot* y = &ps->slot[i];
            uint32_t v = y->key ? *y->key : 0;
            if ((v != y->seen || !intact(fx, y)) && bad++ < 20) FX_LOG("[ndcheck] pass %s slot %u (reg %u) stale%c", ps->name ? ps->name : "?", i, y->reg, 10);
        }
        if (++n % 200000 == 0) FX_LOG("[ndcheck] %u native draws checked, %u bad%c", n, bad, 10);
    }
    guest_com_dev_unlock();
    g_cur_func = c;
    return 1;
}
int fx_direct_matrix(uint32_t eff, uint32_t h, const float* m) {
    if (g_pkx) return 0;
    if (ft_role == 1 || MEM32(eff) != fx_vt_va()) return 0;
    fx_effect* fx = (fx_effect*)((fx_com*)hle_ptr(eff))->impl;
    fx_pass* ps = fx->pass;
    gl9_dev* d = fx->dev;
    if (!ps) return 0;
    if (!ps->stamped || ps->overlaps || g_ver != ps->ver_after || d->vsc_serial != ps->vs_after ||
        d->psc_serial != ps->ps_after || d->tex_ser != ps->tex_after || ps->nslot > 256)
        return 0;
    fx_param* p = param_of(fx, h);
    if (!p || p->elems || p->type != PT_FLOAT || p->rows != 4 || p->cols != 4 || !is_matrix(p)) return 0;
    if (ps->kn != ps->nslot) pass_keys(ps);
    uint32_t nk = 0;
    for (uint32_t i = 0; i < ps->nslot; i++) {
        if (ps->kind[i] == 2) return 0;   /* a sampler at 16 or more: the quick commit sets it each time */
        if (ps->keys[i] == p->ver) {
            if (ps->kind[i]) return 0;
            nk++;
        }
    }
    if (!nk) return 0;
    if (!memcmp(p->data, m, 64)) return 1;   /* no change: the quick commit would upload nothing */
    memcpy(p->data, m, 64);
    bump(p->ver);
    uint32_t c = g_cur_func;
    guest_com_dev_lock();
    /* what quick_plan would upload with this one change: the slots that follow its version */
    for (uint32_t i = 0; i < ps->nslot; i++)
        if (ps->keys[i] == p->ver && *p->ver != ps->slot[i].seen) upload(fx, &ps->slot[i], *p->ver, 0);
    ps->vs_after = d->vsc_serial, ps->ps_after = d->psc_serial, ps->ver_after = g_ver, ps->tex_after = d->tex_ser;
    if (fxd_check()) {   /* DRV_FXD_CHECK (sim) */
        static uint32_t n, bad;
        for (uint32_t i = 0; i < ps->nslot; i++) {
            fx_slot* x = &ps->slot[i];
            uint32_t v = x->key ? *x->key : 0;
            if (v != x->seen || !intact(fx, x)) { if (bad++ < 20) FX_LOG("[fxdcheck] pass %s slot %u (reg %u%s) stale%c", ps->name ? ps->name : "?", i, x->reg, x->sampler ? " sampler" : "", 10); }
        }
        if (++n % 200000 == 0) FX_LOG("[fxdcheck] %u direct commits checked, %u stale slots%c", n, bad, 10);
    }
    guest_com_dev_unlock();
    g_cur_func = c;
    return 1;
}

/* ---- ID3DXEffectPool ---- */
static void pool_release(fx_pool* pool) {
    if (--pool->refs > 0) return;
    for (fx_shared* s = pool->shared, *n; s; s = n) {
        n = s->next;
        if (is_texture(s->type)) release_obj(s->data[0]);
        free(s->data), free(s->rdata), free(s->name), free(s);
    }
    hle_heap_free(pool->com);
    free(pool);
}
static U pool_QueryInterface(void* self, U iid, U out) {
    (void)self, (void)iid;
    if (out) *(U*)hle_ptr(out) = 0;
    return 0x80004002u;
}
static U pool_AddRef(void* self) { fx_pool* p = (fx_pool*)((fx_com*)self)->impl; return (U)++p->refs; }
static U pool_Release(void* self) {
    fx_pool* p = (fx_pool*)((fx_com*)self)->impl;
    int left = p->refs - 1;
    pool_release(p);
    return (U)(left < 0 ? 0 : left);
}
static void* const k_pool_vt[3] = { pool_QueryInterface, pool_AddRef, pool_Release };
static const char* const k_pool_sigs[3] = { "hpww", "hp", "hp" };

/* D3DXCreateEffectPool(ppPool) */
uint32_t fx_create_pool(uint32_t pp_pool) {
    if (!pp_pool) return INVALID;
    fx_pool* pool = calloc(1, sizeof *pool);
    pool->com = (fx_com*)hle_heap_alloc(sizeof *pool->com, 1);
    pool->com->vt = guest_com_vtable_own(k_pool_vt, k_pool_sigs, 3);
    pool->com->impl = pool;
    pool->refs = 1;
    *(uint32_t*)hle_ptr(pp_pool) = hle_va(pool->com);
    return 0;
}

/* D3DXCreateEffect(device, data, size, defines, include, flags, pool, ppEffect, ppErrors),
 * for a compiled effect */
uint32_t fx_create_effect(uint32_t dev, uint32_t data, uint32_t size, uint32_t pool, uint32_t pp_effect, uint32_t pp_errors) {
    if (pp_errors) *(uint32_t*)hle_ptr(pp_errors) = 0;
    if (!dev || !data || !pp_effect || size < 16) return INVALID;
    const uint8_t* blob = (const uint8_t*)hle_ptr(data);
    uint32_t tag;
    memcpy(&tag, blob, 4);
    if (tag != 0xFEFF0901u) { FX_LOG("an effect that is not compiled: not done\n"); return E_FAIL_; }
    fx_effect* fx = calloc(1, sizeof *fx);
    uint8_t* copy = hle_heap_alloc(size, 0);   /* names and code, kept as D3DX keeps its copy: in the guest heap */
    if (!copy) { free(fx); return 0x8007000Eu; }   /* E_OUTOFMEMORY */
    memcpy(copy, blob, size);
    fx->base = copy + 8, fx->size = size - 8;
    fx->dev = (gl9_dev*)hle_ptr(dev);
    gl9_addref(fx->dev);
    fx->refs = 1;
    if (pool) {
        fx->pool = (fx_pool*)((fx_com*)hle_ptr(pool))->impl;
        fx->pool->refs++;
    }
    parse(fx);
    share(fx);
    rcopy(fx);
    build_passes(fx);
    for (uint32_t i = 0; i < fx->ntech && !fx->cur; i++)
        if (valid(fx, &fx->tech[i])) fx->cur = &fx->tech[i];
    if (!fx->cur && fx->ntech) fx->cur = &fx->tech[0];
    if (getenv("FX_DUMP")) {   /* each pass's uploads, to check against the constant tables */
        FX_LOG("effect %#x: %u parameters, %u techniques\n", data, fx->nparam, fx->ntech);
        for (uint32_t i = 0; i < fx->ntech; i++)
            for (uint32_t k = 0; k < fx->tech[i].npass; k++) {
                fx_pass* ps = &fx->tech[i].pass[k];
                FX_LOG("  %s/%u: vs %u ps %u%s\n", fx->tech[i].name, k, ps->vs ? ps->vs->id : 0, ps->ps ? ps->ps->id : 0,
                       valid(fx, &fx->tech[i]) ? "" : " (not valid)");
                for (uint32_t s = 0; s < ps->nslot; s++) {
                    fx_slot* sl = &ps->slot[s];
                    FX_LOG("    %s %s%u x%u <- %s%s%s\n", sl->ps ? "ps" : "vs", sl->sampler ? "s" : "c", sl->reg, sl->nreg,
                           sl->p->name, sl->tex ? " tex " : "", sl->tex ? sl->tex->name : "");
                }
            }
    }
    fx->com = (fx_com*)hle_heap_alloc(sizeof *fx->com, 1);
    fx->com->vt = fx_vtable();
    fx->com->impl = fx;
    *(uint32_t*)hle_ptr(pp_effect) = hle_va(fx->com);
    return 0;
}
