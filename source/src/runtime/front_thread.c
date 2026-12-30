/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* front_thread.c - the front thread (front_thread.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif
#include "front_thread.h"

int ft_on;
volatile int ft_xtid = -1;
#if DRV_FT_BUILD
__thread int ft_role;
#endif
uint32_t ft_syncs, ft_entries;

void hle_free_thread_init(void);
uint64_t hle_now_us(void);
void guest_com_block_hold(int on);
void guest_com_block_yield(void);
extern void (*guest_com_leave)(void);
void gl9_reap(void);

/* ---- the ring: words, an entry [length, handler, arguments..]; a handler
 * of 0 skips to the ring's start ---- */
#define FT_N (1u << 18)   /* 1 MB (2 on the sim): ~10000 entries a frame of ~4 words fit twenty-five times over */
#define FT_MASK (FT_N - 1)
static ft_w* g_ring;
static volatile uint32_t g_head, g_tail;   /* words written by R, run by X (counts, wrapping) */
static uint32_t g_pos, g_need;              /* R's entry being written */
static volatile int g_sleeping;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_xbusy;                    /* X's microseconds at work, for the report */

static inline uint32_t ld(volatile uint32_t* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void pause_n(int* k) {   /* a wait: spin, then yield, then sleep */
    if (++*k < 200) return;
    if (*k < 2000) { sched_yield(); return; }
    usleep(20);
}
static void room(uint32_t h, uint32_t n) {
    for (int k = 0; h + n - ld(&g_tail) > FT_N;) pause_n(&k);
}
ft_w* ft_begin(ft_fn fn, uint32_t nw) {
    uint32_t need = 2 + nw, h = g_head, at = h & FT_MASK;
    if (at + need > FT_N) {   /* no room before the end: skip to the start */
        uint32_t skip = FT_N - at;
        room(h, skip);
        g_ring[at] = skip, g_ring[at + 1] = 0;
        h += skip;
        __atomic_store_n(&g_head, h, __ATOMIC_RELEASE);
        at = 0;
    }
    room(h, need);
    g_ring[at] = need, g_ring[at + 1] = (ft_w)fn;
    g_pos = h, g_need = need;
    return &g_ring[at + 2];
}
static void wake(void) {
    pthread_mutex_lock(&g_mu);
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
}
void ft_end(void) {
    __atomic_store_n(&g_head, g_pos + g_need, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);   /* against X's look at the head after it says it sleeps */
    ft_entries++;
    if (__atomic_load_n(&g_sleeping, __ATOMIC_RELAXED)) wake();
    if (ft_on == 2) ft_drain();
}
void ft_drain(void) {
    uint32_t h = g_head;
    for (int k = 0; ld(&g_tail) != h;) pause_n(&k);
}
static void h_sync(const ft_w* a) { ((void (*)(void*))a[0])((void*)a[1]); }
void ft_sync(void (*fn)(void*), void* arg) {
    ft_w* a = ft_begin(h_sync, 2);
    a[0] = (ft_w)fn, a[1] = (ft_w)arg;
    ft_end();
    ft_drain();
    ft_syncs++;
}

/* ---- X ---- */
static void x_wait(uint32_t t) {
    for (int k = 0; k < 4000; k++) {   /* ~tens of us: R's next entry is usually that close */
        if (ld(&g_head) != t) return;
        if (!(k & 63)) guest_com_block_yield();   /* the main thread's calls in while R walks */
    }
    pthread_mutex_lock(&g_mu);
    __atomic_store_n(&g_sleeping, 1, __ATOMIC_SEQ_CST);
    while (ld(&g_head) == t) pthread_cond_wait(&g_cv, &g_mu);
    __atomic_store_n(&g_sleeping, 0, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&g_mu);
}
int drv_ok(const char* what, int r);   /* vita_main.c */
static void* x_main(void* unused) {
    (void)unused;
#ifdef __vita__
    {   /* DRV_FRONT_CORES=mask (default 3: cores 0 and 1, beside the main thread and the GL worker) */
        const char* m = getenv("DRV_FRONT_CORES");
        int mask = m ? (int)strtol(m, NULL, 0) & 7 : 3;
        drv_ok("the front thread's cores", sceKernelChangeThreadCpuAffinityMask(0, (mask ? mask : 3) << 16));
    }
    ft_xtid = sceKernelGetThreadId();   /* past rthread.c's machine gate */
#endif
    hle_free_thread_init();   /* a guest state of its own: the profiler's marks, the device lock's holder */
#if DRV_FT_BUILD
    ft_role = 2;
#endif
    for (;;) {
        uint32_t t = g_tail, h = ld(&g_head);
        if (t == h) { x_wait(t); continue; }
        uint64_t t0 = hle_now_us();
        while (t != h) {
            uint32_t at = t & FT_MASK, len = (uint32_t)g_ring[at];
            ft_fn fn = (ft_fn)g_ring[at + 1];
            if (fn) {
                guest_com_block_yield();   /* the main thread's device calls between ours, as R let them in */
                fn(&g_ring[at + 2]);
            }
            t += len;
            __atomic_store_n(&g_tail, t, __ATOMIC_RELEASE);
            if (t == h) h = ld(&g_head);
        }
        g_xbusy += hle_now_us() - t0;
    }
    return NULL;
}

void ft_start(void) {
    const char* e = getenv("DRV_FRONT_THREAD");
    if (!e || !atoi(e) || g_ring) return;
    if (!DRV_FT_BUILD) { fprintf(stderr, "[front] DRV_FRONT_THREAD ignored: built without DRV_FT_BUILD\n"); return; }
    g_ring = (ft_w*)malloc(FT_N * sizeof(ft_w));
    if (!g_ring) { fprintf(stderr, "[front] no ring: off\n"); return; }
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256u << 10);
    pthread_t th;
    int r = pthread_create(&th, &at, x_main, NULL);
    pthread_attr_destroy(&at);
    if (r) { fprintf(stderr, "[front] no thread (%d): off\n", r); return; }
    ft_on = atoi(e);
    fprintf(stderr, "[front] the effects' commits and the device's front run on a thread of their own%s\n",
            ft_on == 2 ? " (R waits after every call: the check)" : "");
}

/* the render block's ends: X holds the device's lock the block through (as R
 * did), and lets the objects freed since the last block go first */
static void h_block_begin(const ft_w* a) { (void)a; guest_com_block_hold(1); gl9_reap(); }
static void h_block_end(const ft_w* a) {
    (void)a;
    guest_com_block_hold(0);
    if (guest_com_leave) guest_com_leave();
}
void ft_block_begin(void) {
    gl9_ft_mirror();   /* X is idle: the last block was drained */
    ft_begin(h_block_begin, 0);
    ft_end();
}
void ft_block_end(void) {
    ft_begin(h_block_end, 0);
    ft_end();
    ft_drain();
}

/* rthread.c's [frame] line, every 300 frames */
void ft_report(void) {
    static uint32_t e0, s0;
    static uint64_t b0;
    if (!ft_on) return;
    fprintf(stderr, "[front] a frame: %.0f entries, %.1f waited for, thread X %.1f ms at work\n", (ft_entries - e0) / 300.0,
            (ft_syncs - s0) / 300.0, (double)(g_xbusy - b0) / 300e3);
    e0 = ft_entries, s0 = ft_syncs, b0 = g_xbusy;
}
