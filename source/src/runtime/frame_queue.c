/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* frame_queue.c - input lag: when the game's next step may begin (included by rthread.c).
 * At a steady 30 fps the queue in front of the screen fills up and never empties: every picture waited behind two others, and
 * its finished lists waited for the end of the next step before that. rc3, pad to screen: 160 ms (run 718).
 * Now (1) the lists go to the draw as soon as the traversal is through with them, from the wait below or between two world
 * ticks (hand_over, rthread.c), and (2) while driving a step, and its pad reading, begins DRV_LAG refreshes before its
 * picture's turn on the screen: 6 = 100 ms (the default: runs 727 and 728), 7 = 117, 5 = 83, 4 = 67, 8 = 133. Up to three pictures are in work at once: in Miami
 * at night one takes about 75 ms, and two at a time gave 23 to 27 fps (run 724). None is begun earlier than its turn asks for.
 * Nothing makes more pictures wait by itself. DRV_LAG=0: the queue may fill, as up to rc3.
 * The net: a count gone wrong would cost the longest wait at every picture. Eight such waits in a row, all of them in play, and
 * the pacing is off (rc3's queue), with a line that says why. A queue that is only full empties within five: each wait shows more
 * pictures than it lets begin. Pictures that are not play's in between start the count anew: outside the world the draws jump
 * from 40 to 600, play came and went, and the waits added up over the gaps (rc4e, simulator, 26 December). After NET_CALM
 * without play (a menu, a pause, a load) it is on again, NET_MAX times a session.
 * DRV_LAG_TURN=n and DRV_LAG_WAYS=0,6,7: a test, the ways by turns of n pictures. */
#include "lag_measure.c"
#define NET_CALM 2000000u
#define NET_MAX 5
#define FQ_WAIT_US 60000u   /* never longer than this for the screen */
extern volatile uint32_t drv_main_frames;
int drv_lag_fresh;          /* the pad is read again after the wait (dinput8.c) */
static int hand_over(void);
static int wj_run(void);
#ifdef DRV_SIM_PRE_H   /* a test: DRV_LAG_BREAK=n,m,s: from play's picture n on the count is 3 too high, for m pictures; s=1: as if none were shown */
static int g_brk_n = -1, g_brk_m, g_brk_s, g_brk_at;
static int lag_broken(void) {
    if (g_brk_n < 0) { const char* e = getenv("DRV_LAG_BREAK"); g_brk_n = 0; if (e) sscanf(e, "%d,%d,%d", &g_brk_n, &g_brk_m, &g_brk_s); }
    return g_brk_n && g_brk_at >= g_brk_n && g_brk_at < g_brk_n + g_brk_m;
}
#else
#define lag_broken() 0
#define g_brk_s 0
#endif
static int lag_ahead(void) {   /* pictures begun and not yet shown: with the traversal, the draw, the swap, the screen */
    int un = g_unpres, q = (int)(g_pr_n - g_sw_done), s = (int)(g_sw_add - g_sw_shown);
    return un + (q > 0 ? q : 0) + (s > 0 ? s : 0) + (g_tjob.pending != 0);
}
static int lag_due(void) {
    int a = lag_ahead() + (lag_broken() ? 3 : 0), way = drv_lag_mode;
    if (a > (way > 7 ? 3 : 2)) return 0;
    /* its turn: two refreshes a picture after the newest shown one's */
    int64_t at = (int64_t)g_flip + ((int64_t)2 * (a + 1) - way) * (int64_t)LM_REFRESH;
    return (int64_t)hle_now_us() >= at;
}
static void lag_gate(int play) {   /* main, a frame function done: before the next step reads the pad */
    static int up, row, turn, nt, ways[8], nways, at;
    static uint64_t last, calm;
    static int net, trips;   /* net: the way to go back to; 0: not tripped */
    static uint32_t shown0;
    if (!up) {
        const char* e = getenv("DRV_LAG");
        up = 1;
#if defined(__arm__)
        drv_lag_mode = e ? atoi(e) : 6;
#else
        drv_lag_mode = e ? atoi(e) : 0;
#endif
        if (drv_lag_mode && (drv_lag_mode < 4 || drv_lag_mode > 8)) drv_lag_mode = 6;
        turn = getenv("DRV_LAG_TURN") ? atoi(getenv("DRV_LAG_TURN")) : 0;
        for (const char* w = getenv("DRV_LAG_WAYS"); w && *w && nways < 8;) { char* z; long v = strtol(w, &z, 10); if (z == w) break; ways[nways++] = v == 0 || (v >= 4 && v <= 8) ? (int)v : 6; w = *z ? z + 1 : z; }
        if (nways) drv_lag_mode = ways[0];
        if (drv_lag_mode) fprintf(stderr, "[lag] a step begins %d refreshes before its picture's turn\n", drv_lag_mode);
        else fprintf(stderr, "[lag] the screen's queue may fill\n");
    }
    if (!play) {
        if (!g_tjob.pending) g_unpres = 0;
        last = 0, row = 0;
        if (net) {
            uint64_t now = hle_now_us();
            if (!calm) calm = now;
            else if (now - calm > NET_CALM && trips < NET_MAX) {
                drv_lag_mode = net, net = 0;
                fprintf(stderr, "[lag] on again at frame %u: %d refreshes\n", (unsigned)drv_main_frames, drv_lag_mode);
            }
        }
        return;
    }
    calm = 0;
#ifdef DRV_SIM_PRE_H
    g_brk_at++;
#endif
    uint64_t t0 = hle_now_us();
    if (last && t0 - last > 200000) fprintf(stderr, "[lag] a stop of %u ms at %u ms (frame %u)\n", (unsigned)((t0 - last) / 1000), (unsigned)(last / 1000), (unsigned)drv_main_frames);
    if (!last) { g_play_t0 = t0; g_each_n = 0; __atomic_store_n(&g_each_full, 0, __ATOMIC_RELEASE); }
    last = t0;
    lag_say(0);
    if (lm_each()) lag_say_each();
    if (turn > 0 && nways > 1 && ++nt >= turn) lag_say(1), nt = 0, at = (at + 1) % nways, drv_lag_mode = ways[at];
    FTR('X', (uint32_t)drv_lag_mode + 1);
    if (!drv_lag_mode) return;
    hle_block_begin();         /* the game's other threads may run meanwhile */
    int late = 0;
    for (;;) {
        if (g_tjob.pending && !__atomic_load_n(&g_tbusy, __ATOMIC_ACQUIRE)) { hle_block_end(); hand_over(); hle_block_begin(); }
        if (lag_due()) break;
        if (hle_now_us() - t0 > FQ_WAIT_US) { late = 1; break; }
        if (!wj_run()) sceKernelDelayThread(200);
    }
    hle_block_end();
    if (!late) row = 0;
    else {
        if (!row++) shown0 = g_sw_shown;
        if (row == 8) {
            uint32_t s = lag_broken() && g_brk_s ? 0 : g_sw_shown - shown0;
            net = drv_lag_mode, drv_lag_mode = 0, row = 0, trips++;
            fprintf(stderr, "[lag] off, time %d, at frame %u: 8 waits of %u ms in a row; %s (%u shown meanwhile; %u begun, %u shown; ahead: %d drawn, %d to swap, %d on the way to the screen, %d in the traversal)%s\n",
                    trips, (unsigned)drv_main_frames, FQ_WAIT_US / 1000u, s ? "the count is wrong, pictures were shown" : "the screen showed nothing", (unsigned)s,
                    (unsigned)g_sw_try, (unsigned)g_sw_shown, g_unpres, (int)(g_pr_n - g_sw_done), (int)(g_sw_add - g_sw_shown), g_tjob.pending != 0,
                    trips < NET_MAX ? "; on again after the next menu, pause or load" : "; for good");
        }
    }
    drv_lag_fresh = 1;
    FTR('W', (uint32_t)(hle_now_us() - t0) + 1);
}
