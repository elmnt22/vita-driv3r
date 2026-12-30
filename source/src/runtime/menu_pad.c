/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* menu_pad.c - the menus as a pad's owner expects them.
 *
 * Back: the menus read the keyboard, where back is Esc, which Start gives.
 * Circle is Esc too while a menu is up (its pointer function runs every
 * frame, drawn or not), and only then: in a car and on foot it has uses of
 * its own. A press that closed a menu stays out of the game until it is let
 * go, and one from the game does not go back in a menu.
 *
 * Prompts: the texts name the keyboard's Enter and Esc. The function that
 * finishes each string of a text file as it loads (sub_005CF940, stdcall,
 * 1 arg: the UTF-16 text, in place) also puts the buttons' names there: X
 * and O, which fit in every language's space. */
#include <string.h>
#include "win32hle.h"
#include "tick_native.h"
#include "name_entry.h"
#include "../dx/dx.h"
#include "pad_preset.h"

void sub_005CF940_orig(void);
uint32_t hle_ticks_ms(void);
int drv_win_key(void);             /* hle.c: DRV_WIN (bench) */
volatile uint32_t drv_menu_seen;   /* widescreen.c: when the pointer function last ran */

void menu_pad_filter(dx_input* in) {
    enum { UP, BACK, PLAY };   /* circle: not down, or down since a menu or since play */
    static int held;
    const int win = drv_win_key();
    if (win) in->key[win] = 1;
    int menu = drv_menu_seen && hle_ticks_ms() - drv_menu_seen < 150;
    if (!in->btn[PAD_CIRCLE]) { held = UP; return; }
    if (held == UP) held = menu ? BACK : PLAY;
    if (held != BACK) return;
    in->btn[PAD_CIRCLE] = 0;
    if (menu) in->key[0x01] = 1;   /* DIK_ESCAPE */
}

/* the key names as the five languages' texts write them, with what stands before
 * where a bare word could be another (French "entrée" is also a way in) */
static const struct { const uint16_t* from; const uint16_t* to; } NAMES[] = {
    { u"'ENTER'", u"X" },        { u"'Enter'", u"X" },        { u"'Esc'", u"O" },
    { u"sur ENTREE ", u"sur X " }, { u"sur Entr\u00E9e ", u"sur X " }, { u"sur Echap ", u"sur O " },
    { u"\"Eingabe\"", u"X" },    { u"\"Esc\"", u"O" },
    { u"'INVIO'", u"X" },        { u"'Invio'", u"X" },
    { u"Pulsar INTRO ", u"Pulsar X " }, { u"Pulsar Intro ", u"Pulsar X " }, { u"\"Intro\"", u"X" },
};

static void name_buttons(uint16_t* t) {
    for (uint16_t* p = t; *p; p++)
        for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++) {
            const uint16_t *f = NAMES[i].from, *to = NAMES[i].to;
            size_t n = 0, k = 0;
            while (f[n] && p[n] == f[n]) n++;
            if (f[n]) continue;
            for (; to[k]; k++) p[k] = to[k];
            uint16_t *d = p + k, *s = p + n;   /* never longer: the rest moves down */
            while ((*d++ = *s++)) {}
            return;   /* one name a text */
        }
}

void drv_hle_text_finish(void) {
    uint32_t text = MEM32(g_esp + 4);
    sub_005CF940_orig();
    if (text) name_buttons((uint16_t*)hle_ptr(text));
}
