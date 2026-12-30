/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* shader.c - Direct3D 9 shader bytecode (vs/ps 1.x and 2.0) to GLSL 1.20.
 * See shader.h for the GLSL interface. Semantics follow the D3D9 shader
 * reference; Wine's GLSL backend and ToGL's dx9asmtogl2 (ref/ToGL) were the
 * cross-checks for the corner cases (vs 1.1 address register, cnd, co-issue). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader.h"

void sm_printf(sm_buf* b, const char* fmt, ...) {
    va_list ap;
    for (;;) {
        int room = b->cap - b->n;
        va_start(ap, fmt);
        int k = room > 0 ? vsnprintf(b->p + b->n, room, fmt, ap) : -1;
        va_end(ap);
        if (k >= 0 && k < room) { b->n += k; return; }
        b->cap = b->cap ? b->cap * 2 : 4096;
        if (k >= b->cap) b->cap = k + 4096;
        b->p = (char*)realloc(b->p, b->cap);
    }
}

/* Fixed-function inputs use the generator's conventional locations. */
int sm_attr_location(int usage, int index) {
    switch (usage) {
    case 0: case 9: return index ? 7 : 0;   /* POSITION, POSITIONT */
    case 1: return 1;                        /* BLENDWEIGHT */
    case 2: return 2;                        /* BLENDINDICES */
    case 3: return 3;                        /* NORMAL */
    case 10: return 4 + (index & 1);         /* COLOR0/1 */
    case 6: return 6;                        /* TANGENT */
    case 5: return 8 + (index & 7);          /* TEXCOORD0..7 */
    default: return 7;                       /* PSIZE, BINORMAL, FOG, DEPTH, SAMPLE */
    }
}

/* Programmable inputs use the shader's register numbers. A semantic includes
 * its index: car deformation uses NORMAL0 and NORMAL1 simultaneously. */
int sm_shader_attr_location(const sm_shader* s, int usage, int index) {
    int semantic = usage | (index << 8);
    for (int i = 0; i < 16; ++i)
        if (s->input_semantic[i] == semantic) return i;
    return -1;
}

uint32_t sm_length(const uint32_t* code) {
    uint32_t n = 1;
    while (code[n] != 0x0000FFFFu) {
        if ((code[n] & 0xFFFF) == 0xFFFE) n += (code[n] >> 16) & 0x7FFF;
        n++;
    }
    return n + 1;
}

enum { R_TEMP = 0, R_INPUT = 1, R_CONST = 2, R_ADDR = 3, R_TEXTURE = 3, R_RASTOUT = 4, R_ATTROUT = 5,
       R_TEXCRDOUT = 6, R_COLOROUT = 8, R_DEPTHOUT = 9, R_SAMPLER = 10 };

typedef struct {
    int type, num, mask, mod, shift, rel, relcomp;
    uint32_t swz;
} reg_t;

typedef struct {
    sm_shader* sh;
    sm_buf body;
    int ps, major, minor, t_local;   /* t_local: ps 1.1-1.3, where tN is a register set by tex */
    uint32_t rmask, tmask, omask;
    int inloc[16];
    uint8_t cdef[256];
    float cval[256][4];
    int maxc, relc, depth_out, tmp;
} ctx_t;

static void fail(ctx_t* c, const char* fmt, ...) {
    if (c->sh->err[0]) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->sh->err, sizeof c->sh->err, fmt, ap);
    va_end(ap);
}

static void fmtf(char* out, float f) {
    if (f != f) f = 0;
    if (f > 3.0e38f) f = 3.0e38f;
    if (f < -3.0e38f) f = -3.0e38f;
    sprintf(out, "%.9g", f);
    if (!strpbrk(out, ".e")) strcat(out, ".0");
}

static reg_t parse_reg(ctx_t* c, const uint32_t* t, int* used, int dst) {
    reg_t r;
    memset(&r, 0, sizeof r);
    uint32_t k = t[0];
    r.type = ((k >> 28) & 7) | ((k >> 8) & 0x18);
    r.num = k & 0x7FF;
    if (dst) { r.mask = (k >> 16) & 0xF; r.mod = (k >> 20) & 0xF; r.shift = (k >> 24) & 0xF; }
    else { r.swz = (k >> 16) & 0xFF; r.mod = (k >> 24) & 0xF; }
    r.rel = (k >> 13) & 1;
    *used = 1;
    if (r.rel && c->major >= 2) { r.relcomp = (t[1] >> 16) & 3; *used = 2; }
    return r;
}

static void regname(ctx_t* c, const reg_t* r, int k, char* out) {
    int n = r->num + k;
    switch (r->type) {
    case R_TEMP:
        c->rmask |= 1u << (n & 31);
        sprintf(out, "r%d", n);
        return;
    case R_INPUT:
        if (c->ps) sprintf(out, "v_c%d", n & 1);
        else sprintf(out, "iv%d", n & 15);
        return;
    case R_CONST:
        if (r->rel) {
            c->relc = 1;
            sprintf(out, "%s[int(ar.%c) + %d]", c->ps ? "pc" : "vc", "xyzw"[r->relcomp], n);
        } else if (n < 256 && c->cdef[n]) {
            sprintf(out, "cd%d", n);
        } else {
            if (n + 1 > c->maxc) c->maxc = n + 1;
            sprintf(out, "%s[%d]", c->ps ? "pc" : "vc", n);
        }
        return;
    case R_ADDR:   /* R_TEXTURE in a pixel shader */
        if (!c->ps) strcpy(out, "ar");
        else if (c->t_local) { c->tmask |= 1u << (n & 7); sprintf(out, "t%d", n & 7); }
        else sprintf(out, "v_t%d", n & 7);
        return;
    case R_RASTOUT: strcpy(out, n == 0 ? "o_pos" : n == 1 ? "o_fog" : "o_pts"); return;
    case R_ATTROUT: sprintf(out, "o_d%d", n & 1); return;
    case R_TEXCRDOUT: sprintf(out, "o_t%d", n & 7); return;
    case R_COLOROUT: c->omask |= 1u << (n & 3); sprintf(out, "oc%d", n & 3); return;
    case R_DEPTHOUT: c->depth_out = 1; strcpy(out, "odepth"); return;
    case R_SAMPLER: sprintf(out, "s%d", n); return;
    }
    fail(c, "register type %d", r->type);
    strcpy(out, "r0");
}

static void src_expr(ctx_t* c, const reg_t* r, int k, char* out) {
    char base[64], x[112];
    regname(c, r, k, base);
    if (r->swz != 0xE4)
        sprintf(x, "%s.%c%c%c%c", base, "xyzw"[r->swz & 3], "xyzw"[(r->swz >> 2) & 3],
                "xyzw"[(r->swz >> 4) & 3], "xyzw"[(r->swz >> 6) & 3]);
    else
        strcpy(x, base);
    switch (r->mod) {
    case 0: strcpy(out, x); return;
    case 1: sprintf(out, "(-%s)", x); return;
    case 2: sprintf(out, "(%s - 0.5)", x); return;                 /* bias */
    case 3: sprintf(out, "(0.5 - %s)", x); return;
    case 4: sprintf(out, "(%s * 2.0 - 1.0)", x); return;           /* sign (_bx2) */
    case 5: sprintf(out, "(1.0 - %s * 2.0)", x); return;
    case 6: sprintf(out, "(1.0 - %s)", x); return;                 /* complement */
    case 7: sprintf(out, "(%s * 2.0)", x); return;                 /* x2 */
    case 8: sprintf(out, "(%s * -2.0)", x); return;
    case 9: sprintf(out, "(%s / %s.z)", x, base); return;          /* dz */
    case 10: sprintf(out, "(%s / %s.w)", x, base); return;         /* dw */
    case 11: sprintf(out, "abs(%s)", x); return;
    case 12: sprintf(out, "(-abs(%s))", x); return;
    }
    fail(c, "source modifier %d", r->mod);
    strcpy(out, x);
}

/* The one component a scalar instruction reads: the replicated one, else w. */
static void src_scalar(ctx_t* c, const reg_t* r, char* out) {
    reg_t s = *r;
    int a = r->swz & 3;
    int rep = ((r->swz >> 2) & 3) == a && ((r->swz >> 4) & 3) == a && ((r->swz >> 6) & 3) == a;
    int comp = rep ? a : (r->swz >> 6) & 3;
    s.swz = comp * 0x55u;
    char e[160];
    src_expr(c, &s, 0, e);
    sprintf(out, "(%s).x", e);
}

static const char* maskstr(int m, char* buf) {
    int n = 0;
    buf[n++] = '.';
    for (int i = 0; i < 4; i++) if (m & (1 << i)) buf[n++] = "xyzw"[i];
    buf[n] = 0;
    return buf;
}

/* ps 1.x texture lookups go through TEX<N>, defined per sampler type. */
static void tex_lookup(ctx_t* c, int smp, const char* coord, char* out, int proj, int bias) {
    c->sh->samplers |= 1u << smp;
    if (c->major >= 2) {
        int cube = (c->sh->cube >> smp) & 1;
        if (cube) sprintf(out, "textureCube(s%d, (%s).xyz)", smp, coord);
        else if (proj) sprintf(out, "texture2DProj(s%d, %s)", smp, coord);
        else if (bias) sprintf(out, "texture2D(s%d, (%s).xy, (%s).w)", smp, coord, coord);
        else sprintf(out, "texture2D(s%d, (%s).xy)", smp, coord);
    } else {
        sprintf(out, "TEX%d(%s)", smp, coord);
    }
}

typedef struct { int op, coissue, ctrl, n; reg_t p[6]; } inst_t;

static void assign(ctx_t* c, const reg_t* d, const char* tmp) {
    char dn[64], m[8];
    regname(c, d, 0, dn);
    sm_printf(&c->body, "  %s%s = %s%s;\n", dn, maskstr(d->mask, m), tmp, m);
}

/* One instruction; the result goes to a temporary and its assignment is
 * returned in *pending (co-issued pairs read before either writes). */
static void emit(ctx_t* c, const inst_t* in, sm_buf* pending) {
    char s[4][320], e[1400], dn[64], t[96];
    const reg_t* d = &in->p[0];
    int ns = in->n - 1;
    switch (in->op) {
    case 31: case 81: case 0: return;   /* dcl, def (handled up front), nop */
    }
    for (int i = 0; i < ns && i < 4; i++) src_expr(c, &in->p[1 + i], 0, s[i]);
    char sc0[200], sc1[200];
    e[0] = 0;
    switch (in->op) {
    case 1: /* mov */
        if (!c->ps && d->type == R_ADDR) sprintf(e, "floor(%s)", s[0]);   /* vs 1.1 mov to a0 */
        else strcpy(e, s[0]);
        break;
    case 46: sprintf(e, "floor(%s + 0.5)", s[0]); break;   /* mova */
    case 2: sprintf(e, "(%s + %s)", s[0], s[1]); break;
    case 3: sprintf(e, "(%s - %s)", s[0], s[1]); break;
    case 4: sprintf(e, "(%s * %s + %s)", s[0], s[1], s[2]); break;
    case 5: sprintf(e, "(%s * %s)", s[0], s[1]); break;
    case 6: src_scalar(c, &in->p[1], sc0); sprintf(e, "vec4(1.0 / %s)", sc0); break;
    case 7: src_scalar(c, &in->p[1], sc0); sprintf(e, "vec4(inversesqrt(abs(%s)))", sc0); break;
    case 8: sprintf(e, "vec4(dot((%s).xyz, (%s).xyz))", s[0], s[1]); break;
    case 9: sprintf(e, "vec4(dot(%s, %s))", s[0], s[1]); break;
    case 10: sprintf(e, "min(%s, %s)", s[0], s[1]); break;
    case 11: sprintf(e, "max(%s, %s)", s[0], s[1]); break;
    case 12: sprintf(e, "vec4(lessThan(%s, %s))", s[0], s[1]); break;
    case 13: sprintf(e, "vec4(greaterThanEqual(%s, %s))", s[0], s[1]); break;
    case 14: src_scalar(c, &in->p[1], sc0); sprintf(e, "vec4(exp2(%s))", sc0); break;
    /* log(0) is -FLT_MAX in D3D9, not -inf: a specular pow as exp(log(x) * n)
     * at x = 0 made NaN on the Vita (black roads and cars) */
    case 15: src_scalar(c, &in->p[1], sc0); sprintf(e, "vec4(log2(max(abs(%s), 1e-30)))", sc0); break;
    case 78: /* expp */
        src_scalar(c, &in->p[1], sc0);
        if (c->major >= 2) sprintf(e, "vec4(exp2(%s))", sc0);
        else sprintf(e, "vec4(exp2(floor(%s)), fract(%s), exp2(%s), 1.0)", sc0, sc0, sc0);
        break;
    case 79: /* logp */
        src_scalar(c, &in->p[1], sc0);
        if (c->major >= 2) sprintf(e, "vec4(log2(max(abs(%s), 1e-30)))", sc0);
        else sprintf(e, "vec4(floor(log2(abs(%s))), abs(%s) / exp2(floor(log2(abs(%s)))), log2(abs(%s)), 1.0)",
                     sc0, sc0, sc0, sc0);
        break;
    case 16: /* lit */
        sprintf(e, "vec4(1.0, max((%s).x, 0.0), (%s).x > 0.0 ? pow(max((%s).y, 0.0), clamp((%s).w, -127.9961, 127.9961)) : 0.0, 1.0)",
                s[0], s[0], s[0], s[0]);
        break;
    case 17: sprintf(e, "vec4(1.0, (%s).y * (%s).y, (%s).z, (%s).w)", s[0], s[1], s[0], s[1]); break;   /* dst */
    case 18: sprintf(e, "mix(%s, %s, %s)", s[2], s[1], s[0]); break;   /* lrp */
    case 19: sprintf(e, "fract(%s)", s[0]); break;
    case 20: case 21: case 22: case 23: case 24: { /* m4x4 m4x3 m3x4 m3x3 m3x2 */
        static const int rows[] = { 4, 3, 4, 3, 2 }, dp4[] = { 1, 1, 0, 0, 0 };
        int k = in->op - 20;
        char comp[4][360];
        for (int i = 0; i < 4; i++) {
            if (i < rows[k]) {
                char m[320];
                src_expr(c, &in->p[2], i, m);
                if (dp4[k]) sprintf(comp[i], "dot(%s, %s)", s[0], m);
                else sprintf(comp[i], "dot((%s).xyz, (%s).xyz)", s[0], m);
            } else strcpy(comp[i], "0.0");
        }
        sprintf(e, "vec4(%s, %s, %s, %s)", comp[0], comp[1], comp[2], comp[3]);
        break;
    }
    case 32: src_scalar(c, &in->p[1], sc0); src_scalar(c, &in->p[2], sc1);
        sprintf(e, "vec4(pow(abs(%s), %s))", sc0, sc1); break;
    case 33: sprintf(e, "vec4(cross((%s).xyz, (%s).xyz), 0.0)", s[0], s[1]); break;
    case 34: sprintf(e, "sign(%s)", s[0]); break;
    case 35: sprintf(e, "abs(%s)", s[0]); break;
    case 36: sprintf(e, "((%s) * inversesqrt(dot((%s).xyz, (%s).xyz)))", s[0], s[0], s[0]); break;
    case 37: src_scalar(c, &in->p[1], sc0); sprintf(e, "vec4(cos(%s), sin(%s), 0.0, 0.0)", sc0, sc0); break;
    case 80: sprintf(e, "mix(%s, %s, vec4(greaterThan(%s, vec4(0.5))))", s[2], s[1], s[0]); break;   /* cnd */
    case 88: sprintf(e, "mix(%s, %s, vec4(greaterThanEqual(%s, vec4(0.0))))", s[2], s[1], s[0]); break;   /* cmp */
    case 90: src_scalar(c, &in->p[3], sc0);
        sprintf(e, "vec4(dot((%s).xy, (%s).xy) + %s)", s[0], s[1], sc0); break;   /* dp2add */
    case 64: /* texcoord / texcrd */
        regname(c, d, 0, dn);
        if (c->t_local) {
            sm_printf(&c->body, "  %s = clamp(vec4(v_t%d.xyz, 1.0), 0.0, 1.0);\n", dn, d->num);
            return;
        }
        strcpy(e, s[0]);
        break;
    case 65: /* texkill */
        if (c->ps && c->major == 1 && d->type == R_TEXTURE) sprintf(t, "v_t%d", d->num);
        else regname(c, d, 0, t);
        sm_printf(&c->body, "  if (any(lessThan((%s).xyz, vec3(0.0)))) discard;\n", t);
        return;
    case 66: /* tex / texld */
        if (c->major >= 2) {
            tex_lookup(c, in->p[2].num, s[0], e, in->ctrl == 1, in->ctrl == 2);
        } else if (c->t_local) {
            char co[16];
            sprintf(co, "v_t%d", d->num);
            regname(c, d, 0, dn);
            tex_lookup(c, d->num, co, e, 0, 0);
            sm_printf(&c->body, "  %s = %s;\n", dn, e);
            return;
        } else {
            tex_lookup(c, d->num, s[0], e, 0, 0);
        }
        break;
    default:
        fail(c, "opcode %d", in->op);
        return;
    }
    if (d->shift) {
        static const char* const sc[16] = { "", "2.0", "4.0", "8.0", "", "", "", "", "", "", "", "", "",
                                            "0.125", "0.25", "0.5" };
        char x[1500];
        sprintf(x, "(%s * %s)", e, sc[d->shift]);
        strcpy(e, x);
    }
    if (d->mod & 1) {
        char x[1500];
        sprintf(x, "clamp(%s, 0.0, 1.0)", e);
        strcpy(e, x);
    }
    sprintf(t, "_t%d", c->tmp++);
    sm_printf(&c->body, "  vec4 %s = %s;\n", t, e);
    regname(c, d, 0, dn);
    char m[8];
    sm_printf(pending, "  %s%s = %s%s;\n", dn, maskstr(d->mask, m), t, m);
}

static int parse(ctx_t* c, const uint32_t* code, inst_t** out) {
    int cap = 256, n = 0;
    inst_t* v = (inst_t*)malloc(cap * sizeof *v);
    uint32_t i = 1;
    for (;;) {
        uint32_t tk = code[i];
        int op = tk & 0xFFFF;
        if (op == 0xFFFF) break;
        if (op == 0xFFFE) { i += 1 + ((tk >> 16) & 0x7FFF); continue; }
        int len;
        if (c->major >= 2) len = (tk >> 24) & 0xF;
        else if (op == 81) len = 5;
        else for (len = 0; code[i + 1 + len] & 0x80000000u; len++) {}
        if (n == cap) v = (inst_t*)realloc(v, (cap *= 2) * sizeof *v);
        inst_t* in = &v[n++];
        memset(in, 0, sizeof *in);
        in->op = op;
        in->coissue = (tk >> 30) & 1;
        in->ctrl = (tk >> 16) & 0xFF;
        const uint32_t* p = code + i + 1;
        if (op == 81) {   /* def: register, then four floats */
            int u;
            reg_t r = parse_reg(c, p, &u, 1);
            if (r.num < 256) {
                c->cdef[r.num] = 1;
                memcpy(c->cval[r.num], p + 1, 16);
            }
        } else if (op == 31) {   /* dcl: usage token, then register */
            int u;
            reg_t r = parse_reg(c, p + 1, &u, 1);
            if (!c->ps && r.type == R_INPUT && r.num < 16) {
                c->inloc[r.num] = r.num;
                c->sh->input_semantic[r.num] = (p[0] & 0x1F) | (((p[0] >> 16) & 0xF) << 8);
            }
            if (c->ps && r.type == R_SAMPLER && ((p[0] >> 27) & 0xF) == 3) c->sh->cube |= 1u << r.num;
            if (c->ps && r.type == R_SAMPLER && ((p[0] >> 27) & 0xF) == 4) fail(c, "volume sampler");
        } else {
            int k = 0, first = 1;
            while (k < len && in->n < 6) {
                int u;
                in->p[in->n++] = parse_reg(c, p + k, &u, first);
                first = 0;
                k += u;
            }
        }
        i += 1 + len;
        if (i > 65536) { fail(c, "no END token"); break; }
    }
    *out = v;
    return n;
}

/* The end of every pixel shader: fog, alpha test, output; the color is in outc.
 * u_aref is (reference, tolerance): D3D compares alpha at 8 bits. */
void sm_ps_tail(sm_buf* o) {
    sm_printf(o,
        "#ifdef FOG\n  outc.rgb = mix(u_fogcolor.rgb, outc.rgb, clamp(v_fog, 0.0, 1.0));\n#endif\n"
        "#ifdef ATEST\n"
        "#if ATEST == 1\n  discard;\n"
        "#elif ATEST == 2\n  if (!(outc.a < u_aref.x - u_aref.y)) discard;\n"
        "#elif ATEST == 3\n  if (abs(outc.a - u_aref.x) > u_aref.y) discard;\n"
        "#elif ATEST == 4\n  if (!(outc.a <= u_aref.x + u_aref.y)) discard;\n"
        "#elif ATEST == 5\n  if (!(outc.a > u_aref.x + u_aref.y)) discard;\n"
        "#elif ATEST == 6\n  if (abs(outc.a - u_aref.x) <= u_aref.y) discard;\n"
        "#elif ATEST == 7\n  if (!(outc.a >= u_aref.x - u_aref.y)) discard;\n"
        "#endif\n#endif\n"
        "#ifdef VCLIP\n  if (any(lessThan(gl_FragCoord.xy, u_vclip.xy)) || any(greaterThanEqual(gl_FragCoord.xy, u_vclip.zw))) discard;\n#endif\n"
        "  gl_FragColor = outc;\n");
}

int sm_translate(const uint32_t* code, sm_shader* sh) {
    ctx_t cx, *c = &cx;
    memset(sh, 0, sizeof *sh);
    memset(c, 0, sizeof *c);
    c->sh = sh;
    uint32_t ver = code[0];
    c->ps = sh->ps = (ver >> 16) == 0xFFFF;
    if (!c->ps && (ver >> 16) != 0xFFFE) { strcpy(sh->err, "not a shader"); return 0; }
    c->major = sh->major = (ver >> 8) & 0xFF;
    c->minor = sh->minor = ver & 0xFF;
    if (c->major < 1 || c->major > 2) { sprintf(sh->err, "shader model %d.%d", c->major, c->minor); return 0; }
    c->t_local = c->ps && c->major == 1 && c->minor < 4;
    for (int i = 0; i < 16; i++) c->inloc[i] = sh->input_semantic[i] = -1;

    inst_t* ins;
    int n = parse(c, code, &ins);
    for (int i = 0; i < n; i++) {
        sm_buf pending = { 0 };
        emit(c, &ins[i], &pending);
        if (i + 1 < n && ins[i + 1].coissue) emit(c, &ins[++i], &pending);
        if (pending.n) sm_printf(&c->body, "%s", pending.p);
        free(pending.p);
    }
    free(ins);

    sm_buf o = { 0 };
    sm_printf(&o, SM_VARYINGS);
    if (c->ps) {
        sh->nconst = c->relc ? 32 : c->maxc;
        if (sh->nconst) sm_printf(&o, "uniform vec4 pc[%d];\n", sh->nconst);
        sm_printf(&o, "uniform vec4 u_fogcolor;\nuniform vec4 u_aref;\nuniform vec4 u_vclip;\n");
        for (int s = 0; s < 16; s++) {
            if (!((sh->samplers >> s) & 1)) continue;
            if (c->major >= 2)
                sm_printf(&o, "uniform %s s%d;\n", (sh->cube >> s) & 1 ? "samplerCube" : "sampler2D", s);
            else
                sm_printf(&o, "#ifdef CUBE%d\nuniform samplerCube s%d;\n#define TEX%d(c) textureCube(s%d, (c).xyz)\n"
                              "#else\nuniform sampler2D s%d;\n#define TEX%d(c) texture2D(s%d, (c).xy)\n#endif\n",
                          s, s, s, s, s, s, s);
        }
    } else {
        sh->nconst = c->relc ? 256 : c->maxc;
        sh->relc = c->relc;
        if (sh->nconst) sm_printf(&o, "uniform vec4 vc[%d];\n", sh->nconst);
        sm_printf(&o, "uniform vec4 u_posfix;\n");
        for (int i = 0; i < 16; i++)
            if (c->inloc[i] >= 0 && !((sh->attrs >> c->inloc[i]) & 1)) {
                sh->attrs |= 1u << c->inloc[i];
                sm_printf(&o, "attribute vec4 in%d;\n", c->inloc[i]);
            }
    }
    for (int i = 0; i < 256; i++) {
        if (!c->cdef[i]) continue;
        char f[4][32];
        for (int k = 0; k < 4; k++) fmtf(f[k], c->cval[i][k]);
        sm_printf(&o, "const vec4 cd%d = vec4(%s, %s, %s, %s);\n", i, f[0], f[1], f[2], f[3]);
    }
    sm_printf(&o, "void main() {\n");
    for (int i = 0; i < 32; i++) if ((c->rmask >> i) & 1) sm_printf(&o, "  vec4 r%d = vec4(0.0);\n", i);
    if (c->ps) {
        for (int i = 0; i < 8; i++) if ((c->tmask >> i) & 1) sm_printf(&o, "  vec4 t%d = vec4(0.0);\n", i);
        for (int i = 0; i < 4; i++) if ((c->omask >> i) & 1) sm_printf(&o, "  vec4 oc%d = vec4(0.0);\n", i);
        if (c->depth_out) sm_printf(&o, "  vec4 odepth = vec4(gl_FragCoord.z);\n");
    } else {
        for (int i = 0; i < 16; i++) {
            int l = c->inloc[i];
            if (l < 0) continue;
            sm_printf(&o, "#ifdef BGRA%d\n  vec4 iv%d = in%d.zyxw;\n#else\n  vec4 iv%d = in%d;\n#endif\n", l, i, l, i, l);
        }
        sm_printf(&o, "  vec4 ar = vec4(0.0);\n  vec4 o_pos = vec4(0.0, 0.0, 0.0, 1.0);\n  vec4 o_fog = vec4(1.0);\n  vec4 o_pts = vec4(1.0);\n"
                      "  vec4 o_d0 = vec4(1.0);\n  vec4 o_d1 = vec4(0.0);\n");
        for (int i = 0; i < 8; i++) sm_printf(&o, "  vec4 o_t%d = vec4(0.0, 0.0, 0.0, 1.0);\n", i);
    }
    sm_printf(&o, "%s", c->body.p ? c->body.p : "");
    free(c->body.p);
    if (c->ps) {
        sm_printf(&o, "  vec4 outc = %s;\n", c->major == 1 ? (c->rmask & 1 ? "r0" : "vec4(0.0)") : (c->omask & 1 ? "oc0" : "vec4(0.0)"));
        sm_ps_tail(&o);
        if (c->depth_out) sm_printf(&o, "  gl_FragDepth = odepth.x;\n");
    } else {
        sm_printf(&o,
            "  gl_Position = o_pos;\n"
            "  gl_Position.xy += u_posfix.xy * o_pos.w;\n"
            "  gl_Position.y *= u_posfix.z;\n"
            "  gl_Position.z = o_pos.z * 2.0 - o_pos.w;\n"
            "  v_c0 = clamp(o_d0, 0.0, 1.0);\n  v_c1 = clamp(o_d1, 0.0, 1.0);\n"
            "  v_t0 = o_t0; v_t1 = o_t1; v_t2 = o_t2; v_t3 = o_t3; v_t4 = o_t4; v_t5 = o_t5; v_t6 = o_t6; v_t7 = o_t7;\n"
            "  v_fog = o_fog.x;\n");
    }
    sm_printf(&o, "}\n");
    sh->src = o.p;
    if (sh->err[0]) { free(sh->src); sh->src = NULL; return 0; }
    return 1;
}

void sm_free(sm_shader* s) {
    free(s->src);
    s->src = NULL;
}
