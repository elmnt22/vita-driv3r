/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* front_thread.h - the front thread (DRV_FRONT_THREAD, plan
 * work/front_thread_plan_20261206.md).
 *
 * The render thread (R) walks the game's lists; the effects' commits and
 * d3d9gl's front device run on a thread of their own (X). R's calls into the
 * device and the effects become entries in a ring (one producer, R; one
 * consumer, X), each a handler and its argument words: X runs them in order,
 * so the device sees the calls it always did, from one thread. What R reads
 * back it gets from copies of its own (the render states, the effects'
 * parameters); anything else waits for X to catch up and runs there.
 *
 * Arguments are copied into the entry (a pointer's data with it), and COM
 * objects an entry names hold a reference until X has run it. */
#ifndef FRONT_THREAD_H
#define FRONT_THREAD_H
#include <stdint.h>

extern int ft_on;              /* DRV_FRONT_THREAD: 0 off, 1 on, 2 on with R waiting after every entry (a check) */
/* DRV_FT_BUILD (default 0): the front thread lost its Vita A/B (runs 544-547) and its
 * __thread role, emutls on the Vita (a call per read), slowed every device/effect call
 * even when off. Compiled out unless built with -DDRV_FT_BUILD=1. */
#ifndef DRV_FT_BUILD
#define DRV_FT_BUILD 0
#endif
#if DRV_FT_BUILD
extern __thread int ft_role;
#else
#define ft_role 0
#endif
extern volatile int ft_xtid;   /* the front thread's id (rthread.c's machine gate lets it by) */   /* 1 on R while the front thread takes its calls, 2 on X */

/* a word of the ring: a pointer fits (the sim is 64-bit) */
typedef uintptr_t ft_w;
#define FT_NW(bytes) (((bytes) + sizeof(ft_w) - 1) / sizeof(ft_w))
typedef void (*ft_fn)(const ft_w* a);
/* R: an entry of nw argument words for fn, then ft_end to hand it over */
ft_w* ft_begin(ft_fn fn, uint32_t nw);
void ft_end(void);
/* R: wait until X has run every entry */
void ft_drain(void);
/* R: fn(arg) on X, waited for (anything without an entry of its own) */
void ft_sync(void (*fn)(void*), void* arg);

/* rthread.c: start X (with the render thread), and the render block's ends */
void ft_start(void);
void ft_block_begin(void);
void ft_block_end(void);
void ft_report(void);
/* d3d9gl_dev.c: R's copies of the device's render states and frame counts, from the device (X idle) */
void gl9_ft_mirror(void);

/* R's calls that had to wait, by kind, for the [front] line */
extern uint32_t ft_syncs, ft_entries;
#endif
