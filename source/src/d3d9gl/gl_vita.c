/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* gl_vita.c - vitaGL at the Vita's native 960x544, for the Vita build of d3d9gl.
 * The screen is the window, so the game's window handle is not used. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/gxm.h>
#include <vitashark.h>
#include "gl_api.h"
#include "../runtime/frame_trace.h"

#define VITA_W 960
#define VITA_H 544

/* rthread.c (frame_queue.c): the pictures counted from the Present to the screen */
void lag_present(void); void lag_swap_a(void*); void lag_swap_b(void); void lag_display(void*, uint32_t);
#ifdef DRV_SIM_PRE_H
void lag_sim_start(void);
static int g_lagb; static char g_lagm[3];
#define LAG_ADDR (&g_lagm[g_lagb++ % 3])
#else
extern void* gxm_color_surfaces_addr[]; extern unsigned int gxm_back_buffer_index;
#define LAG_ADDR gxm_color_surfaces_addr[gxm_back_buffer_index]
#endif
static int g_up;
static int g_interval = -1;

/* Frame pacing ("[pace]" lines): how many vblanks each frame of play stayed
 * on screen. vitaGL's display callback runs once a frame on its display queue,
 * just before the frame's sceDisplaySetFrameBuf; each frame shows from the
 * vblank after that, so the vcount between two callbacks is how long the
 * earlier one was shown. At the 30 fps lock (DRV_VSYNC=2), 2 is on time, 3 a
 * frame shown for 50 ms, 4+ worse. Only frames of play (200+ draws, no movie,
 * interval 2) count; a summary every 600 of them. D3D9GL_PACE=0 turns it off. */
#ifndef DRV_SIM_PRE_H
#include <psp2/display.h>
static volatile uint32_t g_pace_hist[6];   /* [d] frames shown d vblanks, [5] 5 or more */
static volatile int g_pace_play;
static uint32_t g_pace_last;
uint64_t hle_now_us(void);
/* present to display (P2, work/fable_feel_review_20261207.md): each Present's
 * time (glwin_swap, the render thread) in a ring by swap number; the display
 * callback for the same flip (they run in order, one a swap) takes the time
 * since. The pipeline's depth behind the game's Present, in ms. */
static volatile uint64_t g_lat_at[16];
static volatile uint32_t g_lat_swaps, g_lat_shown;
static volatile uint64_t g_lat_sum, g_lat_n, g_lat_max;
static void pace_display_cb(void* fb) {
    (void)fb;
    uint32_t vc = (uint32_t)sceDisplayGetVcount();
    FTR('D', vc);
    lag_display(fb, (uint32_t)vc);
    if (g_pace_last && g_pace_play) {
        uint32_t d = vc - g_pace_last;
        g_pace_hist[d >= 5 ? 5 : d]++;
    }
    g_pace_last = vc;
    /* more flips than the game's swaps (movies, the swaps for upload room):
     * those match no Present, so the count never runs ahead of the swaps */
    if (g_lat_shown >= g_lat_swaps) { g_lat_shown = g_lat_swaps; return; }
    uint32_t k = g_lat_shown++;
    if (g_lat_swaps - k > 15) { g_lat_shown = g_lat_swaps; return; }   /* fell behind: start again */
    if (g_pace_play) {
        uint64_t d = hle_now_us() - g_lat_at[k & 15];
        if (d < 500000) { g_lat_sum += d, g_lat_n++; if (d > g_lat_max) g_lat_max = d; }
    }
}
static int pace_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("D3D9GL_PACE") || atoi(getenv("D3D9GL_PACE"));
    return on;
}
static void pace_report(void) {   /* the worker, at a swap */
    uint32_t h[6], n = 0;
    for (int i = 0; i < 6; i++) n += h[i] = g_pace_hist[i];
    if (n < 600) return;
    for (int i = 0; i < 6; i++) __atomic_fetch_sub(&g_pace_hist[i], h[i], __ATOMIC_RELAXED);
    double k = 100.0 / n;
    uint64_t ls = g_lat_sum, ln = g_lat_n, lm = g_lat_max;
    g_lat_sum = g_lat_n = g_lat_max = 0;
    fprintf(stderr, "[pace] %u frames of play: on time (2 vblanks) %.1f%%, 3 %.1f%%, 4 %.1f%%, 5+ %.1f%% (1: %u), "
            "shown at %.1f fps; present to display %.1f ms (max %.1f)\n", (unsigned)n, h[2] * k, h[3] * k, h[4] * k, h[5] * k,
            (unsigned)(h[0] + h[1]), 60.0 * n / (h[1] + 2.0 * h[2] + 3.0 * h[3] + 4.0 * h[4] + 5.0 * h[5] + 1e-9),
            ln ? ls / 1e3 / ln : 0.0, lm / 1e3);
}
#endif

/* the shader compiler's own messages, which vitaGL does not pass on */
static void shark_log(const char* msg, shark_log_level level, int line) {
    static const char* const k_level[] = { "info", "warning", "error" };
    fprintf(stderr, "[shark] %s, line %d: %s\n", k_level[level <= SHARK_LOG_ERROR ? level : SHARK_LOG_ERROR], line, msg);
}

/* vitaGL's own error messages when it is built with LOG_ERRORS and its
 * vgl_log pointed here (E:/armtest/deps/vitaGL_drv_log); the first 300 only */
#include <stdarg.h>
void vgl_log_hook(const char* fmt, ...) {
    static int n;
    if (n >= 300) return;
    n++;
    va_list ap;
    va_start(ap, fmt);
    fputs("[vgl] ", stderr);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static int g_all_fast, g_half = -1;
/* Vertex shaders compiled at O2 without fast maths: with Ofast + fastmath the
 * compiler fused and reordered each shader's position maths its own way, and
 * a window drawn by one shader over the wall of another (the same plane, no
 * depth bias) fought it in stripes (user, 2026-11-20). D3D9GL_VS_FAST=1 for
 * the old setting. */
int glwin_vs_precise(void) {
    static int on = -1;
    if (on < 0) { const char* e = getenv("D3D9GL_VS_FAST"); on = !(e && atoi(e)); }
    return on && !g_all_fast;
}
/* the options of the shaders compiled from here (d3d9gl_dev.c compile):
 * half for pixel shaders with D3D9GL_PS_HALF; vitaGL reads them at each compile */
void glwin_shader_half(int half) {
    if (half == g_half) return;
    g_half = half;
    if (half == 2) vglSetupRuntimeShaderCompiler(SHARK_OPT_DEFAULT, GL_FALSE, GL_FALSE, GL_FALSE);
    else vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, GL_TRUE, half || g_all_fast, g_all_fast);
}

/* the half-size pass (d3d9gl_dev.c): the bound framebuffer keeps its depth
 * across a switch away and back, and the texture bound to the active unit
 * reads it (the read framebuffer's, w x h) */
void glwin_keep_depth(void) {
#ifndef DRV_SIM_PRE_H
    vglFramebufferKeepDepth();
#endif
}
void glwin_depth_texture(int w, int h) {
#ifdef DRV_SIM_PRE_H
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, 0, 0, w, h, 0);   /* the desktop: a copy */
#else
    (void)w, (void)h;
    vglTexImageDepthBuffer(GL_TEXTURE_2D);   /* the Vita: the depth buffer's own memory */
#endif
}

int glwin_create(uint32_t wnd) {
    (void)wnd;
    if (g_up) return 1;
    shark_install_log_cb(shark_log);
    /* fast maths, but full precision: fastprecision computes in halves, and
     * Miami's world positions (thousands of units) and skinning matrices came
     * out as spikes and stretched people. D3D9GL_SHADER_FAST=1 for the old
     * all-fast setting, to compare. */
    const char* fast = getenv("D3D9GL_SHADER_FAST");
    g_all_fast = fast && atoi(fast);
    vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, GL_TRUE, g_all_fast, g_all_fast);
    /* vitaGL's RAM pools uncached, as UG2 has them: the CPU writes texels and
     * vertices there for the GPU, and nothing has to be written back from the
     * cache first. D3D9GL_CACHEDMEM=1 for cached pools, to compare. */
    const char* cached = getenv("D3D9GL_CACHEDMEM");
    vglUseCachedMem(cached && atoi(cached) ? GL_TRUE : GL_FALSE);
    /* compile at glCompileShader, so a shader that does not translate fails
     * there (its log shown, its programs skipped). The default postpones it to
     * glLinkProgram, which then crashes on the failed half. GLOBAL, not
     * SHADER_PAIR: d3d9gl shares one compiled shader among many programs. */
    vglSetSemanticBindingMode(VGL_MODE_GLOBAL);
    /* The generators declare two colors, eight texcoords and fog in every
     * shader. Automatic GLOBAL binding puts all eleven into ten TEXCOORD
     * slots. Give the shared interface stable, separate semantics instead.
     * This SDK header spells the name as char **, but the stock archive
     * passes the argument directly to strcpy (a single string). */
    vglAddSemanticBinding((const GLchar *const *)"v_c0", 0, VGL_TYPE_COLOR);
    vglAddSemanticBinding((const GLchar *const *)"v_c1", 1, VGL_TYPE_COLOR);
    vglAddSemanticBinding((const GLchar *const *)"v_fog", 0, VGL_TYPE_FOG);
    for (int i = 0; i < 8; ++i) {
        char name[16];
        snprintf(name, sizeof name, "v_t%d", i);
        vglAddSemanticBinding((const GLchar *const *)name, i, VGL_TYPE_TEXCOORD);
    }
    SceKernelFreeMemorySizeInfo mem = { sizeof mem };
    sceKernelGetFreeMemorySize(&mem);
    fprintf(stderr, "[gl] free before vitaGL: user %u MB, cdram %u MB, phycont %u MB\n",
            (unsigned)(mem.size_user >> 20), (unsigned)(mem.size_cdram >> 20), (unsigned)(mem.size_phycont >> 20));
    /* vitaGL takes all free memory but a threshold in each kind: 8 MB of
     * user memory, kept for thread stacks, and 1 MB of phycont; a city's
     * textures want all the rest. Its result is not success: it is GL_TRUE
     * only when the size asked for was too big and it fell back to a smaller
     * one.
     * Its circular pool, a frame's streamed vertices and uniforms in each of
     * the three display buffers, is 32 MB by default, out of the same user
     * memory; the game streams under 1 MB a frame (the peak is on the [gl] lines), so
     * it is 8 MB, or VGL_CIRCULAR_MB. A frame past it falls back to
     * allocations, slower but correct. */
    const char* cmb = getenv("VGL_CIRCULAR_MB");
    vglSetCircularPoolSize((cmb ? atoi(cmb) : 8) * 1024 * 1024);
    /* and ReadFile's read-ahead buffer (win32hle, HLE_READAHEAD_KB, 12 MB): the
     * RAM pool kept 45 MB free at the load's worst (Vita run 325) */
    const char* rak = getenv("HLE_READAHEAD_KB");
    uint32_t ra = ((uint32_t)(rak ? atoi(rak) : 12288) * 1024u + 0xFFFFFu) & ~0xFFFFFu;
#ifndef DRV_SIM_PRE_H
    {   /* D3D9GL_PARAMBUF_MB=n (test, GXM plan 0c): sceGxm's parameter buffer, 16 MB by default, out of
           the same user memory. A busy frame past it makes the GPU render the scene in parts. */
        const char* pb = getenv("D3D9GL_PARAMBUF_MB");
        if (pb && atoi(pb) >= 16) {
            vglSetParamBufferSize((uint32_t)atoi(pb) * 1024u * 1024u);
            fprintf(stderr, "[gl] parameter buffer %d MB%c", atoi(pb), 10);
        }
    }
#endif
#ifndef DRV_SIM_PRE_H
    {   /* D3D9GL_DISPLAY_BUFFERS=2: double buffering, one frame less queued
         * behind the game's Present (P2, work/fable_feel_review_20261207.md);
         * vitaGL's default is 3 */
        const char* db = getenv("D3D9GL_DISPLAY_BUFFERS");
        if (db && atoi(db) == 2) {
            vglUseTripleBuffering(GL_FALSE);
            fprintf(stderr, "[gl] display: double buffered\n");
        }
    }
#endif
#ifndef DRV_SIM_PRE_H
    { void vita_splash_end(void); vita_splash_end(); }   /* the boot splash's 2 s out, its buffer off the display */
#endif
    /* the last: the memory the system keeps for its dialogs, ~9 MB, left to it
     * for the keyboard of the Name Entry screen (name_entry.c). vitaGL took it
     * as one more pool; 50 MB of its others is free in play. */
    if (vglInitWithCustomThreshold(0, VITA_W, VITA_H, 8 * 1024 * 1024 + ra, 0, 1024 * 1024, 16 * 1024 * 1024, SCE_GXM_MULTISAMPLE_NONE))
        fprintf(stderr, "[gl] vitaGL could not use %dx%d\n", VITA_W, VITA_H);
    g_up = 1;
#ifndef DRV_SIM_PRE_H
    fprintf(stderr, "[gl] vitaGL pools: ram %u MB, cdram %u MB, phycont %u MB\n",   /* what the parameter buffer left */
            (unsigned)(vglMemTotal(VGL_MEM_RAM) >> 20), (unsigned)(vglMemTotal(VGL_MEM_VRAM) >> 20),
            (unsigned)(vglMemTotal(VGL_MEM_PHYCONT) >> 20));
#endif
    fprintf(stderr, "[gl] %s / %s / %s\n", (const char*)glGetString(GL_VENDOR),
            (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_VERSION));
    shark_install_log_cb(shark_log);
    shark_set_warnings_level(SHARK_WARN_SILENT);
#ifndef DRV_SIM_PRE_H
    if (pace_on()) vglSetDisplayCallback(pace_display_cb);
#endif
    gl9_prep_programs();   /* the listed programs the cache lacks, behind a progress screen, before the worker owns GL */
    glq_start();
    return 1;
}

/* vitaGL's circular pool (vgl.c), to log its frame peak */
extern uint8_t* circular_data_pool[];
extern uint8_t* circular_data_pool_ptr[];
extern uint8_t* circular_data_pool_limit[];
extern int vgl_circular_idx;
static int g_frame_ops;

/* A level load runs for tens of seconds between two Presents, uploading
 * thousands of textures. vitaGL stages each upload in the frame's circular
 * pool, and once that is full gives each its own allocation, freed only a few
 * swaps later; its list of those holds 16384 a frame, unchecked. Miami's
 * load ran the pools out that way (19 MB in one frame) and crashed in the
 * shader translator, which does not check its allocation. So an upload that
 * would overrun the pool, or one more than 8000 into a frame, first asks for
 * a swap (glwin_swap_now, the caller having bound the display): the screen
 * shows the last frame again. */
static uint32_t g_over;   /* bytes past the pool this frame, left to vitaGL's own allocations */
int glwin_pool_full(uint32_t bytes, int drawing) {
    glq_sync();   /* the pool is the worker's */
    uint8_t* p = circular_data_pool_ptr[vgl_circular_idx];
    if (++g_frame_ops >= 8000) return 1;
    if (p == circular_data_pool[vgl_circular_idx] || p + bytes <= circular_data_pool_limit[vgl_circular_idx]) return 0;
    /* A frame of play half drawn (the first frame after a load uploads ~5 MB,
     * run 357): a swap there leaves the scene's framebuffer mid-frame and
     * shows a display buffer nothing was blitted to; suspected for the user's
     * one-frame black triangles. Let vitaGL allocate the few uploads of such
     * a frame instead, up to 8 MB. */
    if (drawing && (g_over += bytes) <= 8u << 20) return 0;
    return 1;
}
extern volatile int drv_ime_on;   /* name_entry.c: the system's keyboard is up */
void glwin_swap_now(void) {
    glq_sync();
    sceGxmTransferFinish();   /* the next swap reuses the pool the queued transfers read */
    g_frame_ops = 0;
    g_over = 0;
    vglSwapBuffers(GL_FALSE);
}

/* win32hle's guest clocks (kernel32.c) */
extern volatile uint64_t hle_guest_cap_us;
void hle_guest_frame(void);
extern int gl9_frame_draws;   /* d3d9gl_dev.c: draws in the frame being presented */
int hle_bink_active(void);   /* win32hle/bink.c: successfully opened movies */
void drv_frame(void);          /* runtime/hle.c: the host's once-a-frame work on the game */

/* DRV_MAXDT_MS=n: a frame of play simulates at most about n ms; past that
 * the game's clocks run at 1/16 until the next Present, so a slow frame plays
 * in slow motion instead of stepping its physics through the whole gap. Only
 * frames of play (200+ draws): the loading screens pace themselves by the
 * clock (run 32). Never backwards: run 33's rewind left every timer the
 * frame set ~100 s in the future. DRV_MAXDT_B_MS=m switches between n and m
 * every 20 s (an A/B within one run), logging "[maxdt] n ms" at each switch. */
static void cap_frame_time(void) {
    static int cap_us = -1, cap_a, cap_b;
    static uint64_t next_switch;
    if (cap_us < 0) {
        cap_us = cap_a = getenv("DRV_MAXDT_MS") ? atoi(getenv("DRV_MAXDT_MS")) * 1000 : 0;
        cap_b = getenv("DRV_MAXDT_B_MS") ? atoi(getenv("DRV_MAXDT_B_MS")) * 1000 : 0;
    }
    if (cap_b) {
        uint64_t now = sceKernelGetProcessTimeWide();
        if (!next_switch) next_switch = now + 20000000u;
        else if (now >= next_switch) {
            next_switch = now + 20000000u;
            cap_us = cap_us == cap_a ? cap_b : cap_a;
            fprintf(stderr, "[maxdt] %d ms\n", cap_us / 1000);
        }
    }
    if (!cap_us) return;
    hle_guest_frame();
    hle_guest_cap_us = gl9_frame_draws >= 200 ? (uint64_t)cap_us : 0;
}

void glwin_swap(int interval) {
    /* DRV_VSYNC=n: vblanks a frame in place of the game's present interval
     * (0 none, 1 = 60 fps, 2 = 30 fps locked: vita_main.c's default) */
    static int force = -2;
    if (force == -2) force = getenv("DRV_VSYNC") ? atoi(getenv("DRV_VSYNC")) : -1;
    if (force >= 0) interval = force;
    /* Movies are paced by BinkWait already. At interval 2, a 25 fps movie
     * can only present at 33/67 ms intervals. Let it use every vblank
     * (33/50 ms), then restore the gameplay interval as its handle closes.
     * DRV_MOVIE_VSYNC can override this for on-device comparisons. Preserve
     * an explicit no-vsync setting. Resolve this before queuing the swap. */
    if (hle_bink_active() && interval > 0) {
        static int movie_interval = -1;
        if (movie_interval < 0) {
            const char* value = getenv("DRV_MOVIE_VSYNC");
            movie_interval = value ? atoi(value) : 1;
            if (movie_interval < 0) movie_interval = 1;
        }
        interval = movie_interval;
    }
    static int logged_interval = -1;
    if (logged_interval != interval) {
        fprintf(stderr, "[gl] present interval %d%s\n", interval, hle_bink_active() ? " (movie)" : "");
        logged_interval = interval;
    }
    /* A frame of play has 200 draws or more; facing a wall it can have fewer (190
     * at a house in Miami), so play goes on down to 60. Loading screens have 3. */
    static int play;
    play = gl9_frame_draws >= (play ? 60 : 200);
    cap_frame_time();
    drv_frame();
    FTR('P', (uint32_t)gl9_frame_draws);
#ifndef DRV_SIM_PRE_H
    g_lat_at[g_lat_swaps & 15] = hle_now_us(), g_lat_swaps++;   /* present to display: this swap's time */
#endif
    {   extern int drv_tick_lock_play;   /* hle.c DRV_TICKLOCK: world ticks locked to the display */
        drv_tick_lock_play = interval == 2 && play && !hle_bink_active(); }
#ifndef DRV_SIM_PRE_H
    g_pace_play = interval == 2 && play && !hle_bink_active();
#endif
#ifdef DRV_SIM_PRE_H
    lag_sim_start();
#endif
    lag_present();
    glq_swap(interval);
}

#ifdef DRV_SIM_PRE_H
int lag_proof(uint32_t);
static void proof_pixels(void) {
    static unsigned char px[2][960 * 544 * 4]; static int k;
    if (!lag_proof(0)) return;
    k ^= 1;
    (glReadPixels)(0, 0, 960, 544, GL_RGBA, GL_UNSIGNED_BYTE, px[k]);
    uint64_t s = 0;
    for (int i = 0; i < 960 * 544 * 4; i += 4) s += (uint32_t)abs(px[0][i] - px[1][i]);
    lag_proof((uint32_t)(s * 100 / (960 * 544)));
}
#endif
#ifdef DRV_SIM_PRE_H
/* DRV_HAND_CLEAR=1: the whole picture wiped before each of them, whatever the game itself clears */
void gl9_hand_clear(void) {
    static int on = -1; if (on < 0) on = getenv("DRV_HAND_CLEAR") && atoi(getenv("DRV_HAND_CLEAR"));
    if (!on) return;
    GLint sc = 0, m[4] = { 1, 1, 1, 1 };
    glGetIntegerv(GL_SCISSOR_TEST, &sc); glGetIntegerv(GL_COLOR_WRITEMASK, m);
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1); glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(m[0], m[1], m[2], m[3]); if (sc) glEnable(GL_SCISSOR_TEST);
}
/* rthread.c DRV_HAND_CHECK: pass 0 and 1 the same lists drawn at once, 2 where rc3 drew them */
void gl9_hand_check(int pass) {
    static unsigned char px[3][960 * 544 * 4];
    static uint32_t n, bad1, bad2, shots;
    glReadPixels(0, 0, 960, 544, GL_RGBA, GL_UNSIGNED_BYTE, px[pass]);
    if (pass != 2) return;
    uint32_t d[2] = { 0, 0 }, top[2] = { 0, 0 }; uint64_t lum = 0;
    for (int i = 0; i < 960 * 544 * 4; i += 4) {
        lum += px[0][i + 1];
        for (int k = 0; k < 2; k++) {
            int m = 0;
            for (int c = 0; c < 3; c++) { int x = abs(px[k][i + c] - px[k + 1][i + c]); if (x > m) m = x; }
            if (m > 4) d[k]++;
            if ((uint32_t)m > top[k]) top[k] = m;
        }
    }
    n++, bad1 += d[0] > 0, bad2 += d[1] > 0;
    if (d[1] || n % (getenv("DRV_HAND_CHECK")[0] == '1' && !getenv("DRV_HAND_CHECK")[1] ? 300 : 1) == 0)
        fprintf(stderr, "[hand] step %u: second drawing now against rc3's time: %u pixels differ (most %u); first against second drawing: %u (most %u), brightness %u; so far %u and %u steps\n", (unsigned)n, (unsigned)d[1], (unsigned)top[1], (unsigned)d[0], (unsigned)top[0], (unsigned)(lum / (960 * 544)), (unsigned)bad2, (unsigned)bad1);
    if ((d[1] > 0 && shots < 12) || n % 1500 == 20) {
        char p[96]; shots++;
        for (int k = 0; k < 3; k++) {
            snprintf(p, sizeof p, "E:/drv_native/scratch/hand/hand%u_%d.raw", (unsigned)n, k);
            FILE* f = (fopen)(p, "wb"); if (f) fwrite(px[k], 1, sizeof px[k], f), fclose(f);
        }
    }
}
#endif
/* the swap itself: on glq's worker when it runs */
void glwin_swap_gl(int interval) {
    static uint32_t peak;
    g_frame_ops = 0;
    g_over = 0;
    uint32_t used = (uint32_t)(circular_data_pool_ptr[vgl_circular_idx] - circular_data_pool[vgl_circular_idx]);
    if (used > peak + 256 * 1024) fprintf(stderr, "[gl] circular pool peak %u KB a frame\n", (peak = used) >> 10);
    if (interval != g_interval) {
        g_interval = interval;
#ifndef DRV_SIM_PRE_H
        /* vitaGL's own: its display queue waits this many vblanks a flip
         * (vglWaitVblankStart only knows 0 or 1) */
        extern uint32_t vsync_interval;
        vsync_interval = (uint32_t)interval;
#else
        (vglWaitVblankStart)((GLboolean)interval);
#endif
    }
#ifdef DRV_SIM_PRE_H
    proof_pixels();
#endif
    lag_swap_a(LAG_ADDR);
    (vglSwapBuffers)(drv_ime_on ? GL_TRUE : GL_FALSE);   /* true: with the system's dialog */
    lag_swap_b();
#ifndef DRV_SIM_PRE_H
    if (pace_on()) pace_report();
#endif
}

void glwin_set_client_size(int w, int h) { (void)w, (void)h; }

void glwin_client_size(int* w, int* h) {
    *w = VITA_W;
    *h = VITA_H;
}
