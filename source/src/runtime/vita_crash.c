/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* vita_crash.c - crash records through kubridge exception handlers; see vita_crash.h.
 *
 * The handler runs on the faulting thread with about 0x400 bytes of stack to spare, so it
 * formats into a static buffer with its own hex writer (no snprintf) and does as few calls as
 * it can: the log's ring out (vita_log_drain), one sceIoWrite of the record, then
 * sceKernelExitProcess. The first thread to fault writes the record; any other that
 * faults meanwhile waits for the exit. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
void vita_log_drain(void);   /* vita_main.c: the log ring out */

#include "../../vita/kubridge/kubridge_min.h"
#include "vita_crash.h"

uint32_t recomp_cur_func(void);   /* the lifted function running last (recomp_types.h) */

static SceUID crash_fd = -1;
static volatile int crash_claimed;
static char rec[4096];
static int rec_n;
static SceKernelThreadInfo crash_thread;

static void put_str(const char* s) {
    while (*s && rec_n < (int)sizeof rec - 1) rec[rec_n++] = *s++;
}
static void put_hex(uint32_t v) {
    static const char digits[] = "0123456789abcdef";
    char t[9];
    for (int i = 7; i >= 0; i--, v >>= 4) t[i] = digits[v & 15];
    t[8] = 0;
    put_str(t);
}
static void put_reg(const char* name, uint32_t v) {
    put_str(name);
    put_str("=");
    put_hex(v);
    put_str(" ");
}

static void crash_handler(KuKernelExceptionContext* c) {
    if (__atomic_exchange_n(&crash_claimed, 1, __ATOMIC_ACQ_REL))
        for (;;) sceKernelDelayThread(1000000);   /* another thread is writing the record */
    static const char* const kinds[] = { "data abort", "prefetch abort", "undefined instruction" };
    rec_n = 0;
    put_str("crash: ");
    put_str(c->exceptionType < 3 ? kinds[c->exceptionType] : "exception");
    put_str("\n");
    put_reg("pc", c->pc);
    put_reg("lr", c->lr);
    put_reg("sp", c->sp);
    put_reg("far", c->FAR);
    put_reg("fsr", c->FSR);
    put_reg("spsr", c->SPSR);
    put_reg("fpscr", c->FPSCR);
    put_str("\n");
    const uint32_t* r = &c->r0;
    static const char* const names[] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
                                         "r8", "r9", "r10", "r11", "r12" };
    for (int i = 0; i < 13; i++) {
        put_reg(names[i], r[i]);
        if (i == 6) put_str("\n");
    }
    put_str("\n");
    put_reg("guest sub", recomp_cur_func());
    /* the run-time address of a known function: pc - (anchor - its address in the ELF)
     * symbolises even if the module was relocated */
    put_reg("anchor vita_crash_init", (uint32_t)(uintptr_t)&vita_crash_init);
    put_str("\n");
    SceUID tid = sceKernelGetThreadId();
    put_reg("thread", (uint32_t)tid);
    memset(&crash_thread, 0, sizeof crash_thread);
    crash_thread.size = sizeof crash_thread;
    uint32_t lo = 0, hi = 0;
    if (sceKernelGetThreadInfo(tid, &crash_thread) >= 0) {
        put_str(crash_thread.name);
        lo = (uint32_t)(uintptr_t)crash_thread.stack;
        hi = lo + (uint32_t)crash_thread.stackSize;
        put_str(" stack ");
        put_hex(lo);
        put_str("-");
        put_hex(hi);
    }
    put_str("\n");
    /* stack words, only inside the thread's own stack (a bad sp must not fault again here) */
    uint32_t sp = c->sp & ~3u;
    if (sp >= lo && sp < hi) {
        for (int i = 0; i < 96 && sp + 4 * i + 4 <= hi; i++) {
            if (i % 8 == 0) {
                put_hex(sp + 4 * i);
                put_str(":");
            }
            put_str(" ");
            put_hex(((const uint32_t*)(uintptr_t)sp)[i]);
            if (i % 8 == 7) put_str("\n");
        }
        put_str("\n");
    } else {
        put_str("sp outside the thread's stack: no stack words\n");
    }
    put_str("end\n");
    vita_log_drain();   /* the log's last lines, still in its ring (vita_main.c) */
    if (crash_fd >= 0) sceIoWrite(crash_fd, rec, rec_n);
    sceKernelExitProcess(0);
    for (;;) sceKernelDelayThread(1000000);
}

int vita_crash_init(const char* dir) {
    char path[256];
    snprintf(path, sizeof path, "%s/crash.txt", dir);
    crash_fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    KuKernelExceptionHandlerOpt opt = { sizeof opt };
    int e0 = kuKernelRegisterExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT, crash_handler, NULL, &opt);
    if (e0 >= 0) {
        int e1 = kuKernelRegisterExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_PREFETCH_ABORT, crash_handler, NULL, &opt);
        int e2 = kuKernelRegisterExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_UNDEFINED_INSTRUCTION, crash_handler, NULL,
                                                  &opt);
        fprintf(stderr, "[crash] kubridge handlers registered (data %08x prefetch %08x undef %08x), record %s, "
                "anchor vita_crash_init %p\n", (unsigned)e0, (unsigned)e1, (unsigned)e2, path, (void*)&vita_crash_init);
        return 1;
    }
    int ea = kuKernelRegisterAbortHandler(crash_handler, NULL, NULL);
    if (ea >= 0) {
        fprintf(stderr, "[crash] old kubridge (no exception API, %08x): abort handler only, undefined "
                "instructions still give the system dump; record %s, anchor vita_crash_init %p\n",
                (unsigned)e0, path, (void*)&vita_crash_init);
        return 1;
    }
    fprintf(stderr, "[crash] kubridge not loaded (%08x / %08x): crashes give the system dump\n", (unsigned)e0,
            (unsigned)ea);
    return 0;
}

void vita_crash_test(const char* dir) {
    char path[256], kind[4] = { 0 };
    snprintf(path, sizeof path, "%s/crash_test", dir);
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return;
    sceIoRead(fd, kind, sizeof kind - 1);
    sceIoClose(fd);
    fprintf(stderr, "[crash] test: %s now (remove %s to boot normally)\n",
            kind[0] == 'u' ? "undefined instruction" : "data abort", path);
    if (kind[0] == 'u') __builtin_trap();
    static volatile uintptr_t bad = 8;   /* the first page is unmapped; volatile so GCC can't see it */
    *(volatile uint32_t*)bad = 0xdeadbeef;
}
