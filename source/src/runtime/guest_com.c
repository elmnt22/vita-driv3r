/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* guest_com.c - vtables of call adapters in guest memory (guest_com.h).
 *
 * A win32hle shim is a plain void(void) with no context, so each vtable entry
 * gets its own: a pool of GC_MAX numbered shims, each handing its number to
 * one dispatcher, which looks up the host function and signature bound to it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include "win32hle.h"
#include "guest_com.h"
#include "front_thread.h"

#define GC_MAX 1000          /* adapters; the shim names below are three digits */
#define GC_ARGS 12

/* n: the arguments; ptrs: bit k, argument k a pointer ('p'); slow: a float,
 * an out-pointer ('O', 'L') or a void return, the general path's business
 * (worked out once, at bind: ~7400 calls a frame in Driv3r) */
typedef struct { const void* fn; const char* sig; int n, slow, own; uint32_t ptrs; uint16_t table, method;
                 const void* px; int pxk; } gc_slot;   /* on the render thread with the front thread: the stand-in, its kind */
static gc_slot g_slot[GC_MAX];
static uint32_t g_shim_va[GC_MAX];
static int g_used;

static void gc_fail(const char* what, int i) {
    fprintf(stderr, "[guest_com] %s (adapter %d, signature %s)\n", what, i, g_slot[i].sig ? g_slot[i].sig : "?");
    abort();
}

static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* a host pointer a method stored where the guest will read it */
static void to_guest(uint32_t va_slot, uint32_t before) {
    uint32_t* slot = (uint32_t*)hle_ptr(va_slot);
    if (*slot && *slot != before) *slot = hle_va((void*)(uintptr_t)*slot);
}

typedef uint32_t U;
uint32_t guest_com_calls;   /* for [prof] */
/* rthread.c: calls by adapter while guest_com_window is set (outside the draw) */
typedef struct { int i; uint32_t fn, n, part; } guest_com_caller_t;
#define GC_WINDOW_BY 256
volatile int guest_com_window;
uint32_t guest_com_window_calls[GC_MAX];
int guest_com_adapters(void) { return g_used; }
void guest_com_adapter(int i, int* table, int* method, const char** sig) {
    *table = g_slot[i].table, *method = g_slot[i].method, *sig = g_slot[i].sig;
}
guest_com_caller_t guest_com_window_by[GC_WINDOW_BY];   /* and by the lifted function calling */
int guest_com_window_nby;
static void window_count(int i) {
    guest_com_window_calls[i]++;
    uint32_t fn = recomp_cur_func(), part = 0;
#ifdef RECOMP_SHADOW_STACK
    /* the part of the frame: the frame function 005B40C0's child it runs
     * under, or the sim (0057F860) */
    uint32_t d = g_sdepth;
    for (uint32_t k = 0; k < d && k <= RECOMP_SSTK_MASK; k++) {
        uint32_t v = g_sstk[k];
        if (v == 0x0057F860u) { part = v; break; }
        if (v == 0x005B40C0u) { part = k + 1 < d ? g_sstk[k + 1] : fn; break; }
    }
#endif
    int k = 0;
    while (k < guest_com_window_nby && !(guest_com_window_by[k].i == i && guest_com_window_by[k].fn == fn &&
                                         guest_com_window_by[k].part == part)) k++;
    if (k == guest_com_window_nby) {
        if (k == GC_WINDOW_BY) return;
        guest_com_window_by[guest_com_window_nby++] = (guest_com_caller_t){ i, fn, 0, part };
    }
    guest_com_window_by[k].n++;
}
static U gc_invoke(const void* fn, const char* sig, int n, const U* a, int i);
static U ft_invoke(const void* fn, const char* sig, int n, const U* a, int i);
/* d3d9gl_dev.c / fx.c: a method's stand-in on the render thread with the
 * front thread: kind 1 the function returned, 2 run on the front thread, 3 as it is */
const void* gl9_px_of(const void* fn, int* kind);
const void* fx_px_of(const void* fn, int* kind);
static void px_resolve(gc_slot* s) {
    int k = 2;
    const void* p = s->own ? fx_px_of(s->fn, &k) : gl9_px_of(s->fn, &k);
    s->px = k == 1 ? p : s->fn;
    s->pxk = k;
}
static void gc_call(int i) {
    guest_com_calls++;
    if (guest_com_window) window_count(i);
    const char* sig = g_slot[i].sig;
    const void* fn = g_slot[i].fn;
    if (!fn) gc_fail("unbound adapter called", i);
    int n = g_slot[i].n;
    if (ft_role == 1) {   /* the render thread, its device and effect calls taken by the front thread */
        if (!g_slot[i].pxk) px_resolve(&g_slot[i]);
        fn = g_slot[i].px;
    }
    U w[GC_ARGS], a[GC_ARGS], before[GC_ARGS];
    if (!g_slot[i].slow && !(ft_role == 1 && g_slot[i].pxk == 2)) {
        uint32_t ptrs = g_slot[i].ptrs;
        for (int k = 0; k < n; k++) {
            a[k] = hle_a32(k);
            if ((ptrs >> k) & 1) a[k] = (U)(uintptr_t)hle_ptr(a[k]);
        }
        U r;
        switch (n) {
        case 1:  r = ((U (*)(U))fn)(a[0]); break;
        case 2:  r = ((U (*)(U, U))fn)(a[0], a[1]); break;
        case 3:  r = ((U (*)(U, U, U))fn)(a[0], a[1], a[2]); break;
        case 4:  r = ((U (*)(U, U, U, U))fn)(a[0], a[1], a[2], a[3]); break;
        case 5:  r = ((U (*)(U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4]); break;
        case 6:  r = ((U (*)(U, U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4], a[5]); break;
        default: goto general;
        }
        RET(r, n);
    }
general:
    for (int k = 0; k < n; k++) {
        w[k] = hle_a32(k);
        switch (sig[1 + k]) {
        case 'p': case 'O': case 'L': a[k] = (U)(uintptr_t)hle_ptr(w[k]); break;
        default: a[k] = w[k];
        }
        before[k] = 0;
        if (w[k] && sig[1 + k] == 'O') before[k] = *(U*)hle_ptr(w[k]);
        if (w[k] && sig[1 + k] == 'L') before[k] = *(U*)hle_ptr(w[k] + 4);
    }
    U r = (g_slot[i].pxk == 2 && ft_role == 1) ? ft_invoke(fn, sig, n, a, i) : gc_invoke(fn, sig, n, a, i);
    for (int k = 0; k < n; k++) {
        if (!w[k]) continue;
        if (sig[1 + k] == 'O') to_guest(w[k], before[k]);
        else if (sig[1 + k] == 'L') to_guest(w[k] + 4, before[k]);
    }
    if (sig[0] == 'v') r = 0;
    RET(r, n);
}
/* the call itself, by signature */
static U gc_invoke(const void* fn, const char* sig, int n, const U* a, int i) {
    U r = 0;
    if (strchr(sig, 'f')) {
        /* a float goes in a VFP register on the Vita, so each one is spelled out */
        if (!strcmp(sig, "hpwpwwfw"))         /* Clear */
            r = ((U (*)(U, U, U, U, U, float, U))fn)(a[0], a[1], a[2], a[3], a[4], u2f(a[5]), a[6]);
        else if (!strcmp(sig, "hpf"))         /* SetNPatchMode */
            r = ((U (*)(U, float))fn)(a[0], u2f(a[1]));
        else if (!strcmp(sig, "fp"))          /* GetNPatchMode */
            r = f2u(((float (*)(U))fn)(a[0]));
        else gc_fail("no call for this float signature", i);
    } else switch (n) {
        case 1:  r = ((U (*)(U))fn)(a[0]); break;
        case 2:  r = ((U (*)(U, U))fn)(a[0], a[1]); break;
        case 3:  r = ((U (*)(U, U, U))fn)(a[0], a[1], a[2]); break;
        case 4:  r = ((U (*)(U, U, U, U))fn)(a[0], a[1], a[2], a[3]); break;
        case 5:  r = ((U (*)(U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4]); break;
        case 6:  r = ((U (*)(U, U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4], a[5]); break;
        case 7:  r = ((U (*)(U, U, U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6]); break;
        case 8:  r = ((U (*)(U, U, U, U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]); break;
        case 9:  r = ((U (*)(U, U, U, U, U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8]); break;
        case 10: r = ((U (*)(U, U, U, U, U, U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]); break;
        case 11: r = ((U (*)(U, U, U, U, U, U, U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10]); break;
        case 12: r = ((U (*)(U, U, U, U, U, U, U, U, U, U, U, U))fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]); break;
        default: gc_fail("too many arguments", i);
    }
    return r;
}
/* on the front thread, the render thread waiting (front_thread.h) */
typedef struct { const void* fn; const char* sig; int n; const U* a; U r; int i; } gc_job;
static void ft_invoke_job(void* p) { gc_job* j = (gc_job*)p; j->r = gc_invoke(j->fn, j->sig, j->n, j->a, j->i); }
static U ft_invoke(const void* fn, const char* sig, int n, const U* a, int i) {
    gc_job j = { fn, sig, n, a, 0, i };
    ft_sync(ft_invoke_job, &j);
    return j.r;
}

/* the pool: gc_shim_000 .. gc_shim_999, each passing its own number */
/* once the draw runs on a thread of its own (rthread.c), both threads call the
 * device: d3d9gl and its GL queue take one caller at a time */
volatile int guest_com_shared;
void (*guest_com_leave)(void);   /* after each call then: GL back to its thread (glq_release) */
/* a spinlock, not a mutex: the render thread makes ~2300 calls a frame, and
 * the main thread's few are short; a long wait sleeps between looks */
static volatile int g_dev;
static inline void dev_lock(void) {
    for (int n = 0; __atomic_exchange_n(&g_dev, 1, __ATOMIC_ACQUIRE);)
        while (__atomic_load_n(&g_dev, __ATOMIC_RELAXED))
            if (++n > 2000) usleep(20);
}
static inline void dev_unlock(void) { __atomic_store_n(&g_dev, 0, __ATOMIC_RELEASE); }
/* The render block holds it throughout (guest_com_block_hold): a lock a call
 * cost its thread ~2.5 ms a frame (run 216). Another thread that wants it says
 * so (g_dev_want), and the block lets go at its next call (dev_yield). The
 * holder is known by its guest state, two instructions to read. */
static volatile int g_dev_want;
static void* volatile g_dev_block;   /* the holding block's thread's guest state */
static inline int block_mine(void) {
#ifdef RECOMP_CPU_TLS
    return g_dev_block && (void*)recomp_cpu_self() == g_dev_block;
#else
    return 0;
#endif
}
/* a thread other than the block's. Waiting, it lets the machine go: the block
 * may need the machine (a guest allocation) before it gets to a call */
void hle_block_begin(void); void hle_block_end(void);
static void other_lock(void) {
    if (!__atomic_exchange_n(&g_dev, 1, __ATOMIC_ACQUIRE)) return;
    __atomic_add_fetch(&g_dev_want, 1, __ATOMIC_RELAXED);   /* a count: main and the traversal may both wait (Fable's review) */
    hle_block_begin();
    dev_lock();
    hle_block_end();
    __atomic_sub_fetch(&g_dev_want, 1, __ATOMIC_RELAXED);
}
static inline void dev_yield(void) {   /* the block's thread, between calls */
    if (!__atomic_load_n(&g_dev_want, __ATOMIC_RELAXED)) return;
    dev_unlock();
    for (int n = 0; __atomic_load_n(&g_dev_want, __ATOMIC_RELAXED);) if (++n > 2000) usleep(20);
    dev_lock();
}
void guest_com_block_hold(int on) {
    if (!guest_com_shared) return;
#ifdef RECOMP_CPU_TLS
    if (on) dev_lock(), g_dev_block = recomp_cpu_self();
    else g_dev_block = NULL, dev_unlock();
#else
    (void)on;
#endif
}
/* the natives that call d3d9gl straight (fx.c, render.c): the same lock */
void guest_com_dev_lock(void) {
    if (!guest_com_shared || ft_role == 1) return;   /* R with the front thread: X holds it */
    if (block_mine()) dev_yield();
    else other_lock();
}
void guest_com_dev_unlock(void) { if (guest_com_shared && ft_role != 1 && !block_mine()) dev_unlock(); }
/* the front thread, between its entries: the others' calls in, as the block lets them */
void guest_com_block_yield(void) { if (guest_com_shared && block_mine()) dev_yield(); }
static void gc_dispatch(int i) {
    /* DirectSound/DirectInput and the effects (own): they lock for themselves */
    if (!guest_com_shared || g_slot[i].own || ft_role == 1) { gc_call(i); return; }
    int mine = block_mine();
    if (mine) dev_yield();
    else other_lock();
    gc_call(i);
    if (guest_com_leave) guest_com_leave();
    if (!mine) dev_unlock();
}

#define GC_SHIM(d) static void gc_shim_##d(void) { gc_dispatch(1##d - 1000); }
#define GC_SHIM10(d) GC_SHIM(d##0) GC_SHIM(d##1) GC_SHIM(d##2) GC_SHIM(d##3) GC_SHIM(d##4) \
                     GC_SHIM(d##5) GC_SHIM(d##6) GC_SHIM(d##7) GC_SHIM(d##8) GC_SHIM(d##9)
#define GC_SHIM100(d) GC_SHIM10(d##0) GC_SHIM10(d##1) GC_SHIM10(d##2) GC_SHIM10(d##3) GC_SHIM10(d##4) \
                      GC_SHIM10(d##5) GC_SHIM10(d##6) GC_SHIM10(d##7) GC_SHIM10(d##8) GC_SHIM10(d##9)
GC_SHIM100(0) GC_SHIM100(1) GC_SHIM100(2) GC_SHIM100(3) GC_SHIM100(4)
GC_SHIM100(5) GC_SHIM100(6) GC_SHIM100(7) GC_SHIM100(8) GC_SHIM100(9)

#define GC_REF(d) gc_shim_##d,
#define GC_REF10(d) GC_REF(d##0) GC_REF(d##1) GC_REF(d##2) GC_REF(d##3) GC_REF(d##4) \
                    GC_REF(d##5) GC_REF(d##6) GC_REF(d##7) GC_REF(d##8) GC_REF(d##9)
#define GC_REF100(d) GC_REF10(d##0) GC_REF10(d##1) GC_REF10(d##2) GC_REF10(d##3) GC_REF10(d##4) \
                     GC_REF10(d##5) GC_REF10(d##6) GC_REF10(d##7) GC_REF10(d##8) GC_REF10(d##9)
static recomp_func_t const k_shims[GC_MAX] = {
    GC_REF100(0) GC_REF100(1) GC_REF100(2) GC_REF100(3) GC_REF100(4)
    GC_REF100(5) GC_REF100(6) GC_REF100(7) GC_REF100(8) GC_REF100(9)
};

/* shims are registered as they are first needed, so hle_name names them */
static int g_binding_own;   /* guest_com_vtable_words: the dx layer's */
static uint32_t gc_bind(const void* fn, const char* sig, int table, int method) {
    if (g_used >= GC_MAX) { fprintf(stderr, "[guest_com] out of adapters\n"); abort(); }
    int i = g_used++;
    static char names[GC_MAX][24];
    snprintf(names[i], sizeof names[i], "guest_com#%03d", i);
    win32hle_shim reg[2] = { { names[i], k_shims[i] }, { NULL, NULL } };
    win32hle_register(reg);
    g_slot[i].fn = fn;
    g_slot[i].sig = sig;
    g_slot[i].table = (uint16_t)table, g_slot[i].method = (uint16_t)method;
    g_slot[i].n = (int)strlen(sig) - 1;
    g_slot[i].slow = strpbrk(sig, "vfOL") != NULL || g_slot[i].n < 1;   /* sig[0] is the return: h, v or f */
    g_slot[i].ptrs = 0;
    g_slot[i].own = g_binding_own;
    for (int k = 0; k < g_slot[i].n && k < 32; k++) if (sig[1 + k] == 'p') g_slot[i].ptrs |= 1u << k;
    g_shim_va[i] = hle_resolve(names[i]);
    if (getenv("DRV_PROFILE"))   /* the [prof] idle names: which host call each one is (addr2line) */
        fprintf(stderr, "[guest_com] %s = %p %s\n", names[i], fn, sig);
    return g_shim_va[i];
}

/* fns -> its guest vtable */
#define GC_TABLES 64
static struct { const void* fns; uint32_t va; } g_tables[GC_TABLES];
static int g_ntables;

static uint32_t cached(void* const* fns) {
    for (int t = 0; t < g_ntables; t++)
        if (g_tables[t].fns == fns) return g_tables[t].va;
    return 0;
}
static void remember(void* const* fns, uint32_t va) {
    if (g_ntables >= GC_TABLES) { fprintf(stderr, "[guest_com] too many vtables\n"); abort(); }
    g_tables[g_ntables].fns = fns;
    g_tables[g_ntables].va = va;
    g_ntables++;
}

uint32_t guest_com_vtable(void* const* fns, const char* const* sigs, int n) {
    uint32_t va = cached(fns);
    if (va) return va;
    uint32_t* vt = (uint32_t*)hle_heap_alloc((uint32_t)(4 * n), 1);
    for (int k = 0; k < n; k++) {
        if (!sigs[k]) { fprintf(stderr, "[guest_com] vtable entry %d has no signature\n", k); abort(); }
        if ((int)strlen(sigs[k]) - 1 > GC_ARGS) { fprintf(stderr, "[guest_com] %s: too many arguments\n", sigs[k]); abort(); }
        vt[k] = gc_bind(fns[k], sigs[k], g_ntables, k);
    }
    va = hle_va(vt);
    remember(fns, va);
    return va;
}

/* the same, for objects that take the device lock themselves where they
 * call it (fx.c's effects): their calls do not hold it */
uint32_t guest_com_vtable_own(void* const* fns, const char* const* sigs, int n) {
    g_binding_own = 1;
    uint32_t va = guest_com_vtable(fns, sigs, n);
    g_binding_own = 0;
    return va;
}

uint32_t guest_com_vtable_words(void* const* fns, const uint8_t* nargs, int n) {
    uint32_t va = cached(fns);
    if (va) return va;
    const char* sigs[256];
    if (n > 256) { fprintf(stderr, "[guest_com] vtable too long\n"); abort(); }
    for (int k = 0; k < n; k++) {
        char* s = (char*)calloc(1, (size_t)nargs[k] + 2);
        s[0] = 'h';
        memset(s + 1, 'w', nargs[k]);
        sigs[k] = s;
    }
    g_binding_own = 1;
    va = guest_com_vtable(fns, sigs, n);
    g_binding_own = 0;
    return va;
}
