/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* gen_copy.h - the Vita, the translated code only (vita/CMakeLists.txt puts it
 * before every file of it): "rep movsd" with a fixed count is a matrix, a vector
 * or a small struct, over a thousand places. As memmove each went through a
 * veneer and an import stub to the system's copy; here it is a few NEON loads
 * and stores in place. recomp_rep_movs only asks for memmove when the
 * destination is not inside the source further up, so going forward is right.
 * Bigger or unknown sizes go to the system's as before. */
#ifndef GEN_COPY_H
#define GEN_COPY_H
#include <string.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#include <stdint.h>
static inline __attribute__((always_inline)) void* gen_memmove(void* d, const void* s, size_t n) {
    if (!__builtin_constant_p(n) || n > 128 || n & 3) return memmove(d, s, n);
    uint8_t* t = (uint8_t*)d;
    const uint8_t* f = (const uint8_t*)s;
#pragma GCC unroll 4
    for (; n >= 32; n -= 32, t += 32, f += 32) {
        const uint8x16_t a = vld1q_u8(f), b = vld1q_u8(f + 16);
        vst1q_u8(t, a), vst1q_u8(t + 16, b);
    }
    if (n >= 16) vst1q_u8(t, vld1q_u8(f)), n -= 16, t += 16, f += 16;
    if (n >= 8) vst1_u8(t, vld1_u8(f)), n -= 8, t += 8, f += 8;
    if (n) { uint32_t w; memcpy(&w, f, 4); memcpy(t, &w, 4); }
    return d;
}
#define memmove(d, s, n) gen_memmove(d, s, n)
#endif
#endif
