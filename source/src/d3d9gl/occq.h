/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* occq.h - DRV_OCCQ (crossport plan step 4, 2026-12-17): the city cull's
 * boxes against the frame's own depth, through occlusion queries.
 *
 * The traversal (render.c city_cull) puts each box it keeps for the main
 * camera in a slot: a key (the corners' hash) and the 8 corners, a little
 * larger. At the present, d3d9gl (on the GL thread) draws the newest full
 * slot's boxes against the finished depth, one query each, and reads the
 * answers of an earlier slot once the GPU has them: the keys of the hidden
 * boxes, newest two sets. The traversal leaves out a box hidden in both, so a
 * box comes back at most two or three frames after it shows. */
#pragma once
#include <stdint.h>

#define OQ_SLOTS 4
#define OQ_MAX 768          /* boxes a frame (Istanbul ~450 kept for the main camera) */

typedef struct {
    volatile int state;     /* 0 free, 1 the traversal filling it, 2 full, 3 queries out */
    uint32_t frame, n;
    uint32_t key[OQ_MAX];
    uint8_t was[OQ_MAX];    /* 1: hidden in the last answers when recorded (DRV_OCCQ_SKIP) */
    float v[OQ_MAX][24];    /* 8 corners, xyz, bit order: corner i = c0 + (i&1) a + (i&2) b + (i&4) c */
} oq_slot;

extern oq_slot oq_slots[OQ_SLOTS];
/* the hidden keys, sorted: [0] the newest answers, [1] the ones before; a
 * seqlock (odd while they change) */
extern volatile uint32_t oq_seq;
extern uint32_t oq_hid[2][OQ_MAX];
extern volatile int oq_hidn[2];
int oq_on(void);            /* DRV_OCCQ=1 */
