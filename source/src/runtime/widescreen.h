/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* widescreen.h - the WidescreenFix port (widescreen.c) */
#pragma once

/* Read the settings (ini may be missing: the defaults are used) and set up for
 * a w x h screen. Call once the exe is mapped, before it runs. */
void ws_init(const char* ini, int w, int h);
