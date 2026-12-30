/* SPDX-License-Identifier: GPL-3.0-only - port of ThirteenAG's Driv3r WidescreenFix, changed 2026 by @tbgports; see LICENSE_SCOPE.md */
/* widescreen.c - ThirteenAG's Driv3r WidescreenFix (WidescreenFixesPack),
 * ported to the recompiled EU v1.0 exe: its patterns mostly miss this build,
 * so the sites were found again by hand (run_lift.py MID_HOOKS and WRAPS name
 * them; the object fix is a PATCHES entry there).
 *
 * The 3D comes from the game's own 16:9 mode (screen mode 2: a wider FOV, a
 * 16:9 HUD viewport), which is right for any screen near 16:9, the Vita's
 * 960x544 included. What the fix adds on top, and this does:
 *   - hor+ for the 2D: quads are drawn in 0..1 over the whole screen, so they
 *     come out stretched; squeeze them back to 4:3 in the middle, and move the
 *     HUD's top corner items out to the corners (HudAspectRatioConstraint);
 *   - a square radar at the right edge;
 *   - FOVFactor, DrawDistanceFactor, SkipIntro.
 * Not ported yet: turn indicators.
 *
 * Portable: guest memory through MEM32/MEMF, settings from a small ini. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "recomp_types.h"
#include "widescreen.h"

#define BASE_ASPECT (4.0f / 3.0f)
#define FOV_WIDE    0x006F7900u     /* the FOV used in 16:9 mode (1.308) */
#define FOV_NARROW  0x006F5D14u     /* ...and in the others (1.04) */

enum { MODE_WIDE16BY9 = 2 };
enum { TAG_NONE, TAG_FADE, TAG_FULL, TAG_CAPTURE, TAG_MAP_FRAME };

static struct {
    int on;                 /* the screen is wide enough for 16:9 mode */
    int skip_intro;
    float fov_factor, draw_factor;
    float aspect, hud_aspect;
    int w, h;
} g_ws;
static int g_tag;           /* which caller the quad writer is drawing for */
static int g_in_hud;        /* inside the HUD pass (0x56CFB0) */
static uint32_t g_hud;      /* the HUD: this of the last HUD pass */
static uint32_t g_hud_view; /* its viewport argument */

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- settings ---- */
static int key_eq(const char* a, const char* b) {
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++;
    return !*a && !*b;
}
static char* trim(char* s) {
    while (isspace((unsigned char)*s)) s++;
    char* e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}
/* "Auto" (or empty): the screen's aspect; "16:9", "21/9" or "1.78": that */
static float parse_aspect(const char* v) {
    float a, b;
    if (sscanf(v, "%f%*[:/]%f", &a, &b) == 2 && a > 0 && b > 0) return a / b;
    if (sscanf(v, "%f", &a) == 1 && a > 0) return a;
    return 0;
}

void ws_init(const char* ini, int w, int h) {
    int enabled = 1;
    char hud[64] = "Auto";
    g_ws.skip_intro = 1;
    g_ws.fov_factor = 1.0f;
    g_ws.draw_factor = 1.0f;
    FILE* f = ini ? fopen(ini, "r") : NULL;
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            char* s = trim(line);
            char* eq = strchr(s, '=');
            if (!eq || *s == ';' || *s == '#' || *s == '[') continue;
            *eq = 0;
            char *k = trim(s), *v = trim(eq + 1);
            char* c = strpbrk(v, ";#");
            if (c) *c = 0, v = trim(v);
            if (key_eq(k, "Enabled")) enabled = atoi(v);
            else if (key_eq(k, "SkipIntro")) g_ws.skip_intro = atoi(v);
            else if (key_eq(k, "FOVFactor")) g_ws.fov_factor = (float)atof(v);
            else if (key_eq(k, "DrawDistanceFactor")) g_ws.draw_factor = (float)atof(v);
            else if (key_eq(k, "HudAspectRatioConstraint")) snprintf(hud, sizeof hud, "%s", v);
        }
        fclose(f);
    }
    if (getenv("DRV_DRAWDIST")) g_ws.draw_factor = (float)atof(getenv("DRV_DRAWDIST"));   /* a test run's override */
    g_ws.w = w > 0 ? w : 640;
    g_ws.h = h > 0 ? h : 480;
    g_ws.aspect = (float)g_ws.w / g_ws.h;
    g_ws.on = enabled && g_ws.aspect > 1.5f;
    if (!isfinite(g_ws.fov_factor)) g_ws.fov_factor = 1.0f;
    g_ws.fov_factor = clampf(g_ws.fov_factor, 0.5f, 2.0f);
    if (!isfinite(g_ws.draw_factor) || g_ws.draw_factor <= 0) g_ws.draw_factor = 1.0f;
    float c = parse_aspect(hud);
    g_ws.hud_aspect = c >= BASE_ASPECT && c <= g_ws.aspect ? c : g_ws.aspect;

    if (g_ws.on)
        MEMF(FOV_WIDE) = clampf(2.0f * atanf(tanf(1.04f * 0.5f) * (g_ws.aspect / BASE_ASPECT)) * g_ws.fov_factor,
                                0.01f, 3.124f);
    else if (enabled && g_ws.fov_factor != 1.0f)
        MEMF(FOV_NARROW) = clampf(MEMF(FOV_NARROW) * g_ws.fov_factor, 0.01f, 3.124f);
    fprintf(stderr, "[widescreen] %s: %dx%d (%.3f), HUD %.3f, FOV %.3f, draw distance x%.2f, skip intro %d\n",
            !enabled ? "off" : g_ws.on ? "16:9 mode" : "4:3 screen, 16:9 mode left alone",
            g_ws.w, g_ws.h, g_ws.aspect, g_ws.hud_aspect, MEMF(g_ws.on ? FOV_WIDE : FOV_NARROW),
            g_ws.draw_factor, g_ws.skip_intro);
    if (!enabled) g_ws.draw_factor = 1.0f, g_ws.skip_intro = 0;
}

/* ---- the hooks (run_lift.py MID_HOOKS, WRAPS) ---- */
/* SkipIntro, in the start of the full-screen movies (sub_00588190, edi = the
 * movie state: +0x0C which, +0x10 a name). 0-2 are the logos at the boot; 3
 * plays the movie named: the boot's last logo, but also Options > Extras,
 * View Cutscenes and the trailer of an idle menu, which stay. */
int drv_mid_skip_intro(void) {
    if (!g_ws.skip_intro) return 0;
    return MEM32(g_edi + 0x0C) != 3 || !strcmp((const char*)ADDR(g_edi + 0x10), "FMV\\NVIDIA.XMV");
}

/* The menu's screen mode setter: always 16:9 on a wide screen. */
int drv_mid_screen_mode(void) {
    if (g_ws.on) MEM32(g_ecx + 0x14) = MODE_WIDE16BY9;
    return 0;
}

/* The far planes: sixteen distances at +0x40. */
int drv_mid_draw_distance(void) {
    if (g_ws.draw_factor != 1.0f)
        for (uint32_t o = 0x40; o <= 0x7C; o += 4) MEMF(g_esi + o) *= g_ws.draw_factor;
    return 0;
}

int drv_mid_tag_fade(void) { g_tag = TAG_FADE; return 0; }
int drv_mid_tag_full(void) { g_tag = TAG_FULL; return 0; }
int drv_mid_tag_capture(void) { g_tag = TAG_CAPTURE; return 0; }
int drv_mid_tag_map_frame(void) { g_tag = TAG_MAP_FRAME; return 0; }
int drv_mid_tag_clear(void) { g_tag = TAG_NONE; return 0; }

void drv_wrap_hud_pass_enter(void) {
    g_in_hud = 1;
    g_hud = g_ecx;
    g_hud_view = MEM32(g_esp + 4);
}
void drv_wrap_hud_pass_leave(void) { g_in_hud = 0; }

/* The quad writer (0x5A58D0) has just written one quad: six vertices of
 * {x, y, colour, u, v} in clip space, the last ending at esi. Its source
 * element (x, y, w, h at +0x10 in 0..1) is at [edi+8] + ebp - 0x30. */
int drv_ws_quads(void) { return g_ws.on && g_tag != TAG_FADE && g_tag != TAG_MAP_FRAME; }
/* v: the six vertices; src: the element; view: the quad writer's this (tick_quads.c) */
static void hud_quad(float* v, uint32_t src, uint32_t view) {
#define VX(i) v[(i) * 5]
#define VU(i) v[(i) * 5 + 3]
    if (g_tag == TAG_CAPTURE) {
        /* The pause map shows a capture of the game view, which has the
         * screen's shape: crop its sides to the viewport's instead. */
        if (view != g_hud_view || !view) return;     /* the HUD pass's viewport */
        int32_t vw = (int32_t)MEM32(view + 0x1E8), vh = (int32_t)MEM32(view + 0x1EC);
        static int logged;
        if (!logged++) fprintf(stderr, "[widescreen] pause map viewport %dx%d\n", vw, vh);
        if (vw <= 0 || vh <= 0 || vw > 16384 || vh > 16384) return;
        float crop = clampf(((float)vw / vh) / g_ws.aspect, 0.0f, 1.0f);
        for (int i = 0; i < 6; i++) VU(i) = 0.5f + (VU(i) - 0.5f) * crop;
        return;
    }
    float x1 = MEMF(src + 0x10), y1 = MEMF(src + 0x14);
    float x2 = MEMF(src + 0x18) + x1;
    float stretch = g_ws.aspect / BASE_ASPECT;
    if (g_in_hud) {
        /* Items in the top corners go out to the corners of the HUD area. */
        int top = y1 <= 0.35f, left = x1 <= 0.22f, right = x2 >= 1.0f - 0.22f;
        if (top && left != right) {
            float constrained = clampf(g_ws.aspect, BASE_ASPECT, g_ws.hud_aspect);
            float side = (1.0f - BASE_ASPECT / constrained) * g_ws.hud_aspect / g_ws.aspect;
            float bias = left ? -side : side;
            for (int i = 0; i < 6; i++) VX(i) = VX(i) / stretch + bias;
            return;
        }
    }
    if (g_tag == TAG_FULL && x1 == 0.0f && x2 == 1.0f) return;    /* full-screen: keep it so */
    for (int i = 0; i < 6; i++) VX(i) /= stretch;
#undef VX
#undef VU
}
void drv_ws_quad(float* v, uint32_t src, uint32_t view) { hud_quad(v, src, view); }
int drv_mid_hud_quad(void) {
    if (drv_ws_quads()) hud_quad((float*)ADDR(g_esi - 0x7C), MEM32(g_edi + 8) + g_ebp - 0x30, MEM32(g_esp + 0x10));
    return 0;
}

/* The menus' mouse pointer, 0x4948B0 (thiscall, the view; ret 4): its place in
 * 0..1 at this+0x18. A pad player never moves it, and its tip showed in the top
 * left corner of every menu. Drawn only for 2 s after it moves (the right stick
 * is the mouse: vita_main.c rstick_mouse). */
uint32_t hle_ticks_ms(void);
void sub_004948B0_orig(void);
extern volatile uint32_t drv_menu_seen;
void drv_hle_menu_pointer(void) {
    static uint32_t self, x, y, moved, last;   /* x, y: the bits */
    static int shown;
    uint32_t nx = MEM32(g_ecx + 0x18), ny = MEM32(g_ecx + 0x1C), now = hle_ticks_ms();
    if (g_ecx != self || now - last > 250) self = g_ecx, x = nx, y = ny, shown = 0;   /* a new screen puts it back */
    last = now;
    drv_menu_seen = now;   /* menu_pad.c */
    if (nx != x || ny != y) x = nx, y = ny, moved = now, shown = 1;
    if (shown && now - moved < 2000) sub_004948B0_orig();
    else g_esp += 8;
}

/* The radar's rectangle (x, w, h at +0x0C, +0x14, +0x18 in 0..1): square in
 * pixels, at the right edge of the HUD area. Not while the pause map grows
 * it to full screen and back. */
int drv_mid_radar(void) {
    if (!g_ws.on || (g_hud && MEM8(g_hud + 0x1A58))) return 0;
    float W = (float)g_ws.w, H = (float)g_ws.h;
    float constrained = clampf(g_ws.aspect, BASE_ASPECT, g_ws.hud_aspect);
    float w = MEMF(g_esi + 0x18) * H / W;
    float margin = 24.0f * (H / 480.0f) / W;
    float right = 0.5f + 0.5f * fminf(1.0f, constrained / g_ws.aspect);
    MEMF(g_esi + 0x14) = w;
    MEMF(g_esi + 0x0C) = right - w - margin;
    return 0;
}
