/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* guest_com.h - vtables the lifted game can call, on a host where it cannot
 * call host functions directly (the Vita, through win32hle).
 *
 * The game calls a COM method by loading a function address from the object's
 * vtable and calling it with stdcall arguments on the guest stack. Here each
 * vtable entry is the address of a win32hle shim, an adapter that reads those
 * arguments, converts them as the method's signature says, calls the host
 * function, and returns its result in eax. */
#pragma once
#include <stdint.h>

/* A signature is the return kind, then one letter per argument, this included
 * (see tools/gen_d3d9gl_sigs.py):
 *   return  h a 32-bit value   v nothing   f a float
 *   w a 32-bit value           f a float (its bits)
 *   p a guest address, passed as a host pointer
 *   O a pointer to a pointer the method stores: passed like p, and the host
 *     pointer stored is turned back into a guest address
 *   L a D3DLOCKED_RECT*: like p, and its pBits turned into a guest address */

/* The guest address of a vtable of n adapters, for fns[i] with sigs[i]. The
 * same fns gives the same vtable. */
uint32_t guest_com_vtable(void* const* fns, const char* const* sigs, int n);

/* The same for methods that take and return guest words (src/dx). */
uint32_t guest_com_vtable_words(void* const* fns, const uint8_t* nargs, int n);

/* Once the draw has a thread of its own: the lock every device call takes.
 * Natives that call d3d9gl directly hold it a call at a time. */
void guest_com_dev_lock(void);
void guest_com_dev_unlock(void);
/* the render block: the lock held from its start to its end, let go between calls when wanted */
void guest_com_block_hold(int on);
/* guest_com_vtable for such objects: their calls do not take the lock */
uint32_t guest_com_vtable_own(void* const* fns, const char* const* sigs, int n);
