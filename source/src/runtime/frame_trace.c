/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* frame_trace.c - DRV_FRAMETRACE (frame_trace.h) */
#include <stdio.h>
#include <stdlib.h>
#include "frame_trace.h"
uint64_t hle_now_us(void);
int drv_ftr_on;
#define N 1024u
static struct { uint32_t us, arg; volatile uint32_t seq; char what; } g_ev[N];
static volatile uint32_t g_head;
static uint32_t g_tail;

void drv_ftr_init(void) {
    const char* e = getenv("DRV_FRAMETRACE");
    drv_ftr_on = e && atoi(e);
}
void drv_ftr_put(char what, uint32_t arg) {   /* any thread */
    uint32_t i = __atomic_fetch_add(&g_head, 1, __ATOMIC_RELAXED), k = i % N;
    g_ev[k].us = (uint32_t)hle_now_us(), g_ev[k].arg = arg, g_ev[k].what = what;
    __atomic_store_n(&g_ev[k].seq, i + 1, __ATOMIC_RELEASE);
}
void drv_ftr_flush(void) {
    char b[2048];
    uint32_t h = __atomic_load_n(&g_head, __ATOMIC_ACQUIRE), t0 = 0;
    int n = 0;
    if (h - g_tail > N - 64) {   /* main away for long (a load): start again */
        g_tail = h;
        fprintf(stderr, "[tr] gap%c", 10);
        return;
    }
    while (g_tail != h && n < (int)sizeof b - 48) {
        uint32_t k = g_tail % N;
        if (__atomic_load_n(&g_ev[k].seq, __ATOMIC_ACQUIRE) != g_tail + 1) break;   /* still being written */
        if (!n) t0 = g_ev[k].us, n = snprintf(b, sizeof b, "[tr] %u", (unsigned)t0);
        n += snprintf(b + n, sizeof b - n, " %c%d", g_ev[k].what, (int)(g_ev[k].us - t0));
        if (g_ev[k].arg) n += snprintf(b + n, sizeof b - n, ":%u", (unsigned)g_ev[k].arg);
        g_tail++;
    }
    if (n) b[n++] = 10, fwrite(b, 1, n, stderr);
}
