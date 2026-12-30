/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* pad_preset.c - the Vita's controls in the game's pad bindings (pad_preset.h).
 *
 * A binding record (13 words, read from ProfileData and the defaults set up by
 * sub_006E9xxx):
 *   0 set: 0 general, 1 pause map, 2 driving, 3 on foot
 *   1 text id   2 analog: 1 if the two slots are an axis's two directions
 *   3..6  slot 1: keyboard DIK, pad kind (0 button, 1 axis), pad code, axis direction
 *   7..10 slot 2: the same
 *   11 action id (controls.txt)   12 action id of slot 2 for an analog pair, else -1
 * A pad code is 0x1000-0x1003 for the hat's up, right, down and left, then
 * 0x1004 + n for button n (sub_005AACC0 fills the game's state that way);
 * 0x4000 is none. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp_types.h"
#include "pad_preset.h"

#define TABLE 0x7A08E8u
#define RECORDS 50
#define REC(i) (TABLE + 0x34u * (uint32_t)(i))
#define PAD_NONE 0x4000u

static const char* const k_buttons[PAD_BUTTONS] = {
    "cross", "circle", "square", "triangle", "l", "r", "select", "start",
    "l+r", "rear_touch", "up", "down", "left", "right",
};

/* the actions a button can be bound to, and the user's layout as the default */
typedef struct { int set, action; const char* section; const char* name; int button; } binding;
static binding g_bind[] = {
    { 0, 0x00, "general", "skip_sequence", PAD_CROSS },
    { 0, 0x27, "general", "camera_change", PAD_SELECT },
    { 0, 0x41, "general", "action_button", PAD_L },
    { 2, 0x1B, "driving", "steer_left", PAD_LEFT },
    { 2, 0x1C, "driving", "steer_right", PAD_RIGHT },
    { 2, 0x1F, "driving", "lean_forward", PAD_UP },
    { 2, 0x20, "driving", "lean_back", PAD_DOWN },
    { 2, 0x21, "driving", "accelerate", PAD_CROSS },
    { 2, 0x22, "driving", "burnout", PAD_CIRCLE },
    { 2, 0x23, "driving", "handbrake", PAD_TRIANGLE },
    { 2, 0x24, "driving", "brake_reverse", PAD_SQUARE },
    { 2, 0x25, "driving", "exit_vehicle", PAD_L },
    { 2, 0x26, "driving", "horn", PAD_R },
    { 2, 0x28, "driving", "thrillcam", PAD_LR },
    { 3, 0x36, "on_foot", "enter_vehicle", PAD_L },
    { 3, 0x3B, "on_foot", "draw_holster", PAD_TRIANGLE },
    { 3, 0x3C, "on_foot", "shoot", PAD_R },
    { 3, 0x3D, "on_foot", "change_weapon", PAD_SQUARE },
    { 3, 0x3E, "on_foot", "reload", PAD_CIRCLE },
    { 3, 0x3F, "on_foot", "jump", PAD_CROSS },
    { 3, 0x40, "on_foot", "crouch_roll", PAD_LR },
};
#define NBIND ((int)(sizeof g_bind / sizeof *g_bind))

/* the sticks: action pairs set to an axis (0 X, 1 Y, 3 Rx, 4 Ry) and direction.
 * Directions copy the game's own defaults: walk back is Y direction 0, as is
 * steer left on X; its on-foot look runs the other way and is kept. */
typedef struct { int set, action; uint32_t axis1, dir1, axis2, dir2; } stick;
static const stick k_sticks[] = {
    { 2, 0x19, 0, 0, 0, 1 },     /* analogue steer: left stick X (the default) */
    { 2, 0x1D, 1, 0, 1, 1 },     /* analogue lean (bikes): left stick Y (the default) */
    { 2, 0x29, 3, 1, 3, 0 },     /* look right / left: right stick X, the way round the user asked for */
    { 2, 0x2C, 4, 1, 0xB, 0 },   /* look back: right stick pulled down (direction 0 was up; the user, 2026-11-02) */
    { 3, 0x33, 1, 0, 1, 1 },     /* walk: left stick Y (the default) */
    { 3, 0x34, 0, 0, 0, 1 },     /* turn: left stick X (the default) */
    { 3, 0x37, 3, 1, 3, 0 },     /* aim left / right: right stick X (the default) */
    { 3, 0x39, 4, 1, 4, 0 },     /* aim up / down: right stick Y (the default) */
};

static int button_named(const char* s) {
    if (!strcmp(s, "none")) return -1;
    for (int b = 0; b < PAD_BUTTONS; b++)
        if (!strcmp(s, k_buttons[b])) return b;
    return -2;
}

static void write_default(const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "# Driv3r on the Vita: which button does what. Buttons: cross circle square\n"
               "# triangle l r select start l+r rear_touch up down left right, or none.\n"
               "# Sticks: left steers / walks, right looks / aims, right stick down looks back.\n"
               "# Start pauses (it is also Esc); the d-pad and cross also work the menus.\n");
    const char* section = "";
    for (int i = 0; i < NBIND; i++) {
        if (strcmp(section, g_bind[i].section)) fprintf(f, "\n[%s]\n", section = g_bind[i].section);
        fprintf(f, "%s = %s\n", g_bind[i].name, k_buttons[g_bind[i].button]);
    }
    fclose(f);
}

void pad_preset_load(const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) {
        write_default(path);
        return;
    }
    char line[256], section[64] = "";
    while (fgets(line, sizeof line, f)) {
        char key[64], val[64];
        if (sscanf(line, " [%63[^]]]", section) == 1) continue;
        if (sscanf(line, " %63[a-z_+] = %63[a-z_+]", key, val) != 2) continue;
        int b = button_named(val), found = 0;
        for (int i = 0; i < NBIND; i++)
            if (!strcmp(g_bind[i].section, section) && !strcmp(g_bind[i].name, key)) {
                if (b >= -1) g_bind[i].button = b;
                found = 1;
            }
        if (!found || b < -1) fprintf(stderr, "[controls] %s: ignored \"%s = %s\" in [%s]\n", path, key, val, section);
    }
    fclose(f);
}

static void set_word(uint32_t va, uint32_t v) { if (MEM32(va) != v) MEM32(va) = v; }

static int find(uint32_t table, int n, int set, int action) {
    for (int i = 0; i < n; i++)
        if (MEM32(table + 0x34u * (uint32_t)i) == (uint32_t)set && MEM32(table + 0x34u * (uint32_t)i + 44) == (uint32_t)action) return i;
    return -1;
}

static void apply_to(uint32_t table, int n) {
    for (int i = 0; i < NBIND; i++) {
        int r = find(table, n, g_bind[i].set, g_bind[i].action);
        if (r < 0) continue;
        uint32_t code = g_bind[i].button < 0 ? PAD_NONE : 0x1004u + (uint32_t)g_bind[i].button;
        for (int slot = 0; slot < 2; slot++) {
            uint32_t s = table + 0x34u * (uint32_t)r + 12 + 16u * (uint32_t)slot;
            set_word(s + 4, 0);
            set_word(s + 8, code);
            set_word(s + 12, 0);
        }
    }
    for (size_t i = 0; i < sizeof k_sticks / sizeof *k_sticks; i++) {
        int r = find(table, n, k_sticks[i].set, k_sticks[i].action);
        if (r < 0) continue;
        uint32_t s = table + 0x34u * (uint32_t)r + 12;
        /* On foot the right stick moves the mouse (vita_main.c rstick_mouse), and
         * the game reads these two bindings as well, turning the other way,
         * slowly first, then as fast: a held stick slowed the view down, stopped it and
         * turned it back (the user, 2026-12-27; simulator, the view's angle a
         * picture). The mouse does it alone. DRV_RSTICK_PAD=1: both, as before. */
        static int own = -1;
        if (own < 0) own = getenv("DRV_RSTICK_PAD") && atoi(getenv("DRV_RSTICK_PAD")), fprintf(stderr, "[controls] the game's own look by the right stick on foot: %s\n", own ? "on" : "left out");
        if (!own && k_sticks[i].set == 3 && (k_sticks[i].action == 0x37 || k_sticks[i].action == 0x39)) {
            for (int slot = 0; slot < 2; slot++) {
                uint32_t t = s + 16u * (uint32_t)slot;
                set_word(t + 4, 0), set_word(t + 8, PAD_NONE), set_word(t + 12, 0);
            }
            continue;
        }
        set_word(s + 4, 1), set_word(s + 8, k_sticks[i].axis1), set_word(s + 12, k_sticks[i].dir1);
        set_word(s + 20, 1), set_word(s + 24, k_sticks[i].axis2), set_word(s + 28, k_sticks[i].dir2);
    }
}

/* The bindings in use: the input manager's (the object at 0x8B86B8, which the
 * keymap menu edits through its vtable); its slot 0x1C returns the table and
 * its size, as the menu's keymap_reset uses it. The table at TABLE is only
 * the defaults copied there on a reset: a profile brings its own. */
static uint32_t live_table(int* n) {
    uint32_t mgr = MEM32(0x008B86B8u);
    if (!mgr) return 0;
    recomp_func_t fn = recomp_lookup_any(MEM32(MEM32(mgr) + 0x70));
    if (!fn) return 0;
    uint32_t esp = g_esp, eax = g_eax, ecx = g_ecx, edx = g_edx, caller = g_cur_func;
    g_esp -= 4; MEM32(g_esp) = 0;   /* the size, written by the callee */
    uint32_t size_at = g_esp;
    g_esp -= 4; MEM32(g_esp) = size_at;
    g_esp -= 4; MEM32(g_esp) = RECOMP_RETADDR;
    g_ecx = mgr;
    fn();
    uint32_t table = g_eax, size = MEM32(size_at);
    g_esp = esp, g_eax = eax, g_ecx = ecx, g_edx = edx, g_cur_func = caller;
    static uint32_t logged;
    if (table != logged) {
        fprintf(stderr, "[controls] bindings in use at 0x%08X, %u bytes\n", table, size);
        logged = table;
    }
    *n = (int)(size / 0x34u);
    return *n > 0 && *n <= 200 ? table : 0;
}

void pad_preset_apply(void) {
    if (MEM32(REC(RECORDS - 1) + 44) != 0x40) return;   /* not set up yet */
    apply_to(TABLE, RECORDS);
    int n = 0;
    uint32_t live = live_table(&n);
    if (live && live != TABLE) apply_to(live, n);
}
