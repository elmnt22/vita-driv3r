/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* vita_crash.h - crash records through kubridge (bythos14/kubridge v0.3+, kubridge.skprx in
 * the taiHEN config). A data abort, prefetch abort or undefined instruction writes a short
 * record to ux0:data/driv3r/crash.txt (registers, fault address and status, the lifted guest
 * function, thread, stack words) and ends the process, so a crash leaves crash.txt instead of
 * the system's crash dialog someone has to close, and runs can go unattended. Without kubridge
 * the init logs that and the system's dump is what remains. From the Hot Pursuit port's crash.c.
 *
 * Test switch: a file crash_test next to crash.txt makes vita_crash_test() fault on purpose:
 * "u" in it for an undefined instruction, anything else (or empty) for a data abort. */
#ifndef VITA_CRASH_H
#define VITA_CRASH_H

/* Opens <dir>/crash.txt (truncated: empty after a run means no crash) and registers the
 * handlers. Returns 1 when registered. */
int vita_crash_init(const char* dir);
/* Faults if <dir>/crash_test exists; otherwise returns. */
void vita_crash_test(const char* dir);

#endif
