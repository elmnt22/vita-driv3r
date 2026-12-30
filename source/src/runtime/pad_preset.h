/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* pad_preset.h - the Vita's controls, set in the game's own pad bindings.
 *
 * The Vita appears to the game as a DirectInput pad (dx_vita.c) with these
 * buttons. The game keeps separate bindings for driving and on foot (one
 * 13-word record per action, in the table at 0x7A08E8 that the profile is
 * loaded into), so pad_preset_apply writes the layout from controls.ini into
 * the pad half of those records and leaves the keyboard half alone. */
#pragma once
#include <stdint.h>

enum {   /* the pad's buttons, as the game numbers them (its code 0x1004 + n) */
    PAD_CROSS, PAD_CIRCLE, PAD_SQUARE, PAD_TRIANGLE, PAD_L, PAD_R, PAD_SELECT, PAD_START,
    PAD_LR,           /* L and R together (their own buttons are then released) */
    PAD_REAR_TOUCH,   /* a tap on the rear touch pad */
    PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT,
    PAD_BUTTONS
};

/* Read path (writing the default layout there first if it is missing). */
void pad_preset_load(const char* path);
/* Write the layout into the game's binding table, where it differs. Cheap;
 * called after each input poll, so it also covers a profile just loaded. */
void pad_preset_apply(void);
