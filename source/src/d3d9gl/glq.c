/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* glq.c - vitaGL on a core of its own: the ring of queued GL calls (glq.h)
 * and the worker that runs them.
 *
 * The ring is words: a header (op | words << 8) and the call's arguments,
 * arrays inline. One producer (the guest thread holding the machine, which is
 * the one calling the device) and one consumer (the worker). The producer
 * wakes a sleeping worker only every so many words, at a sync and at a swap,
 * so a frame costs tens of wake-ups, not one per draw. A sync waits for the
 * worker to sleep on an empty ring; after it the caller owns GL until its
 * next queued call (the sim moves its GL context between the threads then:
 * desktop contexts belong to one thread at a time). */
#define GLQ_IMPL
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/processmgr.h>
#include "gl_api.h"
#include "glq.h"

enum {
    OP_WRAP, OP_ATTACH, OP_RELEASE, OP_ACTIVETEXTURE, OP_BINDTEXTURE, OP_TEXPARAMI, OP_TEXPARAMF, 
    OP_ENABLE, OP_DISABLE, OP_VIEWPORT, OP_SCISSOR, OP_DEPTHRANGE, OP_DEPTHFUNC, OP_DEPTHMASK, OP_COLORMASK,
    OP_FRONTFACE, OP_CULLFACE, OP_BLENDFUNC, OP_BLENDEQ, OP_STENCILFUNC, OP_STENCILOP, OP_STENCILFUNCSEP, OP_STENCILOPSEP,
    OP_STENCILMASK, OP_POLYOFFSET, OP_USEPROGRAM, OP_UNIFORM1I, OP_UNIFORM4FV, OP_UNIFORMMAT4FV,
    OP_BINDBUFFER, OP_BUFFERDATA, OP_ATTRIBPTR, OP_ATTRIBON, OP_ATTRIBOFF, OP_DRAWARRAYS, OP_DRAWELEMENTS,
    OP_BINDFB, OP_CLEAR, OP_CLEARCOLOR, OP_CLEARDEPTH, OP_CLEARSTENCIL, OP_PIXELSTORE, OP_BUFWRITE, OP_SWAP, OP_DRAWELEMENTSBV, OP_UNIFORM4FVOFS, OP_CALL,
};

#define RING_BYTES (3u << 20)
#define KICK_WORDS 4096u            /* wake a sleeping worker every 16 KB of calls */
#define BIG_WORDS (g_size / 4)   /* the ring in use (D3D9GL_RING_KB) over 4: a call with more than this inline runs directly instead */

int glq_on;
void (*glq_attach_hook)(int on);
uint32_t glq_worker_tp = 0xFFFFFFFFu;
void (*glq_frame_hook)(void);

static uint32_t* g_ring;
static uint32_t g_size;             /* words */
/* word indices. The game thread writes at g_wh and publishes it to g_head
 * a batch at a time (a release store is a barrier on the A9: one a call cost
 * more than the calls); it reads the worker's g_tail only when the ring looks
 * full (g_tail_seen). What each core writes sits on its own cache line. */
#define LINE __attribute__((aligned(64)))
static uint32_t g_head LINE;        /* published to the worker (atomic) */
static uint32_t g_tail LINE;        /* the worker's (atomic) */
static int g_sleeping LINE;         /* the worker's */
static uint32_t g_swaps_done;       /* the worker's */
static uint32_t g_wh LINE;          /* the game thread's from here */
static uint32_t g_tail_seen, g_unpub;
static uint32_t g_pending;          /* words since the last kick */
static int g_main_owns;             /* after a sync: the caller has GL until its next queued call */
extern uint32_t glq_full_n;
static int g_waiting;
static uint32_t g_swaps_queued;
#define PUBLISH_WORDS 256u          /* publish every 1 KB of calls, and at each kick */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_work = PTHREAD_COND_INITIALIZER, g_idle = PTHREAD_COND_INITIALIZER;

void glwin_swap_gl(int interval);   /* gl_vita.c: the swap itself */

static inline uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static void buffer_write(GLenum target, GLuint buf, uint32_t size, int discard, uint32_t lo, uint32_t n, const void* src) {
    glBindBuffer(target, buf);
    if (discard == 1) glBufferData(target, size, NULL, GL_DYNAMIC_DRAW);
    if (!n) return;
    if (discard == 2) { glBufferSubData(target, lo, n, src); return; }   /* in order with the draws (b_Lock) */
    /* vitaGL's glBufferSubData on a buffer drawn from in the last frames
     * copies all of it (d3d9gl_obj.c): the bytes go where the buffer is.
     * Storage vitaGL could not allocate (offset+NULL back) is skipped. */
    uint8_t* dst = (uint8_t*)glMapBufferRange(target, lo, n, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    if ((uintptr_t)dst >= size) memcpy(dst, src, n);
    glUnmapBuffer(target);
}

/* ---- the worker ---- */
static uint32_t run(uint32_t t) {
    const uint32_t* w = g_ring + t;
    uint32_t op = w[0] & 255, n = w[0] >> 8;
    const uint32_t* a = w + 1;
    switch (op) {
    case OP_WRAP: return 0;
    case OP_ATTACH: if (glq_attach_hook) glq_attach_hook(1); break;
    case OP_RELEASE: if (glq_attach_hook) glq_attach_hook(0); break;
    case OP_ACTIVETEXTURE: glActiveTexture(a[0]); break;
    case OP_BINDTEXTURE: glBindTexture(a[0], a[1]); break;
    case OP_TEXPARAMI: glTexParameteri(a[0], a[1], (GLint)a[2]); break;
    case OP_TEXPARAMF: glTexParameterf(a[0], a[1], u2f(a[2])); break;
    case OP_ENABLE: glEnable(a[0]); break;
    case OP_DISABLE: glDisable(a[0]); break;
    case OP_VIEWPORT: glViewport((GLint)a[0], (GLint)a[1], (GLsizei)a[2], (GLsizei)a[3]); break;
    case OP_SCISSOR: glScissor((GLint)a[0], (GLint)a[1], (GLsizei)a[2], (GLsizei)a[3]); break;
    case OP_DEPTHRANGE: glDepthRange(u2f(a[0]), u2f(a[1])); break;
    case OP_DEPTHFUNC: glDepthFunc(a[0]); break;
    case OP_DEPTHMASK: glDepthMask((GLboolean)a[0]); break;
    case OP_COLORMASK: glColorMask((GLboolean)a[0], (GLboolean)a[1], (GLboolean)a[2], (GLboolean)a[3]); break;
    case OP_FRONTFACE: glFrontFace(a[0]); break;
    case OP_CULLFACE: glCullFace(a[0]); break;
    case OP_BLENDFUNC: glBlendFuncSeparate(a[0], a[1], a[2], a[3]); break;
    case OP_BLENDEQ: glBlendEquationSeparate(a[0], a[1]); break;
    case OP_STENCILFUNC: glStencilFunc(a[0], (GLint)a[1], a[2]); break;
    case OP_STENCILOP: glStencilOp(a[0], a[1], a[2]); break;
    case OP_STENCILFUNCSEP: glStencilFuncSeparate(a[0], a[1], (GLint)a[2], a[3]); break;
    case OP_STENCILOPSEP: glStencilOpSeparate(a[0], a[1], a[2], a[3]); break;
    case OP_STENCILMASK: glStencilMask(a[0]); break;
    case OP_POLYOFFSET: glPolygonOffset(u2f(a[0]), u2f(a[1])); break;
    case OP_USEPROGRAM: glUseProgram(a[0]); break;
    case OP_UNIFORM1I: glUniform1i((GLint)a[0], (GLint)a[1]); break;
    case OP_UNIFORM4FV: glUniform4fv((GLint)a[0], (GLsizei)a[1], (const GLfloat*)(a + 2)); break;
    case OP_UNIFORM4FVOFS: vglUniform4fvOffset((GLint)a[0], (GLint)a[1], (GLsizei)a[2], (const GLfloat*)(a + 3)); break;
    case OP_UNIFORMMAT4FV: glUniformMatrix4fv((GLint)a[0], (GLsizei)a[1], (GLboolean)a[2], (const GLfloat*)(a + 3)); break;
    case OP_BINDBUFFER: glBindBuffer(a[0], a[1]); break;
    case OP_BUFFERDATA: glBufferData(a[0], (GLsizeiptr)a[1], NULL, a[2]); break;
    case OP_ATTRIBPTR: glVertexAttribPointer(a[0], (GLint)a[1], a[2], (GLboolean)a[3], (GLsizei)a[4], (const void*)(uintptr_t)a[5]); break;
    case OP_ATTRIBON: glEnableVertexAttribArray(a[0]); break;
    case OP_ATTRIBOFF: glDisableVertexAttribArray(a[0]); break;
    case OP_DRAWARRAYS: glDrawArrays(a[0], (GLint)a[1], (GLsizei)a[2]); break;
    case OP_DRAWELEMENTS: glDrawElements(a[0], (GLsizei)a[1], a[2], (const void*)(uintptr_t)a[3]); break;
    case OP_DRAWELEMENTSBV: glDrawElementsBaseVertex(a[0], (GLsizei)a[1], a[2], (const void*)(uintptr_t)a[3], (GLint)a[4]); break;
    case OP_BINDFB: glBindFramebuffer(a[0], a[1]); break;
    case OP_CLEAR: glClear(a[0]); break;
    case OP_CLEARCOLOR: glClearColor(u2f(a[0]), u2f(a[1]), u2f(a[2]), u2f(a[3])); break;
    case OP_CLEARDEPTH: glClearDepth(u2f(a[0])); break;
    case OP_CLEARSTENCIL: glClearStencil((GLint)a[0]); break;
    case OP_PIXELSTORE: glPixelStorei(a[0], (GLint)a[1]); break;
    case OP_BUFWRITE: buffer_write(a[0], a[1], a[2], (int)a[3], a[4], a[5], a + 6); break;
    case OP_CALL: ((glq_fn)(uintptr_t)a[0])(a + 1); break;
    case OP_SWAP:
        glwin_swap_gl((int)a[0]);
        __atomic_store_n(&g_swaps_done, a[1], __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&g_waiting, __ATOMIC_SEQ_CST)) {
            pthread_mutex_lock(&g_mu);
            pthread_cond_broadcast(&g_idle);
            pthread_mutex_unlock(&g_mu);
        }
        break;
    default:
        fprintf(stderr, "[glq] bad op %u at %u\n", op, t);
        abort();
    }
next:
    t += 1 + n;
    return t == g_size ? 0 : t;
}

/* a pthread: pthread-embedded's mutexes and conds only work in its own threads */
int glq_worker_tid;   /* rthread.c reads its CPU time */
int drv_ok(const char* what, int r);   /* vita_main.c */
static void* worker(void* unused) {
    (void)unused;
    {   /* DRV_GLQ_CORES=bits (default 7: cores 0-2; 6: cores 1 and 2; 2: core 1 only) */
        const char* c = getenv("DRV_GLQ_CORES");
        int bits = c ? (int)strtol(c, NULL, 0) : 7;   /* runs 372/374: cores 1+2 beat core 1 alone (on time ~78 -> ~84%, traversal -1.7 ms); run 377: 0+1+2 >= 1+2 (main outranks it on core 0) */
        drv_ok("the GL worker's cores", sceKernelChangeThreadCpuAffinityMask(0, bits << 16));
        if (c) fprintf(stderr, "[glq] worker cores 0x%X%c", bits, 10);
    }
    glq_worker_tid = sceKernelGetThreadId();
    __atomic_store_n(&glq_worker_tp, glq_tp(), __ATOMIC_SEQ_CST);
    /* DRV_GLQ_SPIN=n: the loads before it sleeps. Was 4000, 100 us or more each
     * time it caught up, on cores the main and traversal threads need (Fable's
     * review, 2026-11-20) */
    const int spin = getenv("DRV_GLQ_SPIN") ? atoi(getenv("DRV_GLQ_SPIN")) : 400;
    fprintf(stderr, "[glq] the worker spins %d loads before it sleeps%c", spin, 10);
    for (;;) {
        uint32_t t = g_tail;
        if (t == __atomic_load_n(&g_head, __ATOMIC_ACQUIRE)) {
            /* a short spin first: cheaper than a wake-up when more comes at once */
            int i;
            for (i = 0; i < spin && t == __atomic_load_n(&g_head, __ATOMIC_ACQUIRE); i++) {}
            if (i == spin) {
                pthread_mutex_lock(&g_mu);
                __atomic_store_n(&g_sleeping, 1, __ATOMIC_SEQ_CST);
                if (g_waiting) pthread_cond_broadcast(&g_idle);
                while (t == __atomic_load_n(&g_head, __ATOMIC_SEQ_CST)) pthread_cond_wait(&g_work, &g_mu);
                __atomic_store_n(&g_sleeping, 0, __ATOMIC_SEQ_CST);
                pthread_mutex_unlock(&g_mu);
            }
            continue;
        }
        __atomic_store_n(&g_tail, run(t), __ATOMIC_RELEASE);
    }
    return NULL;
}

/* ---- the producer ---- */
static void publish(void) {
    g_unpub = 0;
    __atomic_store_n(&g_head, g_wh, __ATOMIC_RELEASE);
}

void glq_kick(void) {
    publish();
    g_pending = 0;
    /* the head's store before the look at g_sleeping (the worker sets it, then
     * looks at the head) */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_sleeping, __ATOMIC_RELAXED)) {
        pthread_mutex_lock(&g_mu);
        pthread_cond_signal(&g_work);
        pthread_mutex_unlock(&g_mu);
    }
}

/* room for n words in one piece; the caller fills them and calls commit */
static uint32_t* reserve(uint32_t n);
extern volatile uint32_t gl9_pd;   /* DRV_PD bit 16 (d3d9gl_int.h PD_RING) */
static inline void commit(uint32_t n) {
    g_wh += n;
    if (g_wh == g_size) g_wh = 0;
    /* DRV_PD bit 16: the ring's next lines, for writing, while this one goes: each
     * draw's record starts lines no cache has (a hint: past the end is harmless) */
    if (gl9_pd & 0x2000) {   /* DRV_PD bit 0x2000: the lines 1 KB ahead, each once (a DRAM line ~275 ns) */
        static uint32_t pf_hi;
        uint32_t lim = g_wh + 256 < g_size ? g_wh + 256 : g_size;
        if (pf_hi < g_wh || pf_hi > g_wh + 512) pf_hi = (g_wh + 8) & ~7u;
        for (; pf_hi < lim; pf_hi += 8) __builtin_prefetch(g_ring + pf_hi, 1);
    } else if (gl9_pd & 16) __builtin_prefetch(g_ring + g_wh + 24, 1), __builtin_prefetch(g_ring + g_wh + 32, 1);
    if ((g_unpub += n) >= PUBLISH_WORDS) {
        if ((g_pending += g_unpub) >= KICK_WORDS) glq_kick();
        else publish();
    }
}
static uint32_t* reserve(uint32_t n) {
    if (g_main_owns) {   /* GL goes back to the worker */
        g_main_owns = 0;
        if (glq_attach_hook) {
            glq_attach_hook(0);
            uint32_t* w = reserve(1);
            w[0] = OP_ATTACH;
            commit(1);
        }
    }
    for (;;) {
        /* g_tail_seen only lags the worker, so the room it shows is there */
        uint32_t h = g_wh, t = g_tail_seen;
        if (h >= t ? n <= g_size - h - (t == 0) : n < t - h) return g_ring + h;
        t = g_tail_seen = __atomic_load_n(&g_tail, __ATOMIC_ACQUIRE);
        if (h >= t) {
            uint32_t room = g_size - h - (t == 0);
            if (n <= room) return g_ring + h;
            if (n < t) {   /* from the start: the rest of the end is skipped */
                g_ring[h] = OP_WRAP;
                g_wh = 0;
                continue;
            }
        } else if (n < t - h) return g_ring + h;
        glq_kick();   /* full: let the worker catch up */
        if (glq_frame_hook) glq_frame_hook();
        glq_full_n++;
        sceKernelDelayThread(50);
    }
}

static int idle_now(uint32_t unused) {
    (void)unused;
    return __atomic_load_n(&g_sleeping, __ATOMIC_SEQ_CST) &&
           __atomic_load_n(&g_tail, __ATOMIC_SEQ_CST) == __atomic_load_n(&g_head, __ATOMIC_SEQ_CST);
}
static int swapped(uint32_t want) { return __atomic_load_n(&g_swaps_done, __ATOMIC_SEQ_CST) >= want; }

/* the worker broadcasts g_idle when it goes to sleep and after a swap,
 * while g_waiting. The sim polls instead: a swap on the worker waits for the
 * window's own thread, this one, to take its messages (glq_frame_hook). */
static void wait_for(int (*done)(uint32_t), uint32_t arg) {
    if (glq_frame_hook) {
        while (!done(arg)) glq_frame_hook(), sceKernelDelayThread(500);
        return;
    }
    pthread_mutex_lock(&g_mu);
    __atomic_store_n(&g_waiting, 1, __ATOMIC_SEQ_CST);
    while (!done(arg)) pthread_cond_wait(&g_idle, &g_mu);
    __atomic_store_n(&g_waiting, 0, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&g_mu);
}

static void glq_sync_wait(void);
uint32_t glq_sync_n, glq_full_n;   /* syncs that waited, and how long (rthread.c's [frame] line) */
uint64_t glq_sync_us;
uint64_t hle_now_us(void);
void glq_sync(void) {
    if (glq_direct() || g_main_owns) return;
    glq_sync_n++;
    uint64_t t0 = hle_now_us();
    glq_sync_wait();
    glq_sync_us += hle_now_us() - t0;
}
static int drained(uint32_t unused) {
    (void)unused;
    return __atomic_load_n(&g_tail, __ATOMIC_ACQUIRE) == __atomic_load_n(&g_head, __ATOMIC_SEQ_CST);
}
static void glq_sync_wait(void) {
    if (glq_attach_hook) {   /* the sim: the worker lets the context go last */
        uint32_t* w = reserve(1);
        w[0] = OP_RELEASE;
        commit(1);
        glq_kick();
        wait_for(idle_now, 0);   /* the worker asleep on an empty ring */
        g_main_owns = 1;
        glq_attach_hook(1);
        return;
    }
    /* the Vita: the ring run dry is enough. The worker stores g_tail after each
     * call returns and touches GL only in run(), so with tail == head it is
     * spinning or asleep and GL is ours until the next queued call. Waiting for
     * it to sleep cost a spin and a wake-up, ~100 us a sync, ~5 s a level load
     * (48k syncs: buffers and textures being made). */
    glq_kick();
    for (int i = 0; i < 200000 && !drained(0); i++) {}
    if (!drained(0)) wait_for(drained, 0);   /* a long call: it broadcasts when it sleeps */
    g_main_owns = 1;
    if (glq_attach_hook) glq_attach_hook(1);
}

/* a second thread calling the device (guest_com_shared): GL goes back to
 * the worker after each of its calls, the sim's context with it */
void glq_release(void) {
    if (!g_main_owns) return;
    g_main_owns = 0;
    if (glq_attach_hook) {
        glq_attach_hook(0);
        uint32_t* w = reserve(1);
        w[0] = OP_ATTACH;
        commit(1);
    }
}

void glq_swap(int interval) {
    if (glq_direct()) { glwin_swap_gl(interval); if (glq_frame_hook) glq_frame_hook(); return; }
    uint32_t* w = reserve(3);
    w[0] = OP_SWAP | 2u << 8;
    w[1] = (uint32_t)interval;
    w[2] = ++g_swaps_queued;
    commit(3);
    glq_kick();
    /* one frame in flight: the swap before this one done. D3D9GL_INFLIGHT=2
     * (test): two, so the recording thread runs a frame further ahead */
    static int inflight;
    if (!inflight) { const char* e = getenv("D3D9GL_INFLIGHT"); inflight = e && atoi(e) > 1 ? 2 : 1; }
    if (g_swaps_queued >= (uint32_t)inflight) wait_for(swapped, g_swaps_queued - (uint32_t)inflight);
    if (glq_frame_hook) glq_frame_hook();
}

static int watch(SceSize args, void* argp) {   /* GLQ_DEBUG=1 (temporary) */
    (void)args, (void)argp;
    for (;;) {
        sceKernelDelayThread(2000000);
        fprintf(stderr, "[glq] head %u tail %u sleeping %d waiting %d owns %d swaps %u/%u op %u\n", g_head, g_tail, g_sleeping,
                g_waiting, g_main_owns, g_swaps_done, g_swaps_queued, g_ring[g_tail] & 255);
    }
    return 0;
}

void glq_start(void) {
    const char* e = getenv("D3D9GL_GLTHREAD");
    if (glq_on || (e && !atoi(e))) return;
    /* cached memory: only the two CPUs read and write the ring (vitaGL's
     * RAM pool is uncached, for the GPU), and the cores keep caches coherent.
     * D3D9GL_RING_UNCACHED=1 for the pool, to compare. */
    const char* unc = getenv("D3D9GL_RING_UNCACHED");
    if (!(unc && atoi(unc))) {
        SceUID blk = sceKernelAllocMemBlock("glq_ring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, RING_BYTES, NULL);
        if (blk >= 0) sceKernelGetMemBlockBase(blk, (void**)&g_ring);
        else fprintf(stderr, "[glq] no cached block for the ring (0x%08X): vitaGL's pool\n", (unsigned)blk);
    }
    if (!g_ring) g_ring = (uint32_t*)vglAlloc(RING_BYTES, VGL_MEM_RAM);
    if (!g_ring) { fprintf(stderr, "[glq] no memory for the ring: GL stays on the game's thread\n"); return; }
    g_size = RING_BYTES / 4;
    {   /* D3D9GL_RING_KB=n (256 up to 3072): use only that much of it, to stay in the L2 (per-draw plan, 2026-11-30) */
        const char* rk = getenv("D3D9GL_RING_KB");
        uint32_t kb = rk ? (uint32_t)atoi(rk) : 0;
        if (kb >= 256 && kb * 1024u <= RING_BYTES) g_size = kb * 256u;
    }
    /* the game on core 0, vitaGL on core 1 (dx_vita's mixer is on core 2) */
    drv_ok("main's core", sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_0));
    glq_on = 1;
    g_main_owns = 1;   /* the context is still here: the first queued call hands it over */
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 0x10000);
    int r = pthread_create(&th, &at, worker, NULL);
    pthread_attr_destroy(&at);
    if (r) { glq_on = 0; fprintf(stderr, "[glq] no worker thread (%d)\n", r); return; }
    /* glq_direct tells the worker by its thread pointer: known before any call */
    while (__atomic_load_n(&glq_worker_tp, __ATOMIC_SEQ_CST) == 0xFFFFFFFFu) sceKernelDelayThread(100);
    if (glq_worker_tp == glq_tp()) fprintf(stderr, "[glq] the worker's thread pointer is this thread's: no device on the worker\n");
    if (getenv("GLQ_DEBUG")) sceKernelStartThread(sceKernelCreateThread("glq_watch", watch, 0x10000100, 0x4000, 0, 0, NULL), 0, NULL);
    fprintf(stderr, "[glq] GL calls run on their own thread (core 1), %u KB ring\n", g_size >> 8);
}

/* ---- the queued calls ---- */
#define PUT(op_, nw) uint32_t* w = reserve(1 + (nw)); w[0] = (op_) | (uint32_t)(nw) << 8; uint32_t* a = w + 1
#define END(nw) commit(1 + (nw))

void glq_glActiveTexture(GLenum t) { if (glq_direct()) { glActiveTexture(t); return; } PUT(OP_ACTIVETEXTURE, 1); a[0] = t; END(1); }
void glq_glBindTexture(GLenum t, GLuint tex) { if (glq_direct()) { glBindTexture(t, tex); return; } PUT(OP_BINDTEXTURE, 2); a[0] = t, a[1] = tex; END(2); }
void glq_glTexParameteri(GLenum t, GLenum p, GLint v) { if (glq_direct()) { glTexParameteri(t, p, v); return; } PUT(OP_TEXPARAMI, 3); a[0] = t, a[1] = p, a[2] = (uint32_t)v; END(3); }
void glq_glTexParameterf(GLenum t, GLenum p, GLfloat v) { if (glq_direct()) { glTexParameterf(t, p, v); return; } PUT(OP_TEXPARAMF, 3); a[0] = t, a[1] = p, a[2] = f2u(v); END(3); }
void glq_glEnable(GLenum c) { if (glq_direct()) { glEnable(c); return; } PUT(OP_ENABLE, 1); a[0] = c; END(1); }
void glq_glDisable(GLenum c) { if (glq_direct()) { glDisable(c); return; } PUT(OP_DISABLE, 1); a[0] = c; END(1); }
void glq_glViewport(GLint x, GLint y, GLsizei ww, GLsizei h) {
    if (glq_direct()) { glViewport(x, y, ww, h); return; }
    PUT(OP_VIEWPORT, 4); a[0] = (uint32_t)x, a[1] = (uint32_t)y, a[2] = (uint32_t)ww, a[3] = (uint32_t)h; END(4);
}
void glq_glScissor(GLint x, GLint y, GLsizei ww, GLsizei h) {
    if (glq_direct()) { glScissor(x, y, ww, h); return; }
    PUT(OP_SCISSOR, 4); a[0] = (uint32_t)x, a[1] = (uint32_t)y, a[2] = (uint32_t)ww, a[3] = (uint32_t)h; END(4);
}
void glq_glDepthRange(GLdouble n, GLdouble f) { if (glq_direct()) { glDepthRange(n, f); return; } PUT(OP_DEPTHRANGE, 2); a[0] = f2u((float)n), a[1] = f2u((float)f); END(2); }
void glq_glDepthFunc(GLenum f) { if (glq_direct()) { glDepthFunc(f); return; } PUT(OP_DEPTHFUNC, 1); a[0] = f; END(1); }
void glq_glDepthMask(GLboolean m) { if (glq_direct()) { glDepthMask(m); return; } PUT(OP_DEPTHMASK, 1); a[0] = m; END(1); }
void glq_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean al) {
    if (glq_direct()) { glColorMask(r, g, b, al); return; }
    PUT(OP_COLORMASK, 4); a[0] = r, a[1] = g, a[2] = b, a[3] = al; END(4);
}
void glq_glFrontFace(GLenum m) { if (glq_direct()) { glFrontFace(m); return; } PUT(OP_FRONTFACE, 1); a[0] = m; END(1); }
void glq_glCullFace(GLenum m) { if (glq_direct()) { glCullFace(m); return; } PUT(OP_CULLFACE, 1); a[0] = m; END(1); }
void glq_glBlendFuncSeparate(GLenum sc, GLenum dc, GLenum sa, GLenum da) {
    if (glq_direct()) { glBlendFuncSeparate(sc, dc, sa, da); return; }
    PUT(OP_BLENDFUNC, 4); a[0] = sc, a[1] = dc, a[2] = sa, a[3] = da; END(4);
}
void glq_glBlendEquationSeparate(GLenum c, GLenum al) { if (glq_direct()) { glBlendEquationSeparate(c, al); return; } PUT(OP_BLENDEQ, 2); a[0] = c, a[1] = al; END(2); }
void glq_glStencilFunc(GLenum f, GLint ref, GLuint mask) { if (glq_direct()) { glStencilFunc(f, ref, mask); return; } PUT(OP_STENCILFUNC, 3); a[0] = f, a[1] = (uint32_t)ref, a[2] = mask; END(3); }
void glq_glStencilFuncSeparate(GLenum face, GLenum f, GLint ref, GLuint mask) { if (glq_direct()) { glStencilFuncSeparate(face, f, ref, mask); return; } PUT(OP_STENCILFUNCSEP, 4); a[0] = face, a[1] = f, a[2] = (uint32_t)ref, a[3] = mask; END(4); }
void glq_glStencilOpSeparate(GLenum face, GLenum sf, GLenum zf, GLenum zp) { if (glq_direct()) { glStencilOpSeparate(face, sf, zf, zp); return; } PUT(OP_STENCILOPSEP, 4); a[0] = face, a[1] = sf, a[2] = zf, a[3] = zp; END(4); }
void glq_glStencilOp(GLenum sf, GLenum zf, GLenum zp) { if (glq_direct()) { glStencilOp(sf, zf, zp); return; } PUT(OP_STENCILOP, 3); a[0] = sf, a[1] = zf, a[2] = zp; END(3); }
void glq_glStencilMask(GLuint m) { if (glq_direct()) { glStencilMask(m); return; } PUT(OP_STENCILMASK, 1); a[0] = m; END(1); }
void glq_glPolygonOffset(GLfloat f, GLfloat u) { if (glq_direct()) { glPolygonOffset(f, u); return; } PUT(OP_POLYOFFSET, 2); a[0] = f2u(f), a[1] = f2u(u); END(2); }
void glq_glUseProgram(GLuint p) { if (glq_direct()) { glUseProgram(p); return; } PUT(OP_USEPROGRAM, 1); a[0] = p; END(1); }
void glq_glUniform1i(GLint loc, GLint v) { if (glq_direct()) { glUniform1i(loc, v); return; } PUT(OP_UNIFORM1I, 2); a[0] = (uint32_t)loc, a[1] = (uint32_t)v; END(2); }
void glq_glUniform4fv(GLint loc, GLsizei n, const GLfloat* v) {
    uint32_t nw = 2 + 4 * (uint32_t)n;
    if (glq_direct() || nw > BIG_WORDS) { glq_sync(); glUniform4fv(loc, n, v); return; }
    PUT(OP_UNIFORM4FV, nw); a[0] = (uint32_t)loc, a[1] = (uint32_t)n; memcpy(a + 2, v, 16 * (size_t)n); END(nw);
}
void glq_vglUniform4fvOffset(GLint loc, GLint first, GLsizei n, const GLfloat* v) {
    uint32_t nw = 3 + 4 * (uint32_t)n;
    if (glq_direct() || nw > BIG_WORDS) { glq_sync(); vglUniform4fvOffset(loc, first, n, v); return; }
    PUT(OP_UNIFORM4FVOFS, nw); a[0] = (uint32_t)loc, a[1] = (uint32_t)first, a[2] = (uint32_t)n; memcpy(a + 3, v, 16 * (size_t)n); END(nw);
}
void glq_glUniformMatrix4fv(GLint loc, GLsizei n, GLboolean t, const GLfloat* v) {
    uint32_t nw = 3 + 16 * (uint32_t)n;
    if (glq_direct() || nw > BIG_WORDS) { glq_sync(); glUniformMatrix4fv(loc, n, t, v); return; }
    PUT(OP_UNIFORMMAT4FV, nw); a[0] = (uint32_t)loc, a[1] = (uint32_t)n, a[2] = t; memcpy(a + 3, v, 64 * (size_t)n); END(nw);
}
void glq_glBindBuffer(GLenum t, GLuint b) { if (glq_direct()) { glBindBuffer(t, b); return; } PUT(OP_BINDBUFFER, 2); a[0] = t, a[1] = b; END(2); }
void glq_glBufferData(GLenum t, GLsizeiptr n, const void* d, GLenum u) {
    if (glq_direct() || d) { glq_sync(); glBufferData(t, n, d, u); return; }   /* with data: rare (the blit quad) */
    PUT(OP_BUFFERDATA, 3); a[0] = t, a[1] = (uint32_t)n, a[2] = u; END(3);
}
void glq_glVertexAttribPointer(GLuint i, GLint n, GLenum t, GLboolean norm, GLsizei stride, const void* p) {
    if (glq_direct()) { glVertexAttribPointer(i, n, t, norm, stride, p); return; }
    PUT(OP_ATTRIBPTR, 6); a[0] = i, a[1] = (uint32_t)n, a[2] = t, a[3] = norm, a[4] = (uint32_t)stride, a[5] = (uint32_t)(uintptr_t)p; END(6);
}
void glq_glEnableVertexAttribArray(GLuint i) { if (glq_direct()) { glEnableVertexAttribArray(i); return; } PUT(OP_ATTRIBON, 1); a[0] = i; END(1); }
void glq_glDisableVertexAttribArray(GLuint i) { if (glq_direct()) { glDisableVertexAttribArray(i); return; } PUT(OP_ATTRIBOFF, 1); a[0] = i; END(1); }
void glq_glDrawArrays(GLenum m, GLint first, GLsizei n) { if (glq_direct()) { glDrawArrays(m, first, n); return; } PUT(OP_DRAWARRAYS, 3); a[0] = m, a[1] = (uint32_t)first, a[2] = (uint32_t)n; END(3); }
void glq_glDrawElements(GLenum m, GLsizei n, GLenum t, const void* off) {
    if (glq_direct()) { glDrawElements(m, n, t, off); return; }
    PUT(OP_DRAWELEMENTS, 4); a[0] = m, a[1] = (uint32_t)n, a[2] = t, a[3] = (uint32_t)(uintptr_t)off; END(4);
}
void glq_glDrawElementsBaseVertex(GLenum m, GLsizei n, GLenum t, const void* off, GLint base) {
    if (glq_direct()) { glDrawElementsBaseVertex(m, n, t, off, base); return; }
    PUT(OP_DRAWELEMENTSBV, 5); a[0] = m, a[1] = (uint32_t)n, a[2] = t, a[3] = (uint32_t)(uintptr_t)off, a[4] = (uint32_t)base; END(5);
}
void glq_glBindFramebuffer(GLenum t, GLuint f) { if (glq_direct()) { glBindFramebuffer(t, f); return; } PUT(OP_BINDFB, 2); a[0] = t, a[1] = f; END(2); }
void glq_glClear(GLbitfield bits) { if (glq_direct()) { glClear(bits); return; } PUT(OP_CLEAR, 1); a[0] = bits; END(1); }
void glq_glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat al) {
    if (glq_direct()) { glClearColor(r, g, b, al); return; }
    PUT(OP_CLEARCOLOR, 4); a[0] = f2u(r), a[1] = f2u(g), a[2] = f2u(b), a[3] = f2u(al); END(4);
}
void glq_glClearDepth(GLdouble d) { if (glq_direct()) { glClearDepth(d); return; } PUT(OP_CLEARDEPTH, 1); a[0] = f2u((float)d); END(1); }
void glq_glClearStencil(GLint s) { if (glq_direct()) { glClearStencil(s); return; } PUT(OP_CLEARSTENCIL, 1); a[0] = (uint32_t)s; END(1); }
void glq_glPixelStorei(GLenum p, GLint v) { if (glq_direct()) { glPixelStorei(p, v); return; } PUT(OP_PIXELSTORE, 2); a[0] = p, a[1] = (uint32_t)v; END(2); }

uint32_t* glq_call(glq_fn fn, uint32_t nw) {
    uint32_t* w = reserve(2 + nw);
    w[0] = OP_CALL | (1 + nw) << 8;
    w[1] = (uint32_t)(uintptr_t)fn;
    return w + 2;
}
void glq_call_end(uint32_t nw) { commit(2 + nw); }

void glq_buffer_write(GLenum target, GLuint buf, uint32_t size, int discard, uint32_t lo, uint32_t n, const void* src) {
    uint32_t nw = 6 + (n + 3) / 4;
    if (glq_direct() || nw > BIG_WORDS) { glq_sync(); buffer_write(target, buf, size, discard, lo, n, src); return; }
    PUT(OP_BUFWRITE, nw);
    a[0] = target, a[1] = buf, a[2] = size, a[3] = (uint32_t)discard, a[4] = lo, a[5] = n;
    memcpy(a + 6, src, n);
    END(nw);
}
