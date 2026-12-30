/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* name_entry.c: the system's keyboard, or the pad, for the game's Name Entry screen */
#ifndef NAME_ENTRY_H
#define NAME_ENTRY_H
extern volatile int drv_ime_on;   /* the system's dialog is up: swaps must draw it */
#include "../dx/dx.h"
void name_entry_filter(dx_input* in);   /* vita_main.c, last in the poll */
/* menu_pad.c: circle as Esc while a menu is up */
extern volatile uint32_t drv_menu_seen;
void menu_pad_filter(dx_input* in);
#endif
