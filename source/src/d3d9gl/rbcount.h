/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* TEMP (strip): D3D9GL_RBCOUNT sim builds count the calls on the render thread
 * that hand data back to the game (device/effect Gets, Creates, Locks). */
#ifndef RBCOUNT_H
#define RBCOUNT_H
#ifdef D3D9GL_RBCOUNT
int gl9_rbreg(const char* name);
void gl9_rbhit(int k);
#define RBC(name) do { static int k_ = -1; if (k_ < 0) k_ = gl9_rbreg(name); gl9_rbhit(k_); } while (0)
#else
#define RBC(name) ((void)0)
#endif
#endif
