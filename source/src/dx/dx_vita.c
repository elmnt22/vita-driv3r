/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* dx_vita.c - the Vita platform under dsound8.c and dinput8.c: a SceAudioOut
 * port for the mix, and the buttons, sticks and rear touch pad as a DirectInput
 * pad (button numbers in pad_preset.h). Guest memory is win32hle's arena, and
 * vtables are guest_com adapters. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include "dx.h"
#include "win32hle.h"
#include "guest_com.h"
#include "pad_preset.h"

uintptr_t dx_mem_base;

void* dx_alloc(size_t n) { return hle_heap_alloc((uint32_t)(n ? n : 1), 1); }
void dx_free(void* p) { if (p) hle_heap_free(p); }

static pthread_mutex_t g_mu;
static pthread_once_t g_mu_once = PTHREAD_ONCE_INIT;
static void mu_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_mu, &a);
}
void dx_lock(void) { pthread_once(&g_mu_once, mu_init); pthread_mutex_lock(&g_mu); }
void dx_unlock(void) { pthread_mutex_unlock(&g_mu); }

uint32_t dx_call_guest(uint32_t va, int nargs, const uint32_t* args) { return hle_call_guest(va, nargs, args); }
uint32_t dx_vtable(void* const* fns, const uint8_t* nargs, int n) { return guest_com_vtable_words(fns, nargs, n); }
uint32_t dx_ms(void) { return (uint32_t)(sceKernelGetProcessTimeWide() / 1000); }
uint64_t dx_us(void) { return sceKernelGetProcessTimeWide(); }
void dx_set_event(uint32_t h) { hle_set_event(h); }   /* a flag its waiters poll */

/* ---- audio: a BGM port (it takes 44.1 kHz) fed from a thread on its own core ---- */
#define AO_FRAMES 1024
static void (*g_mix)(int16_t*, int);
static int g_port = -1;

int dx_audio_tid;     /* for rthread.c's CPU print */
static int audio_thread(SceSize args, void* argp) {
    (void)args, (void)argp;
    static int16_t pcm[2][AO_FRAMES * 2];
    for (int i = 0;; i ^= 1) {
        g_mix(pcm[i], AO_FRAMES);
        sceAudioOutOutput(g_port, pcm[i]);   /* blocks until the previous buffer is playing */
    }
    return 0;
}
int dx_audio_start(void (*mix)(int16_t* out, int frames)) {
    g_mix = mix;
    g_port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, AO_FRAMES, DX_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (g_port < 0) {
        DX_LOG("[dx] sceAudioOutOpenPort failed (0x%08X): silent\n", (unsigned)g_port);
        return 0;
    }
    int vol[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
    sceAudioOutSetVolume(g_port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    /* the mix on core 1, with the GL worker: on core 2 it took ~20 ms a frame from the draw (DRV_AUDIO_CORE=0/2: another core) */
    const char* core = getenv("DRV_AUDIO_CORE");
    int mask = core && *core == '0' ? SCE_KERNEL_CPU_MASK_USER_0 : core && *core == '2' ? SCE_KERNEL_CPU_MASK_USER_2
                                                                                           : SCE_KERNEL_CPU_MASK_USER_1;
    SceUID t = sceKernelCreateThread("dx_audio", audio_thread, 0x10000100 - 20, 0x10000, 0, mask, NULL);
    dx_audio_tid = t;
    if (t < 0) {
        DX_LOG("[dx] audio thread failed: silent\n");
        return 0;
    }
    int r = sceKernelStartThread(t, 0, NULL);
    if (r < 0) {
        DX_LOG("[dx] audio thread not started (0x%X): silent\n", (unsigned)r);
        return 0;
    }
    return 1;
}

/* ---- input ---- */
#define DIK_ESCAPE 0x01
#define DIK_RETURN 0x1C
#define DIK_UP 0xC8
#define DIK_LEFT 0xCB
#define DIK_RIGHT 0xCD
#define DIK_DOWN 0xD0

static float stick(unsigned char v) {
    float f = ((float)v - 127.5f) / 127.5f;
    return f < -1 ? -1 : f > 1 ? 1 : f;
}

/* The pad and the rear panel read by a thread of their own on core 1, every
 * 4 ms, so that the game's thread does not wait for the system's calls:
 * DRV_PAD_THREAD=1 (off: read here, as before). A snapshot's two counters are
 * equal when it is whole. */
static SceCtrlData g_pad;
static int g_touch_n;
static volatile uint32_t g_pad_a, g_pad_b;
static int pad_thread(SceSize n, void* arg) {
    (void)n, (void)arg;
    for (uint32_t k = 0;; k++) {
        SceCtrlData c;
        static SceTouchData t;
        memset(&c, 0, sizeof c);
        sceCtrlPeekBufferPositive(0, &c, 1);
        if (k % 12 == 0) memset(&t, 0, sizeof t), sceTouchPeek(SCE_TOUCH_PORT_BACK, &t, 1);
        g_pad_a++;
        __sync_synchronize();
        g_pad = c, g_touch_n = t.reportNum;
        __sync_synchronize();
        g_pad_b = g_pad_a;
        sceKernelDelayThread(4000);
    }
    return 0;
}
static int pad_snapshot(SceCtrlData* c, int* touch) {
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DRV_PAD_THREAD");
        on = e && atoi(e);
        if (on) {
            SceUID t = sceKernelCreateThread("dx_pad", pad_thread, 0x10000100 - 10, 0x2000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
            on = t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0;
            DX_LOG("[dx] the pad on a thread of its own: %s\n", on ? "yes" : "failed");
        }
    }
    if (!on || !g_pad_b) return 0;
    for (int i = 0; i < 8; i++) {
        uint32_t b = g_pad_b;
        __sync_synchronize();
        *c = g_pad, *touch = g_touch_n;
        __sync_synchronize();
        if (g_pad_a == b) return 1;
    }
    return 0;
}
void dx_input_poll(dx_input* in) {
    static int init;
    if (!init) {
        init = 1;
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
        sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    }
    SceCtrlData c;
    static SceTouchData t;   /* the rear panel is only a button: read every 50 ms */
    static uint32_t touched;
    int touch;
    if (!pad_snapshot(&c, &touch)) {
        memset(&c, 0, sizeof c);
        sceCtrlPeekBufferPositive(0, &c, 1);
        {   extern volatile uint64_t drv_pad_ts; drv_pad_ts = c.timeStamp; }   /* lag_measure.c */
        uint32_t now = sceKernelGetProcessTimeLow() / 1000;
        if (!touched || now - touched >= 50) {
            memset(&t, 0, sizeof t);
            sceTouchPeek(SCE_TOUCH_PORT_BACK, &t, 1);
            touched = now ? now : 1;
        }
        touch = t.reportNum;
    }

    unsigned b = c.buttons;
    int both = (b & SCE_CTRL_LTRIGGER) && (b & SCE_CTRL_RTRIGGER);
    memset(in->btn, 0, sizeof in->btn);
    in->btn[PAD_CROSS] = !!(b & SCE_CTRL_CROSS);
    in->btn[PAD_CIRCLE] = !!(b & SCE_CTRL_CIRCLE);
    in->btn[PAD_SQUARE] = !!(b & SCE_CTRL_SQUARE);
    in->btn[PAD_TRIANGLE] = !!(b & SCE_CTRL_TRIANGLE);
    in->btn[PAD_L] = !both && (b & SCE_CTRL_LTRIGGER);
    in->btn[PAD_R] = !both && (b & SCE_CTRL_RTRIGGER);
    in->btn[PAD_SELECT] = !!(b & SCE_CTRL_SELECT);
    in->btn[PAD_START] = !!(b & SCE_CTRL_START);
    in->btn[PAD_LR] = both;
    in->btn[PAD_REAR_TOUCH] = touch > 0;
    in->btn[PAD_UP] = !!(b & SCE_CTRL_UP);
    in->btn[PAD_DOWN] = !!(b & SCE_CTRL_DOWN);
    in->btn[PAD_LEFT] = !!(b & SCE_CTRL_LEFT);
    in->btn[PAD_RIGHT] = !!(b & SCE_CTRL_RIGHT);
    in->pad = 1;
    in->pov = -1;
    in->axis[0] = stick(c.lx), in->axis[1] = stick(c.ly);
    in->axis[2] = 0;
    in->axis[3] = stick(c.rx), in->axis[4] = stick(c.ry);
    in->axis[5] = 0;
    /* the d-pad is the left stick too while that is centred: it walks on foot (the game
     * has no buttons for that), and in a car steers and leans as its buttons do */
    if (fabsf(in->axis[0]) < 0.25f && fabsf(in->axis[1]) < 0.25f) {
        if (in->btn[PAD_LEFT] != in->btn[PAD_RIGHT]) in->axis[0] = in->btn[PAD_LEFT] ? -1.0f : 1.0f;
        if (in->btn[PAD_UP] != in->btn[PAD_DOWN]) in->axis[1] = in->btn[PAD_UP] ? -1.0f : 1.0f;
    }

    /* the menus read the keyboard: the d-pad is the arrows, cross Enter, start Esc */
    memset(in->key, 0, sizeof in->key);
    in->key[DIK_UP] = in->btn[PAD_UP];
    in->key[DIK_DOWN] = in->btn[PAD_DOWN];
    in->key[DIK_LEFT] = in->btn[PAD_LEFT];
    in->key[DIK_RIGHT] = in->btn[PAD_RIGHT];
    in->key[DIK_RETURN] = in->btn[PAD_CROSS];
    in->key[DIK_ESCAPE] = in->btn[PAD_START];
}
const char* dx_pad_name(void) { return "PS Vita"; }
