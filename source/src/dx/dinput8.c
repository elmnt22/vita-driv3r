/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* dinput8.c - DirectInput 8 (ANSI): the system keyboard, the system mouse
 * and one game controller, read from the platform's dx_input_poll.
 *
 * Each device is a list of objects (keys, axes, buttons, a POV), and a data
 * format the game sets is matched against them the way DirectInput does it:
 * by type, GUID and instance, first unused match. GetDeviceState writes the
 * format's structure; GetDeviceData reports changes since the last read, as
 * events at the format's offsets (deltas for relative axes). The census
 * (docs/dinput_dsound_census.md): Driv3r reads the keyboard and the mouse
 * through buffers, asks key names for its controls screen, and enumerates
 * attached game controllers. */
#include <stdlib.h>
#include "dx.h"

#define DI_OK               0x00000000u
#define DI_NOEFFECT         0x00000001u
#define DI_BUFFEROVERFLOW   0x00000001u
#define DI_NOTATTACHED      0x00000001u
#define DIERR_INVALIDPARAM  0x80070057u
#define DIERR_NOTACQUIRED   0x8007000Cu
#define DIERR_ACQUIRED      0x800700AAu
#define DIERR_NOTFOUND      0x80070002u
#define DIERR_DEVICENOTREG  0x80040154u
#define DIERR_UNSUPPORTED   0x80004001u
#define DIERR_OBJECTNOTFOUND 0x80070002u

#define DIDFT_RELAXIS   0x01u
#define DIDFT_ABSAXIS   0x02u
#define DIDFT_AXIS      0x03u
#define DIDFT_PSHBUTTON 0x04u
#define DIDFT_BUTTON    0x0Cu
#define DIDFT_POV       0x10u
#define DIDFT_OPTIONAL  0x80000000u
#define DIDF_ABSAXIS    1u

#define G_XAXIS  0xA36D02E0u
#define G_YAXIS  0xA36D02E1u
#define G_ZAXIS  0xA36D02E2u
#define G_RZAXIS 0xA36D02E3u
#define G_BUTTON 0xA36D02F0u
#define G_POV    0xA36D02F2u
#define G_RXAXIS 0xA36D02F4u
#define G_RYAXIS 0xA36D02F5u
#define G_KEY    0x55728220u

enum { KBD, MOUSE, PAD, NKINDS };
#define PAD_BUTTONS 14   /* as pad_preset.h numbers them: the d-pad is buttons 10-13 */
#define MAX_OBJ 256
#define MAX_EVENTS 256

typedef struct { uint32_t guid, type; } di_obj;      /* type: DIDFT bits | instance << 8 */

static int nobj(int kind) { return kind == KBD ? 256 : kind == MOUSE ? 11 : 6 + 1 + PAD_BUTTONS; }
static di_obj obj_at(int kind, int i) {
    static const uint32_t axes[6] = { G_XAXIS, G_YAXIS, G_ZAXIS, G_RXAXIS, G_RYAXIS, G_RZAXIS };
    di_obj o;
    if (kind == KBD) o.guid = G_KEY, o.type = DIDFT_PSHBUTTON | (uint32_t)i << 8;
    else if (kind == MOUSE)
        o = i < 3 ? (di_obj){ axes[i], DIDFT_RELAXIS | (uint32_t)i << 8 }
                  : (di_obj){ G_BUTTON, DIDFT_PSHBUTTON | (uint32_t)(i - 3) << 8 };
    else if (i < 6) o.guid = axes[i], o.type = DIDFT_ABSAXIS | (uint32_t)i << 8;
    else if (i == 6) o.guid = G_POV, o.type = DIDFT_POV;
    else o.guid = G_BUTTON, o.type = DIDFT_PSHBUTTON | (uint32_t)(i - 7) << 8;
    return o;
}
static int is_axis(di_obj o) { return (o.type & DIDFT_AXIS) != 0; }
static int is_dword(di_obj o) { return (o.type & (DIDFT_AXIS | DIDFT_POV)) != 0; }

typedef struct { uint32_t ofs, data, ts, seq; } di_ev;

typedef struct {
    uint32_t vt, refs;          /* what the guest sees */
    int kind, acquired, abs_axes;
    uint32_t data_size;
    int32_t ofs_of[MAX_OBJ];    /* the object's offset in the data format, or -1 */
    int32_t lo[6], hi[6];       /* pad axis ranges */
    uint32_t dead[6];
    uint32_t bufsize;
    di_ev ev[MAX_EVENTS];
    int head, count, overflow;
    uint32_t seq;
    int32_t prev[MAX_OBJ];      /* last values reported through the buffer */
    int held;                   /* how many of them are not 0 */
    int32_t sprev[3];           /* mouse totals at the last GetDeviceState */
} di_dev;

#include "../runtime/frame_trace.h"
typedef struct { uint32_t vt, refs; } di_root;

void (*dx_input_filter)(dx_input* in);
void (*dx_input_motion)(dx_input* in);
static uint32_t g_vt_di, g_vt_dev;
static uint32_t g_scratch;      /* guest memory for the structures handed to callbacks */

#ifdef __vita__
#include <psp2/kernel/processmgr.h>
#endif
/* A poll costs the Vita ~100 us (the pad read and the controls filter), and
 * the game reads its three devices several times a frame, spread over it:
 * reads within 20 ms of a poll share it (8 ms polled ~3 times a frame). */
static void poll_now(dx_input* in);
static void poll(dx_input* in) {
    static dx_input last;
    static uint32_t last_ms, have;
    uint32_t now = dx_ms();
    extern int drv_lag_fresh;   /* frame_queue.c: read again after the wait */
    if (!have || now - last_ms >= 20 || drv_lag_fresh) {
        drv_lag_fresh = 0;
        FTR('I', 0);
        poll_now(&last);
        {   void lm_pad(const void*, uint32_t); lm_pad(&last, sizeof last); }   /* lag_measure.c */
        last_ms = now, have = 1;
    }
    *in = last;
    /* the mouse a stick moves (vita_main.c): by the reads, not the 20 ms
     * polls, or a read inside the 20 ms saw no motion and the next twice */
    if (dx_input_motion) dx_input_motion(in);
}
static void poll_now(dx_input* in) {
    static int timed = -1;   /* DRV_DI_TIME=1: what a poll costs, to the log */
    if (timed < 0) timed = getenv("DRV_DI_TIME") && atoi(getenv("DRV_DI_TIME"));
    uint64_t t0 = timed ? dx_us() : 0;
    memset(in, 0, sizeof *in);
    dx_input_poll(in);
    uint64_t t1 = timed ? dx_us() : 0;
    if (dx_input_filter) dx_input_filter(in);
    if (timed) {
        static uint32_t n, hw, fl, top;
        uint32_t a = (uint32_t)(t1 - t0), b = (uint32_t)(dx_us() - t1);
        n++, hw += a, fl += b;
        if (a > top) top = a;
        if (n == 500) { DX_LOG("[dinput] 500 polls: pad read %u us each (most %u), filter %u us\n", hw / n, top, fl / n); n = hw = fl = top = 0; }
    }
}

/* the object's value: 0x80 for a button down, running totals for the mouse
 * axes, the range for a pad axis, hundredths of a degree for the POV */
static int32_t raw(const di_dev* d, int i, const dx_input* in) {
    if (d->kind == KBD) return in->key[i] ? 0x80 : 0;
    if (d->kind == MOUSE) {
        if (i == 0) return in->mouse_x;
        if (i == 1) return in->mouse_y;
        if (i == 2) return in->mouse_z;
        return in->mouse_btn[i - 3] ? 0x80 : 0;
    }
    if (i < 6) {
        float v = in->axis[i], dz = (float)d->dead[i] / 10000.0f;
        if (v > -dz && v < dz) v = 0;
        double t = (v + 1.0) * 0.5;
        return d->lo[i] + (int32_t)(t * ((double)d->hi[i] - d->lo[i]) + 0.5);
    }
    if (i == 6) return in->pov;
    return in->btn[i - 7] ? 0x80 : 0;
}

static di_dev* dev_of(uint32_t self) { return (di_dev*)G2H(self); }

static int find_obj(const di_dev* d, uint32_t obj, uint32_t how) {
    int n = nobj(d->kind);
    for (int i = 0; i < n; i++) {
        if (how == 1 && d->ofs_of[i] >= 0 && (uint32_t)d->ofs_of[i] == obj) return i;      /* DIPH_BYOFFSET */
        if (how == 2 && (obj_at(d->kind, i).type & 0xFFFFFFu) == (obj & 0xFFFFFFu)) return i;   /* DIPH_BYID */
    }
    /* by offset with no format set: the keyboard's offsets are its DIK codes */
    if (how == 1 && d->kind == KBD && obj < 256) return (int)obj;
    return -1;
}

/* ---- key names, as DirectInput gives them for a US keyboard ---- */
static const char* key_name(int k) {
    static const char* const lo[0x59] = { 0, "Esc", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=",
        "Backspace", "Tab", "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "[", "]", "Enter", "Ctrl", "A", "S",
        "D", "F", "G", "H", "J", "K", "L", ";", "'", "`", "Shift", "\\", "Z", "X", "C", "V", "B", "N", "M", ",",
        ".", "/", "Right Shift", "Num *", "Alt", "Space", "Caps Lock", "F1", "F2", "F3", "F4", "F5", "F6", "F7",
        "F8", "F9", "F10", "Pause", "Scroll Lock", "Num 7", "Num 8", "Num 9", "Num -", "Num 4", "Num 5",
        "Num 6", "Num +", "Num 1", "Num 2", "Num 3", "Num 0", "Num Del", 0, 0, "\\", "F11", "F12" };
    if (k < 0x59) return lo[k];
    switch (k) {
    case 0x9C: return "Num Enter";  case 0x9D: return "Right Ctrl"; case 0xB5: return "Num /";
    case 0xB7: return "Prnt Scrn";  case 0xB8: return "Right Alt";  case 0xC5: return "Num Lock";
    case 0xC7: return "Home";       case 0xC8: return "Up";         case 0xC9: return "Page Up";
    case 0xCB: return "Left";       case 0xCD: return "Right";      case 0xCF: return "End";
    case 0xD0: return "Down";       case 0xD1: return "Page Down";  case 0xD2: return "Insert";
    case 0xD3: return "Delete";     case 0xDB: return "Left Windows"; case 0xDC: return "Right Windows";
    case 0xDD: return "Application";
    }
    return 0;
}
static void obj_name(const di_dev* d, int i, char* out, size_t n) {
    static const char* const axes[6] = { "X Axis", "Y Axis", "Z Axis", "X Rotation", "Y Rotation", "Z Rotation" };
    const char* s = NULL;
    if (d->kind == KBD) s = key_name(i);
    else if (d->kind == MOUSE && i < 3) s = axes[i];
    else if (d->kind == PAD && i < 6) s = axes[i];
    else if (d->kind == PAD && i == 6) s = "Hat Switch";
    if (s) snprintf(out, n, "%s", s);
    else if (d->kind == KBD) snprintf(out, n, "Key %d", i);
    else snprintf(out, n, "Button %d", d->kind == MOUSE ? i - 3 : i - 7);
}

static void put_guid(uint32_t va, uint32_t d1) {
    static const uint8_t tail[8] = { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 };
    dx_guid* g = (dx_guid*)G2H(va);
    g->d1 = d1, g->d2 = d1 == G_KEY ? 0xD33C : 0xC9F3, g->d3 = 0x11CF;
    memcpy(g->d4, tail, 8);
}
#define GUID_SYSMOUSE    0x6F1D2B60u
#define GUID_SYSKEYBOARD 0x6F1D2B61u
#define GUID_PAD         0xD3A1B2C0u   /* ours */
static uint32_t kind_guid(int kind) { return kind == KBD ? GUID_SYSKEYBOARD : kind == MOUSE ? GUID_SYSMOUSE : GUID_PAD; }
static uint32_t dev_type(int kind) { return kind == KBD ? 0x413u : kind == MOUSE ? 0x212u : 0x10215u; }
static const char* kind_name(int kind) { return kind == KBD ? "Keyboard" : kind == MOUSE ? "Mouse" : dx_pad_name(); }

/* DIDEVICEOBJECTINSTANCEA: size, guidType, ofs, type, flags, name[260], ... (316 bytes) */
static void fill_objinst(const di_dev* d, int i, uint32_t va) {
    uint32_t size = GW(va) >= 24 && GW(va) <= 316 ? GW(va) : 316;
    memset(G2H(va + 4), 0, size - 4);
    di_obj o = obj_at(d->kind, i);
    put_guid(va + 4, o.guid);
    GW(va + 20) = d->ofs_of[i] >= 0 ? (uint32_t)d->ofs_of[i] : (d->kind == KBD ? (uint32_t)i : 0);
    GW(va + 24) = o.type, GW(va + 28) = is_axis(o) ? 0x100u : 0;   /* DIDOI_ASPECTPOSITION */
    if (size >= 292) obj_name(d, i, (char*)G2H(va + 32), 260);
}

/* DIDEVICEINSTANCEA: size, guidInstance, guidProduct, devType, instance and
 * product names [260], guidFFDriver, usage page, usage (580 bytes) */
static void fill_devinst(int kind, uint32_t va) {
    uint32_t size = GW(va) >= 52 && GW(va) <= 580 ? GW(va) : 580;
    memset(G2H(va + 4), 0, size - 4);
    put_guid(va + 4, kind_guid(kind)), put_guid(va + 20, kind_guid(kind));
    ((dx_guid*)G2H(va + 4))->d2 = 0xD5A0;
    ((dx_guid*)G2H(va + 20))->d2 = 0xD5A0;
    GW(va + 36) = dev_type(kind);
    if (size >= 560) {
        snprintf((char*)G2H(va + 40), 260, "%s", kind_name(kind));
        snprintf((char*)G2H(va + 300), 260, "%s", kind_name(kind));
    }
    if (size >= 580 && kind == PAD) GH(va + 576) = 1, GH(va + 578) = 5;   /* generic desktop, game pad */
}

static uint32_t scratch(void) {
    if (!g_scratch) g_scratch = H2G(dx_alloc(1024));
    return g_scratch;
}

/* ---- IDirectInputDevice8A ---- */
static uint32_t DXAPI v_QueryInterface(uint32_t self, uint32_t iid, uint32_t out) {
    const dx_guid* g = dx_guid_at(iid);
    if (!out || !g) return DX_E_POINTER;
    GW(out) = 0;
    /* IUnknown, IDirectInputDevice(2,7,8)A */
    if (g->d1 != 0 && g->d1 != 0x5944E680u && g->d1 != 0x5944E682u && g->d1 != 0x57D7C6BCu && g->d1 != 0x54D41080u)
        return DX_E_NOINTERFACE;
    dev_of(self)->refs++;
    GW(out) = self;
    return DX_OK;
}
static uint32_t DXAPI v_AddRef(uint32_t self) { return ++dev_of(self)->refs; }
static uint32_t DXAPI v_Release(uint32_t self) {
    di_dev* d = dev_of(self);
    uint32_t n = --d->refs;
    if (!n) dx_free(d);
    return n;
}
/* DIDEVCAPS: size, flags, devType, axes, buttons, POVs, ... */
static uint32_t DXAPI v_GetCapabilities(uint32_t self, uint32_t c) {
    di_dev* d = dev_of(self);
    if (!c) return DX_E_POINTER;
    GW(c + 4) = d->kind == PAD ? 3u : 1u;   /* DIDC_ATTACHED, and POLLEDDEVICE for the pad */
    GW(c + 8) = dev_type(d->kind);
    GW(c + 12) = d->kind == KBD ? 0 : d->kind == MOUSE ? 3 : 6;
    GW(c + 16) = d->kind == KBD ? 256 : d->kind == MOUSE ? 8 : PAD_BUTTONS;
    GW(c + 20) = d->kind == PAD;
    return DI_OK;
}
static uint32_t DXAPI v_EnumObjects(uint32_t self, uint32_t cb, uint32_t ref, uint32_t flags) {
    di_dev* d = dev_of(self);
    if (!cb) return DIERR_INVALIDPARAM;
    uint32_t buf = scratch();
    uint32_t want = flags & 0xFFu;          /* DIDFT_ALL is 0 */
    for (int i = 0, n = nobj(d->kind); i < n; i++) {
        di_obj o = obj_at(d->kind, i);
        if (want && !(o.type & want)) continue;
        if (d->kind == KBD && !key_name(i)) continue;
        GW(buf) = 316;
        fill_objinst(d, i, buf);
        uint32_t args[2] = { buf, ref };
        if (!dx_call_guest(cb, 2, args)) break;   /* DIENUM_STOP */
    }
    return DI_OK;
}
/* DIPROPHEADER: size, header size, obj, how; the value follows at +16 */
static uint32_t DXAPI v_GetProperty(uint32_t self, uint32_t prop, uint32_t h) {
    di_dev* d = dev_of(self);
    if (!h) return DIERR_INVALIDPARAM;
    uint32_t obj = GW(h + 8), how = GW(h + 12);
    int i = how ? find_obj(d, obj, how) : -1;
    if (how && i < 0) return DIERR_OBJECTNOTFOUND;
    switch (prop) {
    case 1: GW(h + 16) = d->bufsize; return DI_OK;                         /* BUFFERSIZE */
    case 2: GW(h + 16) = d->abs_axes ? 0 : 1; return DI_OK;                /* AXISMODE */
    case 3: GW(h + 16) = 1; return DI_OK;                                  /* GRANULARITY */
    case 4:                                                                /* RANGE */
        if (d->kind != PAD || i < 0 || i >= 6) return DIERR_UNSUPPORTED;
        GW(h + 16) = (uint32_t)d->lo[i], GW(h + 20) = (uint32_t)d->hi[i];
        return DI_OK;
    case 5: GW(h + 16) = d->kind == PAD && i >= 0 && i < 6 ? d->dead[i] : 0; return DI_OK;   /* DEADZONE */
    case 6: GW(h + 16) = 10000; return DI_OK;                              /* SATURATION */
    case 13: case 14: case 20: {                                           /* INSTANCENAME, PRODUCTNAME, KEYNAME */
        char name[64];
        if (prop == 20) {
            if (i < 0) return DIERR_OBJECTNOTFOUND;
            obj_name(d, i, name, sizeof name);
        } else snprintf(name, sizeof name, "%s", kind_name(d->kind));
        uint16_t* w = (uint16_t*)G2H(h + 16);
        int k = 0;
        for (; name[k] && k < 259; k++) w[k] = (uint8_t)name[k];
        w[k] = 0;
        return DI_OK;
    }
    case 23: GW(h + 16) = d->kind == KBD && i >= 0 ? (uint32_t)i : 0; return d->kind == KBD ? DI_OK : DIERR_UNSUPPORTED;   /* SCANCODE */
    }
    DX_LOG("[dinput] GetProperty %u: unsupported\n", prop);
    return DIERR_UNSUPPORTED;
}
static uint32_t DXAPI v_SetProperty(uint32_t self, uint32_t prop, uint32_t h) {
    di_dev* d = dev_of(self);
    if (!h) return DIERR_INVALIDPARAM;
    uint32_t obj = GW(h + 8), how = GW(h + 12);
    int i = how ? find_obj(d, obj, how) : -1;
    if (how && i < 0) return DIERR_OBJECTNOTFOUND;
    switch (prop) {
    case 1:                                                                /* BUFFERSIZE */
        if (d->acquired) return DIERR_ACQUIRED;
        d->bufsize = GW(h + 16) < MAX_EVENTS ? GW(h + 16) : MAX_EVENTS;
        return DI_OK;
    case 2: d->abs_axes = GW(h + 16) == 0; return DI_OK;                   /* AXISMODE */
    case 4: case 5:                                                        /* RANGE, DEADZONE */
        if (d->kind != PAD) return DIERR_UNSUPPORTED;
        for (int a = 0; a < 6; a++)
            if (i < 0 || i == a) {
                if (prop == 4) d->lo[a] = (int32_t)GW(h + 16), d->hi[a] = (int32_t)GW(h + 20);
                else d->dead[a] = GW(h + 16);
            }
        return DI_OK;
    case 6: return DI_OK;                                                  /* SATURATION */
    }
    DX_LOG("[dinput] SetProperty %u: ignored\n", prop);
    return DI_OK;
}
static void baseline(di_dev* d) {
    dx_input in;
    poll(&in);
    d->held = 0;
    for (int i = 0, n = nobj(d->kind); i < n; i++) d->prev[i] = raw(d, i, &in), d->held += d->prev[i] != 0;
    if (d->kind == MOUSE) d->sprev[0] = in.mouse_x, d->sprev[1] = in.mouse_y, d->sprev[2] = in.mouse_z;
    d->head = d->count = d->overflow = 0;
}
static uint32_t DXAPI v_Acquire(uint32_t self) {
    di_dev* d = dev_of(self);
    if (d->acquired) return DX_S_FALSE;
    d->acquired = 1;
    baseline(d);
    return DI_OK;
}
static uint32_t DXAPI v_Unacquire(uint32_t self) {
    di_dev* d = dev_of(self);
    if (!d->acquired) return DI_NOEFFECT;
    d->acquired = 0;
    return DI_OK;
}
static uint32_t DXAPI v_GetDeviceState(uint32_t self, uint32_t size, uint32_t out) {
    di_dev* d = dev_of(self);
    if (!d->acquired) return DIERR_NOTACQUIRED;
    if (!out || size != d->data_size) return DIERR_INVALIDPARAM;
    dx_input in;
    poll(&in);
    uint8_t* p = (uint8_t*)G2H(out);
    memset(p, 0, size);
    for (int i = 0, n = nobj(d->kind); i < n; i++) {
        if (d->ofs_of[i] < 0) continue;
        di_obj o = obj_at(d->kind, i);
        int32_t v = raw(d, i, &in);
        if (d->kind == MOUSE && i < 3 && !d->abs_axes) v -= d->sprev[i];
        if (is_dword(o)) memcpy(p + d->ofs_of[i], &v, 4);
        else p[d->ofs_of[i]] = (uint8_t)v;
    }
    if (d->kind == MOUSE) d->sprev[0] = in.mouse_x, d->sprev[1] = in.mouse_y, d->sprev[2] = in.mouse_z;
    return DI_OK;
}
static void push(di_dev* d, uint32_t ofs, uint32_t data) {
    if (d->count >= (int)d->bufsize) { d->overflow = 1; return; }
    di_ev* e = &d->ev[(d->head + d->count++) % MAX_EVENTS];
    e->ofs = ofs, e->data = data, e->ts = dx_ms(), e->seq = ++d->seq;
}
static void gather(di_dev* d) {
    dx_input in;
    poll(&in);
    if (d->kind == KBD && !d->held) {       /* no key down, then or now: nearly every read on the Vita */
        static const uint8_t none[sizeof in.key];
        if (!memcmp(in.key, none, sizeof none)) return;
    }
    for (int i = 0, n = nobj(d->kind); i < n; i++) {
        int32_t v = raw(d, i, &in);
        if (v == d->prev[i]) continue;
        d->held += (v != 0) - (d->prev[i] != 0);
        int rel = d->kind == MOUSE && i < 3 && !d->abs_axes;
        if (d->ofs_of[i] >= 0) push(d, (uint32_t)d->ofs_of[i], (uint32_t)(rel ? v - d->prev[i] : v));
        d->prev[i] = v;
    }
}
/* DIDEVICEOBJECTDATA: ofs, data, timestamp, sequence, app data (20 bytes) */
static uint32_t DXAPI gdd(uint32_t self, uint32_t objsize, uint32_t out, uint32_t inout, uint32_t flags);
static uint32_t DXAPI v_GetDeviceData(uint32_t self, uint32_t objsize, uint32_t out, uint32_t inout, uint32_t flags) {
    return gdd(self, objsize, out, inout, flags);
}
static uint32_t DXAPI gdd(uint32_t self, uint32_t objsize, uint32_t out, uint32_t inout, uint32_t flags) {
    di_dev* d = dev_of(self);
    if (!d->acquired) return DIERR_NOTACQUIRED;
    if (!inout || (objsize != 20 && objsize != 16) || !d->bufsize) return DIERR_INVALIDPARAM;
    gather(d);
    uint32_t want = GW(inout), n = 0;
    int peek = flags & 1;                   /* DIGDD_PEEK */
    while (n < want && (int)n < d->count) {
        const di_ev* e = &d->ev[(d->head + n) % MAX_EVENTS];
        if (out) {
            uint32_t at = out + n * objsize;
            GW(at) = e->ofs, GW(at + 4) = e->data, GW(at + 8) = e->ts, GW(at + 12) = e->seq;
            if (objsize == 20) GW(at + 16) = 0;
        }
        n++;
    }
    if (!peek) d->head = (d->head + (int)n) % MAX_EVENTS, d->count -= (int)n;
    GW(inout) = n;
    uint32_t hr = d->overflow ? DI_BUFFEROVERFLOW : DI_OK;
    if (!peek) d->overflow = 0;
    return hr;
}
/* DIDATAFORMAT: size, objsize, flags, datasize, nobjs, rgodf;
 * DIOBJECTDATAFORMAT: pguid, ofs, type, flags */
static uint32_t DXAPI v_SetDataFormat(uint32_t self, uint32_t fmt) {
    di_dev* d = dev_of(self);
    if (!fmt) return DIERR_INVALIDPARAM;
    if (d->acquired) return DIERR_ACQUIRED;
    uint32_t objsize = GW(fmt + 4), flags = GW(fmt + 8), size = GW(fmt + 12), n = GW(fmt + 16), rg = GW(fmt + 20);
    if (objsize < 16 || (n && !rg)) return DIERR_INVALIDPARAM;
    int32_t ofs_of[MAX_OBJ];
    for (int i = 0; i < MAX_OBJ; i++) ofs_of[i] = -1;
    int count = nobj(d->kind);
    for (uint32_t j = 0; j < n; j++) {
        uint32_t e = rg + j * objsize, pg = GW(e), ofs = GW(e + 4), type = GW(e + 8);
        uint32_t want = type & 0xFFu, inst = (type >> 8) & 0xFFFFu, guid = pg ? GW(pg) : 0;
        int hit = -1;
        for (int i = 0; i < count && hit < 0; i++) {
            di_obj o = obj_at(d->kind, i);
            if (ofs_of[i] >= 0 || (want && !(o.type & want))) continue;
            if (inst != 0xFFFFu && ((o.type >> 8) & 0xFFFFu) != inst) continue;
            if (pg && guid != o.guid) continue;
            hit = i;
        }
        if (hit >= 0) ofs_of[hit] = (int32_t)ofs;
        else if (!(type & DIDFT_OPTIONAL)) {
            DX_LOG("[dinput] SetDataFormat: no object for %08X type %08X\n", guid, type);
            return DIERR_INVALIDPARAM;
        }
    }
    memcpy(d->ofs_of, ofs_of, sizeof ofs_of);
    d->data_size = size;
    d->abs_axes = d->kind != MOUSE || (flags & DIDF_ABSAXIS);
    return DI_OK;
}
static uint32_t DXAPI v_SetEventNotification(uint32_t self, uint32_t h) { (void)self, (void)h; return DI_OK; }
static uint32_t DXAPI v_SetCooperativeLevel(uint32_t self, uint32_t hwnd, uint32_t f) { (void)self, (void)hwnd, (void)f; return DI_OK; }
static uint32_t DXAPI v_GetObjectInfo(uint32_t self, uint32_t inst, uint32_t obj, uint32_t how) {
    di_dev* d = dev_of(self);
    int i = find_obj(d, obj, how);
    if (!inst) return DX_E_POINTER;
    if (i < 0) return DIERR_OBJECTNOTFOUND;
    fill_objinst(d, i, inst);
    return DI_OK;
}
static uint32_t DXAPI v_GetDeviceInfo(uint32_t self, uint32_t inst) {
    if (!inst) return DX_E_POINTER;
    fill_devinst(dev_of(self)->kind, inst);
    return DI_OK;
}
static uint32_t DXAPI v_RunControlPanel(uint32_t self, uint32_t hwnd, uint32_t f) { (void)self, (void)hwnd, (void)f; return DI_OK; }
static uint32_t DXAPI v_Initialize(uint32_t self, uint32_t hinst, uint32_t ver, uint32_t g) { (void)self, (void)hinst, (void)ver, (void)g; return DI_OK; }
static uint32_t DXAPI v_CreateEffect(uint32_t self, uint32_t g, uint32_t e, uint32_t out, uint32_t outer) {
    (void)self, (void)g, (void)e, (void)outer;
    if (out) GW(out) = 0;
    return DIERR_UNSUPPORTED;
}
static uint32_t DXAPI v_EnumEffects(uint32_t self, uint32_t cb, uint32_t ref, uint32_t type) { (void)self, (void)cb, (void)ref, (void)type; return DI_OK; }
static uint32_t DXAPI v_GetEffectInfo(uint32_t self, uint32_t info, uint32_t g) { (void)self, (void)info, (void)g; return DIERR_UNSUPPORTED; }
static uint32_t DXAPI v_GetForceFeedbackState(uint32_t self, uint32_t o) { (void)self, (void)o; return DIERR_UNSUPPORTED; }
static uint32_t DXAPI v_SendForceFeedbackCommand(uint32_t self, uint32_t f) { (void)self, (void)f; return DIERR_UNSUPPORTED; }
static uint32_t DXAPI v_EnumCreatedEffectObjects(uint32_t self, uint32_t cb, uint32_t ref, uint32_t f) { (void)self, (void)cb, (void)ref, (void)f; return DI_OK; }
static uint32_t DXAPI v_Escape(uint32_t self, uint32_t e) { (void)self, (void)e; return DIERR_UNSUPPORTED; }
static uint32_t DXAPI v_Poll(uint32_t self) {
    di_dev* d = dev_of(self);
    /* unacquired, as DirectInput says: Driv3r acquires its pad only when Poll fails */
    if (!d->acquired) return DIERR_NOTACQUIRED;
    return d->kind == PAD ? DI_OK : DI_NOEFFECT;
}
static uint32_t DXAPI v_SendDeviceData(uint32_t self, uint32_t s, uint32_t dd, uint32_t io, uint32_t f) { (void)self, (void)s, (void)dd, (void)io, (void)f; return DIERR_UNSUPPORTED; }
static uint32_t DXAPI v_EnumEffectsInFile(uint32_t self, uint32_t file, uint32_t cb, uint32_t ref, uint32_t f) { (void)self, (void)file, (void)cb, (void)ref, (void)f; return DIERR_UNSUPPORTED; }
static uint32_t DXAPI v_WriteEffectToFile(uint32_t self, uint32_t file, uint32_t n, uint32_t e, uint32_t f) { (void)self, (void)file, (void)n, (void)e, (void)f; return DIERR_UNSUPPORTED; }
static uint32_t DXAPI v_BuildActionMap(uint32_t self, uint32_t af, uint32_t user, uint32_t f) { (void)self, (void)af, (void)user, (void)f; return DX_E_NOTIMPL; }
static uint32_t DXAPI v_SetActionMap(uint32_t self, uint32_t af, uint32_t user, uint32_t f) { (void)self, (void)af, (void)user, (void)f; return DX_E_NOTIMPL; }
static uint32_t DXAPI v_GetImageInfo(uint32_t self, uint32_t h) { (void)self, (void)h; return DX_E_NOTIMPL; }

/* ---- IDirectInput8A ---- */
static uint32_t DXAPI i_QueryInterface(uint32_t self, uint32_t iid, uint32_t out) {
    const dx_guid* g = dx_guid_at(iid);
    if (!out || !g) return DX_E_POINTER;
    GW(out) = 0;
    if (g->d1 != 0 && g->d1 != 0xBF798030u) return DX_E_NOINTERFACE;   /* IUnknown, IDirectInput8A */
    ((di_root*)G2H(self))->refs++;
    GW(out) = self;
    return DX_OK;
}
static uint32_t DXAPI i_AddRef(uint32_t self) { return ++((di_root*)G2H(self))->refs; }
static uint32_t DXAPI i_Release(uint32_t self) {
    di_root* r = (di_root*)G2H(self);
    uint32_t n = --r->refs;
    if (!n) dx_free(r);
    return n;
}
static int pad_attached(void) {
    dx_input in;
    poll(&in);
    return in.pad;
}
static uint32_t DXAPI i_CreateDevice(uint32_t self, uint32_t guid, uint32_t out, uint32_t outer) {
    (void)self;
    const dx_guid* g = dx_guid_at(guid);
    if (!g || !out || outer) return DIERR_INVALIDPARAM;
    GW(out) = 0;
    int kind = g->d1 == GUID_SYSKEYBOARD ? KBD : g->d1 == GUID_SYSMOUSE ? MOUSE : g->d1 == GUID_PAD ? PAD : -1;
    if (kind < 0 || (kind == PAD && !pad_attached())) return DIERR_DEVICENOTREG;
    di_dev* d = (di_dev*)dx_alloc(sizeof *d);
    if (!d) return DX_E_OUTOFMEMORY;
    d->vt = g_vt_dev, d->refs = 1, d->kind = kind, d->abs_axes = kind != MOUSE;
    for (int i = 0; i < MAX_OBJ; i++) d->ofs_of[i] = -1;
    for (int a = 0; a < 6; a++) d->lo[a] = 0, d->hi[a] = 65535;
    DX_LOG("[dinput] %s created\n", kind_name(kind));
    GW(out) = H2G(d);
    return DI_OK;
}
static int class_has(uint32_t type, int kind) {
    switch (type & 0xFFu) {
    case 0: return 1;                                   /* DI8DEVCLASS_ALL */
    case 1: return 0;                                   /* DEVICE: nothing else */
    case 2: case 0x12: return kind == MOUSE;            /* POINTER, DI8DEVTYPE_MOUSE */
    case 3: case 0x13: return kind == KBD;              /* KEYBOARD */
    case 4: case 0x14: case 0x15: return kind == PAD;   /* GAMECTRL, JOYSTICK, GAMEPAD */
    }
    return 0;
}
static uint32_t DXAPI i_EnumDevices(uint32_t self, uint32_t type, uint32_t cb, uint32_t ref, uint32_t flags) {
    (void)self, (void)flags;
    if (!cb) return DIERR_INVALIDPARAM;
    uint32_t buf = scratch();
    for (int k = 0; k < NKINDS; k++) {
        if (!class_has(type, k) || (k == PAD && !pad_attached())) continue;
        GW(buf) = 580;
        fill_devinst(k, buf);
        uint32_t args[2] = { buf, ref };
        if (!dx_call_guest(cb, 2, args)) break;
    }
    return DI_OK;
}
static uint32_t DXAPI i_GetDeviceStatus(uint32_t self, uint32_t guid) {
    (void)self;
    const dx_guid* g = dx_guid_at(guid);
    if (!g) return DIERR_INVALIDPARAM;
    if (g->d1 == GUID_PAD) return pad_attached() ? DI_OK : DI_NOTATTACHED;
    return g->d1 == GUID_SYSKEYBOARD || g->d1 == GUID_SYSMOUSE ? DI_OK : DIERR_DEVICENOTREG;
}
static uint32_t DXAPI i_RunControlPanel(uint32_t self, uint32_t hwnd, uint32_t f) { (void)self, (void)hwnd, (void)f; return DI_OK; }
static uint32_t DXAPI i_Initialize(uint32_t self, uint32_t hinst, uint32_t ver) { (void)self, (void)hinst, (void)ver; return DI_OK; }
static uint32_t DXAPI i_FindDevice(uint32_t self, uint32_t g, uint32_t name, uint32_t out) { (void)self, (void)g, (void)name, (void)out; return DIERR_NOTFOUND; }
static uint32_t DXAPI i_EnumDevicesBySemantics(uint32_t self, uint32_t u, uint32_t af, uint32_t cb, uint32_t ref, uint32_t f) {
    (void)self, (void)u, (void)af, (void)cb, (void)ref, (void)f;
    return DX_E_NOTIMPL;
}
static uint32_t DXAPI i_ConfigureDevices(uint32_t self, uint32_t cb, uint32_t p, uint32_t f, uint32_t ref) {
    (void)self, (void)cb, (void)p, (void)f, (void)ref;
    return DX_E_NOTIMPL;
}

#define N(a) (int)(sizeof(a) / sizeof *(a))
static void vtables(void) {
    static void* const di[] = { i_QueryInterface, i_AddRef, i_Release, i_CreateDevice, i_EnumDevices,
        i_GetDeviceStatus, i_RunControlPanel, i_Initialize, i_FindDevice, i_EnumDevicesBySemantics,
        i_ConfigureDevices };
    static const uint8_t di_n[] = { 3, 1, 1, 4, 5, 2, 3, 3, 4, 6, 5 };
    static void* const dev[] = { v_QueryInterface, v_AddRef, v_Release, v_GetCapabilities, v_EnumObjects,
        v_GetProperty, v_SetProperty, v_Acquire, v_Unacquire, v_GetDeviceState, v_GetDeviceData,
        v_SetDataFormat, v_SetEventNotification, v_SetCooperativeLevel, v_GetObjectInfo, v_GetDeviceInfo,
        v_RunControlPanel, v_Initialize, v_CreateEffect, v_EnumEffects, v_GetEffectInfo,
        v_GetForceFeedbackState, v_SendForceFeedbackCommand, v_EnumCreatedEffectObjects, v_Escape, v_Poll,
        v_SendDeviceData, v_EnumEffectsInFile, v_WriteEffectToFile, v_BuildActionMap, v_SetActionMap,
        v_GetImageInfo };
    static const uint8_t dev_n[] = { 3, 1, 1, 2, 4, 3, 3, 1, 1, 3, 5, 2, 2, 3, 4, 2, 3, 4, 5, 4, 3, 2, 2, 4,
        2, 1, 5, 5, 5, 4, 4, 2 };
    DX_ASSERT(N(di) == N(di_n) && N(dev) == N(dev_n) && N(dev) == 32);
    g_vt_di = dx_vtable(di, di_n, N(di));
    g_vt_dev = dx_vtable(dev, dev_n, N(dev));
}

uint32_t DXAPI dx_DirectInput8Create(uint32_t hinst, uint32_t ver, uint32_t iid, uint32_t out, uint32_t outer) {
    (void)hinst, (void)ver, (void)iid;
    if (!out || outer) return DIERR_INVALIDPARAM;
    if (!g_vt_di) vtables();
    di_root* r = (di_root*)dx_alloc(sizeof *r);
    if (!r) return DX_E_OUTOFMEMORY;
    r->vt = g_vt_di, r->refs = 1;
    GW(out) = H2G(r);
    return DI_OK;
}
