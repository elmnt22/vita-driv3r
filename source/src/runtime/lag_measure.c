/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* lag_measure.c - how long from the pad to the screen, for every picture of play ("[lag]" lines, one every 600 pictures).
 * Included by rthread.c; the same file measures the older build, so that the two can be compared.
 * The time travels with the picture's own data: the newest pad reading when its traversal starts (the world it shows has
 * had that reading's ticks), over the hand-over to the draw, the Present and the swap, to the display callback. The picture
 * is on the screen from the refresh after that. Up to rc4b the reading of the NEXT step was taken, a whole game frame too
 * new: rc3's "112 ms" of run 718 are 160.
 * Pictures are counted at the swap and told by their buffer's address when shown. */
#define LM_REFRESH 16683u
#ifndef FTR
#define FTR(what, arg) ((void)0)   /* the older sources have no frame trace */
#endif
volatile uint64_t drv_pad_us;    /* dinput8.c: when the pad was read last */
volatile uint64_t drv_pad_ts;    /* dx_vita.c: the system's own time of that sample */
static volatile uint32_t g_sw_add, g_sw_try, g_sw_shown, g_pr_n, g_sw_done;   /* swaps in the queue, begun, shown; the game's Presents, theirs done */
static void* volatile g_sw_addr[16];
static volatile int g_unpres;    /* a picture handed to the draw, not presented yet */
typedef struct { uint64_t pad, hand, pres; int ov; } lm_t;
static lm_t g_lm_trav, g_lm_job, g_lm_drawn, g_lm_pr[8], g_lm_sw[16];   /* a picture's times on its way; pad 0: not measured */
static volatile uint64_t g_flip;   /* the newest shown picture's time on the screen */
static volatile uint32_t g_lm_n, g_lm_h[400], g_lm_part[4], g_late, g_late4, g_early, g_ph10;
static volatile uint32_t g_age_n, g_age_us, g_age_no;
/* a test's: DRV_LAG_EACH=n: the first n pictures of play after every start, pause or load, one by one ("[lage]" lines, written when
 * the n are full, so that nothing is written meanwhile); DRV_LAG_RESERVE=1: how long before its refresh each picture was ready ("[lagr]"). */
#define LM_EACH 512
static struct { uint16_t ms, hand, pres, left; uint8_t dv, ov; } g_each[LM_EACH];
static volatile uint32_t g_each_n, g_each_full, g_lm_r[17];
static volatile int g_lm_ov;     /* the traversal runs beside the draw */
static volatile uint64_t g_play_t0;   /* main: when this stretch of play began */
static int lm_env(const char* k, int max) { const char* e = getenv(k); int v = e ? atoi(e) : 0; return v < 0 ? 0 : v > max ? max : v; }
static int lm_each(void) { static int n = -1; if (n < 0) n = lm_env("DRV_LAG_EACH", LM_EACH); return n; }
int drv_lag_mode;
extern int drv_tick_lock_play;
static void lm_world(void) { g_lm_trav.pad = drv_tick_lock_play ? drv_pad_us : 0; }   /* main: the traversal starts */
static void lm_kick(int trav) {      /* main: the lists go to the draw */
    g_lm_job.pad = trav ? g_lm_trav.pad : 0, g_lm_job.hand = hle_now_us(), g_lm_job.ov = g_lm_ov, g_unpres = 1;
    g_lm_trav.pad = 0;
}
static void lm_drawn(void) { g_lm_drawn = g_lm_job; }                    /* the draw's thread: the lists are drawn, not presented */
void lag_present(void) {             /* the draw's thread, before the swap is queued */
    g_lm_drawn.pres = hle_now_us();
    g_lm_pr[g_pr_n & 7] = g_lm_drawn;
    g_lm_drawn.pad = 0;
    __atomic_add_fetch(&g_pr_n, 1, __ATOMIC_SEQ_CST);
    g_unpres = 0;
}
#if defined(__vita__) && !defined(__arm__)   /* the simulator only */
static volatile int g_sim_show;
/* DRV_LAG_PROOF=1, the measure's own proof: a line for every change of the pad and for every picture with its reading and how
 * much its pixels differ from the picture before (gl_vita.c). lag2/proof.py: is the first picture counted with the changed
 * reading the first one that looks different? */
static int lm_proof(void) { static int on = -1; if (on < 0) on = getenv("DRV_LAG_PROOF") && atoi(getenv("DRV_LAG_PROOF")); return on; }
static volatile uint32_t g_proof_diff;
int lag_proof(uint32_t diff) { g_proof_diff = diff; return lm_proof(); }
#endif
void lag_swap_a(void* addr) {
    uint32_t n = g_sw_try + 1;
#if defined(__vita__) && !defined(__arm__)   /* the simulator's stand-in: the Vita's queue holds two behind the one shown */
    while (g_sim_show && g_sw_add - g_sw_shown > 2) sceKernelDelayThread(500);
#endif
    g_lm_sw[n & 15] = g_lm_pr[g_sw_done & 7];
#if defined(__vita__) && !defined(__arm__)
    if (lm_proof() && g_lm_sw[n & 15].pad) fprintf(stderr, "[proof] picture %u pad %llu diff %u\n", (unsigned)n, (unsigned long long)g_lm_sw[n & 15].pad, (unsigned)g_proof_diff);
#endif
    g_sw_addr[n & 15] = addr;
    __atomic_store_n(&g_sw_try, n, __ATOMIC_SEQ_CST);
    FTR('S', n);
}
void lag_swap_b(void) {
    __atomic_store_n(&g_sw_add, g_sw_try, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&g_sw_done, 1, __ATOMIC_SEQ_CST);
    FTR('s', 0);
}
void lag_display(void* fb, uint32_t vc) {   /* vitaGL's display callback, one a picture in order; the picture shows from the next refresh */
    uint32_t n = g_sw_shown + 1, t = g_sw_try;
    if ((int32_t)(t - n) < 0 || g_sw_addr[n & 15] != fb) {
        uint32_t k = t;
        while (k + 3 > t && (int32_t)(k - g_sw_shown) > 0 && g_sw_addr[k & 15] != fb) k--;
        if ((int32_t)(k - g_sw_shown) <= 0 || g_sw_addr[k & 15] != fb) return;   /* none of ours */
        n = k;
    }
    /* the refresh's own time: the earliest seen, carried on by a little more than the 16,683.3 us it takes (a slower clock would add up otherwise) */
    static uint64_t base;
    static uint32_t vlast;
    static int was;   /* the picture before was one of play too */
    uint64_t t1 = hle_now_us();
    uint32_t dv = vc - vlast;
    if (!base || dv > 60) base = t1;
    else base += (uint64_t)dv * 16685u;
    if (t1 < base || t1 - base > 17500u) base = t1;
    uint64_t flip = base + LM_REFRESH;
    lm_t m = g_lm_sw[n & 15];
    if (m.pad && flip > m.pad && flip - m.pad < 1000000u) {
        uint32_t d = (uint32_t)(flip - m.pad), ms = d / 1000;
        g_lm_h[ms < 399 ? ms : 399]++;
        g_lm_part[0] += (uint32_t)(m.hand - m.pad) / 10, g_lm_part[1] += (uint32_t)(m.pres - m.pad) / 10;
        g_lm_part[2] += (uint32_t)(t1 - m.pad) / 10, g_lm_part[3] += d / 10;
        if (t1 - base > 10000u) g_ph10++;
        if (was && dv == 3) g_late++;
        if (was && dv > 3) g_late4++;
        if (was && dv == 1) g_early++;
        g_lm_n++;
        {
            const uint32_t left = t1 - base < LM_REFRESH ? (uint32_t)(LM_REFRESH - (t1 - base)) : 0;
            g_lm_r[left / 1000 < 16 ? left / 1000 : 16]++;
            static uint64_t seen;   /* the stretch of play the list is of */
            const uint64_t st = g_play_t0;
            if (lm_each() && !g_each_full) {
                if (seen != st) seen = st, g_each_n = 0;
                const uint32_t i = g_each_n;
                if (m.pad >= st && i < (uint32_t)lm_each()) {
                    g_each[i].ms = (uint16_t)(d / 100), g_each[i].hand = (uint16_t)((m.hand - m.pad) / 100), g_each[i].pres = (uint16_t)((m.pres - m.pad) / 100);
                    g_each[i].left = (uint16_t)(left / 100), g_each[i].dv = (uint8_t)(dv > 255 ? 255 : dv), g_each[i].ov = (uint8_t)m.ov;
                    g_each_n = i + 1;
                    if (i + 1 == (uint32_t)lm_each()) __atomic_store_n(&g_each_full, 1, __ATOMIC_RELEASE);
                }
            }
        }
    }
    was = m.pad != 0, vlast = vc;
    g_flip = flip;
    __atomic_store_n(&g_sw_shown, n, __ATOMIC_SEQ_CST);
    FTR('Q', n);
}
void lm_pad(const void* in, uint32_t size) {   /* dinput8.c, the pad just read */
    uint64_t now = hle_now_us(), ts = drv_pad_ts;
    drv_pad_us = now;
    (void)in, (void)size, (void)ts;
#if defined(__vita__) && !defined(__arm__)
    if (lm_proof()) {
        static uint32_t was;
        uint32_t h = 2166136261u;
        for (uint32_t i = 0; i < size; i++) h = (h ^ ((const uint8_t*)in)[i]) * 16777619u;
        if (h != was) fprintf(stderr, "[proof] input %llu\n", (unsigned long long)now), was = h;
    }
#endif
#if defined(__arm__)
    if (!drv_tick_lock_play || !ts) return;
    uint64_t a = now - ts;
    if (a > 200000u) a = sceKernelGetSystemTimeWide() - ts;   /* whichever clock it is by */
    if (a > 200000u) { g_age_no++; return; }
    g_age_us += (uint32_t)a, g_age_n++;
#endif
}
static uint32_t lm_at(const uint32_t* h, uint32_t n, uint32_t per1000) {
    uint32_t s = 0, k = 0;
    while (k < 399 && (s += h[k]) * 1000ull < (uint64_t)n * per1000) k++;
    return k;
}
static void lag_say_each(void) {   /* main: the list, once it is full; tenths of a ms: pad to screen/to the hand-over/to the Present/left before the refresh/refreshes the picture before was shown, * = beside the draw */
    static uint64_t told; static uint32_t start;
    if (!__atomic_load_n(&g_each_full, __ATOMIC_ACQUIRE)) return;
    if (told != g_play_t0) told = g_play_t0, start++;
    else return;   /* this stretch's is written: the next one begins with the next start (lag_gate) */
    char b[1000]; int at = 0;
    for (uint32_t i = 0; i < (uint32_t)lm_each(); i++) {
        at += snprintf(b + at, sizeof b - at, " %u/%u/%u/%u/%u%s", g_each[i].ms, g_each[i].hand, g_each[i].pres, g_each[i].left, g_each[i].dv, g_each[i].ov ? "*" : "");
        if (at > (int)sizeof b - 48 || i + 1 == (uint32_t)lm_each()) fprintf(stderr, "[lage] start %u to %u |%s\n", (unsigned)start, (unsigned)(i + 1), b), at = 0;
    }
}
static void lag_say(int force) {   /* main: a line every 600 pictures, or at a change of way */
    uint32_t n = g_lm_n, h[400], p[4];
    if (n < 600 && !(force && n)) return;
    for (int i = 0; i < 400; i++) h[i] = g_lm_h[i], g_lm_h[i] = 0;
    for (int i = 0; i < 4; i++) p[i] = g_lm_part[i], g_lm_part[i] = 0;
    double k = 100.0 * n;
    fprintf(stderr, "[lag] way %d: %u pictures of play, pad to screen %.1f ms (middle %u, 90%% %u, 99%% %u; to the hand-over %.1f, the Present %.1f, the callback %.1f), "
            "3 refreshes %u, 4 or more %u, 1 %u, little reserve %u; pad sample %.1f ms old (%u, unknown %u)\n",
            drv_lag_mode, (unsigned)n, p[3] / k, (unsigned)lm_at(h, n, 500), (unsigned)lm_at(h, n, 900), (unsigned)lm_at(h, n, 990), p[0] / k, p[1] / k, p[2] / k,
            (unsigned)g_late, (unsigned)g_late4, (unsigned)g_early, (unsigned)g_ph10, g_age_n ? g_age_us / 1e3 / g_age_n : 0.0, (unsigned)g_age_n, (unsigned)g_age_no);
    char b[1200];   /* every picture's time in whole ms, for sums over a minute or a city (lag2/sums.py) */
    int at = 0;
    for (int i = 0; i < 400 && at < (int)sizeof b - 24; i++) if (h[i]) at += snprintf(b + at, sizeof b - at, " %d:%u", i, (unsigned)h[i]);
    fprintf(stderr, "[lagh] way %d at %u ms late %u %u |%s\n", drv_lag_mode, (unsigned)(hle_now_us() / 1000), (unsigned)g_late, (unsigned)g_late4, b);
    static int rs = -1;
    if (rs < 0) rs = lm_env("DRV_LAG_RESERVE", 1);
    if (rs) {
        at = 0;
        for (int i = 0; i < 17; i++) at += snprintf(b + at, sizeof b - at, " %d:%u", i, (unsigned)g_lm_r[i]);
        fprintf(stderr, "[lagr] ready before the refresh, whole ms |%s\n", b);
    }
    for (int i = 0; i < 17; i++) g_lm_r[i] = 0;
    g_lm_n = g_late = g_late4 = g_early = g_ph10 = g_age_n = g_age_us = g_age_no = 0;
}
#if defined(__vita__) && !defined(__arm__)
static void* lag_sim_show(void* u) {   /* the simulator's screen: the next picture every second refresh, or later */
    const uint64_t T = 33367;
    uint64_t next = 0;
    (void)u;
    for (;;) {
        while (g_sw_add == g_sw_shown) sceKernelDelayThread(200);
        uint64_t now = hle_now_us();
        while (next && next + T / 2 < now) next += T / 2;
        if (!next) next = now;
        FTR('D', (uint32_t)(now / (T / 2)));
        lag_display(g_sw_addr[(g_sw_shown + 1) & 15], (uint32_t)(now / (T / 2)));
        next += T;
        while (hle_now_us() < next) sceKernelDelayThread(200);
    }
    return 0;
}
void lag_sim_start(void) { pthread_t t; if (!g_sim_show && (drv_lag_mode || getenv("DRV_LAG_SHOW"))) g_sim_show = 1, g_sw_shown = g_sw_add, pthread_create(&t, NULL, lag_sim_show, NULL); }
#endif
