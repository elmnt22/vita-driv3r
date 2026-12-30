/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
#pragma once
/* the boot logo and the start-up error screens (vita_splash.c): Vita build only, not the sim */
#include <stdint.h>
void vita_splash_show(void);
void vita_splash_end(void);
/* a picture from vita_pictures.S until a button is pressed; wait = 0: just returns */
void vita_error_screen(const uint8_t* png, const uint8_t* end, int wait);
extern const uint8_t pic_logo[], pic_logo_end[];
extern const uint8_t pic_err_exe_missing[], pic_err_exe_missing_end[];
extern const uint8_t pic_err_exe_wrong[], pic_err_exe_wrong_end[];
extern const uint8_t pic_err_data_missing[], pic_err_data_missing_end[];
extern const char vita_notice[];   /* vita/NOTICE.txt, also written to the log */
