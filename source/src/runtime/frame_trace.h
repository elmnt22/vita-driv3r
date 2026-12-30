/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* frame_trace.h - DRV_FRAMETRACE=1: when each stage of each frame began and
 * ended, a "[tr]" line a frame of main's; tools/late_frames.py reads them and
 * says which stage made each missed refresh late.
 *   M m main's frame function in (arg: frame), out   a traversal waited for,
 *   h lists handed over, r last draw waited for      G g tick gate wait
 *   k a world tick begins   T t traversal            R r' render job: R, e
 *   P game's Present (arg: draws)   S s the swap on the GL worker
 *   D display callback: the GPU is done with the frame (arg: vblank count)
 */ 
#ifndef FRAME_TRACE_H
#define FRAME_TRACE_H
#include <stdint.h>
extern int drv_ftr_on;
void drv_ftr_put(char what, uint32_t arg);
void drv_ftr_flush(void);   /* main, once a frame: the events so far, as a line */
void drv_ftr_init(void);
#define FTR(what, arg) do { if (__builtin_expect(drv_ftr_on, 0)) drv_ftr_put(what, arg); } while (0)
#endif
