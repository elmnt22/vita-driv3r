/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* dx.h - DirectSound 8 and DirectInput 8 for the recompiled game, written to
 * run on the Windows host and on the Vita alike.
 *
 * Everything the game sees is guest memory: the objects, the sample data it
 * Locks, the structures handed to its callbacks. Every method takes guest
 * words (pointers as guest addresses, floats as their bits) and returns one,
 * so a method is called the same way from both hosts: through the native
 * bridge on Windows (stdcall, guest address == host address), and through a
 * shim that passes the stack words on the Vita (guest address + arena base).
 * docs/dinput_dsound_census.md says what Driv3r uses. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

/* stdcall where the guest calls the methods itself (the PC build); the Vita
 * build's go through guest_com's adapters, which call them as plain C, also
 * in the x86 simulator (sim/) */
#if (defined(_M_IX86) || defined(__i386__)) && !defined(__vita__)
#define DXAPI __stdcall
#else
#define DXAPI
#endif

/* a compile-time check, for C compilers without _Static_assert */
#define DX_ASSERT(c) do { typedef char dx_assert_[(c) ? 1 : -1]; (void)sizeof(dx_assert_); } while (0)
#define DX_LOG(...) fprintf(stderr, __VA_ARGS__)
#define DX_TODO(name) do { static int once_; if (!once_++) DX_LOG("[dx] unimplemented: %s\n", name); } while (0)

/* ---- guest memory ---- */
extern uintptr_t dx_mem_base;            /* 0 on Windows */
#define G2H(va) ((void*)(dx_mem_base + (uint32_t)(va)))
#define H2G(p)  ((uint32_t)((uintptr_t)(p) - dx_mem_base))
#define GW(va)  (*(volatile uint32_t*)G2H(va))        /* a guest word */
#define GH(va)  (*(volatile uint16_t*)G2H(va))
static inline float dx_f(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }
static inline uint32_t dx_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

typedef struct { uint32_t d1; uint16_t d2, d3; uint8_t d4[8]; } dx_guid;
static inline const dx_guid* dx_guid_at(uint32_t va) { return va ? (const dx_guid*)G2H(va) : NULL; }

/* ---- the platform: dx_win.c, dx_vita.c ---- */
void* dx_alloc(size_t n);                /* zeroed, guest-visible */
void dx_free(void* p);
void dx_lock(void);                      /* one lock for the mixer and the objects; nests */
void dx_unlock(void);
uint32_t dx_call_guest(uint32_t va, int nargs, const uint32_t* args);
/* a vtable the guest can call: fns[i] takes nargs[i] words (this included) */
uint32_t dx_vtable(void* const* fns, const uint8_t* nargs, int n);
uint32_t dx_ms(void);                    /* a millisecond clock */
uint64_t dx_us(void);                    /* TEMP DRV_DI_TIME: a microsecond clock */
void dx_set_event(uint32_t h);           /* SetEvent on a guest's event handle, from any thread */

#define DX_RATE 44100                    /* the mix: s16 stereo at this rate */
/* Start the output; it calls mix from its own thread for frames frames. */
int dx_audio_start(void (*mix)(int16_t* out, int frames));

typedef struct {
    uint8_t key[256];                    /* by DIK code; nonzero = down */
    int32_t mouse_x, mouse_y, mouse_z;   /* running totals: devices take deltas */
    uint8_t mouse_btn[8];
    int pad;                             /* a game controller is attached */
    float axis[6];                       /* X Y Z Rx Ry Rz, -1..1 */
    uint8_t btn[16];
    int32_t pov;                         /* hundredths of a degree, -1 centred */
} dx_input;
void dx_input_poll(dx_input* in);
const char* dx_pad_name(void);
extern void (*dx_input_filter)(dx_input* in);   /* the host's say after each poll (scripted keys) */
extern void (*dx_input_motion)(dx_input* in);   /* each read, the poll fresh or not: motion by the reads' own pace */

/* ---- the entry points (guest words in, HRESULT out) ---- */
uint32_t DXAPI dx_DirectSoundCreate8(uint32_t guid, uint32_t out, uint32_t outer);
uint32_t DXAPI dx_DirectInput8Create(uint32_t hinst, uint32_t ver, uint32_t iid, uint32_t out, uint32_t outer);

/* ---- HRESULTs ---- */
#define DX_OK            0x00000000u
#define DX_S_FALSE       0x00000001u
#define DX_E_NOTIMPL     0x80004001u
#define DX_E_NOINTERFACE 0x80004002u
#define DX_E_POINTER     0x80004003u
#define DX_E_FAIL        0x80004005u
#define DX_E_INVALIDARG  0x80070057u
#define DX_E_OUTOFMEMORY 0x8007000Eu
