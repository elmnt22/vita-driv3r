/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* Local diagnostic format, version 1. All fields are 32-bit Windows D3D9
 * types. Followed by VS/PS bytecode, 16 stream byte arrays, index data,
 * then each used texture's faces/mips (row pitch, row count, byte array).
 * Captures contain CPU resource copies; they do not capture earlier draws. */
#pragma once
#ifdef _WIN32
#include <d3d9.h>
#else
#include "d3d9_portable.h"
#endif

typedef struct {
    DWORD magic, version, width, height, ps_hash;
    DWORD primitive, base, min_vertex, num_vertices, start, count;
    D3DVIEWPORT9 viewport;
    RECT scissor;
    DWORD rs[256], ss[16][14];
    float vc[256][4], pc[32][4];
    D3DVERTEXELEMENT9 decl[64];
    DWORD vs_words, ps_words;
    struct { DWORD size, offset, stride; } stream[16];
    DWORD index_size, index_format;
    struct { DWORD width, height, levels, faces, format, lod; } texture[16];
} draw_capture;

#define DRAW_CAPTURE_MAGIC 0x31433944u
