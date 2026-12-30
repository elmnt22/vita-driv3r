/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* name_entry.c - typing a profile's or a replay's name without a keyboard.
 *
 * The game reads the name from the keyboard's letter keys (sub_00572A10, every
 * tick while its Name Entry screen is up), which a Vita does not have: a new
 * player could not make a profile, so could not save. Here the system's
 * keyboard opens with that screen. Where it does not open, or is closed
 * without a name, the pad types: up and down change the last letter (or put
 * the first), right adds one, left takes one away, cross accepts. The letters
 * are the ones the game's own table has: a-z, A-Z, 0-9 and _ (its space).
 *
 * The object: +0 the text (UTF-16), +4 the most letters, +8 how many there
 * are. The function returns 0 in al when the name is accepted, 1 until then.
 *
 * DRV_IME=0: no system keyboard, the pad only. DRV_IME_TEST=name (a scripted
 * run): the keyboard is closed after 5 s, as if name had been typed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tick_native.h"
#include "name_entry.h"
#include "../dx/dx.h"
#if defined(__vita__) && !defined(DRV_SIM_PRE_H)
#define HAVE_IME 1
#include <psp2/common_dialog.h>
#include <psp2/display.h>
#include <psp2/ime_dialog.h>
#endif

void sub_00572A10_orig(void);
uint32_t hle_ticks_ms(void);
volatile int drv_ime_on;   /* gl_vita.c: the swap draws the system's dialog */
static int g_release;      /* the button that closed the keyboard is still down */

static int name_char(uint32_t c) {
    if (c == ' ') return '_';
    return (c - 'a' < 26u || c - 'A' < 26u || c - '0' < 10u || c == '_') ? (int)c : 0;
}
static uint32_t set_name(uint32_t self, const uint16_t* s) {
    uint32_t text = MEM32(self), max = MEM32(self + 4), n = 0;
    for (; *s && n < max; s++) {
        int c = name_char(*s);
        if (c) { MEM16(text + 2 * n) = (uint16_t)c; n++; }
    }
    MEM16(text + 2 * n) = 0;
    MEM32(self + 8) = n;
    return n;
}

/* the pad: d-pad presses reach the game as the arrow keys (dx_vita.c) */
static int pressed(uint32_t dik) {
    static uint32_t held, next;   /* the key repeats when held */
    uint32_t kb = MEM32(0x008B83E0u), now = hle_ticks_ms();
    if (!MEM8(kb + 4) || !(MEM8(kb + 0x1C + dik) & 0x80)) { if (held == dik) held = 0; return 0; }
    if (held != dik) { held = dik, next = now + 400; return !(MEM8(kb + 0x11C + dik) & 0x80); }
    if ((int32_t)(now - next) < 0) return 0;
    next = now + 110;
    return 1;
}
static void pad_type(uint32_t self) {
    static const char set[] = "abcdefghijklmnopqrstuvwxyz0123456789_";
    enum { N = sizeof set - 1 };
    uint32_t text = MEM32(self), max = MEM32(self + 4), n = MEM32(self + 8);
    int up = pressed(0xC8), down = pressed(0xD0);
    int step = up - down, add = pressed(0xCD), del = pressed(0xCB);
    if (del && n) MEM16(text + 2 * --n) = 0;
    else if (n < max && (add || (step && !n))) {
        MEM16(text + 2 * n) = n ? 'a' : 'A';   /* a name's first letter is a capital */
        MEM16(text + 2 * ++n) = 0;
    } else if (step && n) {
        uint32_t c = MEM16(text + 2 * (n - 1)), upper = c - 'A' < 26u;
        const char* p = strchr(set, (int)(upper ? c + 32 : c) & 0x7F);
        int i = p && *p ? (int)(p - set) : 0;
        c = (uint8_t)set[(i + step + N) % N];
        MEM16(text + 2 * (n - 1)) = (uint16_t)(n == 1 && c - 'a' < 26u ? c - 32 : c);
    }
    MEM32(self + 8) = n;
}

#ifdef HAVE_IME
static uint16_t g_title[32], g_initial[33], g_text[33];
static uint32_t g_opened;
static void widen(uint16_t* d, const char* s) { while ((*d++ = (uint8_t)*s++)) {} }

static int ime_open(uint32_t self) {
    SceImeDialogParam p;
    sceImeDialogParamInit(&p);
    uint32_t text = MEM32(self), max = MEM32(self + 4), n = MEM32(self + 8);
    if (max > 32) max = 32;
    if (n > max) n = max;
    for (uint32_t i = 0; i < n; i++) g_initial[i] = MEM16(text + 2 * i);
    g_initial[n] = 0;
    memset(g_text, 0, sizeof g_text);
    widen(g_title, "Name");
    p.type = SCE_IME_TYPE_BASIC_LATIN;
    p.option = SCE_IME_OPTION_NO_ASSISTANCE;
    p.dialogMode = SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL;
    p.textBoxMode = SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR;
    p.title = g_title;
    p.maxTextLength = max;
    p.initialText = g_initial;
    p.inputTextBuffer = g_text;
    int rc = sceImeDialogInit(&p);
    fprintf(stderr, "[name] the system's keyboard: 0x%08X%s\n", (unsigned)rc, rc < 0 ? ", the pad types" : "");
    if (rc < 0) return 0;
    g_opened = hle_ticks_ms();
    drv_ime_on = 1;
    return 1;
}
/* what the screen shows, dialog and all (a scripted run's check) */
static void screen_file(const char* path) {
    SceDisplayFrameBuf fb = { sizeof fb };
    if (sceDisplayGetFrameBuf(&fb, SCE_DISPLAY_SETBUF_IMMEDIATE) < 0 || !fb.base) return;
    FILE* f = fopen(path, "wb");
    if (!f) return;
    for (uint32_t y = 0; y < fb.height; y++) fwrite((const uint32_t*)fb.base + y * fb.pitch, 4, fb.width, f);
    fclose(f);
    fprintf(stderr, "[name] %s: %ux%u RGBA\n", path, fb.width, fb.height);
}
/* 1 while it is up; then 0, and *ok: a name was given */
static int ime_run(uint32_t self, int* ok) {
    const char* test = getenv("DRV_IME_TEST");
    static int shot, aborted;
    *ok = 0;
    uint32_t up = hle_ticks_ms() - g_opened;
    if (!up) shot = aborted = 0;
    if (test && up > 4000 && !shot) shot = 1, screen_file("ux0:data/driv3r/shots/ime.rgba");
    if (test && up > 5000 && !aborted) aborted = 1, sceImeDialogAbort();
    int st = sceImeDialogGetStatus();
    if (st == SCE_COMMON_DIALOG_STATUS_RUNNING) return 1;
    if (st == SCE_COMMON_DIALOG_STATUS_FINISHED) {
        SceImeDialogResult r;
        memset(&r, 0, sizeof r);
        sceImeDialogGetResult(&r);
        fprintf(stderr, "[name] the keyboard closed: result %d, button %d\n", (int)r.result, (int)r.button);
        if (aborted) widen(g_text, test);
        *ok = (aborted || r.button == SCE_IME_DIALOG_BUTTON_ENTER) && set_name(self, g_text) > 0;
        sceImeDialogTerm();
    }
    shot = aborted = 0;
    drv_ime_on = 0;
    g_release = 1;
    return 0;
}
#endif

/* the pad and the keys are the dialog's while it is up, and the press that closes it */
void name_entry_filter(dx_input* in) {
    if (!drv_ime_on && !g_release) return;
    int any = 0;
    for (size_t i = 0; i < sizeof in->btn / sizeof *in->btn; i++) any |= in->btn[i];
    if (!drv_ime_on && !any) g_release = 0;
    memset(in->btn, 0, sizeof in->btn);
    memset(in->key, 0, sizeof in->key);
    memset(in->axis, 0, sizeof in->axis);
}

void drv_hle_name_entry(void) {
    static uint32_t self, last;
    uint32_t now = hle_ticks_ms(), me = g_ecx;
    int opened = me != self || now - last > 500;   /* the screen came up */
    self = me, last = now;
#ifdef HAVE_IME
    if (opened && !drv_ime_on && !(getenv("DRV_IME") && !atoi(getenv("DRV_IME")))) ime_open(me);
    if (drv_ime_on) {
        int ok, up = ime_run(me, &ok);
        if (up || ok) {
            g_eax = (g_eax & ~0xFFu) | (uint32_t)(up != 0);
            g_esp += 4;
            return;
        }
    }
#endif
    (void)opened;
    pad_type(me);
    sub_00572A10_orig();   /* a real keyboard's letters, backspace, and Enter */
}
