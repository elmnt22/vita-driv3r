/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* shader.h - Direct3D 9 shader bytecode (vs/ps 1.x and 2.0) to GLSL 1.20.
 *
 * The GLSL interface, shared with the fixed-function generator (ff.c) and
 * the device (device.c):
 *   vertex   attribute vec4 in<L>   L = shader input register (fixed function:
 *                                  sm_attr_location(usage, index))
 *            uniform vec4 vc[256]   uniform vec4 u_posfix
 *   varyings v_c0 v_c1 (colors), v_t0..v_t7 (texcoords), v_fog
 *   pixel    uniform vec4 pc[32], sampler s<N>, u_fogcolor, u_aref
 * Variants are chosen with #defines put in front of the source:
 *   vertex   BGRA<L>   attribute L holds D3DCOLOR bytes (swizzle them)
 *   pixel    CUBE<N>   sampler N is a cube map (ps 1.x, where no dcl says)
 *            FOG       blend toward u_fogcolor by v_fog
 *            ATEST <D3DCMPFUNC>  alpha test against u_aref
 */
#pragma once
#include <stdint.h>

typedef struct {
    int ps, major, minor;
    char* src;               /* GLSL after the #version and variant lines; malloc'd */
    uint32_t attrs;          /* vs: attribute locations read */
    int input_semantic[16];  /* vs: (usage | index << 8) by input register, -1 if absent */
    int nconst;              /* constant registers to upload (vc or pc) */
    int relc;                /* reads constants through the address register */
    uint32_t samplers;       /* ps: samplers read */
    uint32_t cube;           /* ps 2.0: samplers declared as cube maps */
    char err[160];           /* why translation failed */
} sm_shader;

int  sm_attr_location(int usage, int index);
int  sm_shader_attr_location(const sm_shader* s, int usage, int index);
int  sm_translate(const uint32_t* code, sm_shader* out);   /* 1 on success */
void sm_free(sm_shader* s);
uint32_t sm_length(const uint32_t* code);                    /* in tokens, through END */

/* growable text, also used by ff.c */
typedef struct { char* p; int n, cap; } sm_buf;
void sm_printf(sm_buf* b, const char* fmt, ...);

/* the varyings from vertex to pixel shader, one name per declaration:
 * vitaGL's GLSL translator reads only the first name of a list */
#define SM_VARYINGS \
    "varying vec4 v_c0;\nvarying vec4 v_c1;\n" \
    "varying vec4 v_t0;\nvarying vec4 v_t1;\nvarying vec4 v_t2;\nvarying vec4 v_t3;\n" \
    "varying vec4 v_t4;\nvarying vec4 v_t5;\nvarying vec4 v_t6;\nvarying vec4 v_t7;\n" \
    "varying float v_fog;\n"

void sm_ps_tail(sm_buf* o);   /* fog, alpha test and gl_FragColor, from a vec4 outc */
