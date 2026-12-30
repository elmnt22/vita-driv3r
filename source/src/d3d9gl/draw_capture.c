/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3d9gl_int.h"
#include "draw_capture.h"
#ifndef MAX_PATH
#define MAX_PATH 260
#endif

/* D3D9GL_CAPTURE=FRAME:DIR records up to 64 distinct material draws.
 * D3D9GL_DUMP_PS optionally restricts the pixel shader hashes. */
void gl9_capture_draw(gl9_dev* dev, D3DPRIMITIVETYPE prim, INT base,
                      UINT minv, UINT nv, UINT start, UINT count) {
    static int initialized, from, n;
    static char dir[MAX_PATH];
    static uint32_t seen[64];
    if (!initialized) {
        const char* e = getenv("D3D9GL_CAPTURE");
        initialized = 1;
        from = -1;
        if (e && sscanf(e, "%d:%259[^\n]", &from, dir) != 2) from = -1;
    }
    if (from < 0 || dev->frames < from || n == 64 || !dev->vs || !dev->ps || !dev->decl || !dev->ib) return;
    uint32_t hash = 2166136261u;
    for (UINT i = 0; i < dev->ps->len * 4; ++i) hash = (hash ^ ((BYTE*)dev->ps->code)[i]) * 16777619u;
    char hex[16];
    snprintf(hex, sizeof hex, "%08X", hash);
    const char* only = getenv("D3D9GL_DUMP_PS");
    if (only && !strstr(only, hex)) return;
    uint32_t key = hash;
    for (int s = 0; s < 16; ++s) key = (key ^ (uint32_t)(uintptr_t)dev->tex[s]) * 16777619u;
    for (int i = 0; i < n; ++i) if (seen[i] == key) return;

    draw_capture c = {0};
    c.magic = DRAW_CAPTURE_MAGIC; c.version = 1;
    c.width = dev->rt->w; c.height = dev->rt->h; c.ps_hash = hash;
    c.primitive = prim; c.base = base; c.min_vertex = minv; c.num_vertices = nv; c.start = start; c.count = count;
    c.viewport = dev->vp; c.scissor = dev->scissor;
    memcpy(c.rs, dev->rs, sizeof c.rs); memcpy(c.ss, dev->ss, sizeof c.ss);
    memcpy(c.vc, dev->vsc, sizeof c.vc); memcpy(c.pc, dev->psc, sizeof c.pc);
    memcpy(c.decl, dev->decl->el, sizeof c.decl);
    c.vs_words = dev->vs->len; c.ps_words = dev->ps->len;
    for (int s = 0; s < 16; ++s) {
        if (dev->st[s].vb) {
            c.stream[s].size = dev->st[s].vb->size;
            c.stream[s].offset = dev->st[s].off; c.stream[s].stride = dev->st[s].stride;
        }
        gl9_tex* t = dev->tex[s];
        if (!t || !(dev->ps->sm.samplers & (1u << s))) continue;
        /* Render-target textures require a GPU readback, outside this format. */
        for (UINT j = 0; j < t->faces * t->levels; ++j) if (!t->surfs[j]->mem) return;
        c.texture[s].width = t->w; c.texture[s].height = t->h;
        c.texture[s].levels = t->levels; c.texture[s].faces = t->faces;
        c.texture[s].format = t->fmt; c.texture[s].lod = t->lod;
    }
    c.index_size = dev->ib->size; c.index_format = dev->ib->fmt;
    char path[MAX_PATH + 64];
    snprintf(path, sizeof path, "%s/draw_%02d_%08X.d9c", dir, n, hash);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    seen[n++] = key;
    fwrite(&c, sizeof c, 1, f);
    fwrite(dev->vs->code, 4, c.vs_words, f); fwrite(dev->ps->code, 4, c.ps_words, f);
    for (int s = 0; s < 16; ++s) if (c.stream[s].size) fwrite(dev->st[s].vb->mem, 1, c.stream[s].size, f);
    fwrite(dev->ib->mem, 1, c.index_size, f);
    for (int s = 0; s < 16; ++s) {
        gl9_tex* t = dev->tex[s];
        if (!c.texture[s].width) continue;
        for (UINT j = 0; j < t->faces * t->levels; ++j) {
            gl9_surf* sf = t->surfs[j];
            DWORD shape[2] = {gl9_pitch(t->f, sf->w), gl9_rows(t->f, sf->h)};
            fwrite(shape, sizeof shape, 1, f); fwrite(sf->mem, shape[0], shape[1], f);
        }
    }
    if (ferror(f)) D3D9GL_LOG("capture write failed: %s\n", path);
    fclose(f);
    D3D9GL_LOG("captured %s\n", path);
}
