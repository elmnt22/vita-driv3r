/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* ff.c - GLSL for draws without shaders: Direct3D's fixed-function pipeline,
 * the part Driv3r uses (transform, no lighting; texture stage cascade). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d9gl_int.h"

/* vertex: position through World*View*Projection, colors and texcoords through */
char* gl9_ff_vs(uint32_t locs) {
    sm_buf o = { 0 };
    sm_printf(&o, SM_VARYINGS
                  "uniform mat4 u_wvp;\nuniform vec4 u_posfix;\n");
    for (int l = 0; l < 16; l++) if ((locs >> l) & 1) sm_printf(&o, "attribute vec4 in%d;\n", l);
    sm_printf(&o, "void main() {\n  vec4 p = u_wvp * vec4(in0.xyz, 1.0);\n"
                  "  gl_Position = p;\n  gl_Position.xy += u_posfix.xy * p.w;\n  gl_Position.y *= u_posfix.z;\n"
                  "  gl_Position.z = p.z * 2.0 - p.w;\n");
    for (int k = 0; k < 2; k++) {
        int l = 4 + k;
        if ((locs >> l) & 1)
            sm_printf(&o, "#ifdef BGRA%d\n  v_c%d = in%d.zyxw;\n#else\n  v_c%d = in%d;\n#endif\n", l, k, l, k, l);
        else
            sm_printf(&o, "  v_c%d = vec4(%s);\n", k, k ? "0.0" : "1.0");
    }
    for (int t = 0; t < 8; t++) {
        if ((locs >> (8 + t)) & 1) sm_printf(&o, "  v_t%d = in%d;\n", t, 8 + t);
        else sm_printf(&o, "  v_t%d = vec4(0.0, 0.0, 0.0, 1.0);\n", t);
    }
    sm_printf(&o, "  v_fog = %s;\n}\n", (locs >> 5) & 1 ? "v_c1.a" : "1.0");
    return o.p;
}

/* key: w[i] for stage i < 4 = colorop | carg1 << 5 | carg2 << 10 | alphaop << 15 |
 * aarg1 << 20 | aarg2 << 25 | result-in-temp << 30; w[4] = texcoord index per
 * stage (3 bits each); w[5] = specular enable. Arguments packed to 5 bits. */
static uint32_t arg5(DWORD a) { return (a & 7) | ((a >> 4) & 3) << 3; }
static int uses_tex(DWORD op, uint32_t a1, uint32_t a2) {
    return op != D3DTOP_DISABLE && ((a1 & 7) == D3DTA_TEXTURE || (a2 & 7) == D3DTA_TEXTURE ||
                                    op == D3DTOP_BLENDTEXTUREALPHA || op == D3DTOP_BLENDTEXTUREALPHAPM);
}

void gl9_ff_ps_key(gl9_dev* dev, gl9_ffkey* k, uint32_t* samplers) {
    memset(k, 0, sizeof *k);
    *samplers = 0;
    for (int i = 0; i < 4; i++) {
        const DWORD* t = dev->tss[i];
        DWORD cop = t[D3DTSS_COLOROP], aop = t[D3DTSS_ALPHAOP];
        if (cop == D3DTOP_DISABLE) break;
        if (aop == D3DTOP_DISABLE) aop = D3DTOP_SELECTARG2, k->w[6] |= 1u << i;   /* alpha: current, below */
        uint32_t ca1 = arg5(t[D3DTSS_COLORARG1]), ca2 = arg5(t[D3DTSS_COLORARG2]);
        uint32_t aa1 = arg5(t[D3DTSS_ALPHAARG1]), aa2 = arg5(t[D3DTSS_ALPHAARG2]);
        if ((k->w[6] >> i) & 1) aa2 = D3DTA_CURRENT;
        k->w[i] = (cop & 31) | ca1 << 5 | ca2 << 10 | (aop & 31) << 15 | aa1 << 20 | aa2 << 25 |
                  (uint32_t)(t[D3DTSS_RESULTARG] == D3DTA_TEMP) << 30;
        k->w[4] |= (t[D3DTSS_TEXCOORDINDEX] & 7) << (3 * i);
        if (uses_tex(cop, ca1, ca2) || uses_tex(aop, aa1, aa2)) *samplers |= 1u << i;
    }
    k->w[5] = dev->rs[D3DRS_SPECULARENABLE] != 0;
}

static void arg_expr(uint32_t a, char* out) {
    static const char* const base[8] = { "v_c0", "cur", "tex", "u_tfactor", "v_c1", "temp", "u_tfactor", "cur" };
    char x[64];
    if (a & 0x10) sprintf(x, "%s.aaaa", base[a & 7]);   /* ALPHAREPLICATE */
    else strcpy(x, base[a & 7]);
    if (a & 0x08) sprintf(out, "(1.0 - %s)", x);        /* COMPLEMENT */
    else strcpy(out, x);
}

static void op_expr(DWORD op, const char* a, const char* b, char* out) {
    switch (op) {
    case D3DTOP_SELECTARG1: strcpy(out, a); return;
    case D3DTOP_SELECTARG2: strcpy(out, b); return;
    case D3DTOP_MODULATE: sprintf(out, "(%s * %s)", a, b); return;
    case D3DTOP_MODULATE2X: sprintf(out, "(%s * %s * 2.0)", a, b); return;
    case D3DTOP_MODULATE4X: sprintf(out, "(%s * %s * 4.0)", a, b); return;
    case D3DTOP_ADD: sprintf(out, "(%s + %s)", a, b); return;
    case D3DTOP_ADDSIGNED: sprintf(out, "(%s + %s - 0.5)", a, b); return;
    case D3DTOP_ADDSIGNED2X: sprintf(out, "((%s + %s - 0.5) * 2.0)", a, b); return;
    case D3DTOP_SUBTRACT: sprintf(out, "(%s - %s)", a, b); return;
    case D3DTOP_ADDSMOOTH: sprintf(out, "(%s + %s - %s * %s)", a, b, a, b); return;
    case D3DTOP_BLENDDIFFUSEALPHA: sprintf(out, "mix(%s, %s, v_c0.a)", b, a); return;
    case D3DTOP_BLENDTEXTUREALPHA: sprintf(out, "mix(%s, %s, tex.a)", b, a); return;
    case D3DTOP_BLENDFACTORALPHA: sprintf(out, "mix(%s, %s, u_tfactor.a)", b, a); return;
    case D3DTOP_BLENDTEXTUREALPHAPM: sprintf(out, "(%s + %s * (1.0 - tex.a))", a, b); return;
    case D3DTOP_BLENDCURRENTALPHA: sprintf(out, "mix(%s, %s, cur.a)", b, a); return;
    case D3DTOP_DOTPRODUCT3: sprintf(out, "vec4(dot((%s).rgb - 0.5, (%s).rgb - 0.5) * 4.0)", a, b); return;
    }
    D3D9GL_TODO("texture stage operation (see ff.c)");
    sprintf(out, "(%s * %s)", a, b);
}

char* gl9_ff_ps(const gl9_ffkey* k) {
    sm_buf o = { 0 };
    sm_printf(&o, SM_VARYINGS
                  "uniform vec4 u_tfactor;\nuniform vec4 u_fogcolor;\nuniform vec4 u_aref;\nuniform vec4 u_vclip;\n");
    for (int i = 0; i < 4 && k->w[i]; i++) {
        uint32_t w = k->w[i];
        if (!uses_tex(w & 31, (w >> 5) & 31, (w >> 10) & 31) && !uses_tex((w >> 15) & 31, (w >> 20) & 31, (w >> 25) & 31))
            continue;
        sm_printf(&o, "#ifdef CUBE%d\nuniform samplerCube s%d;\n#define TEX%d(c) textureCube(s%d, (c).xyz)\n"
                      "#else\nuniform sampler2D s%d;\n#define TEX%d(c) texture2D(s%d, (c).xy)\n#endif\n",
                  i, i, i, i, i, i, i);
    }
    sm_printf(&o, "void main() {\n  vec4 cur = v_c0;\n  vec4 temp = vec4(0.0);\n  vec4 tex = vec4(1.0);\n");
    for (int i = 0; i < 4 && k->w[i]; i++) {
        uint32_t w = k->w[i];
        char a1[64], a2[64], c[400], a[400];
        if (uses_tex(w & 31, (w >> 5) & 31, (w >> 10) & 31) || uses_tex((w >> 15) & 31, (w >> 20) & 31, (w >> 25) & 31))
            sm_printf(&o, "  tex = TEX%d(v_t%u);\n", i, (k->w[4] >> (3 * i)) & 7);
        arg_expr((w >> 5) & 31, a1);
        arg_expr((w >> 10) & 31, a2);
        op_expr(w & 31, a1, a2, c);
        arg_expr((w >> 20) & 31, a1);
        arg_expr((w >> 25) & 31, a2);
        op_expr((w >> 15) & 31, a1, a2, a);
        sm_printf(&o, "  %s = clamp(vec4((%s).rgb, (%s).a), 0.0, 1.0);\n", (w >> 30) & 1 ? "temp" : "cur", c, a);
    }
    if (k->w[5]) sm_printf(&o, "  cur.rgb = clamp(cur.rgb + v_c1.rgb, 0.0, 1.0);\n");
    sm_printf(&o, "  vec4 outc = cur;\n");
    sm_ps_tail(&o);
    sm_printf(&o, "}\n");
    return o.p;
}
