/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* d3d9gl_obj.c - IDirect3D9 and the resources: textures, surfaces, buffers,
 * vertex declarations, shaders, queries, state blocks. */
#include "rbcount.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d9gl_int.h"

/* ---- formats ---- */
#define GL_ALPHA8 0x803C
#define GL_LUMINANCE8 0x8040
#define GL_LUMINANCE8_ALPHA8 0x8045
#define GL_RGB5 0x8050
#define GL_RGBA4 0x8056
#define GL_RGB5_A1 0x8057
static const gl9_format k_formats[] = {
#ifdef __vita__   /* vitaGL keeps BGRA as it is (a copy); GL_RGBA8/GL_RGB8 converted every texel of every
                   * upload. X8R8G8B8 too: gl9_upload sets its unused byte to 255 first */
    { D3DFMT_A8R8G8B8, 32, 0, GL_BGRA, GL_BGRA, GL_UNSIGNED_BYTE, 1, 0 },
    { D3DFMT_X8R8G8B8, 32, 0, GL_BGRA, GL_BGRA, GL_UNSIGNED_BYTE, 1, 0 },
#else
    { D3DFMT_A8R8G8B8, 32, 0, GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, 1, 0 },
    { D3DFMT_X8R8G8B8, 32, 0, GL_RGB8, GL_BGRA, GL_UNSIGNED_BYTE, 1, 0 },
#endif
    { D3DFMT_R5G6B5, 16, 0, GL_RGB, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 1, 0 },
    { D3DFMT_X1R5G5B5, 16, 0, GL_RGB5, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 0, 0 },
    { D3DFMT_A1R5G5B5, 16, 0, GL_RGB5_A1, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 0, 0 },
#ifdef GL_UNSIGNED_SHORT_4_4_4_4_REV   /* not in vitaGL: the game falls back to another format */
    { D3DFMT_A4R4G4B4, 16, 0, GL_RGBA4, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, 0, 0 },
#endif
    { D3DFMT_A8B8G8R8, 32, 0, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 0, 0 },
    { D3DFMT_X8B8G8R8, 32, 0, GL_RGB8, GL_RGBA, GL_UNSIGNED_BYTE, 0, 0 },
    { D3DFMT_A8, 8, 0, GL_ALPHA8, GL_ALPHA, GL_UNSIGNED_BYTE, 0, 0 },
    { D3DFMT_L8, 8, 0, GL_LUMINANCE8, GL_LUMINANCE, GL_UNSIGNED_BYTE, 0, 0 },
    { D3DFMT_A8L8, 16, 0, GL_LUMINANCE8_ALPHA8, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 0, 0 },
    { D3DFMT_DXT1, 64, 1, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 0, 0, 0 },
    { D3DFMT_DXT2, 128, 1, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 0, 0, 0, 0 },
    { D3DFMT_DXT3, 128, 1, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 0, 0, 0, 0 },
    { D3DFMT_DXT4, 128, 1, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 0, 0, 0 },
    { D3DFMT_DXT5, 128, 1, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 0, 0, 0 },
    { D3DFMT_D24S8, 32, 0, GL_DEPTH24_STENCIL8, 0, 0, 0, 1 },
    { D3DFMT_D24X8, 32, 0, GL_DEPTH24_STENCIL8, 0, 0, 0, 1 },
    { D3DFMT_D16, 16, 0, GL_DEPTH24_STENCIL8, 0, 0, 0, 1 },
};

const gl9_format* gl9_format_of(D3DFORMAT f) {
    for (size_t i = 0; i < sizeof k_formats / sizeof k_formats[0]; i++)
        if (k_formats[i].d3d == f) return &k_formats[i];
    return NULL;
}
UINT gl9_pitch(const gl9_format* f, UINT w) {
    return f->block ? (w + 3) / 4 * (f->bits / 8) : w * (f->bits / 8);
}
UINT gl9_rows(const gl9_format* f, UINT h) { return f->block ? (h + 3) / 4 : h; }

/* ---- the object base ---- */
/* Memory the game is given the address of: the objects (it calls through
 * their first word) and what Lock returns. Guest memory on a host where that
 * isn't the host's (the Vita sets these); the C heap otherwise. */
void* (*gl9_guest_alloc)(size_t n);
void (*gl9_guest_free)(void* p);
void* gl9_galloc(size_t n) { return gl9_guest_alloc ? gl9_guest_alloc(n) : calloc(1, n); }
void gl9_gfree(void* p) { if (!p) return; if (gl9_guest_free) gl9_guest_free(p); else free(p); }

uint32_t (*gl9_guest_vt)(void* const* vt, int nvt);

void* gl9_new(size_t size, int kind, void* const* vt, int nvt, gl9_dev* dev) {
    gl9_obj* o = (gl9_obj*)gl9_galloc(size);
    if (!o) {   /* every caller fills it at once: a named stop, not a write through NULL (Codex 2026-11-20) */
        fprintf(stderr, "[d3d9gl] out of guest memory: %u bytes for a kind %d object\n", (unsigned)size, kind);
        fflush(stderr);
        abort();
    }
    o->vt = gl9_guest_vt ? (void* const*)(uintptr_t)gl9_guest_vt(vt, nvt) : vt;
    o->refs = 1;
    o->zlink = NULL, o->zombie = 0;
    o->kind = kind;
    o->dev = dev;
    return o;
}

static void destroy(gl9_obj* o);

volatile int gl9_defer_free;
static gl9_obj* g_zombies;
static volatile LONG g_zlock;
/* the zombie list's lock: two instructions held, but a holder preempted with
 * a higher-priority spinner on its core never got back (Fable's review 2026-11-20) */
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#define ZLOCK() do { int k_ = 0; while (gl9_xchg(&g_zlock, 1)) if (++k_ > 64) sceKernelDelayThread(10), k_ = 0; } while (0)
#else
#define ZLOCK() do { while (gl9_xchg(&g_zlock, 1)) { } } while (0)
#endif
static void zombie(gl9_obj* o) {
    if (gl9_xchg(&o->zombie, 1)) return;   /* listed already */
    ZLOCK();
    o->zlink = g_zombies, g_zombies = o;
    gl9_xchg(&g_zlock, 0);
}
/* at a point no draw is binding anything (the render block's start): the ones
 * still unreferenced go; one taken again meanwhile is let be */
void gl9_reap(void) {
    ZLOCK();
    gl9_obj* o = g_zombies;
    g_zombies = NULL;
    gl9_xchg(&g_zlock, 0);
    while (o) {
        gl9_obj* next = (gl9_obj*)o->zlink;
        gl9_xchg(&o->zombie, 0);
        if (o->refs <= 0) destroy(o);
        o = next;
    }
}

ULONG gl9_addref(void* obj) {
    gl9_obj* o = (gl9_obj*)obj;
    if (o->kind == K_SURF && ((gl9_surf*)o)->container) return gl9_addref(((gl9_surf*)o)->container);
    return (ULONG)gl9_atomic_inc(&o->refs);
}
ULONG gl9_release(void* obj) {
    gl9_obj* o = (gl9_obj*)obj;
    if (o->kind == K_SURF && ((gl9_surf*)o)->container) return gl9_release(((gl9_surf*)o)->container);
    LONG n = gl9_atomic_dec(&o->refs);
    if (n == 0) {
        if (gl9_defer_free) zombie(o);
        else destroy(o);
    }
    return (ULONG)(n < 0 ? 0 : n);
}

static void free_surf(gl9_surf* s) {
    if (s->rb || s->gltex) gl9_forget(s->o.dev, s->gltex, 1);
    if (s->rb) glDeleteRenderbuffers(1, &s->rb);
    if (s->gltex) glDeleteTextures(1, &s->gltex);
    gl9_gfree(s->mem);
    gl9_gfree(s);
}

static void destroy(gl9_obj* o) {
    while (o->priv) { gl9_priv* p = o->priv; o->priv = p->next; free(p); }
    switch (o->kind) {
    case K_TEX: case K_CUBE: {
        gl9_tex* t = (gl9_tex*)o;
        if (t->gl) gl9_forget(o->dev, t->gl, (t->usage & D3DUSAGE_RENDERTARGET) != 0);
        if (t->gl) glDeleteTextures(1, &t->gl);
        for (UINT i = 0; i < t->levels * t->faces; i++) free_surf(t->surfs[i]);
        free(t->surfs);
        gl9_gfree(t);
        return;
    }
    case K_SURF: free_surf((gl9_surf*)o); return;
    case K_VB: case K_IB: {
        gl9_buf* b = (gl9_buf*)o;
        if (b->gl) {
            /* GL reuses the name; attribute pointers cached against it go */
            gl9_dev* gd = gl9_gl(o->dev);
            for (int l = 0; l < 16; l++) if (gd->attr[l].buf == b->gl) gd->attr[l].buf = 0;
            gd->attr_ser++;
            glDeleteBuffers(1, &b->gl);
        }
        gl9_gfree(b->mem);
        gl9_gfree(b);
        return;
    }
    case K_VS: case K_PS: {   /* GL variants stay cached under the shader's id */
        gl9_shader* s = (gl9_shader*)o;
        free(s->code);
        sm_free(&s->sm);
        gl9_gfree(s);
        return;
    }
    case K_SB: {
        gl9_sb* sb = (gl9_sb*)o;
        for (int i = 0; i < sb->n; i++) if (sb->ops[i].p) gl9_release(sb->ops[i].p);
        free(sb->ops);
        gl9_gfree(sb);
        return;
    }
    case K_DEV: case K_D3D9:   /* the game ends with these; nothing to give back */
        return;
    }
    gl9_gfree(o);
}

/* ---- methods every interface shares ---- */
static HRESULT WINAPI o_QueryInterface(void* self, REFIID iid, void** out) {
    static const IID* const k_iids[] = { 0, &IID_IDirect3D9, &IID_IDirect3DDevice9, &IID_IDirect3DTexture9,
        &IID_IDirect3DCubeTexture9, &IID_IDirect3DSurface9, &IID_IDirect3DVertexBuffer9, &IID_IDirect3DIndexBuffer9,
        &IID_IDirect3DVertexDeclaration9, &IID_IDirect3DVertexShader9, &IID_IDirect3DPixelShader9,
        &IID_IDirect3DQuery9, &IID_IDirect3DStateBlock9 };
    gl9_obj* o = (gl9_obj*)self;
    int k = o->kind;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, k_iids[k]) ||
        ((k == K_TEX || k == K_CUBE || k == K_SURF || k == K_VB || k == K_IB) && IsEqualGUID(iid, &IID_IDirect3DResource9)) ||
        ((k == K_TEX || k == K_CUBE) && IsEqualGUID(iid, &IID_IDirect3DBaseTexture9))) {
        gl9_addref(self);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI o_AddRef(void* self) { return gl9_addref(self); }
static ULONG WINAPI o_Release(void* self) { return gl9_release(self); }
static HRESULT WINAPI o_GetDevice(void* self, void** out) {
    gl9_obj* o = (gl9_obj*)self;
    if (!out) return D3DERR_INVALIDCALL;
    gl9_addref(o->dev);
    *out = o->dev;
    return D3D_OK;
}
static HRESULT WINAPI o_SetPrivateData(void* self, REFGUID g, const void* data, DWORD size, DWORD flags) {
    gl9_obj* o = (gl9_obj*)self;
    gl9_priv** pp = &o->priv;
    for (; *pp; pp = &(*pp)->next)
        if (IsEqualGUID(&(*pp)->guid, g)) { gl9_priv* d = *pp; *pp = d->next; free(d); break; }
    if (flags & D3DSPD_IUNKNOWN) D3D9GL_TODO("SetPrivateData(IUNKNOWN)");
    gl9_priv* p = (gl9_priv*)malloc(sizeof *p + size);
    p->guid = *g;
    p->size = size;
    p->flags = flags;
    memcpy(p->data, data, size);
    p->next = o->priv;
    o->priv = p;
    return D3D_OK;
}
static HRESULT WINAPI o_GetPrivateData(void* self, REFGUID g, void* data, DWORD* size) {
    for (gl9_priv* p = ((gl9_obj*)self)->priv; p; p = p->next) {
        if (!IsEqualGUID(&p->guid, g)) continue;
        if (!data || *size < p->size) { *size = p->size; return data ? D3DERR_MOREDATA : D3D_OK; }
        memcpy(data, p->data, p->size);
        *size = p->size;
        return D3D_OK;
    }
    return D3DERR_NOTFOUND;
}
static HRESULT WINAPI o_FreePrivateData(void* self, REFGUID g) {
    for (gl9_priv** pp = &((gl9_obj*)self)->priv; *pp; pp = &(*pp)->next)
        if (IsEqualGUID(&(*pp)->guid, g)) { gl9_priv* d = *pp; *pp = d->next; free(d); return D3D_OK; }
    return D3DERR_NOTFOUND;
}
static DWORD WINAPI o_SetPriority(void* self, DWORD p) {
    gl9_obj* o = (gl9_obj*)self;
    DWORD old = o->priority;
    o->priority = p;
    return old;
}
static DWORD WINAPI o_GetPriority(void* self) { return ((gl9_obj*)self)->priority; }
static void WINAPI o_PreLoad(void* self) { (void)self; }
static D3DRESOURCETYPE WINAPI o_GetType(void* self) {
    switch (((gl9_obj*)self)->kind) {
    case K_TEX: return D3DRTYPE_TEXTURE;
    case K_CUBE: return D3DRTYPE_CUBETEXTURE;
    case K_SURF: return D3DRTYPE_SURFACE;
    case K_VB: return D3DRTYPE_VERTEXBUFFER;
    default: return D3DRTYPE_INDEXBUFFER;
    }
}

/* ---- surfaces ---- */
static HRESULT WINAPI s_GetContainer(void* self, REFIID iid, void** out) {
    gl9_surf* s = (gl9_surf*)self;
    if (s->container) return o_QueryInterface(s->container, iid, out);
    return o_QueryInterface(s->o.dev, iid, out);
}
static HRESULT WINAPI s_GetDesc(void* self, D3DSURFACE_DESC* d) {
    gl9_surf* s = (gl9_surf*)self;
    memset(d, 0, sizeof *d);
    d->Format = s->fmt;
    d->Type = D3DRTYPE_SURFACE;
    d->Usage = s->usage;
    d->Pool = s->pool;
    d->Width = s->w;
    d->Height = s->h;
    return D3D_OK;
}
static HRESULT surf_lock(gl9_surf* s, D3DLOCKED_RECT* lr, const RECT* r, DWORD flags) {
    if (s->evicted && !s->mem && (flags & D3DLOCK_READONLY))
        D3D9GL_TODO("read-only LockRect of a level whose copy was freed (reads zeros)");
    if (s->locked || !s->f || s->f->depth || s->rb || s->gltex) {
        D3D9GL_TODO("LockRect on a render target or depth surface");
        return D3DERR_INVALIDCALL;
    }
    UINT pitch = gl9_pitch(s->f, s->w);
    if (!s->mem) s->mem = (uint8_t*)gl9_galloc((size_t)pitch * gl9_rows(s->f, s->h));
    s->nlocks++;
    RECT full = { 0, 0, (LONG)s->w, (LONG)s->h };
    s->lockrect = r ? *r : full;
    UINT div = s->f->block ? 4 : 1, unit = s->f->block ? s->f->bits / 8 : s->f->bits / 8;
    lr->Pitch = (INT)pitch;
    lr->pBits = s->mem + (size_t)(s->lockrect.top / div) * pitch + (size_t)(s->lockrect.left / div) * unit;
    s->locked = 1;
    return D3D_OK;
}
static HRESULT surf_unlock(gl9_surf* s) {
    if (!s->locked) return D3DERR_INVALIDCALL;
    s->locked = 0;
    gl9_mark_dirty(s, &s->lockrect);
    gl9_settle(s);
    return D3D_OK;
}
static HRESULT WINAPI s_LockRect(void* self, D3DLOCKED_RECT* lr, const RECT* r, DWORD flags) { RBC("s_LockRect");
    return surf_lock((gl9_surf*)self, lr, r, flags);
}
static HRESULT WINAPI s_UnlockRect(void* self) { RBC("+s_UnlockRect"); return surf_unlock((gl9_surf*)self); }
static HRESULT WINAPI s_GetDC(void* self, HDC* dc) { (void)self; (void)dc; D3D9GL_TODO("Surface::GetDC"); return D3DERR_INVALIDCALL; }
static HRESULT WINAPI s_ReleaseDC(void* self, HDC dc) { (void)self; (void)dc; return D3DERR_INVALIDCALL; }

static void* const k_surf_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, o_GetDevice, o_SetPrivateData, o_GetPrivateData, o_FreePrivateData,
    o_SetPriority, o_GetPriority, o_PreLoad, o_GetType, s_GetContainer, s_GetDesc, s_LockRect, s_UnlockRect,
    s_GetDC, s_ReleaseDC,
};

/* A standalone surface: render target, depth-stencil, or plain memory. */
int gl9_rs_pct = -1;
int gl9_rs(int v) { return gl9_rs_pct > 0 && gl9_rs_pct < 100 ? (v * gl9_rs_pct + 50) / 100 : v; }
gl9_surf* gl9_surf_new(gl9_dev* dev, UINT w, UINT h, D3DFORMAT fmt, DWORD usage, D3DPOOL pool) {
    const gl9_format* f = gl9_format_of(fmt);
    if (!f) return NULL;
    gl9_surf* s = (gl9_surf*)gl9_new(sizeof *s, K_SURF, GL9_VT(k_surf_vt), dev);
    s->w = w; s->h = h; s->fmt = fmt; s->f = f; s->usage = usage; s->pool = pool;
    if (f->depth) {
        glGenRenderbuffers(1, &s->rb);
        glBindRenderbuffer(GL_RENDERBUFFER, s->rb);
        int sc = w == 960 && h == 544;   /* D3D9GL_RES_SCALE */
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, sc ? gl9_rs(w) : w, sc ? gl9_rs(h) : h);
    } else if (usage & D3DUSAGE_RENDERTARGET) {
        glGenTextures(1, &s->gltex);
        glBindTexture(GL_TEXTURE_2D, s->gltex);
        int sc = w == 960 && h == 544;   /* D3D9GL_RES_SCALE */
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, sc ? gl9_rs(w) : w, sc ? gl9_rs(h) : h, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl9_dev* gd = gl9_gl(dev);
        gd->unit_tex[gd->active_unit] = (GLuint)-1;   /* bound just now, on the active unit */
        gd->tex_ser++;
    }
    return s;
}

/* ---- textures ---- */
static DWORD WINAPI t_SetLOD(void* self, DWORD lod) {
    gl9_tex* t = (gl9_tex*)self;
    DWORD old = t->lod;
    t->lod = lod < t->levels ? lod : t->levels - 1;
    t->ss_valid = 0;
    g9_tex_serial++;
    return old;
}
static DWORD WINAPI t_GetLOD(void* self) { return ((gl9_tex*)self)->lod; }
static DWORD WINAPI t_GetLevelCount(void* self) { return ((gl9_tex*)self)->levels; }
static HRESULT WINAPI t_SetAutoGenFilterType(void* self, D3DTEXTUREFILTERTYPE f) { (void)self; (void)f; return D3D_OK; }
static D3DTEXTUREFILTERTYPE WINAPI t_GetAutoGenFilterType(void* self) { (void)self; return D3DTEXF_LINEAR; }
static void WINAPI t_GenerateMipSubLevels(void* self) { (void)self; D3D9GL_TODO("GenerateMipSubLevels"); }
static gl9_surf* level(gl9_tex* t, UINT face, UINT lv) {
    return face < t->faces && lv < t->levels ? t->surfs[face * t->levels + lv] : NULL;
}
static HRESULT WINAPI t_GetLevelDesc(void* self, UINT lv, D3DSURFACE_DESC* d) {
    gl9_surf* s = level((gl9_tex*)self, 0, lv);
    return s ? s_GetDesc(s, d) : D3DERR_INVALIDCALL;
}
static HRESULT WINAPI t_GetSurfaceLevel(void* self, UINT lv, void** out) {
    gl9_surf* s = level((gl9_tex*)self, 0, lv);
    if (!s || !out) return D3DERR_INVALIDCALL;
    gl9_addref(s);
    *out = s;
    return D3D_OK;
}
static HRESULT WINAPI t_LockRect(void* self, UINT lv, D3DLOCKED_RECT* lr, const RECT* r, DWORD f) { RBC("t_LockRect");
    gl9_surf* s = level((gl9_tex*)self, 0, lv);
    return s ? surf_lock(s, lr, r, f) : D3DERR_INVALIDCALL;
}
static HRESULT WINAPI t_UnlockRect(void* self, UINT lv) { RBC("+t_UnlockRect");
    gl9_surf* s = level((gl9_tex*)self, 0, lv);
    return s ? surf_unlock(s) : D3DERR_INVALIDCALL;
}
static HRESULT WINAPI t_AddDirtyRect(void* self, const RECT* r) { (void)self; (void)r; return D3D_OK; }
static HRESULT WINAPI c_GetCubeMapSurface(void* self, D3DCUBEMAP_FACES face, UINT lv, void** out) {
    gl9_surf* s = level((gl9_tex*)self, face, lv);
    if (!s || !out) return D3DERR_INVALIDCALL;
    gl9_addref(s);
    *out = s;
    return D3D_OK;
}
static HRESULT WINAPI c_LockRect(void* self, D3DCUBEMAP_FACES face, UINT lv, D3DLOCKED_RECT* lr, const RECT* r, DWORD f) { RBC("c_LockRect");
    gl9_surf* s = level((gl9_tex*)self, face, lv);
    return s ? surf_lock(s, lr, r, f) : D3DERR_INVALIDCALL;
}
static HRESULT WINAPI c_UnlockRect(void* self, D3DCUBEMAP_FACES face, UINT lv) { RBC("+c_UnlockRect");
    gl9_surf* s = level((gl9_tex*)self, face, lv);
    return s ? surf_unlock(s) : D3DERR_INVALIDCALL;
}
static HRESULT WINAPI c_AddDirtyRect(void* self, D3DCUBEMAP_FACES face, const RECT* r) {
    (void)self; (void)face; (void)r;
    return D3D_OK;
}

static void* const k_tex_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, o_GetDevice, o_SetPrivateData, o_GetPrivateData, o_FreePrivateData,
    o_SetPriority, o_GetPriority, o_PreLoad, o_GetType, t_SetLOD, t_GetLOD, t_GetLevelCount,
    t_SetAutoGenFilterType, t_GetAutoGenFilterType, t_GenerateMipSubLevels,
    t_GetLevelDesc, t_GetSurfaceLevel, t_LockRect, t_UnlockRect, t_AddDirtyRect,
};
static void* const k_cube_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, o_GetDevice, o_SetPrivateData, o_GetPrivateData, o_FreePrivateData,
    o_SetPriority, o_GetPriority, o_PreLoad, o_GetType, t_SetLOD, t_GetLOD, t_GetLevelCount,
    t_SetAutoGenFilterType, t_GetAutoGenFilterType, t_GenerateMipSubLevels,
    t_GetLevelDesc, c_GetCubeMapSurface, c_LockRect, c_UnlockRect, c_AddDirtyRect,
};

HRESULT gl9_tex_new(gl9_dev* dev, int cube, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt,
                    D3DPOOL pool, gl9_tex** out) {
    const gl9_format* f = gl9_format_of(fmt);
    if (!f || f->depth || !w || !h) {
        D3D9GL_LOG("CreateTexture: format %u (%ux%u) not supported\n", (unsigned)fmt, w, h);
        return D3DERR_INVALIDCALL;
    }
    UINT full = 1;
    for (UINT m = w > h ? w : h; m > 1; m >>= 1) full++;
    if (usage & D3DUSAGE_AUTOGENMIPMAP) levels = 1;
    if (!levels || levels > full) levels = full;
    gl9_tex* t = (gl9_tex*)gl9_new(sizeof *t, cube ? K_CUBE : K_TEX, cube ? k_cube_vt : k_tex_vt, cube ? GL9_N(k_cube_vt) : GL9_N(k_tex_vt), dev);
    t->cube = cube;
    t->w = w; t->h = h; t->levels = levels; t->faces = cube ? 6 : 1;
    t->fmt = fmt; t->f = f; t->usage = usage; t->pool = pool;
    t->surfs = (gl9_surf**)calloc(t->faces * levels, sizeof *t->surfs);
    for (UINT face = 0; face < t->faces; face++)
        for (UINT lv = 0; lv < levels; lv++) {
            gl9_surf* s = (gl9_surf*)gl9_new(sizeof *s, K_SURF, GL9_VT(k_surf_vt), dev);
            s->container = t;
            s->level = lv;
            s->face = face;
            s->w = w >> lv ? w >> lv : 1;
            s->h = h >> lv ? h >> lv : 1;
            s->fmt = fmt; s->f = f; s->usage = usage; s->pool = pool;
            t->surfs[face * levels + lv] = s;
        }
    if (pool != D3DPOOL_SYSTEMMEM && pool != D3DPOOL_SCRATCH) {
        if ((usage & D3DUSAGE_RENDERTARGET) && !f->rt) D3D9GL_LOG("render target texture in format %u\n", (unsigned)fmt);
        int64_t t0 = gl9_ticks();
        glGenTextures(1, &t->gl);
        gl9_bind_tex_for_upload(gl9_gl(dev), t);   /* the cache of the device that owns GL (the worker's when deferred), as gl9_upload does: Codex 2026-11-20 */
        GLenum target = cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
        /* the Vita's BGRA textures are for uploads; render targets stay RGBA8, as vitaGL draws into */
        GLenum ifmt = (usage & D3DUSAGE_RENDERTARGET) && f->ifmt == GL_BGRA ? GL_RGBA8 : f->ifmt;
#ifdef __vita__
        /* A city holds more texture than the Vita's GPU memory: a compressed
         * texture with its mip chain (a file's) keeps its levels from the
         * second down, a quarter of the size, which a 960x544 screen rarely
         * misses. Its top level is taken and dropped (gl9_upload).
         * D3D9GL_MIPSKIP=0 keeps every level; =2 also drops the second level
         * of one 512 or more across, a sixteenth of the size. Textures under
         * 128 across (D3D9GL_MIPMIN) stay whole: at 32 across, traffic up
         * close was blocks, and they are 1-3 MB a city (2026-12-22). */
        static UINT mipmin;
        if (!mipmin) mipmin = getenv("D3D9GL_MIPMIN") ? (UINT)atoi(getenv("D3D9GL_MIPMIN")) : 128;
        static int mipskip = -1;
        if (mipskip < 0) mipskip = getenv("D3D9GL_MIPSKIP") ? atoi(getenv("D3D9GL_MIPSKIP")) : 1;
        if (mipskip && f->block && !cube && levels >= 2 && w >= mipmin && h >= mipmin && !(usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DYNAMIC)))
            t->skip = mipskip >= 2 && levels >= 3 && w >= 512 && h >= 512 ? 2 : 1;
#endif
#ifdef GL_TEXTURE_MAX_LEVEL
        glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, levels - 1 - t->skip);
#endif
        /* New storage starts zeroed, as Windows gives it: the Vita's holds
         * whatever was there, and a texture drawn before the game fills it
         * (a menu's, as the screen changes) showed old glyphs for a frame. */
        size_t zn = (size_t)gl9_pitch(f, w) * gl9_rows(f, h);
        void* zero = calloc(1, zn ? zn : 1);
        for (UINT face = 0; face < t->faces; face++)
            for (UINT lv = t->skip; lv < levels; lv++) {
                gl9_surf* s = t->surfs[face * levels + lv];
                GLenum tt = cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : GL_TEXTURE_2D;
                if (f->block)
                    glCompressedTexImage2D(tt, lv - t->skip, f->ifmt, s->w, s->h, 0,
                                           gl9_pitch(f, s->w) * gl9_rows(f, s->h), zero);
                else
                    glTexImage2D(tt, lv - t->skip, ifmt, s->w, s->h, 0, f->fmt, f->type, zero);
            }
        free(zero);
        g9_perf.tex_new++;
        g9_perf.t_tex_new += gl9_ticks() - t0;
    }
    *out = t;
    return D3D_OK;
}

/* ---- vertex and index buffers ---- */
static int g_m2fast = -1;   /* b_Lock: D3D9GL_M2FAST */
static HRESULT WINAPI b_Lock(void* self, UINT off, UINT size, void** p, DWORD flags) { RBC("b_Lock");
    gl9_buf* b = (gl9_buf*)self;
    /* past the end fails, as in D3D: the shadow pass's quads (5DDD90) step
     * through a dynamic buffer and skip theirs on a failed lock; clipped, a
     * quad at the end went into the next allocation (run 265) */
    if (off > b->size || (size && off + size > b->size)) {
        static int n;
        if (n < 20 || !(n & 1023)) fprintf(stderr, "[d3d9gl] lock past the end: %u+%u of %u (%d)\n", off, size, b->size, n);
        n++;
        return D3DERR_INVALIDCALL;
    }
    if (!size) size = b->size - off;
    if (!b->locked) { b->lo = off; b->hi = off + size; }
    else { if (off < b->lo) b->lo = off; if (off + size > b->hi) b->hi = off + size; }
    if (flags & D3DLOCK_DISCARD) b->discard = 1, b->orphan = 0;
    /* A plain lock of a buffer drawn from waits, in D3D, for those draws:
     * they read the old bytes. Written through glq's unsynchronized mapping,
     * draws still queued read the new ones instead (the menus' text drawn
     * with a full-screen quad written after it: the whole font on screen). */
    /* D3D9GL_M2FAST (default 1): vitaGL's glBufferSubData on a buffer drawn
     * from in the last few frames copies the whole buffer first. A small
     * plain lock (64 KB or less) of a big dynamic buffer stays
     * unsynchronized: the game's decal ring (5E0740/5E4650: one quad, 480
     * bytes, into a 4.6 MB alpha-blended VB, about twice a frame) cost the
     * GL worker ~6 ms a frame (run 379); at worst a quad drawn in flight
     * shows its new contents a frame early. Runs 380-382, parked in Miami:
     * frames on time ~80% -> ~97%; uncapped 34.6 -> ~29.5 ms (run 384). */
    else if (!(flags & (D3DLOCK_NOOVERWRITE | D3DLOCK_READONLY)) && b->used && !b->discard) {
        if (g_m2fast < 0) g_m2fast = !getenv("D3D9GL_M2FAST") || atoi(getenv("D3D9GL_M2FAST"));
        if (g_m2fast && (b->usage & D3DUSAGE_DYNAMIC) && b->size >= (1u << 20) && size <= (64u << 10)) {}
        /* A dynamic buffer whose draws read only its start (the HUD's two
         * 300 KB sprite buffers, refilled from 0 each frame, 2-8 KB, drawn
         * from a few KB): a new store (vitaGL copies nothing) and the bytes
         * draws read, again, from mem. Old draws keep the old store. A later
         * draw past them uploads the rest first (d3d9gl_dev.c vb_reads). */
        else if (g_m2fast && (b->usage & D3DUSAGE_DYNAMIC) && b->mem && b->dw <= (128u << 10) && off + size <= (128u << 10)) {
            b->discard = 1, b->orphan = 1;
            b->lo = 0;
            if (b->hi < b->dw) b->hi = b->dw;
        }
        else b->discard = 2;
    }
    int filled = b->nlocks > 0;
    if (!(flags & D3DLOCK_READONLY)) b->locked++, b->nlocks++;
    if (!b->mem) {
        b->mem = (uint8_t*)gl9_galloc(b->size);
#ifdef __vita__
        /* freed after its first fill (b_Unlock): the contents are in GL, in
         * memory the CPU can read, and come back from there. The game locks
         * whole buffers and changes a few vertices: given zeros, the rest
         * went to GL as zeros (spikes to the origin all over Miami). */
        if (filled && b->mem && !(flags & D3DLOCK_DISCARD)) {
            GLenum target = b->o.kind == K_VB ? GL_ARRAY_BUFFER : GL_ELEMENT_ARRAY_BUFFER;
            glBindBuffer(target, b->gl);
            const uint8_t* src = (const uint8_t*)glMapBufferRange(target, 0, b->size, GL_MAP_READ_BIT);
            if ((uintptr_t)src >= 4096) memcpy(b->mem, src, b->size);
            glUnmapBuffer(target);
        }
#else
        (void)filled;
#endif
    }
    *p = b->mem + off;
    return D3D_OK;
}
static HRESULT WINAPI b_Unlock(void* self) { RBC("+b_Unlock");
    gl9_buf* b = (gl9_buf*)self;
    if (!b->locked || --b->locked) return D3D_OK;
    GLenum target = b->o.kind == K_VB ? GL_ARRAY_BUFFER : GL_ELEMENT_ARRAY_BUFFER;
    int64_t t0 = gl9_ticks();
#ifdef __vita__
    /* the bytes copied into glq's ring (or written now with GL direct) */
    if (b->discard == 1) b->valid = b->orphan ? b->hi : b->size;   /* the game's DISCARD: the rest is undefined anyway */
    b->orphan = 0;
    glq_buffer_write(target, b->gl, b->size, b->discard, b->lo, b->hi > b->lo ? b->hi - b->lo : 0, b->mem + b->lo);
    b->discard = 0, b->used = 0;
#else
    glBindBuffer(target, b->gl);
    if (b->discard == 1) glBufferData(target, b->size, NULL, GL_DYNAMIC_DRAW);
    b->discard = 0, b->used = 0;
    if (b->hi > b->lo) glBufferSubData(target, b->lo, b->hi - b->lo, b->mem + b->lo);
#endif
    g9_perf.unlocks++;
    g9_perf.unlock_bytes += b->hi - b->lo;
    g9_perf.t_unlock += gl9_ticks() - t0;
#ifdef __vita__
    /* The guest arena is the Vita's tightest memory: a static buffer, filled
     * once, lives on in GL, so its copy here goes. A later lock gets a new
     * copy and sends only the bytes it locked. */
    if (b->nlocks == 1 && !(b->usage & D3DUSAGE_DYNAMIC) && b->pool != D3DPOOL_SYSTEMMEM) {
        gl9_gfree(b->mem);
        b->mem = NULL;
    }
#endif
    return D3D_OK;
}
static HRESULT WINAPI vb_GetDesc(void* self, D3DVERTEXBUFFER_DESC* d) {
    gl9_buf* b = (gl9_buf*)self;
    memset(d, 0, sizeof *d);
    d->Format = D3DFMT_VERTEXDATA;
    d->Type = D3DRTYPE_VERTEXBUFFER;
    d->Usage = b->usage;
    d->Pool = b->pool;
    d->Size = b->size;
    d->FVF = b->fvf;
    return D3D_OK;
}
static HRESULT WINAPI ib_GetDesc(void* self, D3DINDEXBUFFER_DESC* d) {
    gl9_buf* b = (gl9_buf*)self;
    memset(d, 0, sizeof *d);
    d->Format = b->fmt;
    d->Type = D3DRTYPE_INDEXBUFFER;
    d->Usage = b->usage;
    d->Pool = b->pool;
    d->Size = b->size;
    return D3D_OK;
}
static void* const k_vb_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, o_GetDevice, o_SetPrivateData, o_GetPrivateData, o_FreePrivateData,
    o_SetPriority, o_GetPriority, o_PreLoad, o_GetType, b_Lock, b_Unlock, vb_GetDesc,
};
static void* const k_ib_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, o_GetDevice, o_SetPrivateData, o_GetPrivateData, o_FreePrivateData,
    o_SetPriority, o_GetPriority, o_PreLoad, o_GetType, b_Lock, b_Unlock, ib_GetDesc,
};

HRESULT gl9_buf_new(gl9_dev* dev, int index, UINT size, DWORD usage, DWORD fvf_or_fmt, D3DPOOL pool, gl9_buf** out) {
    if (!size) return D3DERR_INVALIDCALL;
    if (index && fvf_or_fmt != D3DFMT_INDEX16) {
        D3D9GL_LOG("32-bit index buffers are not supported\n");
        return D3DERR_INVALIDCALL;
    }
    gl9_buf* b = (gl9_buf*)gl9_new(sizeof *b, index ? K_IB : K_VB, index ? k_ib_vt : k_vb_vt, index ? GL9_N(k_ib_vt) : GL9_N(k_vb_vt), dev);
    b->size = size;
    b->usage = usage;
    b->pool = pool;
    if (index) b->fmt = (D3DFORMAT)fvf_or_fmt; else b->fvf = fvf_or_fmt;
    b->mem = (uint8_t*)gl9_galloc(size);
    b->valid = size;
    glGenBuffers(1, &b->gl);
    GLenum target = index ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
    glBindBuffer(target, b->gl);
    glBufferData(target, size, NULL, (usage & D3DUSAGE_DYNAMIC) ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
    *out = b;
    return D3D_OK;
}

/* ---- vertex declarations, shaders ---- */
static HRESULT WINAPI d_GetDeclaration(void* self, D3DVERTEXELEMENT9* el, UINT* n) {
    gl9_decl* d = (gl9_decl*)self;
    if (!n) return D3DERR_INVALIDCALL;
    if (el) memcpy(el, d->el, (d->n + 1) * sizeof *el);
    *n = d->n + 1;
    return D3D_OK;
}
static void* const k_decl_vt[] = { o_QueryInterface, o_AddRef, o_Release, o_GetDevice, d_GetDeclaration };

gl9_decl* gl9_decl_new(gl9_dev* dev, const D3DVERTEXELEMENT9* el) {
    gl9_decl* d = (gl9_decl*)gl9_new(sizeof *d, K_DECL, GL9_VT(k_decl_vt), dev);
    while (d->n < 63 && el[d->n].Stream != 0xFF) {
        const D3DVERTEXELEMENT9* e = &el[d->n];
        int loc = sm_attr_location(e->Usage, e->UsageIndex);
        d->locs |= 1u << loc;
        if (e->Type == D3DDECLTYPE_D3DCOLOR) d->bgra |= 1u << loc;
        d->el[d->n] = *e;
        d->n++;
    }
    d->el[d->n] = el[d->n];   /* D3DDECL_END */
    return d;
}

static HRESULT WINAPI sh_GetFunction(void* self, void* data, UINT* size) {
    gl9_shader* s = (gl9_shader*)self;
    if (!size) return D3DERR_INVALIDCALL;
    if (data) {
        if (*size < s->len * 4) return D3DERR_INVALIDCALL;
        memcpy(data, s->code, s->len * 4);
    }
    *size = s->len * 4;
    return D3D_OK;
}
static void* const k_vs_vt[] = { o_QueryInterface, o_AddRef, o_Release, o_GetDevice, sh_GetFunction };
static void* const k_ps_vt[] = { o_QueryInterface, o_AddRef, o_Release, o_GetDevice, sh_GetFunction };

gl9_shader* gl9_shader_new(gl9_dev* dev, int ps, const DWORD* code) {
    gl9_shader* s = (gl9_shader*)gl9_new(sizeof *s, ps ? K_PS : K_VS, ps ? k_ps_vt : k_vs_vt, ps ? GL9_N(k_ps_vt) : GL9_N(k_vs_vt), dev);
    static uint32_t next_id;
    s->id = ++next_id;
    s->len = sm_length((const uint32_t*)code);
    s->code = (uint32_t*)malloc(s->len * 4);
    memcpy(s->code, code, s->len * 4);
    s->chash = 2166136261u;
    for (uint32_t w = 0; w < s->len; w++) s->chash = (s->chash ^ s->code[w]) * 16777619u;
    s->ok = sm_translate(s->code, &s->sm);
    if (!s->ok) D3D9GL_LOG("%s %u.%u not translated: %s\n", ps ? "pixel shader" : "vertex shader",
                           (code[0] >> 8) & 0xFF, code[0] & 0xFF, s->sm.err);
    static int shown;   /* the GLSL of the first vertex shaders that index their constants */
    if (s->ok && !ps && s->sm.relc && getenv("D3D9GL_SHOW_RELC")) {   /* each one's id, the first two's source */
        D3D9GL_LOG("vertex shader %u indexes its constants\n%s\n", s->id, shown < 2 ? s->sm.src : "");
        shown++;
    }
    return s;
}

/* ---- queries ---- */
static D3DQUERYTYPE WINAPI q_GetType(void* self) { return ((gl9_query*)self)->type; }
static DWORD WINAPI q_GetDataSize(void* self) { (void)self; return sizeof(BOOL); }
static HRESULT WINAPI q_Issue(void* self, DWORD flags) { (void)self; (void)flags; return D3D_OK; }
static HRESULT WINAPI q_GetData(void* self, void* data, DWORD size, DWORD flags) {
    (void)self; (void)flags;
    if (data && size >= sizeof(BOOL)) *(BOOL*)data = TRUE;
    return S_OK;
}
static void* const k_query_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, o_GetDevice, q_GetType, q_GetDataSize, q_Issue, q_GetData,
};
/* the front thread's (d3d9gl_dev.c gl9_px_of): methods that touch no state, run as they are on any thread */
int gl9_obj_refs_fn(const void* fn) {
    return fn == (const void*)o_AddRef || fn == (const void*)o_Release || fn == (const void*)q_Issue || fn == (const void*)q_GetData
        || fn == (const void*)q_GetType || fn == (const void*)q_GetDataSize;
}
gl9_query* gl9_query_new(gl9_dev* dev, D3DQUERYTYPE type) {
    gl9_query* q = (gl9_query*)gl9_new(sizeof *q, K_QUERY, GL9_VT(k_query_vt), dev);
    q->type = type;
    return q;
}

/* ---- state blocks ---- */
static HRESULT WINAPI sb_Capture(void* self) { gl9_sb_capture((gl9_sb*)self); return D3D_OK; }
static HRESULT WINAPI sb_Apply(void* self) { gl9_sb_apply((gl9_sb*)self); return D3D_OK; }
static void* const k_sb_vt[] = { o_QueryInterface, o_AddRef, o_Release, o_GetDevice, sb_Capture, sb_Apply };
gl9_sb* gl9_sb_new(gl9_dev* dev) { return (gl9_sb*)gl9_new(sizeof(gl9_sb), K_SB, GL9_VT(k_sb_vt), dev); }

/* Record one Set call; a later one for the same target replaces it. */
void gl9_sb_add(gl9_sb* sb, int what, DWORD a, DWORD b, const void* v, int nwords, void* p) {
    gl9_sbop* op = NULL;
    for (int i = 0; i < sb->n; i++)
        if (sb->ops[i].what == what && sb->ops[i].a == a && sb->ops[i].b == b) { op = &sb->ops[i]; break; }
    if (!op) {
        if (sb->n == sb->cap) sb->ops = (gl9_sbop*)realloc(sb->ops, (sb->cap = sb->cap ? sb->cap * 2 : 32) * sizeof *op);
        op = &sb->ops[sb->n++];
        memset(op, 0, sizeof *op);
        op->what = what; op->a = a; op->b = b;
    }
    if (nwords) memcpy(op->v, v, nwords * 4);
    if (p) gl9_addref(p);
    if (op->p) gl9_release(op->p);
    op->p = p;
}

/* ---- IDirect3D9 ---- */
static const struct { UINT w, h; } k_modes[] = {
    { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 960 }, { 1280, 1024 }, { 1600, 1200 }, { 1920, 1080 },
};
#define NMODES (sizeof k_modes / sizeof k_modes[0])
/* d3d9gl_set_mode: offer only this mode (the Vita's screen, or --size on PC) */
static UINT g_mode_w, g_mode_h;
void d3d9gl_set_mode(UINT w, UINT h) { g_mode_w = w; g_mode_h = h; }
int d3d9gl_get_mode(UINT* w, UINT* h) { *w = g_mode_w; *h = g_mode_h; return g_mode_w != 0; }
static UINT mode_count(void) { return g_mode_w ? 1 : (UINT)NMODES; }

static HRESULT WINAPI d3d_RegisterSoftwareDevice(void* self, void* init) { (void)self; (void)init; return D3DERR_INVALIDCALL; }
static UINT WINAPI d3d_GetAdapterCount(void* self) { (void)self; return 1; }
static HRESULT WINAPI d3d_GetAdapterIdentifier(void* self, UINT ad, DWORD flags, D3DADAPTER_IDENTIFIER9* id) {
    (void)self; (void)flags;
    if (ad || !id) return D3DERR_INVALIDCALL;
    memset(id, 0, sizeof *id);
    strcpy(id->Driver, "d3d9gl.dll");
    strcpy(id->Description, "OpenGL (d3d9gl)");
    strcpy(id->DeviceName, "\\\\.\\DISPLAY1");
    id->DriverVersion.QuadPart = 0x0006000E000A0000ull;
    id->WHQLLevel = 1;
    return D3D_OK;
}
static int mode_format(D3DFORMAT f) { return f == D3DFMT_X8R8G8B8 || f == D3DFMT_R5G6B5; }
static UINT WINAPI d3d_GetAdapterModeCount(void* self, UINT ad, D3DFORMAT f) {
    (void)self;
    return !ad && mode_format(f) ? mode_count() : 0;
}
static HRESULT WINAPI d3d_EnumAdapterModes(void* self, UINT ad, D3DFORMAT f, UINT i, D3DDISPLAYMODE* m) {
    (void)self;
    if (ad || !mode_format(f) || i >= mode_count() || !m) return D3DERR_INVALIDCALL;
    m->Width = g_mode_w ? g_mode_w : k_modes[i].w;
    m->Height = g_mode_w ? g_mode_h : k_modes[i].h;
    m->RefreshRate = 60;
    m->Format = f;
    return D3D_OK;
}
static HRESULT WINAPI d3d_GetAdapterDisplayMode(void* self, UINT ad, D3DDISPLAYMODE* m) {
    (void)self;
    if (ad || !m) return D3DERR_INVALIDCALL;
#ifdef _WIN32
    m->Width = g_mode_w ? g_mode_w : (UINT)GetSystemMetrics(SM_CXSCREEN);
    m->Height = g_mode_w ? g_mode_h : (UINT)GetSystemMetrics(SM_CYSCREEN);
#else
    int w, h;
    glwin_client_size(&w, &h);
    m->Width = g_mode_w ? g_mode_w : (UINT)w;
    m->Height = g_mode_w ? g_mode_h : (UINT)h;
#endif
    m->RefreshRate = 60;
    m->Format = D3DFMT_X8R8G8B8;
    return D3D_OK;
}
static HRESULT WINAPI d3d_CheckDeviceType(void* self, UINT ad, D3DDEVTYPE t, D3DFORMAT disp, D3DFORMAT bb, BOOL win) {
    (void)self; (void)bb; (void)win;
    return !ad && t == D3DDEVTYPE_HAL && mode_format(disp) ? D3D_OK : D3DERR_NOTAVAILABLE;
}
static HRESULT WINAPI d3d_CheckDeviceFormat(void* self, UINT ad, D3DDEVTYPE t, D3DFORMAT afmt, DWORD usage,
                                            D3DRESOURCETYPE rt, D3DFORMAT fmt) {
    (void)self; (void)afmt;
    const gl9_format* f = gl9_format_of(fmt);
    if (ad || t != D3DDEVTYPE_HAL || !f || rt == D3DRTYPE_VOLUMETEXTURE || rt == D3DRTYPE_VOLUME) return D3DERR_NOTAVAILABLE;
    if (usage & D3DUSAGE_DEPTHSTENCIL) return f->depth && rt == D3DRTYPE_SURFACE ? D3D_OK : D3DERR_NOTAVAILABLE;
    if (f->depth) return D3DERR_NOTAVAILABLE;
    if ((usage & D3DUSAGE_RENDERTARGET) && !f->rt) return D3DERR_NOTAVAILABLE;
    if (usage & (D3DUSAGE_QUERY_VERTEXTEXTURE | D3DUSAGE_QUERY_SRGBREAD | D3DUSAGE_QUERY_SRGBWRITE |
                 D3DUSAGE_QUERY_LEGACYBUMPMAP | D3DUSAGE_DMAP)) return D3DERR_NOTAVAILABLE;
    if (usage & D3DUSAGE_AUTOGENMIPMAP) return D3DOK_NOAUTOGEN;
    return D3D_OK;
}
static HRESULT WINAPI d3d_CheckDeviceMultiSampleType(void* self, UINT ad, D3DDEVTYPE t, D3DFORMAT f, BOOL win,
                                                     D3DMULTISAMPLE_TYPE ms, DWORD* q) {
    (void)self; (void)t; (void)f; (void)win;
    if (q) *q = 1;
    return !ad && ms == D3DMULTISAMPLE_NONE ? D3D_OK : D3DERR_NOTAVAILABLE;
}
static HRESULT WINAPI d3d_CheckDepthStencilMatch(void* self, UINT ad, D3DDEVTYPE t, D3DFORMAT a, D3DFORMAT rt, D3DFORMAT ds) {
    (void)self; (void)t; (void)a; (void)rt;
    const gl9_format* f = gl9_format_of(ds);
    return !ad && f && f->depth ? D3D_OK : D3DERR_NOTAVAILABLE;
}
static HRESULT WINAPI d3d_CheckDeviceFormatConversion(void* self, UINT ad, D3DDEVTYPE t, D3DFORMAT a, D3DFORMAT b) {
    (void)self; (void)ad; (void)t; (void)a; (void)b;
    return D3DERR_NOTAVAILABLE;
}

/* A Shader Model 2.0 card of the game's time, with what our GL path does. */
static void fill_caps(D3DCAPS9* c) {
    memset(c, 0, sizeof *c);
    c->DeviceType = D3DDEVTYPE_HAL;
    c->Caps2 = D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_FULLSCREENGAMMA;
    c->Caps3 = D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD | D3DCAPS3_COPY_TO_VIDMEM | D3DCAPS3_COPY_TO_SYSTEMMEM;
    c->PresentationIntervals = D3DPRESENT_INTERVAL_IMMEDIATE | D3DPRESENT_INTERVAL_ONE;
    c->DevCaps = D3DDEVCAPS_EXECUTESYSTEMMEMORY | D3DDEVCAPS_EXECUTEVIDEOMEMORY | D3DDEVCAPS_TLVERTEXSYSTEMMEMORY |
                 D3DDEVCAPS_TLVERTEXVIDEOMEMORY | D3DDEVCAPS_TEXTUREVIDEOMEMORY | D3DDEVCAPS_DRAWPRIMTLVERTEX |
                 D3DDEVCAPS_CANRENDERAFTERFLIP | D3DDEVCAPS_TEXTURENONLOCALVIDMEM | D3DDEVCAPS_DRAWPRIMITIVES2 |
                 D3DDEVCAPS_DRAWPRIMITIVES2EX | D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_CANBLTSYSTONONLOCAL |
                 D3DDEVCAPS_HWRASTERIZATION;
    c->PrimitiveMiscCaps = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW |
                           D3DPMISCCAPS_COLORWRITEENABLE | D3DPMISCCAPS_CLIPTLVERTS | D3DPMISCCAPS_TSSARGTEMP |
                           D3DPMISCCAPS_BLENDOP | D3DPMISCCAPS_SEPARATEALPHABLEND;
    c->RasterCaps = D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_FOGVERTEX | D3DPRASTERCAPS_FOGTABLE |
                    D3DPRASTERCAPS_MIPMAPLODBIAS | D3DPRASTERCAPS_ZFOG | D3DPRASTERCAPS_SCISSORTEST |
                    D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS | D3DPRASTERCAPS_DEPTHBIAS | D3DPRASTERCAPS_ANISOTROPY;
    c->ZCmpCaps = c->AlphaCmpCaps = 0xFF;
    c->SrcBlendCaps = c->DestBlendCaps = 0x1FFF;
    c->ShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB | D3DPSHADECAPS_ALPHAGOURAUDBLEND |
                   D3DPSHADECAPS_FOGGOURAUD;
    c->TextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA | D3DPTEXTURECAPS_PROJECTED |
                     D3DPTEXTURECAPS_CUBEMAP | D3DPTEXTURECAPS_MIPMAP | D3DPTEXTURECAPS_MIPCUBEMAP;
    c->TextureFilterCaps = c->CubeTextureFilterCaps =
        D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MINFANISOTROPIC |
        D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR | D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
    c->TextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR | D3DPTADDRESSCAPS_CLAMP |
                            D3DPTADDRESSCAPS_INDEPENDENTUV;
    c->LineCaps = D3DLINECAPS_TEXTURE | D3DLINECAPS_ZTEST | D3DLINECAPS_BLEND | D3DLINECAPS_ALPHACMP | D3DLINECAPS_FOG;
    c->MaxTextureWidth = c->MaxTextureHeight = 4096;
    c->MaxTextureRepeat = 8192;
    c->MaxTextureAspectRatio = 4096;
    c->MaxAnisotropy = 16;
    c->MaxVertexW = 1e10f;
    c->GuardBandLeft = c->GuardBandTop = -8192.0f;
    c->GuardBandRight = c->GuardBandBottom = 8192.0f;
    c->StencilCaps = 0x1FF;
    c->FVFCaps = 8;
    c->TextureOpCaps = 0x03FFFFFF;
    c->MaxTextureBlendStages = 8;
    c->MaxSimultaneousTextures = 8;
    c->VertexProcessingCaps = D3DVTXPCAPS_TEXGEN | D3DVTXPCAPS_MATERIALSOURCE7 | D3DVTXPCAPS_DIRECTIONALLIGHTS |
                              D3DVTXPCAPS_POSITIONALLIGHTS | D3DVTXPCAPS_LOCALVIEWER;
    c->MaxActiveLights = 8;
    c->MaxVertexBlendMatrices = 4;
    c->MaxPointSize = 64.0f;
    c->MaxPrimitiveCount = 0xFFFFF;
    c->MaxVertexIndex = 0xFFFF;
    c->MaxStreams = 16;
    c->MaxStreamStride = 255;
    c->VertexShaderVersion = D3DVS_VERSION(2, 0);
    c->MaxVertexShaderConst = 256;
    c->PixelShaderVersion = D3DPS_VERSION(2, 0);
    c->PixelShader1xMaxValue = 8.0f;
    c->DevCaps2 = D3DDEVCAPS2_STREAMOFFSET;
    c->NumberOfAdaptersInGroup = 1;
    c->DeclTypes = D3DDTCAPS_UBYTE4 | D3DDTCAPS_UBYTE4N | D3DDTCAPS_SHORT2N | D3DDTCAPS_SHORT4N;
    c->NumSimultaneousRTs = 1;
    c->StretchRectFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                               D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
    c->VS20Caps.NumTemps = 12;
    c->VS20Caps.StaticFlowControlDepth = 1;
    c->PS20Caps.NumTemps = 12;
    c->PS20Caps.NumInstructionSlots = 96;
    c->MaxVShaderInstructionsExecuted = 65535;
    c->MaxPShaderInstructionsExecuted = 96;
}
static HRESULT WINAPI d3d_GetDeviceCaps(void* self, UINT ad, D3DDEVTYPE t, D3DCAPS9* c) {
    (void)self;
    if (ad || t != D3DDEVTYPE_HAL || !c) return D3DERR_INVALIDCALL;
    fill_caps(c);
    return D3D_OK;
}
void gl9_fill_caps(D3DCAPS9* c) { fill_caps(c); }
static HMONITOR WINAPI d3d_GetAdapterMonitor(void* self, UINT ad) {
    (void)self; (void)ad;
#ifdef _WIN32
    POINT p = { 0, 0 };
    return MonitorFromPoint(p, MONITOR_DEFAULTTOPRIMARY);
#else
    return 1;
#endif
}
static HRESULT WINAPI d3d_CreateDevice(void* self, UINT ad, D3DDEVTYPE t, HWND wnd, DWORD flags,
                                       D3DPRESENT_PARAMETERS* pp, void** out) {
    if (ad || t != D3DDEVTYPE_HAL || !pp || !out) return D3DERR_INVALIDCALL;
    return gl9_device_new((gl9_d3d*)self, wnd, flags, pp, (gl9_dev**)out);
}

static void* const k_d3d_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, d3d_RegisterSoftwareDevice, d3d_GetAdapterCount,
    d3d_GetAdapterIdentifier, d3d_GetAdapterModeCount, d3d_EnumAdapterModes, d3d_GetAdapterDisplayMode,
    d3d_CheckDeviceType, d3d_CheckDeviceFormat, d3d_CheckDeviceMultiSampleType, d3d_CheckDepthStencilMatch,
    d3d_CheckDeviceFormatConversion, d3d_GetDeviceCaps, d3d_GetAdapterMonitor, d3d_CreateDevice,
};

/* Methods safe to call without the host's machine lock handoff
 * (native32_add_direct): all but the ones that touch the window, where
 * Windows can call the game's window procedure: IDirect3D9 (CreateDevice) and
 * the device's Present and Reset (gl9_dev_each_method). */
void d3d9gl_each_method(void (*add)(const void* fn)) {
    static void* const* const vts[] = { k_surf_vt, k_tex_vt, k_cube_vt, k_vb_vt, k_ib_vt, k_decl_vt, k_vs_vt,
                                        k_ps_vt, k_query_vt, k_sb_vt };
    static const size_t ns[] = { sizeof k_surf_vt, sizeof k_tex_vt, sizeof k_cube_vt, sizeof k_vb_vt,
                                 sizeof k_ib_vt, sizeof k_decl_vt, sizeof k_vs_vt, sizeof k_ps_vt,
                                 sizeof k_query_vt, sizeof k_sb_vt };
    for (size_t v = 0; v < sizeof vts / sizeof vts[0]; v++)
        for (size_t i = 0; i < ns[v] / sizeof(void*); i++) add(vts[v][i]);
    gl9_dev_each_method(add);
}

gl9_d3d* gl9_d3d_new(void) { return (gl9_d3d*)gl9_new(sizeof(gl9_d3d), K_D3D9, GL9_VT(k_d3d_vt), NULL); }

void* d3d9gl_create(UINT sdk) {
    (void)sdk;
    return gl9_d3d_new();
}

/* ---- the hash map ---- */
static uint32_t key_hash(const uint32_t k[8]) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 8; i++) h = (h ^ k[i]) * 16777619u;
    return h ^ (h >> 15);
}
void* gl9_map_get(gl9_map* m, const uint32_t k[8]) {
    if (!m->cap) return NULL;
    for (uint32_t i = key_hash(k) & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
        if (!m->e[i].v) return NULL;
        if (!memcmp(m->e[i].k, k, 32)) return m->e[i].v;
    }
}
void gl9_map_put(gl9_map* m, const uint32_t k[8], void* v) {
    if ((m->n + 1) * 2 > m->cap) {
        gl9_map old = *m;
        m->cap = m->cap ? m->cap * 2 : 64;
        m->e = (gl9_ent*)calloc(m->cap, sizeof *m->e);
        m->n = 0;
        for (uint32_t i = 0; i < old.cap; i++) if (old.e[i].v) gl9_map_put(m, old.e[i].k, old.e[i].v);
        free(old.e);
    }
    uint32_t i = key_hash(k) & (m->cap - 1);
    while (m->e[i].v && memcmp(m->e[i].k, k, 32)) i = (i + 1) & (m->cap - 1);
    if (!m->e[i].v) m->n++;
    memcpy(m->e[i].k, k, 32);
    m->e[i].v = v;
}

/* ---- guest calling signatures ---- */
#define D3D9GL_SIGS_OBJ
#include "d3d9gl_sigs.inc"
const char* gl9_sig_of(const void* fn) {
    for (const gl9_sig* s = k_sigs_obj; s->fn; s++)
        if (s->fn == fn) return s->sig;
    return gl9_sig_dev(fn);
}

#ifdef D3D9GL_RBCOUNT   /* TEMP (strip): rbcount.h */
#include <stdio.h>
static const char* g_rbn[128];
static unsigned g_rbc[128];
static int g_rbk;
int drv_on_rthread(void);
int gl9_rbreg(const char* name) {
    for (int i = 0; i < g_rbk; i++) if (g_rbn[i] == name) return i;
    if (g_rbk == 128) return 127;
    g_rbn[g_rbk] = name;
    return g_rbk++;
}
void gl9_rbhit(int k) { if (drv_on_rthread()) g_rbc[k]++; }
/* every 300 frames, from rthread.c: a frame's average count of each */
void gl9_rbdump(void) {
    unsigned set = 0, get = 0;
    for (int i = 0; i < g_rbk; i++) *(g_rbn[i][0] == '+' ? &set : &get) += g_rbc[i];
    fprintf(stderr, "[rb] TEMP a frame on the render thread: %.1f calls, %.1f hand data back:", set / 300.0, get / 300.0);
    for (int i = 0; i < g_rbk; i++)
        if (g_rbc[i] >= 30) fprintf(stderr, " %s %.1f", g_rbn[i], g_rbc[i] / 300.0);
    fputc(10, stderr);
    memset(g_rbc, 0, sizeof g_rbc);
}
#endif
