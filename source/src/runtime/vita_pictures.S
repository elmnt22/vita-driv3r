/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* Pictures and the author's notice, built into the program: the boot logo
 * (the author's signature, see vita_splash.c) and the screens shown when the
 * player's game files are missing or wrong (tools/gen_error_screens.py).
 * Found through the include path: img/ and vita/ (vita/CMakeLists.txt). */
    .section .rodata
    .macro blob name, file
    .balign 4
    .global \name
\name:
    .incbin "\file"
    .global \name\()_end
\name\()_end:
    .byte 0
    .endm
    blob pic_logo, "splashlogo.png"
    blob pic_err_exe_missing, "error_screens/exe_missing.png"
    blob pic_err_exe_wrong, "error_screens/exe_wrong.png"
    blob pic_err_data_missing, "error_screens/data_missing.png"
    blob vita_notice, "NOTICE.txt"
