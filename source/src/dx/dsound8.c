/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* dsound8.c - DirectSound 8 with a software mixer: IDirectSound8,
 * IDirectSoundBuffer8, IDirectSound3DBuffer, IDirectSound3DListener and
 * IDirectSoundNotify (the game's music streams wait on its events).
 *
 * A secondary buffer is guest memory the game Locks and writes, as it would
 * be on Windows. The mixer runs on the platform's audio thread, reads every
 * playing buffer at its frequency, volume, pan and 3D placement, and moves
 * its play cursor in real time, so the game's streams (looping buffers it
 * refills by watching GetCurrentPosition) keep working. The primary buffer is
 * only its format and the listener; everything is mixed at DX_RATE.
 *
 * The 3D model is DirectSound's rolloff (full volume inside the minimum
 * distance, min / (min + rolloff * (d - min)) beyond it, no change past the
 * maximum) and an equal-power pan from the listener's right; no doppler and
 * no cones. Deferred settings apply at once.
 *
 * After pcrecomp's runtime/win32hle/dsound.c, which this keeps the mixer of. */
#include <stdlib.h>
#include <math.h>
#include "dx.h"
#if defined(__ARM_NEON)
#include <arm_neon.h>
#include <string.h>
#endif

#define DSERR_INVALIDCALL      0x88780032u
#define DSERR_PRIOLEVELNEEDED  0x88780046u
#define DSERR_INVALIDPARAM     0x80070057u
#define DSERR_ALREADYINITIALIZED 0x88780082u

#define DSBCAPS_PRIMARYBUFFER  0x00000001u
#define DSBCAPS_LOCHARDWARE    0x00000004u
#define DSBCAPS_LOCSOFTWARE    0x00000008u
#define DSBCAPS_CTRL3D         0x00000010u
#define DSBPLAY_LOOPING        0x00000001u
#define DSBSTATUS_PLAYING      0x00000001u
#define DSBSTATUS_LOOPING      0x00000004u
#define DSBLOCK_FROMWRITECURSOR 0x00000001u
#define DSBLOCK_ENTIREBUFFER   0x00000002u
#define DS3DMODE_NORMAL        0
#define DS3DMODE_HEADRELATIVE  1
#define DS3DMODE_DISABLE       2
#define DSBPN_OFFSETSTOP       0xFFFFFFFFu
#define MAX_NOTIFY 16

typedef struct { float x, y, z; } vec3;
typedef struct ds_buf ds_buf;
typedef struct { uint32_t vt; ds_buf* b; } ds_sub;   /* the 3D buffer or the listener, inside its buffer */

struct ds_buf {
    uint32_t vt, refs;          /* what the guest sees */
    ds_sub sub;
    ds_sub ntf;                 /* IDirectSoundNotify */
    int slot;
    uint8_t* data;              /* the samples, guest memory */
    int* data_refs;             /* shared with duplicates */
    uint32_t bytes, flags;
    int channels, bits, rate, block;
    int playing, looping, primary;
    double pos;                 /* the play cursor, in frames */
    int volume, pan;            /* hundredths of a dB, -10000..10000 */
    float gl, gr;               /* from volume and pan */
    vec3 p3, v3;                /* 3D: position, velocity */
    float min_d, max_d;
    int mode;
    uint32_t cone_in, cone_out, cone_vol;
    vec3 cone;
    int nnotify;                /* SetNotificationPositions: byte offsets and their events */
    uint32_t notify_at[MAX_NOTIFY], notify_ev[MAX_NOTIFY];
};

typedef struct { uint32_t vt, refs; } ds_dev;

static struct {                 /* the listener */
    vec3 pos, vel, front, top;
    float dist_f, roll_f, dopp_f;
} g_lis = { {0, 0, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 0}, 1, 1, 1 };

/* the game makes a buffer for every effect sample it loads, and copies of
 * them for the voices: over 256 once a city is loaded */
#define MAX_BUFS 4096
static ds_buf* g_buf[MAX_BUFS];
static int g_nbuf;              /* slots in use are below this: the mixer's bound */
static int g_audio = -1;
static uint32_t g_vt_dev, g_vt_buf, g_vt_3d, g_vt_lis, g_vt_ntf;

static void gains(ds_buf* b) {
    float v = b->volume <= -10000 ? 0.0f : powf(10.0f, (float)b->volume / 2000.0f);
    float l = 1.0f, r = 1.0f;
    if (b->pan < 0) r = b->pan <= -10000 ? 0.0f : powf(10.0f, (float)b->pan / 2000.0f);
    if (b->pan > 0) l = b->pan >= 10000 ? 0.0f : powf(10.0f, (float)-b->pan / 2000.0f);
    b->gl = v * l, b->gr = v * r;
}

/* the 3D gains of a buffer, from the listener */
static void gains3d(const ds_buf* b, float* gl, float* gr) {
    *gl = *gr = 1.0f;
    if (!(b->flags & DSBCAPS_CTRL3D) || b->mode == DS3DMODE_DISABLE) return;
    vec3 rel = b->p3;
    vec3 right = { g_lis.top.y * g_lis.front.z - g_lis.top.z * g_lis.front.y,
                   g_lis.top.z * g_lis.front.x - g_lis.top.x * g_lis.front.z,
                   g_lis.top.x * g_lis.front.y - g_lis.top.y * g_lis.front.x };
    if (b->mode == DS3DMODE_NORMAL)
        rel.x -= g_lis.pos.x, rel.y -= g_lis.pos.y, rel.z -= g_lis.pos.z;
    else
        right.x = 1, right.y = 0, right.z = 0;
    float d = sqrtf(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z);
    float rn = sqrtf(right.x * right.x + right.y * right.y + right.z * right.z);
    float att = 1.0f, dc = d < b->max_d ? d : b->max_d;
    if (dc > b->min_d && b->min_d > 0) att = b->min_d / (b->min_d + g_lis.roll_f * (dc - b->min_d));
    float p = d > 1e-4f && rn > 1e-4f ? (rel.x * right.x + rel.y * right.y + rel.z * right.z) / (d * rn) : 0.0f;
    if (p > 1) p = 1;
    if (p < -1) p = -1;
    float a = (p + 1.0f) * 0.78539816f;     /* equal power, 1 at the centre */
    float l = cosf(a) * 1.41421356f, r = sinf(a) * 1.41421356f;
    *gl = att * (l > 1 ? 1 : l), *gr = att * (r > 1 ? 1 : r);
}

static inline float sample(const ds_buf* b, uint32_t frame, int ch) {
    const uint8_t* p = b->data + (size_t)frame * (uint32_t)b->block + (b->channels > 1 ? (size_t)ch * (uint32_t)(b->bits / 8) : 0);
    return b->bits == 16 ? (float)*(const int16_t*)p * (1.0f / 32768.0f) : ((float)*p - 128.0f) * (1.0f / 128.0f);
}

/* the events of the positions the play cursor moved past: from frame `from`,
 * `frames` on (it wraps); DSBPN_OFFSETSTOP ones when it stops */
static void notify_moved(const ds_buf* b, double from, double frames, uint32_t nframes) {
    for (int i = 0; i < b->nnotify; i++) {
        if (b->notify_at[i] == DSBPN_OFFSETSTOP) continue;
        double d = (double)(b->notify_at[i] / (uint32_t)b->block) - from;
        if (d < 0) d += nframes;
        if (d < frames) dx_set_event(b->notify_ev[i]);
    }
}
static void notify_stop(const ds_buf* b) {
    for (int i = 0; i < b->nnotify; i++) if (b->notify_at[i] == DSBPN_OFFSETSTOP) dx_set_event(b->notify_ev[i]);
}

/* Host streams: PCM the host pushes (a Bink movie's sound, win32hle's bink.c
 * on the Vita), mixed with the buffers. A ring of interleaved s16 at the
 * stream's rate. The names and signatures are win32hle.h's. */
#define MAX_STREAMS 4
#define STREAM_FRAMES (1 << 17)
static struct { int used, channels, rate; float gain; int16_t* ring; uint32_t rd, wr; double pos; } g_stream[MAX_STREAMS];
static void mix(int16_t* out, int frames);
int hle_audio_stream_open(int rate, int channels) {
    if (g_audio < 0) g_audio = dx_audio_start(mix);
    if (!g_audio || rate <= 0) return -1;
    int id = -1;
    dx_lock();
    for (int i = 0; i < MAX_STREAMS && id < 0; i++)
        if (!g_stream[i].used && (g_stream[i].ring = (int16_t*)calloc(STREAM_FRAMES * 2, 2)) != NULL) {
            id = i;
            g_stream[i].used = 1, g_stream[i].channels = channels, g_stream[i].rate = rate, g_stream[i].gain = 1.0f;
            g_stream[i].rd = g_stream[i].wr = 0, g_stream[i].pos = 0;
        }
    dx_unlock();
    return id;
}
void hle_audio_stream_push(int id, const int16_t* pcm, int frames) {
    if (id < 0 || id >= MAX_STREAMS) return;
    dx_lock();
    for (int f = 0; f < frames && g_stream[id].wr - g_stream[id].rd < STREAM_FRAMES - 1; f++, g_stream[id].wr++) {
        uint32_t k = g_stream[id].wr % STREAM_FRAMES;
        g_stream[id].ring[2 * k] = pcm[f * g_stream[id].channels];
        g_stream[id].ring[2 * k + 1] = pcm[f * g_stream[id].channels + (g_stream[id].channels > 1)];
    }
    dx_unlock();
}
int hle_audio_stream_queued(int id) {                   /* frames not yet played */
    if (id < 0 || id >= MAX_STREAMS) return 0;
    dx_lock();
    int n = (int)(g_stream[id].wr - g_stream[id].rd);
    dx_unlock();
    return n;
}
void hle_audio_stream_gain(int id, float gain) { if (id >= 0 && id < MAX_STREAMS) g_stream[id].gain = gain; }
void hle_audio_stream_close(int id) {
    if (id < 0 || id >= MAX_STREAMS) return;
    dx_lock();
    free(g_stream[id].ring);
    memset(&g_stream[id], 0, sizeof g_stream[id]);
    dx_unlock();
}

/* one buffer into acc, under dx_lock */
static void mix_buf(ds_buf* b, float* acc, int frames) {
    if (!b || !b->playing || b->primary || !b->block || !b->data) return;
    uint32_t nframes = b->bytes / (uint32_t)b->block;
    if (!nframes) return;
    float l3, r3;
    gains3d(b, &l3, &r3);
    float gl = b->gl * l3, gr = b->gr * r3;
    double step = (double)b->rate / DX_RATE, from = b->pos;
    int f = 0;
    /* 16-bit samples: runs that stay inside the buffer, on a 32.32 cursor */
    uint64_t sq = (uint64_t)(step * 4294967296.0);
    if (b->bits == 16 && b->block == 2 * b->channels && sq) {
        const int16_t* d = (const int16_t*)b->data;
        float ml = gl * (1.0f / 32768.0f), mr = gr * (1.0f / 32768.0f);
        while (f < frames && b->playing) {
            uint32_t at = (uint32_t)b->pos;
            if (at >= nframes) {
                if (b->looping) { b->pos -= nframes; at = (uint32_t)b->pos; if (at >= nframes) b->pos = 0, at = 0; }
                else { b->playing = 0; b->pos = 0; notify_stop(b); break; }
            }
            if (at + 1 >= nframes) break;   /* the last frame: the general loop's */
            uint64_t q = (uint64_t)((b->pos - at) * 4294967296.0);
            uint64_t room = ((uint64_t)(nframes - 1 - at) << 32) - 1 - q;   /* the cursor stays below the last frame */
            uint64_t can = room / sq + 1;
            int n = can < (uint64_t)(frames - f) ? (int)can : frames - f;
            float* o = acc + 2 * f;
            int i0 = 0;
#if defined(__ARM_NEON)
            /* four frames a step (GCC keeps float loops off NEON): the
             * fractions' low words step in a vector, the frames' places on
             * the ARM side */
            if (n >= 4) {
                static const uint32_t k_k[4] = { 0, 1, 2, 3 };
                uint32_t sl = (uint32_t)sq;
                uint32x4_t F = vmlaq_n_u32(vdupq_n_u32((uint32_t)q), vld1q_u32(k_k), sl), F4 = vdupq_n_u32(sl * 4);
                const float32x4_t G = { ml, mr, ml, mr };
                for (; i0 + 4 <= n; i0 += 4) {
                    uint32_t a0 = (uint32_t)(q >> 32), a1 = (uint32_t)((q + sq) >> 32);
                    uint32_t a2 = (uint32_t)((q + 2 * sq) >> 32), a3 = (uint32_t)((q + 3 * sq) >> 32);
                    q += 4 * sq;
                    float32x4_t T = vcvtq_n_f32_u32(F, 32);
                    F = vaddq_u32(F, F4);
                    float32x4x2_t TT = vzipq_f32(T, T);   /* t0 t0 t1 t1, t2 t2 t3 t3 */
                    float* o = acc + 2 * (f + i0);
                    if (b->channels > 1) {
                        const int16_t* s0 = d + 2 * at;   /* L R of a frame and of the next */
                        float32x4_t X0 = vcvtq_f32_s32(vmovl_s16(vld1_s16(s0 + 2 * a0))), X1 = vcvtq_f32_s32(vmovl_s16(vld1_s16(s0 + 2 * a1)));
                        float32x4_t X2 = vcvtq_f32_s32(vmovl_s16(vld1_s16(s0 + 2 * a2))), X3 = vcvtq_f32_s32(vmovl_s16(vld1_s16(s0 + 2 * a3)));
                        float32x4_t lo = vcombine_f32(vget_low_f32(X0), vget_low_f32(X1)), hi = vcombine_f32(vget_high_f32(X0), vget_high_f32(X1));
                        vst1q_f32(o, vmlaq_f32(vld1q_f32(o), vmlaq_f32(lo, vsubq_f32(hi, lo), TT.val[0]), G));
                        lo = vcombine_f32(vget_low_f32(X2), vget_low_f32(X3)), hi = vcombine_f32(vget_high_f32(X2), vget_high_f32(X3));
                        vst1q_f32(o + 4, vmlaq_f32(vld1q_f32(o + 4), vmlaq_f32(lo, vsubq_f32(hi, lo), TT.val[1]), G));
                    } else {
                        const int16_t* s0 = d + at;   /* a frame and the next, a word (any alignment) each */
                        uint32_t w0, w1, w2, w3;
                        memcpy(&w0, s0 + a0, 4), memcpy(&w1, s0 + a1, 4), memcpy(&w2, s0 + a2, 4), memcpy(&w3, s0 + a3, 4);
                        float32x4_t X01 = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u64(vcreate_u64((uint64_t)w1 << 32 | w0))));
                        float32x4_t X23 = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u64(vcreate_u64((uint64_t)w3 << 32 | w2))));
                        float32x4x2_t AB = vuzpq_f32(X01, X23);   /* the frames, the next ones */
                        float32x4_t V = vmlaq_f32(AB.val[0], vsubq_f32(AB.val[1], AB.val[0]), T);
                        float32x4x2_t VV = vzipq_f32(V, V);
                        vst1q_f32(o, vmlaq_f32(vld1q_f32(o), VV.val[0], G));
                        vst1q_f32(o + 4, vmlaq_f32(vld1q_f32(o + 4), VV.val[1], G));
                    }
                }
            }
#endif
            if (b->channels > 1) {
                const int16_t* s0 = d + 2 * at;
                for (int i = i0; i < n; i++, q += sq) {
                    uint32_t a = (uint32_t)(q >> 32) * 2;
                    float t = (float)(uint32_t)q * (1.0f / 4294967296.0f);
                    float l0 = s0[a], r0 = s0[a + 1];
                    o[2 * i] += (l0 + (s0[a + 2] - l0) * t) * ml;
                    o[2 * i + 1] += (r0 + (s0[a + 3] - r0) * t) * mr;
                }
            } else {
                const int16_t* s0 = d + at;
                for (int i = i0; i < n; i++, q += sq) {
                    uint32_t a = (uint32_t)(q >> 32);
                    float t = (float)(uint32_t)q * (1.0f / 4294967296.0f);
                    float l0 = s0[a], v = l0 + (s0[a + 1] - l0) * t;
                    o[2 * i] += v * ml;
                    o[2 * i + 1] += v * mr;
                }
            }
            b->pos = at + (double)q * (1.0 / 4294967296.0);
            f += n;
        }
    }
    for (; f < frames && b->playing; f++) {
        uint32_t at = (uint32_t)b->pos;
        if (at >= nframes) {
            if (b->looping) { b->pos -= nframes; at = (uint32_t)b->pos; if (at >= nframes) b->pos = 0, at = 0; }
            else { b->playing = 0; b->pos = 0; notify_stop(b); break; }
        }
        uint32_t nx = at + 1 < nframes ? at + 1 : b->looping ? 0 : at;
        float t = (float)(b->pos - at);
        float l0 = sample(b, at, 0), l1 = sample(b, nx, 0);
        float l = l0 + (l1 - l0) * t, r = l;
        if (b->channels > 1) {
            float r0 = sample(b, at, 1), r1 = sample(b, nx, 1);
            r = r0 + (r1 - r0) * t;
        }
        acc[2 * f] += l * gl;
        acc[2 * f + 1] += r * gr;
        b->pos += step;
    }
    if (b->nnotify) notify_moved(b, from, f * step, nframes);
}

static void mix(int16_t* out, int frames) {
    static float acc[2 * 4096];
    if (frames > 4096) frames = 4096;
    memset(acc, 0, sizeof(float) * 2 * (size_t)frames);
    dx_lock();
    for (int i = 0; i < MAX_STREAMS; i++) {
        if (!g_stream[i].used) continue;
        double step = (double)g_stream[i].rate / DX_RATE;
        float g = g_stream[i].gain * (1.0f / 32768.0f);
        for (int f = 0; f < frames && g_stream[i].rd != g_stream[i].wr; f++) {
            uint32_t k = g_stream[i].rd % STREAM_FRAMES;
            acc[2 * f] += g_stream[i].ring[2 * k] * g;
            acc[2 * f + 1] += g_stream[i].ring[2 * k + 1] * g;
            g_stream[i].pos += step;
            while (g_stream[i].pos >= 1.0 && g_stream[i].rd != g_stream[i].wr) g_stream[i].pos -= 1.0, g_stream[i].rd++;
        }
    }
    dx_unlock();
    /* the lock a buffer at a time: held for the whole mix, the game's calls
     * (a SetVolume a voice each frame) waited for it */
    for (int i = 0; i < g_nbuf; i++) {
        if (!g_buf[i] || !g_buf[i]->playing) continue;   /* a hint: mix_buf looks again under the lock */
        dx_lock();
        mix_buf(g_buf[i], acc, frames);
        dx_unlock();
    }
    int k = 0;
#if defined(__ARM_NEON)
    for (; k + 8 <= 2 * frames; k += 8) {   /* truncated, saturated: the loop's clamps */
        int32x4_t a = vcvtq_s32_f32(vmulq_n_f32(vld1q_f32(acc + k), 32767.0f));
        int32x4_t b = vcvtq_s32_f32(vmulq_n_f32(vld1q_f32(acc + k + 4), 32767.0f));
        vst1q_s16(out + k, vcombine_s16(vqmovn_s32(a), vqmovn_s32(b)));
    }
#endif
    for (; k < 2 * frames; k++) {
        float v = acc[k] * 32767.0f;
        out[k] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
    }
}

static ds_buf* buf_of(uint32_t self) { return self ? (ds_buf*)G2H(self) : NULL; }
static ds_buf* sub_of(uint32_t self) { return self ? ((ds_sub*)G2H(self))->b : NULL; }

static ds_buf* new_buf(void) {
    ds_buf* b = (ds_buf*)dx_alloc(sizeof *b);
    if (!b) return NULL;
    dx_lock();
    b->slot = -1;
    for (int i = 0; i < MAX_BUFS && b->slot < 0; i++) if (!g_buf[i]) b->slot = i, g_buf[i] = b;
    if (b->slot >= g_nbuf) g_nbuf = b->slot + 1;
    dx_unlock();
    if (b->slot < 0) {
        static int once;
        if (!once++) DX_LOG("[dsound] out of buffers (%d)\n", MAX_BUFS);
        dx_free(b);
        return NULL;
    }
    b->vt = g_vt_buf, b->refs = 1, b->sub.b = b, b->ntf.vt = g_vt_ntf, b->ntf.b = b;
    b->min_d = 1.0f, b->max_d = 1e9f, b->cone_in = b->cone_out = 360, b->cone.z = 1;
    return b;
}

/* ---- IDirectSoundBuffer8 ---- */
static uint32_t DXAPI b_AddRef(uint32_t self) { ds_buf* b = buf_of(self); return ++b->refs; }
static uint32_t DXAPI b_Release(uint32_t self) {
    ds_buf* b = buf_of(self);
    uint32_t n = --b->refs;
    if (!n) {
        dx_lock();
        g_buf[b->slot] = NULL;
        dx_unlock();
        if (b->data_refs && --*b->data_refs == 0) { dx_free(b->data); free(b->data_refs); }
        dx_free(b);
    }
    return n;
}
static uint32_t DXAPI b_QueryInterface(uint32_t self, uint32_t iid, uint32_t out) {
    ds_buf* b = buf_of(self);
    const dx_guid* g = dx_guid_at(iid);
    if (!out) return DX_E_POINTER;
    GW(out) = 0;
    if (!g) return DX_E_POINTER;
    switch (g->d1) {
    case 0x00000000u: case 0x279AFA85u: case 0x6825A449u:     /* IUnknown, IDirectSoundBuffer(8) */
        GW(out) = H2G(b);
        break;
    case 0x279AFA86u:                                         /* IDirectSound3DBuffer */
        if (!(b->flags & DSBCAPS_CTRL3D) || b->primary) return DX_E_NOINTERFACE;
        b->sub.vt = g_vt_3d, GW(out) = H2G(&b->sub);
        break;
    case 0xB0210783u:                                         /* IDirectSoundNotify */
        if (b->primary) return DX_E_NOINTERFACE;
        GW(out) = H2G(&b->ntf);
        break;
    case 0x279AFA84u:                                         /* IDirectSound3DListener */
        if (!b->primary) return DX_E_NOINTERFACE;
        b->sub.vt = g_vt_lis, GW(out) = H2G(&b->sub);
        break;
    default:
        DX_LOG("[dsound] buffer QueryInterface %08X: no\n", g->d1);
        return DX_E_NOINTERFACE;
    }
    b->refs++;
    return DX_OK;
}
static uint32_t DXAPI b_GetCaps(uint32_t self, uint32_t c) {
    ds_buf* b = buf_of(self);
    if (!c) return DSERR_INVALIDPARAM;
    GW(c + 4) = (b->flags & ~DSBCAPS_LOCHARDWARE) | (b->primary ? 0 : DSBCAPS_LOCSOFTWARE);
    GW(c + 8) = b->bytes, GW(c + 12) = 0, GW(c + 16) = 0;
    return DX_OK;
}
static uint32_t DXAPI b_GetCurrentPosition(uint32_t self, uint32_t play_out, uint32_t write_out) {
    ds_buf* b = buf_of(self);
    dx_lock();
    uint32_t play = b->block ? (uint32_t)b->pos * (uint32_t)b->block : 0;
    uint32_t lead = b->block ? (uint32_t)(b->rate / 100) * (uint32_t)b->block : 0;   /* 10 ms ahead */
    int playing = b->playing;
    dx_unlock();
    if (b->bytes) play %= b->bytes;
    if (play_out) GW(play_out) = play;
    if (write_out) GW(write_out) = b->bytes ? (play + (playing ? lead : 0)) % b->bytes : 0;
    return DX_OK;
}
static uint32_t DXAPI b_GetFormat(uint32_t self, uint32_t w, uint32_t size, uint32_t written) {
    ds_buf* b = buf_of(self);
    if (w && size >= 16) {
        GH(w) = 1, GH(w + 2) = (uint16_t)b->channels, GW(w + 4) = (uint32_t)b->rate;
        GW(w + 8) = (uint32_t)(b->rate * b->block), GH(w + 12) = (uint16_t)b->block, GH(w + 14) = (uint16_t)b->bits;
        if (size >= 18) GH(w + 16) = 0;
    }
    if (written) GW(written) = 18;
    return DX_OK;
}
static uint32_t DXAPI b_GetVolume(uint32_t self, uint32_t o)    { if (o) GW(o) = (uint32_t)buf_of(self)->volume; return DX_OK; }
static uint32_t DXAPI b_GetPan(uint32_t self, uint32_t o)       { if (o) GW(o) = (uint32_t)buf_of(self)->pan; return DX_OK; }
static uint32_t DXAPI b_GetFrequency(uint32_t self, uint32_t o) { if (o) GW(o) = (uint32_t)buf_of(self)->rate; return DX_OK; }
static uint32_t DXAPI b_GetStatus(uint32_t self, uint32_t o) {
    ds_buf* b = buf_of(self);
    if (o) GW(o) = (b->playing ? DSBSTATUS_PLAYING : 0u) | (b->playing && b->looping ? DSBSTATUS_LOOPING : 0u);
    return DX_OK;
}
static uint32_t DXAPI b_Initialize(uint32_t self, uint32_t ds, uint32_t desc) {
    (void)self, (void)ds, (void)desc;
    return DSERR_ALREADYINITIALIZED;
}
static uint32_t DXAPI b_Lock(uint32_t self, uint32_t off, uint32_t n, uint32_t p1, uint32_t n1o,
                             uint32_t p2, uint32_t n2o, uint32_t fl) {
    ds_buf* b = buf_of(self);
    if (b->primary) return DSERR_PRIOLEVELNEEDED;
    if (fl & DSBLOCK_ENTIREBUFFER) off = 0, n = b->bytes;
    else if (fl & DSBLOCK_FROMWRITECURSOR) {
        dx_lock();
        off = b->block ? ((uint32_t)b->pos * (uint32_t)b->block + (uint32_t)(b->rate / 100) * (uint32_t)b->block) % b->bytes : 0;
        dx_unlock();
    }
    if (off >= b->bytes || n > b->bytes) return DSERR_INVALIDPARAM;
    uint32_t n1 = off + n <= b->bytes ? n : b->bytes - off;
    if (p1) GW(p1) = H2G(b->data + off);
    if (n1o) GW(n1o) = n1;
    if (p2) GW(p2) = n1 < n ? H2G(b->data) : 0;
    if (n2o) GW(n2o) = n - n1;
    return DX_OK;
}
static uint32_t DXAPI b_Play(uint32_t self, uint32_t res, uint32_t prio, uint32_t fl) {
    ds_buf* b = buf_of(self);
    (void)res, (void)prio;
    dx_lock();
    b->playing = 1, b->looping = (fl & DSBPLAY_LOOPING) != 0;
    dx_unlock();
    return DX_OK;
}
static uint32_t DXAPI b_SetCurrentPosition(uint32_t self, uint32_t at) {
    ds_buf* b = buf_of(self);
    if (!b->block || !b->bytes) return DSERR_INVALIDPARAM;
    dx_lock();
    b->pos = (double)((at % b->bytes) / (uint32_t)b->block);
    dx_unlock();
    return DX_OK;
}
static void set_format(ds_buf* b, uint32_t w) {
    b->channels = GH(w + 2), b->rate = (int)GW(w + 4), b->block = GH(w + 12), b->bits = GH(w + 14);
}
static uint32_t DXAPI b_SetFormat(uint32_t self, uint32_t w) {
    ds_buf* b = buf_of(self);
    if (!w) return DSERR_INVALIDPARAM;
    if (!b->primary) return DSERR_INVALIDCALL;
    set_format(b, w);                       /* the mix stays at DX_RATE */
    return DX_OK;
}
static uint32_t DXAPI b_SetVolume(uint32_t self, uint32_t v) {
    ds_buf* b = buf_of(self);
    /* the game sets every voice's volume each frame, mostly unchanged: the
     * lock and powf only when it changes (only the game's thread writes it) */
    if (b->volume == (int32_t)v) return DX_OK;
    b->volume = (int32_t)v;
    gains(b);                               /* no lock: the mixer reads a gain whole, old or new */
    return DX_OK;
}
static uint32_t DXAPI b_SetPan(uint32_t self, uint32_t v) {
    ds_buf* b = buf_of(self);
    if (b->pan == (int32_t)v) return DX_OK;
    b->pan = (int32_t)v;
    gains(b);
    return DX_OK;
}
static uint32_t DXAPI b_SetFrequency(uint32_t self, uint32_t v) {
    ds_buf* b = buf_of(self);
    if (v) b->rate = (int)v;                /* DSBFREQUENCY_ORIGINAL keeps it; the mixer reads it once a mix */
    return DX_OK;
}
static uint32_t DXAPI b_Stop(uint32_t self) {
    ds_buf* b = buf_of(self);
    if (!b->playing) return DX_OK;          /* only the game's thread starts a buffer */
    dx_lock();
    if (b->playing) notify_stop(b);
    b->playing = 0;
    dx_unlock();
    return DX_OK;
}
static uint32_t DXAPI b_Unlock(uint32_t self, uint32_t p1, uint32_t n1, uint32_t p2, uint32_t n2) {
    (void)self, (void)p1, (void)n1, (void)p2, (void)n2;
    return DX_OK;                           /* the memory is the buffer */
}
static uint32_t DXAPI b_Restore(uint32_t self) { (void)self; return DX_OK; }
static uint32_t DXAPI b_SetFX(uint32_t self, uint32_t n, uint32_t desc, uint32_t res) {
    (void)self, (void)desc, (void)res;
    if (n) DX_TODO("IDirectSoundBuffer8::SetFX");
    return n ? DX_E_NOTIMPL : DX_OK;
}
static uint32_t DXAPI b_AcquireResources(uint32_t self, uint32_t fl, uint32_t n, uint32_t res) {
    (void)self, (void)fl, (void)n, (void)res;
    return DX_OK;
}
static uint32_t DXAPI b_GetObjectInPath(uint32_t self, uint32_t g, uint32_t i, uint32_t iid, uint32_t out) {
    (void)self, (void)g, (void)i, (void)iid;
    if (out) GW(out) = 0;
    return DX_E_NOTIMPL;
}

/* ---- the 3D buffer and the listener: IUnknown goes to the buffer ---- */
static uint32_t DXAPI s_QueryInterface(uint32_t self, uint32_t iid, uint32_t out) { return b_QueryInterface(H2G(sub_of(self)), iid, out); }
static uint32_t DXAPI s_AddRef(uint32_t self) { return b_AddRef(H2G(sub_of(self))); }
static uint32_t DXAPI s_Release(uint32_t self) { return b_Release(H2G(sub_of(self))); }

static vec3 v3(uint32_t x, uint32_t y, uint32_t z) { vec3 v = { dx_f(x), dx_f(y), dx_f(z) }; return v; }
static void put_v3(uint32_t va, vec3 v) { GW(va) = dx_bits(v.x), GW(va + 4) = dx_bits(v.y), GW(va + 8) = dx_bits(v.z); }
static vec3 get_v3(uint32_t va) { return v3(GW(va), GW(va + 4), GW(va + 8)); }

/* DS3DBUFFER: size, position, velocity, inside and outside cone angles,
 * cone orientation, outside volume, min and max distance, mode */
static uint32_t DXAPI d3_GetAllParameters(uint32_t self, uint32_t p) {
    ds_buf* b = sub_of(self);
    if (!p) return DSERR_INVALIDPARAM;
    put_v3(p + 4, b->p3), put_v3(p + 16, b->v3);
    GW(p + 28) = b->cone_in, GW(p + 32) = b->cone_out, put_v3(p + 36, b->cone), GW(p + 48) = b->cone_vol;
    GW(p + 52) = dx_bits(b->min_d), GW(p + 56) = dx_bits(b->max_d), GW(p + 60) = (uint32_t)b->mode;
    return DX_OK;
}
static uint32_t DXAPI d3_GetConeAngles(uint32_t self, uint32_t in, uint32_t out) {
    ds_buf* b = sub_of(self);
    if (in) GW(in) = b->cone_in;
    if (out) GW(out) = b->cone_out;
    return DX_OK;
}
static uint32_t DXAPI d3_GetConeOrientation(uint32_t self, uint32_t v) { if (v) put_v3(v, sub_of(self)->cone); return DX_OK; }
static uint32_t DXAPI d3_GetConeOutsideVolume(uint32_t self, uint32_t o) { if (o) GW(o) = sub_of(self)->cone_vol; return DX_OK; }
static uint32_t DXAPI d3_GetMaxDistance(uint32_t self, uint32_t o) { if (o) GW(o) = dx_bits(sub_of(self)->max_d); return DX_OK; }
static uint32_t DXAPI d3_GetMinDistance(uint32_t self, uint32_t o) { if (o) GW(o) = dx_bits(sub_of(self)->min_d); return DX_OK; }
static uint32_t DXAPI d3_GetMode(uint32_t self, uint32_t o) { if (o) GW(o) = (uint32_t)sub_of(self)->mode; return DX_OK; }
static uint32_t DXAPI d3_GetPosition(uint32_t self, uint32_t v) { if (v) put_v3(v, sub_of(self)->p3); return DX_OK; }
static uint32_t DXAPI d3_GetVelocity(uint32_t self, uint32_t v) { if (v) put_v3(v, sub_of(self)->v3); return DX_OK; }
static uint32_t DXAPI d3_SetAllParameters(uint32_t self, uint32_t p, uint32_t apply) {
    ds_buf* b = sub_of(self);
    (void)apply;
    if (!p) return DSERR_INVALIDPARAM;
    dx_lock();
    b->p3 = get_v3(p + 4), b->v3 = get_v3(p + 16);
    b->cone_in = GW(p + 28), b->cone_out = GW(p + 32), b->cone = get_v3(p + 36), b->cone_vol = GW(p + 48);
    b->min_d = dx_f(GW(p + 52)), b->max_d = dx_f(GW(p + 56)), b->mode = (int)GW(p + 60);
    dx_unlock();
    return DX_OK;
}
static uint32_t DXAPI d3_SetConeAngles(uint32_t self, uint32_t in, uint32_t out, uint32_t apply) {
    ds_buf* b = sub_of(self);
    (void)apply;
    b->cone_in = in, b->cone_out = out;
    return DX_OK;
}
static uint32_t DXAPI d3_SetConeOrientation(uint32_t self, uint32_t x, uint32_t y, uint32_t z, uint32_t apply) {
    (void)apply;
    sub_of(self)->cone = v3(x, y, z);
    return DX_OK;
}
static uint32_t DXAPI d3_SetConeOutsideVolume(uint32_t self, uint32_t v, uint32_t apply) { (void)apply; sub_of(self)->cone_vol = v; return DX_OK; }
static uint32_t DXAPI d3_SetMaxDistance(uint32_t self, uint32_t f, uint32_t apply) { (void)apply; sub_of(self)->max_d = dx_f(f); return DX_OK; }
static uint32_t DXAPI d3_SetMinDistance(uint32_t self, uint32_t f, uint32_t apply) { (void)apply; sub_of(self)->min_d = dx_f(f); return DX_OK; }
static uint32_t DXAPI d3_SetMode(uint32_t self, uint32_t m, uint32_t apply) { (void)apply; sub_of(self)->mode = (int)m; return DX_OK; }
static uint32_t DXAPI d3_SetPosition(uint32_t self, uint32_t x, uint32_t y, uint32_t z, uint32_t apply) {
    ds_buf* b = sub_of(self);
    const vec3 to = v3(x, y, z);
    (void)apply;
    if (!memcmp(&to, &b->p3, sizeof to)) return DX_OK;   /* what stands still: no wait for the mixer */
    dx_lock();
    b->p3 = to;
    dx_unlock();
    return DX_OK;
}
static uint32_t DXAPI d3_SetVelocity(uint32_t self, uint32_t x, uint32_t y, uint32_t z, uint32_t apply) {
    (void)apply;
    sub_of(self)->v3 = v3(x, y, z);
    return DX_OK;
}

/* DS3DLISTENER: size, position, velocity, front, top, distance, rolloff and
 * doppler factors */
static uint32_t DXAPI l_GetAllParameters(uint32_t self, uint32_t p) {
    (void)self;
    if (!p) return DSERR_INVALIDPARAM;
    put_v3(p + 4, g_lis.pos), put_v3(p + 16, g_lis.vel), put_v3(p + 28, g_lis.front), put_v3(p + 40, g_lis.top);
    GW(p + 52) = dx_bits(g_lis.dist_f), GW(p + 56) = dx_bits(g_lis.roll_f), GW(p + 60) = dx_bits(g_lis.dopp_f);
    return DX_OK;
}
static uint32_t DXAPI l_GetDistanceFactor(uint32_t self, uint32_t o) { (void)self; if (o) GW(o) = dx_bits(g_lis.dist_f); return DX_OK; }
static uint32_t DXAPI l_GetDopplerFactor(uint32_t self, uint32_t o) { (void)self; if (o) GW(o) = dx_bits(g_lis.dopp_f); return DX_OK; }
static uint32_t DXAPI l_GetOrientation(uint32_t self, uint32_t f, uint32_t t) {
    (void)self;
    if (f) put_v3(f, g_lis.front);
    if (t) put_v3(t, g_lis.top);
    return DX_OK;
}
static uint32_t DXAPI l_GetPosition(uint32_t self, uint32_t v) { (void)self; if (v) put_v3(v, g_lis.pos); return DX_OK; }
static uint32_t DXAPI l_GetRolloffFactor(uint32_t self, uint32_t o) { (void)self; if (o) GW(o) = dx_bits(g_lis.roll_f); return DX_OK; }
static uint32_t DXAPI l_GetVelocity(uint32_t self, uint32_t v) { (void)self; if (v) put_v3(v, g_lis.vel); return DX_OK; }
static uint32_t DXAPI l_SetAllParameters(uint32_t self, uint32_t p, uint32_t apply) {
    (void)self, (void)apply;
    if (!p) return DSERR_INVALIDPARAM;
    dx_lock();
    g_lis.pos = get_v3(p + 4), g_lis.vel = get_v3(p + 16), g_lis.front = get_v3(p + 28), g_lis.top = get_v3(p + 40);
    g_lis.dist_f = dx_f(GW(p + 52)), g_lis.roll_f = dx_f(GW(p + 56)), g_lis.dopp_f = dx_f(GW(p + 60));
    dx_unlock();
    return DX_OK;
}
static uint32_t DXAPI l_SetDistanceFactor(uint32_t self, uint32_t f, uint32_t apply) { (void)self, (void)apply; g_lis.dist_f = dx_f(f); return DX_OK; }
static uint32_t DXAPI l_SetDopplerFactor(uint32_t self, uint32_t f, uint32_t apply) { (void)self, (void)apply; g_lis.dopp_f = dx_f(f); return DX_OK; }
static uint32_t DXAPI l_SetOrientation(uint32_t self, uint32_t fx, uint32_t fy, uint32_t fz,
                                       uint32_t tx, uint32_t ty, uint32_t tz, uint32_t apply) {
    (void)self, (void)apply;
    dx_lock();
    g_lis.front = v3(fx, fy, fz), g_lis.top = v3(tx, ty, tz);
    dx_unlock();
    return DX_OK;
}
static uint32_t DXAPI l_SetPosition(uint32_t self, uint32_t x, uint32_t y, uint32_t z, uint32_t apply) {
    (void)self, (void)apply;
    dx_lock();
    g_lis.pos = v3(x, y, z);
    dx_unlock();
    return DX_OK;
}
static uint32_t DXAPI l_SetRolloffFactor(uint32_t self, uint32_t f, uint32_t apply) { (void)self, (void)apply; g_lis.roll_f = dx_f(f); return DX_OK; }
static uint32_t DXAPI l_SetVelocity(uint32_t self, uint32_t x, uint32_t y, uint32_t z, uint32_t apply) {
    (void)self, (void)apply;
    g_lis.vel = v3(x, y, z);
    return DX_OK;
}
static uint32_t DXAPI l_CommitDeferredSettings(uint32_t self) { (void)self; return DX_OK; }

/* ---- IDirectSoundNotify: DSBPOSITIONNOTIFY is an offset and an event ---- */
static uint32_t DXAPI n_SetNotificationPositions(uint32_t self, uint32_t n, uint32_t p) {
    ds_buf* b = sub_of(self);
    if (n > MAX_NOTIFY || (n && !p)) return DSERR_INVALIDPARAM;
    if (b->playing) return DSERR_INVALIDCALL;
    dx_lock();
    for (uint32_t i = 0; i < n; i++) b->notify_at[i] = GW(p + 8 * i), b->notify_ev[i] = GW(p + 8 * i + 4);
    b->nnotify = (int)n;
    dx_unlock();
    return DX_OK;
}

/* ---- IDirectSound8 ---- */
static uint32_t DXAPI d_QueryInterface(uint32_t self, uint32_t iid, uint32_t out) {
    const dx_guid* g = dx_guid_at(iid);
    if (!out || !g) return DX_E_POINTER;
    GW(out) = 0;
    if (g->d1 != 0 && g->d1 != 0x279AFA83u && g->d1 != 0xC50A7E93u) return DX_E_NOINTERFACE;
    ((ds_dev*)G2H(self))->refs++;
    GW(out) = self;
    return DX_OK;
}
static uint32_t DXAPI d_AddRef(uint32_t self) { return ++((ds_dev*)G2H(self))->refs; }
static uint32_t DXAPI d_Release(uint32_t self) {
    ds_dev* d = (ds_dev*)G2H(self);
    uint32_t n = --d->refs;
    if (!n) dx_free(d);
    return n;
}
static uint32_t DXAPI d_CreateSoundBuffer(uint32_t self, uint32_t desc, uint32_t out, uint32_t outer) {
    (void)self;
    if (!desc || !out || outer) return DSERR_INVALIDPARAM;
    GW(out) = 0;
    uint32_t flags = GW(desc + 4), bytes = GW(desc + 8), wfx = GW(desc + 16);
    if (flags & DSBCAPS_LOCHARDWARE) return DX_E_NOTIMPL;    /* what Windows answers: no hardware mixing */
    ds_buf* b = new_buf();
    if (!b) return DX_E_OUTOFMEMORY;
    b->flags = flags;
    b->primary = (flags & DSBCAPS_PRIMARYBUFFER) != 0;
    if (b->primary) {
        b->channels = 2, b->rate = 22050, b->bits = 8, b->block = 2;   /* the default primary format */
    } else {
        if (!wfx || GH(wfx) != 1 || !bytes) { b_Release(H2G(b)); return DSERR_INVALIDPARAM; }   /* PCM only */
        set_format(b, wfx);
        if (!b->block || (flags & DSBCAPS_CTRL3D && b->channels != 1)) { b_Release(H2G(b)); return DSERR_INVALIDPARAM; }
        b->bytes = bytes - bytes % (uint32_t)b->block;
        b->data = (uint8_t*)dx_alloc(b->bytes);
        b->data_refs = (int*)malloc(sizeof(int));
        if (!b->data || !b->data_refs) { b_Release(H2G(b)); return DX_E_OUTOFMEMORY; }
        *b->data_refs = 1;
        if (b->bits == 8) memset(b->data, 0x80, b->bytes);
    }
    gains(b);
    GW(out) = H2G(b);
    return DX_OK;
}
static uint32_t DXAPI d_GetCaps(uint32_t self, uint32_t c) {
    (void)self;
    if (!c) return DSERR_INVALIDPARAM;
    uint32_t size = GW(c);
    memset(G2H(c + 4), 0, size > 4 && size <= 96 ? size - 4 : 92);
    GW(c + 4) = 0x0F1Fu;                    /* primary and secondary mono/stereo 8/16 bit, continuous rate */
    GW(c + 8) = 100, GW(c + 12) = 200000, GW(c + 16) = 1;
    return DX_OK;
}
static uint32_t DXAPI d_DuplicateSoundBuffer(uint32_t self, uint32_t orig, uint32_t out) {
    (void)self;
    if (!orig || !out) return DSERR_INVALIDPARAM;
    ds_buf* o = buf_of(orig);
    if (o->primary) return DSERR_INVALIDCALL;
    ds_buf* b = new_buf();
    if (!b) return DX_E_OUTOFMEMORY;
    int slot = b->slot;
    dx_lock();
    *b = *o;
    b->vt = g_vt_buf, b->refs = 1, b->sub.b = b, b->ntf.b = b, b->slot = slot;
    b->playing = 0, b->pos = 0, b->nnotify = 0;
    ++*b->data_refs;
    dx_unlock();
    GW(out) = H2G(b);
    return DX_OK;
}
static uint32_t DXAPI d_SetCooperativeLevel(uint32_t self, uint32_t hwnd, uint32_t level) {
    (void)self, (void)hwnd, (void)level;
    return DX_OK;
}
static uint32_t DXAPI d_Compact(uint32_t self) { (void)self; return DX_OK; }
static uint32_t DXAPI d_GetSpeakerConfig(uint32_t self, uint32_t o) { (void)self; if (o) GW(o) = 4; return DX_OK; }   /* DSSPEAKER_STEREO */
static uint32_t DXAPI d_SetSpeakerConfig(uint32_t self, uint32_t c) { (void)self, (void)c; return DX_OK; }
static uint32_t DXAPI d_Initialize(uint32_t self, uint32_t g) { (void)self, (void)g; return DX_OK; }
static uint32_t DXAPI d_VerifyCertification(uint32_t self, uint32_t o) { (void)self; if (o) GW(o) = 1; return DX_OK; }   /* DS_UNCERTIFIED */

#define N(a) (int)(sizeof(a) / sizeof *(a))
static void vtables(void) {
    static void* const dev[] = { d_QueryInterface, d_AddRef, d_Release, d_CreateSoundBuffer, d_GetCaps,
        d_DuplicateSoundBuffer, d_SetCooperativeLevel, d_Compact, d_GetSpeakerConfig, d_SetSpeakerConfig,
        d_Initialize, d_VerifyCertification };
    static const uint8_t dev_n[] = { 3, 1, 1, 4, 2, 3, 3, 1, 2, 2, 2, 2 };
    static void* const buf[] = { b_QueryInterface, b_AddRef, b_Release, b_GetCaps, b_GetCurrentPosition,
        b_GetFormat, b_GetVolume, b_GetPan, b_GetFrequency, b_GetStatus, b_Initialize, b_Lock, b_Play,
        b_SetCurrentPosition, b_SetFormat, b_SetVolume, b_SetPan, b_SetFrequency, b_Stop, b_Unlock, b_Restore,
        b_SetFX, b_AcquireResources, b_GetObjectInPath };
    static const uint8_t buf_n[] = { 3, 1, 1, 2, 3, 4, 2, 2, 2, 2, 3, 8, 4, 2, 2, 2, 2, 2, 1, 5, 1, 4, 4, 5 };
    static void* const b3[] = { s_QueryInterface, s_AddRef, s_Release, d3_GetAllParameters, d3_GetConeAngles,
        d3_GetConeOrientation, d3_GetConeOutsideVolume, d3_GetMaxDistance, d3_GetMinDistance, d3_GetMode,
        d3_GetPosition, d3_GetVelocity, d3_SetAllParameters, d3_SetConeAngles, d3_SetConeOrientation,
        d3_SetConeOutsideVolume, d3_SetMaxDistance, d3_SetMinDistance, d3_SetMode, d3_SetPosition, d3_SetVelocity };
    static const uint8_t b3_n[] = { 3, 1, 1, 2, 3, 2, 2, 2, 2, 2, 2, 2, 3, 4, 5, 3, 3, 3, 3, 5, 5 };
    static void* const lis[] = { s_QueryInterface, s_AddRef, s_Release, l_GetAllParameters, l_GetDistanceFactor,
        l_GetDopplerFactor, l_GetOrientation, l_GetPosition, l_GetRolloffFactor, l_GetVelocity,
        l_SetAllParameters, l_SetDistanceFactor, l_SetDopplerFactor, l_SetOrientation, l_SetPosition,
        l_SetRolloffFactor, l_SetVelocity, l_CommitDeferredSettings };
    static const uint8_t lis_n[] = { 3, 1, 1, 2, 2, 2, 3, 2, 2, 2, 3, 3, 3, 8, 5, 3, 5, 1 };
    static void* const ntf[] = { s_QueryInterface, s_AddRef, s_Release, n_SetNotificationPositions };
    static const uint8_t ntf_n[] = { 3, 1, 1, 3 };
    DX_ASSERT(N(dev) == N(dev_n) && N(buf) == N(buf_n) && N(b3) == N(b3_n) && N(lis) == N(lis_n) && N(ntf) == N(ntf_n));
    g_vt_dev = dx_vtable(dev, dev_n, N(dev));
    g_vt_buf = dx_vtable(buf, buf_n, N(buf));
    g_vt_3d = dx_vtable(b3, b3_n, N(b3));
    g_vt_lis = dx_vtable(lis, lis_n, N(lis));
    g_vt_ntf = dx_vtable(ntf, ntf_n, N(ntf));
}

uint32_t DXAPI dx_DirectSoundCreate8(uint32_t guid, uint32_t out, uint32_t outer) {
    (void)guid;
    if (!out || outer) return DSERR_INVALIDPARAM;
    if (!g_vt_dev) vtables();
    if (g_audio < 0) {
        g_audio = dx_audio_start(mix);
        DX_LOG("[dsound] software mixer, %d Hz stereo%s\n", DX_RATE, g_audio ? "" : " (no output)");
    }
    ds_dev* d = (ds_dev*)dx_alloc(sizeof *d);
    if (!d) return DX_E_OUTOFMEMORY;
    d->vt = g_vt_dev, d->refs = 1;
    GW(out) = H2G(d);
    return DX_OK;
}
