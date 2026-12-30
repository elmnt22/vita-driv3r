#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
"""Driv3r (PC, EU v1.0) lift driver: ../work/functions.json -> src/recomp/gen/.

Adapted from the NFS Hot Pursuit 2 recomp's run_lift.py, itself from
sp00nznet/redalert2-recomp's (MIT), on pcrecomp's tools/lift/generate.py + lift32.

Only library classes carry RTTI (work/rtti_seeds.json), so the game's vtable
methods come from tools/cpp/vtable_scan.py (work/vtable_seeds.json). Function
starts that Ghidra found and disasm32 did not (work/ghidra_bounds.csv) are
injected too, when that file exists.

    python run_lift.py --all
    python run_lift.py --max 5000            # OEP closure only
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
_PC = os.path.dirname(_HERE)
_TOOLS = os.path.join(os.environ.get('PCRECOMP', os.path.join(_PC, 'pcrecomp')), 'tools')
sys.path.insert(0, os.path.join(_TOOLS, 'lift'))
sys.path.insert(0, os.path.join(_TOOLS, 'pe'))
sys.path.append(_HERE)                                       # lift_native (python -P)

from capstone import Cs, CS_ARCH_X86, CS_MODE_32          # noqa: E402
from capstone.x86 import X86_OP_MEM                         # noqa: E402
from generate import (EXTENT_REACH, FlagFacts, _jump_table, closure, find_splits,  # noqa: E402
                      flag_summary, linear_disassemble_function, lift_function_linear,
                      true_extent, write_chunk)
from lift32 import Lifter                                  # noqa: E402
from x87local import X87Facts                              # noqa: E402
from stackslots import StackFacts                          # noqa: E402
from pe_analyze import analyze_pe, build_iat_map           # noqa: E402
import lift_native                                          # noqa: E402

EXE = os.path.join(_PC, 'data', 'Driv3r', 'Driv3r.exe')
WORK = os.path.join(_PC, 'work')
CATALOG = os.path.join(WORK, 'functions.json')
VT_SEEDS = os.path.join(WORK, 'vtable_seeds.json')
RTTI_SEEDS = os.path.join(WORK, 'rtti_seeds.json')
GHIDRA = os.path.join(WORK, 'ghidra_bounds.csv')
RUN_SEEDS_JSON = os.path.join(WORK, 'run_seeds.json')
OUT = os.path.join(_HERE, 'src', 'recomp', 'gen')
STATS = os.path.join(WORK, 'lift_stats.json')
# The unwrapped EU v1.0 exe has a zeroed PE timestamp, so pin it by hash.
EXE_MD5 = '26ab2f2571093721e0b33b2987e26459'

# Entries found by running the game (unresolved ICALL targets), by hand.
RUN_SEEDS = []

# Functions whose body is the host's: the host defines drv_hook_<name>(void),
# run like an import shim (arguments from g_esp, pops its own return).
HOOKS = {
}

# Bytes changed before lifting (va -> new bytes; the old ones are checked).
PATCHES = {
    # Objects vanishing at a distance: the test reads the wrong bound
    # (WidescreenFix's object disappearance fix): fld [ebx+0x180] -> [ebx+0x184].
    0x005AE9C4: (b'\x80', b'\x84'),
    0x005AEA07: (b'\x80', b'\x84'),
}

# PATCHES for the Vita build only: a function holding one is lifted twice,
# under #ifdef __vita__ with them and #else without.
VITA_PATCHES = {
    # The renderer's draw lists (sub_005E8030): 256 buckets of 0x400 16-byte
    # entries plus 10 overflow blocks, 4.2 MB, three per view. The sorted
    # output holds only 0x10000 entries, and the buckets are rebalanced when
    # one is 80% full, so 0x200 a bucket is plenty (0x100 dropped sub-models
    # in Miami, keys crowding one bucket). Still 10 overflow blocks: their
    # headers (+0x1C28, 24 bytes) end at the count, +0x1D18. render.c and
    # rthread.c handle the lists with the same sizes (BK_* in render.c). 2.3 MB.
}
# VITA_BK_SLOTS (default 0x100; 0x200 before the city-cycle OOM, 2026-11-20): slots a bucket on the Vita; DRV_BK_SLOTS in
# render.c and rthread.c must match. A power of two: 256 buckets of BK 16-byte
# slots, then the overflow area (BK * 0x280: 0x50000 at 0x200, as before).
BK = int(os.environ.get('VITA_BK_SLOTS', '0x100'), 0)
def _le(v, n): return v.to_bytes(n, 'little')
VITA_PATCHES.update({
    0x005E8035: (bytes.fromhex('00804200'), _le(256 * BK * 16 + BK * 0x280, 4)),  # push 0x428000: the allocation
    0x005E8043: (bytes.fromhex('00004000'), _le(256 * BK * 16, 4)),   # add eax, 0x400000: overflow area
    0x005E80A9: (bytes.fromhex('00400000'), _le(BK * 16, 4)),         # add ebp, 0x4000: bucket stride
    0x005E82C7: (bytes.fromhex('00040000'), _le(BK, 4)),              # cmp [ebx], 0x400: bucket full
    0x005E8302: (bytes.fromhex('ff030000'), _le(BK - 1, 4)),          # test edx, 0x3ff: block full
    0x005E8318: (bytes.fromhex('0e'), _le(BK.bit_length() + 3, 1)),   # shl edx, 0xe: overflow block size
    0x005E8340: (bytes.fromhex('ff03'), _le(BK - 1, 2)),              # and eax, 0x3ff: entry in block
    0x005E8351: (bytes.fromhex('3303'), _le(BK * 4 // 5, 2)),         # cmp edx, 0x333: rebalance at 80%
    0x005E9021: (bytes.fromhex('ff03'), _le(BK - 1, 2)),              # test ecx, 0x3ff: next block (sort)
    0x005E9083: (bytes.fromhex('0004'), _le(BK, 2)),                  # cmp eax, 0x400: rebalance target cap
    0x005E9093: (bytes.fromhex('0004'), _le(BK, 2)),                  # mov [esp], 0x400
    0x005E91BA: (bytes.fromhex('ff03'), _le(BK - 1, 2)),              # test ecx, 0x3ff: next block (rebalance)
})

# Host calls inside a function, before the instruction at va: the host defines
# int drv_mid_<name>(void), which reads and writes the guest registers. With a
# target, a nonzero return jumps there (a label of the same body).
# src/runtime/widescreen.c has the WidescreenFix ones.
MID_HOOKS = {
    # 00593440's position lookup: select its first matching entry natively,
    # then retain the original final iteration and miss/return continuations.
    0x0059345D: ('position_scan', None),
    0x005934F8: ('position_scan_miss', None),
    0x0059386D: ('position_scan_hit', None),
    0x005881A0: ('skip_intro', 0x0058821D),       # ja default -> always the default
    0x005A6B37: ('screen_mode', None),            # the screen mode setter stored [ecx+0x14]
    0x0050B423: ('draw_distance', None),          # three far-plane tables, before pop esi
    0x0050B47B: ('draw_distance', None),
    0x0050B4D3: ('draw_distance', None),
    0x005A5BA4: ('hud_quad', None),               # quad writer: one quad's six vertices done
    0x0056EB81: ('radar', None),                  # radar rectangle set, before pop esi
    0x005B5098: ('sched_now', None),              # hle.c DRV_TICKLOCK: the scheduler's clock read, locked to the display
    0x005B629A: ('pump_resync', None),
    0x005CBA15: ('snd_rate', None),               # the 50 Hz sound task's rate, just pushed (hle.c: DRV_SND_HZ)            # main loop: messages seen, about to drop time (hle.c)
    # The city's region buffers, made when each region is read, not all at
    # once (hle.c): the slot gets a placeholder, the read its buffer.
    0x0048F558: ('region_slot', None),            # sub_0048F4F0: eax = the chunk's size, about to allocate
    0x0048F497: ('region_load', None),            # sub_0048F400: the next region's read, eax = its entry
    0x0048FA58: ('region_load', None),            # sub_0048F820: the first region's read
    # Calls of the quad writer the HUD fix treats differently (it tells them
    # by return address; ours return to C, so tag them around the call).
    0x005709B5: ('tag_fade', None), 0x005709BA: ('tag_clear', None),
    0x005709D4: ('tag_fade', None), 0x005709D9: ('tag_clear', None),
    0x005720BF: ('tag_full', None), 0x005720C4: ('tag_clear', None),
    0x0056D101: ('tag_capture', None), 0x0056D106: ('tag_clear', None),
    0x0056D179: ('tag_capture', None), 0x0056D17E: ('tag_clear', None),
    0x0056D198: ('tag_map_frame', None), 0x0056D19D: ('tag_clear', None),
}

# The world tick's rate (hle.c drv_sim_hz, DRV_SIM_HZ): the game ticks at 120 Hz
# and most of it reads the time step from [0x006ED760], but these places have
# 1/120 s or 120 ticks a second as an immediate. Each is lifted reading the
# host's drv_tick_dt / drv_tick_hz_f / drv_tick_hz instead (1/120, 120.0, 120
# unless DRV_SIM_HZ is set). VA -> (immediate as lifted, host variable).
TICK_SUBS = {
    0x004448D8: ('0x3C088889u', 'drv_tick_dt'),     # car part update (sub_00437F10)
    0x00445415: ('0x3C088889u', 'drv_tick_dt'),     # car update: sub_0046AC30
    0x00445426: ('0x3C088889u', 'drv_tick_dt'),     # car update: sub_0046D370
    0x00445440: ('0x42F00000u', 'drv_tick_hz_f'),   # car update: sub_00445590 (rate, step)
    0x00445445: ('0x3C088889u', 'drv_tick_dt'),
    0x00445470: ('0x42F00000u', 'drv_tick_hz_f'),
    0x00445475: ('0x3C088889u', 'drv_tick_dt'),
    0x00478553: ('0x3C088889u', 'drv_tick_dt'),
    0x00478921: ('0x3C088889u', 'drv_tick_dt'),     # the physics world's step ([0x008B8428] +8)
    0x004D925F: ('0x3C088889u', 'drv_tick_dt'),     # physics mode 1: step and steps a second
    0x004D9269: ('0x78u', 'drv_tick_hz'),
    0x00501240: ('0x3C088889u', 'drv_tick_dt'),
    0x00561AFD: ('0x3C088889u', 'drv_tick_dt'),
}


def apply_tick_subs(body):
    out = []
    for line in body.split('\n'):
        m = re.search(r'/\* 0x([0-9A-F]{8}): ', line)
        if m and int(m.group(1), 16) in TICK_SUBS:
            imm, var = TICK_SUBS[int(m.group(1), 16)]
            code, sep, rest = line.partition('/*')
            if imm not in code:
                sys.exit('tick sub at 0x%s: %s not in %r' % (m.group(1), imm, line))
            line = code.replace(imm, '({ extern uint32_t %s; %s; })' % (var, var)) + sep + rest
        out.append(line)
    return '\n'.join(out)


# Functions run between host calls: sub_X runs drv_wrap_<name>_enter(), the
# lifted body (as sub_X_orig), then drv_wrap_<name>_leave().
WRAPS = {
    0x0056CFB0: 'hud_pass',                       # draws the in-game HUD (this = the HUD)
    # the renderer's functions that change what the draw reads: the frame's
    # thread waits for the render thread's block first (rthread.c)
    0x005E2B90: 'render_sync',                    # the material/texture tables 005E15C0 reads (rthread.c)
    0x005E2B00: 'render_sync',
    0x005E3020: 'render_sync',
    0x005E1680: 'render_sync',
    0x005E1960: 'render_sync',
    0x005EBBF0: 'render_sync',
    0x005DB340: 'render_sync',                    # a viewport's reset, also called outside the frame
    0x005D6920: 'render_sync',                    # the renderer's own state
    0x005D8650: 'render_sync',
    0x005D74E0: 'fog_set',                        # the fog and light settings, read as text (5A6140, this 0x8B8A48): no wait (rthread.c)
    0x004D4D60: 'render_sync',
    0x005D6A40: 'render_sync',                    # the model-set table (0x8B8B68+) the city walk reads: the streamer's
    0x005D6AA0: 'render_sync',                    # installs and removals wait for the traversal, so EPASS=2's walk beside
    0x005D6AC0: 'render_sync',                    # the ticks never sees a set swapped mid-walk (sim watch 2026-11-22:
    0x005D6A70: 'render_sync',                    # main's only in-play writes to what the city cull reads)
    0x005D9460: 'trav_lock',                        # the dynamic vertex queues (REN+0xD3C): the sim and the
    0x005DAA00: 'trav_lock',                        # traversal thread both append (rthread.c DRV_TRAV)
    0x0059F8E0: 'trav_lock',                        # an object both update (08BAFxxx, by the sim's 590970 and
    0x00593220: 'trav_lock',                        # the traversal's 4AA3xx): no traffic without it (Vita run 291)
    0x00596250: 'trav_lock',
    0x0057F860: 'trav_lock_wide',                      # a world tick: the traversal's entity pass waits it out
    0x004F6270: 'trav_lock_ent',                    # DRV_TL_NARROW=1 instead of the two above: the traversal's vehicle
    0x004F66F0: 'trav_lock_ent',                    # pass, against the sim's vehicle removal (4F66F0) and creation
    0x004F6B90: 'trav_lock_ent',                    # (4F6B90/4F6C40/4F6CE0/4F6DC0: pool 4F6800 + list append),
    0x004F6C40: 'trav_lock_ent',                    # the only writers of the vehicle lists (sim DRV_WATCH, 2026-11-02)
    0x004F6CE0: 'trav_lock_ent',
    0x004F6DC0: 'trav_lock_ent',
    0x0053D720: 'trav_lock_ent',                    # peds: the traversal's pass (-> 53CD70) against the sim's ped add
    0x0053D010: 'trav_lock_ent',                    # (53D010 -> append 53BD70) and removal (53E000: erase, release 53D7C0),
    0x0053E000: 'trav_lock_ent',                    # the record array's only writers (DRV_WATCH=8B8584,C,304,4); sim crash in 53CD70 without
    0x004F78A0: 'trav_lock_ent',                    # the sim's vehicle update and ped update (53E9A0): a vehicle's insides
    0x0053E9A0: 'trav_lock_ent',                    # (pose at +0x280) change under 4733D0 otherwise (sim crash, frame 370k)
}

# Functions done natively instead: sub_X runs drv_hle_<name>() (src/runtime/
# hle.c), which takes its arguments from the guest stack and returns like the
# original, or runs the original as sub_X_orig(). For hot code that emulates
# badly, such as D3DX's SSE maths.
REPLACES = {
    0x0043C4F0: 'packed_position',
    0x0043BA70: 'position_from_xyz',
    0x00401CB0: 'direction_from_xyz',
    0x0042D230: 'vector_subtract',
    0x0042F8F0: 'vector_add_inplace',
    0x004064E0: 'vector_scale_inplace',
    0x0043AB80: 'collector_init',
    0x005D4CD0: 'model_lookup',
    0x00679815: 'd3dx_vec4_transform',            # D3DXVec4Transform, SSE (stdcall, 3 args)
    0x006798D5: 'd3dx_matrix_multiply',           # D3DXMatrixMultiply, SSE (stdcall, 3 args)
    0x0065B93B: 'd3dx_vec4_transform_x87',        # D3DXVec4Transform, x87 (stdcall, 3 args)
    0x0065BAE7: 'd3dx_matrix_multiply_x87',       # D3DXMatrixMultiply, x87 (stdcall, 3 args)
    0x0053DA70: 'ped_spawn_a',                    # hle.c: the ambient peds' two spawners (container vtable 6F6E34 +0xC/+8),
    0x0053DF50: 'ped_spawn_b',                    # refused at the DRV_PEDS cap (thiscall, 9 / 3 args, struct out)
    0x00579A20: 'cheat_unlocked',                 # hle.c: the Cheats menu always lists every cheat (DRV_CHEATMENU; thiscall, 1 arg)
    0x00579A40: 'cheat_any_unlocked',             # and always shows (thiscall, no args)
    0x005AB8B0: 'sched_resync',                   # scheduler overrun: drops the time (thiscall, 2 args)
    0x0061661D: 'd3dx_fill_texture',              # D3DXFillTexture, a callback per texel (stdcall, 3 args)
    0x005F3360: 'getptd',                         # the CRT's _getptd, four imports a call (cdecl)
    0x00611F39: 'd3dx_vec4_transform_array_x87',  # D3DXVec4TransformArray, x87 (stdcall, 6 args)
    0x0061235C: 'd3dx_matrix_transpose',          # D3DXMatrixTranspose (stdcall, 2 args)
    0x00611E7F: 'd3dx_vec4_transform_611e7f',     # D3DXVec4Transform, x87, as dispatched here (stdcall, 3 args)
    0x0061210B: 'd3dx_matrix_multiply_61210b',    # D3DXMatrixMultiply, x87, as dispatched here (stdcall, 3 args)
    0x005E7580: 'render_list_walk',              # render.c: the draw submission path
    0x005EBE20: 'render_shader_run',
    0x005EAE70: 'render_draw_batch',
    0x005E9480: 'render_params_lit',
    0x005EA080: 'render_params_car',
    0x005EADB0: 'render_params_base',
    0x005EC630: 'render_bind_textures',
    0x005E9290: 'render_save_lights',
    0x005E9320: 'render_restore_lights',
    0x005E7260: 'render_material',
    0x005DD570: 'render_shader_id',
    0x005EBD10: 'render_filter',
    0x005EBC90: 'render_streams',
    0x005E7300: 'render_draw',
    0x005A9CE0: 'render_city_cull',              # city instance cull + submit (thiscall, 2 args)
    0x004D4F10: 'entity_pass',                   # the traversal's entity pass (rthread.c: takes trav_lock_wide itself; DRV_EPASS)
    0x0050BF00: 'city_walk',                     # the city's quadtree walk (thiscall, 1 arg)
    0x005A4D50: 'clip_box_visible',              # frustum outcodes of a box
    0x005A48E0: 'light_box_outside',             # a box outside the light volumes? (thiscall, 2 args)
    0x00617B0A: 'd3dx_create_effect',            # D3DXCreateEffect: our own effects on the Vita (stdcall, 9 args)
    0x00617675: 'd3dx_create_effect_pool',       # D3DXCreateEffectPool (stdcall, 1 arg)
    0x005A4AA0: 'clip_box_inside',                # a box inside a clip volume? (thiscall, 1 arg)
    0x005DA660: 'render_frame',                   # rthread.c: the frame's draw, the render thread's job (thiscall, 1 arg)
    0x005B40C0: 'frame',                          # rthread.c: a frame's present, draw and traversal (thiscall)
    0x005E87E0: 'bucket_add',                     # render.c: a record's draw items into the buckets (thiscall, 1 arg)
    0x005AC3D0: 'portal_add',                     # hle.c: a portal quad into the clip volumes (thiscall, 4 float4s by value)
    0x005EC4F0: 'render_scene_vector',            # render.c: a scene light vector into the effect (thiscall, 3 args)
    0x005DFC60: 'rs_restore',                     # render.c: the render states back to their defaults (thiscall, 1 arg)
    0x005DFDA0: 'rs_apply',                       # render.c: a render state set to the device (thiscall, 2 args)
    0x005ED7E8: 'ftol2',                          # hle.c: the CRT's _ftol2, ST0 -> edx:eax (cdecl, no args)
    0x00401090: 'game_sin',                       # hle.c: the game's sin of a float (cdecl, 1 arg, ST0 out)
    0x00401170: 'game_cos',                       # hle.c: the game's cos of a float (cdecl, 1 arg, ST0 out)
    0x005DDD90: 'shadow_screen_quad',             # render.c: one of the shadow pass's full-screen quads (thiscall, 6 args)
    0x005E9DE0: 'render_params_volume',           # render.c: a shadow volume's parameters (thiscall, 3 args)
    0x005CBEB0: 'adpcm_decode',                   # hle.c: the music stream's stereo IMA ADPCM (stdcall, 4 args)
    0x004913E0: 'city_path',                      # hle.c: the city's Cities\ path built for a load (thiscall; logs/forces [ecx+0x14] city id, DRV_FORCE_CITY)
    0x00489340: 'mission_tick',                   # hle.c: the mission-ending object, each frame (thiscall; DRV_WIN ends a mission)
    0x005E8F60: 'list_sort',                      # render.c: the buckets sorted into the sort buffer (thiscall, ret; std::sort's recursion + insertion native)
    0x005E8110: 'list_clear',                     # render.c: a draw list cleared (thiscall, ret; 64-bit compares lifted badly)
    0x005DA300: 'render_dyn_streams',             # render.c: a dynamic mesh's declaration and stream (stdcall, 2 args)
    0x005DFF20: 'tss_apply',                      # render.c: a texture stage state set to the device (thiscall, 3 args)
    0x005DFE50: 'ss_apply',                       # render.c: a sampler state set to the device (thiscall, 3 args)
    0x005DF980: 'tss_restore',                    # render.c: a stage's texture stage states back to defaults (thiscall, 2 args)
    0x005DFAF0: 'ss_restore',                     # render.c: a stage's sampler states back to defaults (thiscall, 2 args)
    0x005DF5C0: 'tss_set',                        # render.c: one texture stage state to the device (thiscall, 3 args)
    0x005DF5F0: 'ss_set',                         # render.c: one sampler state to the device (thiscall, 3 args)
    0x005DA260: 'render_set_decl',                # render.c: a vertex declaration to the device (stdcall, 2 args)
    0x00572A10: 'name_entry',                     # name_entry.c: the letters of a name, each tick (thiscall)
    0x005CF940: 'text_finish',                    # menu_pad.c: each string of a text file as it loads (stdcall, 1 arg)
    0x004948B0: 'menu_pointer',                   # widescreen.c: the menus' mouse pointer (thiscall, 1 arg)
    0x0055C490: 'stream_score',                   # tick_stream.c: the city loader's scores for the tiles around (thiscall, 2 args)
    0x005FEB50: 'ascii_icmp',                     # tick_text.c: compare without case, C locale (cdecl, 2 args)
    0x005FEB9E: 'stricmp',                        # tick_text.c: the CRT's _stricmp (cdecl, 2 args)
    0x0057A5F0: 'settings_event',                 # tick_event.c: the settings listener (thiscall, 2 args)
    0x00581060: 'pause_event',                    # tick_event.c: the pause menu listener
    0x0049DF10: 'mission_event',                  # tick_event.c
    0x00589DC0: 'ride_event',                     # tick_event.c
    0x0057DC10: 'movie_event',                    # tick_event.c
    0x00517A10: 'ground_leaf',                    # tick_small.c: ground height, one tree (thiscall, 3 args)
    0x004DC2F0: 'part_copy',                      # tick_small.c (thiscall, 1 arg)
    0x004DC3B0: 'parts_copy',                     # tick_small.c: a car's six parts (thiscall, 1 arg)
    0x004E6C90: 'list_range',                     # tick_small.c (thiscall, 2 args)
    0x0041AA60: 'ray_box',                        # tick_small.c (eax, edx, 5 args, cdecl)
    0x005A3AA0: 'id_find',                        # tick_small.c (thiscall, 1 arg)
    0x005AB250: 'map_next',                       # tick_small.c (thiscall)
    0x005C0580: 'quat_unpack',                    # tick_small.c (cdecl, 2 args)
    0x00517DC0: 'ground_query',                   # tick_small.c: the ground's height under a point (thiscall, 5 args)
    0x00420C20: 'collide_walk',                   # tick_collide.c: points down the static bodies' quadtree (thiscall, 2 args)
    0x004201B0: 'collide_one',                    # tick_collide.c: one point (thiscall, 2 args, al)
    0x004074A0: 'body_hit',                       # tick_shape.c: a moving point against a body's shapes (cdecl, 8 args, ST0)
    0x004092D0: 'body_matrix',                    # tick_shape.c (thiscall, 1 arg)
    0x004F5B80: 'aim_dir',                        # tick_people.c: a person's aim from pitch and yaw (thiscall, 1 arg)
    0x0047CB20: 'cell_ask',                       # tick_people.c: the grid cell at a place (thiscall, 1 arg)
    0x005BDE40: 'anim_find',                      # tick_people.c: a node by its state's flags (thiscall, 3 args)
    0x005BD9A0: 'anim_step',                      # tick_people.c: one animation node (thiscall, 1 arg)
    0x005BDD00: 'anim_update',                    # tick_people.c: a body's animation lists (thiscall)
    0x005D1B90: 'logic_tick',                     # tick_logic.c: the mission logic's triggers (thiscall)
    0x005CA880: 'sound_tick',                     # tick_sound.c: every voice of the sound engine (thiscall)
    0x0041D980: 'box_face',                       # tick_boxes.c: box against box, a face direction (registers, 1 arg)
    0x0041DDD0: 'box_edges',                      # tick_boxes.c: box against box, an edge of each (registers, 2 args)
    0x0053A1F0: 'car_tick',                       # tick_cars.c: a car's timers and the parts of its update (thiscall, 1 arg)
    0x00529270: 'car_speeds',                     # tick_cars.c: its speeds, asked of the body (thiscall)
    0x00527F60: 'car_wheels',                     # tick_cars.c: the wheels' last matrices (thiscall)
    0x0052AAE0: 'car_lights',                     # tick_cars.c: its lamps, on, bright or broken (thiscall)
    0x005C1A20: 'anim_node',                      # tick_anim.c: an animation node moved on (cdecl, 1 arg)
    0x005243D0: 'hits_age',                       # tick_cars.c: the hits a car remembers, a tick older (thiscall)
    0x00401260: 'atan1',                          # tick_maths.c: an arctangent (cdecl, 1 arg, ST0 out)
    0x004012E0: 'angle',                          # tick_maths.c: the angle of a direction (cdecl, 2 args, ST0 out)
    0x0043D9D0: 'norm4',                          # tick_maths.c: four floats made one long (thiscall, 1 arg)
    0x00406550: 'norm3',                          # tick_maths.c: three floats made one long (thiscall, 1 arg)
    0x004128D0: 'quat_norm',                      # tick_maths.c: a quaternion made one long (thiscall, 1 arg)
    0x00401860: 'quat_mul',                       # tick_maths.c: the product of two (thiscall, 2 args)
    0x004F20D0: 'person',                         # tick_person.c: a person's tick (thiscall)
    0x00446270: 'feelings',                       # tick_person.c: what they feel like doing (thiscall)
    0x00431060: 'path_near',                      # tick_near.c: the point of a path nearest a place (thiscall, 3 args, ST0 out)
    0x00406320: 'pairs',                          # tick_near.c: the pairs of bodies whose boxes meet (cdecl, 2 args)
    0x004DF620: 'car_look',                       # tick_carlook.c: a car's smoke, dust, marks, sparks, sleep (thiscall)
    0x00401F40: 'turn_matrix',                    # tick_maths.c: a quaternion's matrix, kept (esi, stdcall 1 arg)
    0x0041CD90: 'rows3',                          # tick_maths.c: a matrix' three rows (thiscall, 1 arg)
    0x005BE740: 'anim_move',                      # tick_anim.c: how far its animations move a figure (thiscall, 3 args)
    0x004F1040: 'step',                           # tick_step.c: the step a person takes in a tick (thiscall)
    0x00501150: 'steer',                          # tick_step.c: a person on foot steered (thiscall, 3 args)
    0x00524910: 'car_parts',                      # tick_cars.c: where a car's parts are (thiscall, 2 args)
    0x00590970: 'effects',                        # tick_things.c: the effects' tick (thiscall)
    0x00512FB0: 'things',                         # tick_things.c: thrown, set and flying things (thiscall)
    0x0040BA40: 'sweep',                          # tick_sweep.c: a body's list of the static things near it (stdcall, 7 args)
    0x004E30A0: 'tyres',                          # tick_tyres.c: a car on its wheels: springs, grip, push and turn (cdecl)
    0x00408F60: 'shapes_box',                     # tick_contact.c: a body's box from its shapes (cdecl, 4 args)
    0x004099B0: 'ground_body',                    # tick_contact.c: a triangle of the ground made into a body (stdcall, 5 args)
    0x004220F0: 'pairs_new',                      # tick_contact.c: the pairs a new body makes (eax the group; 1 arg)
    0x00406CE0: 'bodies_hit',                     # tick_contact.c: two bodies' shapes against each other (eax; cdecl, 2 args)
    0x0041D2A0: 'box_box',                        # tick_contact.c: two boxes set up for their test (ebx, esi, edi; cdecl, 2 args)
    0x0040AAF0: 'rays',                           # tick_rays.c: what up to 12 lines meet, bodies and static things (stdcall, 6 args)
    0x00517690: 'ground_at',                      # tick_ground.c: and in the nine about (stdcall, 2 args)
    0x004049D0: 'probe',                          # tick_probe.c: what an upright shape touches, and the first thing a line meets (cdecl, 5 args)
    0x00550260: 'boat',                           # tick_boat.c: how a boat moves (thiscall)
    0x0044B2A0: 'feel',                           # tick_feel.c: the lines a person feels ahead with (thiscall)
    0x005A58D0: 'quads',                          # tick_quads.c: flat pictures and text to vertices (thiscall, 1 arg)
    0x0047EFB0: 'wake_row',                       # tick_spray.c: the boat's wake, a row of vertices (thiscall, 4 args)
    0x0047EE60: 'wake_strip',                     # tick_spray.c: two rows to a strip (thiscall, 4 args)
    0x005A8CC0: 'vertex_copy',                    # tick_spray.c: 48-byte vertices to the frame's buffer (thiscall, 1 arg; takes trav_lock itself)
    0x005EBFB0: 'render_mat_states',              # render.c: a material's blend states to the device (stdcall, 1 arg)
}


# FC_DEEP=va,va,...: functions the dual simulator (sim/build_dual.sh) checks
DEEP = {int(x, 16) for x in os.environ.get('FC_DEEP', '').split(',') if x}


def apply_mid_hooks(body, hooks=None):
    """Insert the MID_HOOKS calls after their labels; returns (body, hooks placed)."""
    hooks = MID_HOOKS if hooks is None else hooks
    placed = set()

    def sub(m):
        va = int(m.group(1), 16)
        name, target = hooks[va]
        placed.add(va)
        if target is None:
            call = 'RECOMP_REGS_OUT(); drv_mid_%s(); RECOMP_REGS_IN();' % name
        else:
            call = ('RECOMP_REGS_OUT(); if (drv_mid_%s()) { RECOMP_REGS_IN(); goto L_%08X; } RECOMP_REGS_IN();'
                    % (name, target))
        return m.group(0) + '\n    ' + call
    labels = '|'.join('%08X' % a for a in hooks)
    body = re.sub(r'(?m)^L_(%s):' % labels, sub, body)
    if placed:
        decls = ''.join('int drv_mid_%s(void);\n' % n for n in sorted({hooks[a][0] for a in placed}))
        body = decls + body
    return body, placed


def refresh_mid_hooks(out, addresses):
    """Add nonbranching mid-hooks to existing full-register function bodies.

    This preserves a validated lift's arithmetic/stack-slot options. It is
    only suitable for hooks that preserve guest flags/FPU and whose register
    reads/writes are already covered by that body's full register ABI.
    A complete future lift still places these through MID_HOOKS normally.
    Do not update the full-lift stamp: this is a targeted refresh only.
    """
    from pathlib import Path
    pending, edits = set(addresses), []
    for path in sorted(Path(out).glob('recomp_*.c')):
        text = path.read_text(encoding='utf-8')
        changed = text
        for address in sorted(pending.copy()):
            match = re.search(r'(?ms)^void sub_%08X\(void\) \{.*?^\}' % address, changed)
            if not match:
                continue
            body = match.group(0)
            selected = {va: hook for va, hook in MID_HOOKS.items()
                        if re.search(r'/\* 0x%08X:' % va, body)
                        and not re.search(r'\bdrv_mid_%s\s*\(' % hook[0], body)}
            if any(target is not None for _, target in selected.values()):
                raise ValueError('targeted refresh supports nonbranching hooks only')
            abi = re.findall(r'^#define RECOMP_REGS_OUT\(\) ([^\n]+)', changed[:match.start()], re.M)
            if not abi or any('g_' + r not in abi[-1] for r in ('eax', 'ecx', 'edx', 'ebx', 'esp', 'esi', 'edi', 'ebp')):
                raise ValueError('targeted refresh requires a full-register body: %08X' % address)
            for va in selected:
                if 'L_%08X:' % va not in body:
                    instruction = re.compile(r'(?m)^    [^\n]*/\* 0x%08X:[^\n]*$' % va)
                    if len(instruction.findall(body)) != 1:
                        raise ValueError('cannot locate instruction %08X' % va)
                    body = instruction.sub(lambda m: 'L_%08X:\n' % va + m.group(0), body)
            if selected:
                body, placed = apply_mid_hooks(body, selected)
                if placed != set(selected):
                    raise ValueError('not every selected hook was placed')
                changed = changed[:match.start()] + body + changed[match.end():]
            pending.remove(address)
        if changed != text:
            edits.append((path, changed))
    if pending:
        raise ValueError('functions not found: ' + ', '.join('%08X' % va for va in sorted(pending)))
    for path, text in edits:
        path.write_text(text, encoding='utf-8', newline='\n')
        print('[*] mid-hooks refreshed: %s' % path)
    print('[*] targeted refresh changed %d files' % len(edits))


def refresh_replacements(out, addresses):
    """Retain existing generated bodies as _orig and add REPLACES wrappers.

    Only for replacements preserving the existing guest register contract;
    this changes no arithmetic or analysis options in other functions.
    """
    from pathlib import Path
    if set(addresses) - set(REPLACES):
        raise ValueError('every refreshed address must have a REPLACES entry')
    pending, edits = set(addresses), []
    for path in sorted(Path(out).glob('recomp_*.c')):
        text = path.read_text(encoding='utf-8')
        changed = text
        for address in sorted(pending.copy()):
            name, native = 'sub_%08X' % address, REPLACES[address]
            if re.search(r'^void %s_orig\(void\)' % name, changed, re.M):
                if not re.search(r'void %s\(void\).*drv_hle_%s\(' % (name, native), changed):
                    raise ValueError('conflicting existing replacement: %08X' % address)
                pending.remove(address)
                continue
            match = re.search(r'(?ms)^void %s\(void\) \{.*?^\}' % name, changed)
            if not match:
                continue
            original = match.group(0).replace('void %s(void)' % name, 'void %s_orig(void)' % name, 1)
            wrapper = ('\nvoid drv_hle_%s(void);\nvoid %s(void) { g_cur_func = 0x%08Xu; drv_hle_%s(); }'
                       % (native, name, address, native))
            changed = changed[:match.start()] + original + wrapper + changed[match.end():]
            pending.remove(address)
        if changed != text:
            edits.append((path, changed))
    if pending:
        raise ValueError('functions not found: ' + ', '.join('%08X' % va for va in sorted(pending)))
    for path, text in edits:
        path.write_text(text, encoding='utf-8', newline='\n')
        print('[*] replacements refreshed: %s' % path)
    print('[*] targeted replacements changed %d files' % len(edits))


def exe_md5(path):
    return hashlib.md5(open(path, 'rb').read()).hexdigest()


def lifter_stamp():
    h = hashlib.sha1()
    for p in (os.path.join(_TOOLS, 'lift', 'lift32.py'), os.path.join(_TOOLS, 'lift', 'generate.py'),
              os.path.abspath(__file__)):
        h.update(open(p, 'rb').read().replace(b'\r\n', b'\n'))
    return h.hexdigest()[:16]


def extra_seeds():
    seeds = set(RUN_SEEDS)
    for path in (VT_SEEDS, RTTI_SEEDS):
        if os.path.exists(path):
            seeds |= {e['address'] for e in json.load(open(path))}
    if os.path.exists(GHIDRA):
        for line in open(GHIDRA):
            p = line.strip().split(',')
            try:
                seeds.add(int(p[0], 16))
            except ValueError:
                pass
    if os.path.exists(RUN_SEEDS_JSON):
        seeds |= {e['address'] for e in json.load(open(RUN_SEEDS_JSON))}
    return seeds


def _regs_per_call(rf):
    """Registers written back and read back at a direct call, on average."""
    tot = n = 0
    for ss in rf.scans.values():
        for sc in ss:
            for t, _ in sc[3]:
                w, r = rf.call_regs(t)
                tot, n = tot + len(w) + len(r), n + 1
    return tot / max(n, 1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--roots', default='', help='comma-separated extra root VAs')
    ap.add_argument('--max', type=int, default=3000, help='closure size cap')
    ap.add_argument('--all', action='store_true', help='lift every function')
    ap.add_argument('--no-flag-facts', action='store_true',
                    help='no whole-program flag liveness (each function on its own)')
    ap.add_argument('--flags-abi', action='store_true',
                    help='flag liveness assumes the C calling conventions: no caller reads the flags a call leaves')
    ap.add_argument('--x87-local', action='store_true',
                    help='the x87 stack as C locals where the depths of a body are known (x87local)')
    ap.add_argument('--x87-single', action='store_true',
                    help='x87 results rounded to single precision (X87R): the 24-bit precision control '
                         'Direct3D leaves the game thread at')
    ap.add_argument('--stack-slots', metavar='TRACE',
                    help='frame slots as C locals; TRACE: the esp changes a RECOMP_ESP_TRACE sim recorded')
    ap.add_argument('--slot-trace', action='store_true',
                    help='instrument the call sites --stack-slots needs a trace of')
    ap.add_argument('--reg-abi', action='store_true',
                    help='calls hand over and take back only the registers the callee reads and changes (regabi)')
    ap.add_argument('--native-calls', action='store_true',
                    help='the functions as C functions: registers as arguments, floats returned, small leaves '
                         'inline, float compares direct (lift_native; needs the four options above)')
    ap.add_argument('--split', type=int, default=400, help='functions per .c file')
    ap.add_argument('--out', default=OUT)
    ap.add_argument('--refresh-mid-hooks', metavar='VAS',
                    help='add nonbranching mid-hooks to existing full-register bodies (comma-separated VAs)')
    ap.add_argument('--refresh-replacements', metavar='VAS',
                    help='retain existing bodies as _orig and add REPLACES wrappers (comma-separated VAs)')
    ap.add_argument('--check', action='store_true',
                    help='exit 0 if the lift is current, 1 if not')
    args = ap.parse_args()
    if args.refresh_mid_hooks:
        refresh_mid_hooks(args.out, [int(va, 0) for va in args.refresh_mid_hooks.split(',')])
        return
    if args.refresh_replacements:
        refresh_replacements(args.out, [int(va, 0) for va in args.refresh_replacements.split(',')])
        return
    if args.check:
        try:
            sys.exit(0 if open(os.path.join(args.out, 'lift_stamp.txt')).read().strip()
                     == lifter_stamp() else 1)
        except OSError:
            sys.exit(1)
    # Lift into a staging folder and copy over only the files that changed, so
    # a re-lift rebuilds only the chunks it touched.
    final_out, args.out = args.out, args.out + '_stage'
    md5 = exe_md5(EXE)
    if md5 != EXE_MD5:
        sys.exit('%s: md5 %s, expected the EU v1.0 exe %s' % (EXE, md5, EXE_MD5))

    info = analyze_pe(EXE)
    iat = build_iat_map(info)
    cs, ce = info.code_start, info.code_end
    print('[*] base=0x%08X code=0x%08X-0x%08X IAT=%d' % (info.image_base, cs, ce, len(iat)))

    cat = json.load(open(CATALOG))
    byaddr = {f['address']: f for f in cat['functions'] if cs <= f['address'] < ce}
    del cat
    print('[*] catalog: %d functions inside .text' % len(byaddr))

    want = {a for a in extra_seeds() if cs <= a < ce and a not in byaddr}
    known = sorted(set(byaddr) | want)
    nxt = {a: (known[i + 1] if i + 1 < len(known) else ce) for i, a in enumerate(known)}
    for a in want:
        byaddr[a] = {'address': a, 'end': min(nxt[a], a + 0x100), 'calls_to': [],
                     'entry_kind': 'start'}
    print('[*] seeds not in the catalog (vtable/ghidra/run): %d injected' % len(want))

    entry = info.image_base + info.entry_point_rva
    roots = [entry] + [int(x, 0) for x in args.roots.split(',') if x.strip()]
    chosen = set(byaddr) if args.all else set(closure(byaddr, roots, args.max))
    print('[*] lifting %d of %d functions (%s)'
          % (len(chosen), len(byaddr), 'all' if args.all else 'closure, cap %d' % args.max))

    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = True
    # Lay out every section overlapping [cs, ce) at its VA, in case code runs
    # past .text (HP2 kept CPU-feature routines in a section of their own).
    raw = open(EXE, 'rb').read()
    code = bytearray(ce - cs)
    for sec in info.sections:
        va = info.image_base + sec.virtual_address
        lo, hi = max(va, cs), min(va + sec.raw_size, ce)
        if lo < hi:
            code[lo - cs:hi - cs] = raw[sec.raw_offset + lo - va:sec.raw_offset + hi - va]
    for va, (old, new) in PATCHES.items():
        at = va - cs
        if bytes(code[at:at + len(old)]) != old:
            sys.exit('patch at 0x%08X: found %s, expected %s' % (va, code[at:at + len(old)].hex(), old.hex()))
        code[at:at + len(new)] = new
    code_vita = bytearray(code)
    for va, (old, new) in VITA_PATCHES.items():
        at = va - cs
        if bytes(code_vita[at:at + len(old)]) != old:
            sys.exit('vita patch at 0x%08X: found %s, expected %s' % (va, code_vita[at:at + len(old)].hex(), old.hex()))
        code_vita[at:at + len(new)] = new
    code, code_vita = bytes(code), bytes(code_vita)

    lifter = Lifter(iat_map=iat, lifted=set(byaddr), precise_carry=True, precise_sbb=True)
    lifter.x87_single = args.x87_single
    os.makedirs(args.out, exist_ok=True)
    for fn in os.listdir(args.out):
        if fn.startswith('recomp_') and fn.endswith('.c'):
            os.remove(os.path.join(args.out, fn))
    entries, chunk, idx, errors, dirty = [], [], 0, 0, 0
    mid_placed, wrapped, replaced = set(), set(), set()
    ordered = sorted(byaddr)
    starts = {a for a in ordered if byaddr[a].get('entry_kind') != 'alias'}
    t_split = time.time()
    splits = find_splits(md, code, cs, ce, starts)
    starts -= splits
    print('[*] split entries: %d, %.0fs' % (len(splits), time.time() - t_split))
    t0 = time.time()

    def flush(force=False):
        nonlocal chunk, idx
        if chunk and (force or len(chunk) >= args.split):
            write_chunk(args.out, idx, chunk)
            idx += 1
            chunk = []

    # A body's indirect jumps are all jump tables with every arm inside it:
    # the arms are its only local targets. Without them the lift labels every
    # instruction as a target of the switch, and each one becomes a join point
    # GCC carries nothing across (no float narrowing, no register reuse).
    def local_targets(insns, lo, end):
        jumps = [i for i in insns if i.is_uncond_jump and i.get_branch_target() is None]
        if not jumps:
            return None
        arms = set()
        for i in jumps:
            # `jmp [reg + N]` (a virtual call's tail: 4AAFE0, 57F860) and
            # `jmp [abs]` (an import's) leave the body: no local targets.
            op = i.operands[0] if i.operands else None
            if op is not None and op.type == X86_OP_MEM and not op.mem.index:
                continue
            got = _jump_table(i, code, cs, cs, ce)
            if not got:
                return None
            # _jump_table also takes valid-looking dwords BELOW the table (for
            # negative indices). Right after a function's `ret` those are its
            # own code bytes: 4DF620's table at 0x4E11CC reads `c3 8d 49 00`
            # (ret; lea ecx,[ecx]) as an arm 0x00498DC3, outside the body, and
            # the whole 2000-instruction body was lifted label-every-instruction.
            # An out-of-range arm read from below the table is ignored; any
            # other one still means the targets are not known.
            disp = i.operands[0].mem.disp & 0xFFFFFFFF
            below = {int.from_bytes(code[disp - cs - 4 * k:disp - cs - 4 * k + 4], 'little')
                     for k in range(1, 17) if disp - cs - 4 * k >= 0}
            if any(not (lo <= t < end) and t not in below for t in got):
                return None
            arms |= {t for t in got if lo <= t < end}
        return arms

    REGABI_OFF = set()
    fast = None
    def lift_one(addr, name, end, reached):
        nonlocal errors
        if addr in HOOKS:
            hook = HOOKS[addr]
            chunk.append(('extern void drv_hook_%s(void);\nvoid %s(void) { drv_hook_%s(); }\n'
                          % (hook, name, hook), addr, name))
            entries.append((addr, name))
            return
        try:
            lo = min(reached) if reached else addr

            def lift_from(buf):
                insns, leaders = (linear_disassemble_function(md, buf, cs, lo, end, reached=reached)
                                  if end > addr else ([], None))
                if leaders is not None:
                    leaders.add(addr)
                    leaders |= set(MID_HOOKS)
                targets = local_targets(insns, lo, end)
                if targets is not None and leaders is not None:
                    leaders |= targets
                hooked = any(lo <= h < end for h in MID_HOOKS)
                body = (lift_function_linear(lifter, name, insns, leaders, addr, flags=facts, iat=iat,
                                             indirect_targets=targets,
                                             x87=None if hooked else x87,
                                             regs=None if addr in REGABI_OFF or fast else regs,
                                             slots=None if hooked else slots, slot_trace=args.slot_trace)
                        if insns else 'void %s(void) { }\n' % name)
                if fast and insns:
                    body = fast.body(addr, name, body)
                body, placed = apply_mid_hooks(body)
                mid_placed.update(placed)
                return body
            body = lift_from(code)
            if any(lo <= va < end for va in VITA_PATCHES):
                body = '#ifdef __vita__\n%s\n#else\n%s\n#endif\n' % (lift_from(code_vita), body)
            body = apply_tick_subs(body)   # by the VA comments: also the copies in run-on bodies
            if addr in WRAPS:
                w = WRAPS[addr]
                body = body.replace('void %s(void) {' % name, 'static void %s_orig(void) {' % name)
                body += ('void drv_wrap_%s_enter(void);\nvoid drv_wrap_%s_leave(void);\n'
                         'void %s(void) { drv_wrap_%s_enter(); %s_orig(); drv_wrap_%s_leave(); }\n'
                         % (w, w, name, w, name, w))
                wrapped.add(addr)
            if addr in REPLACES:
                r = REPLACES[addr]
                # the original stays callable (sub_X_orig), for a native
                # version that hands the cases it does not cover back to it
                body = body.replace('void %s(void) {' % name, 'void %s_orig(void) {' % name)
                # tagged, so the profiler counts the native's time as its own
                body += ('void drv_hle_%s(void);\n'
                         'void %s(void) { g_cur_func = 0x%08Xu; drv_hle_%s(); }\n' % (r, name, addr, r))
                replaced.add(addr)
            if addr in DEEP and addr not in REPLACES and 'void %s' % name in body:
                # sim/dual.c: this lift against another one, whole memory
                if addr in WRAPS:
                    body = (body.replace('static void %s_orig(void) {' % name, 'void %s_new(void) {' % name)
                            .replace(' %s_orig();' % name, ' drv_deep_%08X();' % addr))
                else:
                    body = body.replace('void %s(void) {' % name, 'void %s_new(void) {' % name)
                    body += 'void %s(void) { drv_deep_%08X(); }\n' % (name, addr)
                body = 'void drv_deep_%08X(void);\n' % addr + body
        except Exception as e:                      # noqa: BLE001 -- counted, not hidden
            body = '/* ERROR %s: %s */\nvoid %s(void) { }\n' % (name, e, name)
            if os.environ.get('LIFT_TB'):
                print('[!] %s: %s' % (name, e), flush=True)
            if os.environ.get('LIFT_TB') and errors < 3:
                import traceback; traceback.print_exc()
            errors += 1
        chunk.append((body, addr, name))
        entries.append((addr, name))
        if len(chunk) >= args.split:
            flush()
            print('[*]   %d/%d (%d err)' % (len(entries), len(chosen), errors), flush=True)

    # Branch/call targets outside the catalog become entries, to a fixpoint.
    def walk(each):
        nonlocal dirty
        todo, added = sorted(chosen), 0
        while todo:
            outside = set()
            for addr in todo:
                reached, behind, called = set(), set(), set()
                end, clean = true_extent(md, code, cs, addr, min(addr + EXTENT_REACH, ce), starts,
                                         reached=reached, behind=behind, called=called)
                outside |= {t for t in behind if t not in reached} | called
                dirty += not clean
                each(addr, 'sub_%08X' % addr, end, reached)
            todo = sorted(t for t in outside if cs <= t < ce and t not in byaddr)
            for t in todo:
                byaddr[t] = {'address': t, 'end': ce, 'calls_to': [], 'entry_kind': 'start'}
                chosen.add(t)
            added += len(todo)
        return added

    # Whole-program flag liveness first (generate.FlagFacts): which functions
    # read the flags they are called with, and which hand theirs back to a
    # caller that reads them. A body with a Vita patch is summarised both ways.
    summaries = {}
    x87_bodies = {}

    def summarise(addr, name, end, reached):
        if addr in HOOKS or end <= addr:
            return
        lo = min(reached) if reached else addr
        outs = []
        for buf in ((code, code_vita) if any(lo <= va < end for va in VITA_PATCHES) else (code,)):
            insns, _ = linear_disassemble_function(md, buf, cs, lo, end, reached=reached)
            outs.append(flag_summary(insns, addr, iat))
            x87_bodies.setdefault(addr, []).append(insns)
        sm = outs[0]
        if len(outs) > 1:
            sm = {'entry': [o['entry'] for o in outs], 'sites': outs[0]['sites'] + outs[1]['sites'],
                  'tails': outs[0]['tails'] + outs[1]['tails']}
        summaries[addr] = sm
    facts, added = None, 0
    if not args.no_flag_facts:
        t_flags = time.time()
        added = walk(summarise)
        dirty = 0
        # the functions an indirect call may reach: those whose address is in
        # the image as a 32-bit value (vtables, callbacks, pushed constants)
        dwords = set()
        for k in range(4):
            n = (len(raw) - k) // 4
            dwords.update(struct.unpack_from('<%dI' % n, raw, k))
        taken = {f for f in summaries if f in dwords}
        facts = FlagFacts(summaries, address_taken=taken, abi=args.flags_abi)
        print('[*] flags: %d functions have their address in the image; an indirect call %s'
              % (len(taken), 'may read them' if facts.icall_live else 'reads none'))
        print('[*] flags: of %d functions, %d read the flags they are called with and %d return '
              'them to a caller that reads them; %.0fs' % (len(summaries), sum(facts.live_in.values()),
                                                         sum(facts.needs_ret.values()), time.time() - t_flags))
        for f, how in facts.indirect_live[:20]:
            print('[*]   flags read after an indirect %s in sub_%08X' % (how, f))
    x87 = None
    if args.x87_local:
        t_x87 = time.time()
        x87 = X87Facts(x87_bodies, Lifter(iat_map=iat, lifted=set(byaddr), precise_carry=True,
                                          precise_sbb=True), iat,
                       arms=lambda ins: _jump_table(ins, code, cs, cs, ce))
        known = [v for v in x87.summary.values() if v is not None]
        print('[*] x87: %d of %d functions with a known stack effect (%d leave a value); %.0fs'
              % (len(known), len(x87.summary), sum(1 for v in known if v > 0), time.time() - t_x87))
        if os.environ.get('X87_EXPLAIN'):
            sys.exit(0)
    slots = None
    if args.stack_slots or args.slot_trace:
        t_s = time.time()
        trace = {}
        if args.stack_slots and os.path.exists(args.stack_slots):
            for ln in open(args.stack_slots):
                f = ln.split()
                if len(f) >= 2 and f[1] != '?' and int(f[1]) >= 0:   # < 0: SEH prologs, alloca
                    trace[int(f[0], 16)] = int(f[1])
        slots = StackFacts(x87_bodies, iat, arms=lambda ins: _jump_table(ins, code, cs, cs, ce), trace=trace)
        print('[*] slots: %d functions with a known ret, %d call sites traced; %.0fs'
              % (sum(1 for v in slots.retpop.values() if v is not None), len(trace), time.time() - t_s))
        if os.environ.get('FRAMES_DUMP'):   # for trying lift_frames.py without the rest: tools/frames_try.py
            import pickle
            tables = {i.address: _jump_table(i, code, cs, cs, ce) for ls in x87_bodies.values() for l in ls for i in l
                      if i.is_jump and i.get_branch_target() is None}
            pickle.dump((x87_bodies, set(iat), tables, trace), open(os.environ['FRAMES_DUMP'], 'wb'))
            sys.exit(0)
        if os.environ.get('STACK_EXPLAIN'):
            from stackslots import Bail
            for v in os.environ['STACK_EXPLAIN'].split(','):
                va = int(v, 16)
                for insns in x87_bodies.get(va, []):
                    try:
                        info = slots.solve(insns, va)
                        sl = slots.slots(insns, va, info, why=True)
                        print('[slots] %08X floor %d, %d slots: %s' % (va, info['floor'], len(sl),
                              ' '.join('%d/%d' % kv for kv in sorted(sl.items()))))
                    except Bail as e:
                        print('[slots] %08X bail: %s' % (va, e))
            sys.exit(0)
    regs = None
    if args.reg_abi or os.environ.get('REGABI_STATS'):
        from regabi import RegFacts, REGS, ALL, VOLATILE
        t_r = time.time()
        # host code runs in a hooked or wrapped body (any register) and instead
        # of a replaced one (the conventions: its arguments are on the stack)
        fixed = {a: (ALL, ALL) for a, ls in x87_bodies.items()
                 if any(i.address in MID_HOOKS for insns in ls for i in insns)}
        fixed.update({a: (ALL, ALL) for a in WRAPS})
        fixed.update({a: (VOLATILE, VOLATILE) for a in REPLACES})
        for rng in filter(None, os.environ.get('REGABI_FIX', '').split(',')):  # bisect aid: lo-hi
            lo, hi = (int(x, 16) for x in rng.split('-'))
            fixed.update({a: (ALL, ALL) for a in x87_bodies if lo <= a < hi and a not in fixed})
            REGABI_OFF.update(a for a in x87_bodies if lo <= a < hi)
        rf = RegFacts(x87_bodies, iat, arms=lambda ins: _jump_table(ins, code, cs, cs, ce), fixed=fixed)
        regs = rf if args.reg_abi else None
        print('[*] regabi: %d functions (%d fixed), registers moved per call %.2f of 14; %.0fs'
              % (len(rf.reads), len(fixed), _regs_per_call(rf), time.time() - t_r))
    if os.environ.get('REGABI_STATS'):
        print('[*] regabi: %d functions, SEH prologs %s; %.0fs' % (len(rf.reads), ' '.join('%08X' % p for p in sorted(rf.prologs)), time.time() - t_r))
        for r in REGS:
            print('[*]   %s: read by %d, changed by %d' % (r, sum(1 for v in rf.reads.values() if r in v),
                                                         sum(1 for v in rf.mods.values() if r in v)))
        for va in [int(x, 16) for x in os.environ.get('REGABI_SHOW', '401F40').split(',')]:
            print('[*]   %08X reads %s mods %s' % (va, sorted(rf.reads.get(va, ())), sorted(rf.mods.get(va, ()))))
        for q in os.environ.get('REGABI_WHY', '').split(','):
            if q:
                va, reg, kind = q.split(':')
                for line in rf.why(int(va, 16), reg, kind)[:30]:
                    print('[*]   why %s %s: %s' % (reg, kind, line))
        import random
        random.seed(1)
        for va in random.sample(sorted(v for v in rf.mods if 'ebp' in rf.mods[v]), 6):
            print('[*]   sample ebp-mod %08X' % va, rf.why(va, 'ebp')[:6])
        sys.exit(0)
    if args.native_calls:
        t_n = time.time()
        host = set(taken)   # and what host code calls by name
        for d in ('runtime', 'dx'):
            for fn in os.listdir(os.path.join(_HERE, 'src', d)):
                txt = open(os.path.join(_HERE, 'src', d, fn), encoding='utf-8', errors='replace').read()
                host |= {int(x, 16) for x in re.findall(r'\bsub_([0-9A-F]{8})\b', txt)}
        fast = lift_native.FastCalls(x87_bodies, iat, lambda ins: _jump_table(ins, code, cs, cs, ce), rf, x87, slots,
                                     facts, set(HOOKS) | {a for a, (r_, m_) in fixed.items()} | DEEP, host)
        print('[*] native calls: facts in %.0fs' % (time.time() - t_n))
    added += walk(lift_one)
    if fast:
        fast.report()
    print('[*] branch and call targets outside the catalog, added as entries: %d' % added)

    missing = (set(MID_HOOKS) - mid_placed) | (set(WRAPS) - wrapped) | (set(REPLACES) - replaced)
    if missing:
        sys.exit('hooks not placed (not an instruction of a lifted body): '
                 + ', '.join('0x%08X' % a for a in sorted(missing)))

    stubs = [a for a in ordered if a not in chosen]
    for a in stubs:
        name = 'sub_%08X' % a
        chunk.append(('void %s(void) { RECOMP_NOT_LIFTED(0x%08Xu); }\n' % (name, a), a, name))
        entries.append((a, name))
        flush()
    flush(force=True)

    with open(os.path.join(args.out, 'recomp_funcs.h'), 'w', newline='\n') as f:
        f.write('/* Driv3r.exe - AUTO-GENERATED by run_lift.py */\n#pragma once\n'
                '#include <stdint.h>\n\n'
                'void recomp_not_lifted(uint32_t va);\n'
                '#define RECOMP_NOT_LIFTED(va) recomp_not_lifted(va)\n\n')
        for a, n in entries:
            f.write('void %s(void);\n' % n)
        if fast:
            f.write('#ifdef RECOMP_GENERATED_CODE\n#include "recomp_fast.h"\n#endif\n')
    if fast:
        with open(os.path.join(args.out, 'recomp_fast.h'), 'w', newline='\n') as f:
            f.write(fast.header())
    with open(os.path.join(args.out, 'recomp_dispatch.c'), 'w', newline='\n') as f:
        f.write('/* Driv3r.exe - AUTO-GENERATED by run_lift.py */\n'
                '#include "recomp_types.h"\n#include "recomp_funcs.h"\n\n'
                'const recomp_dispatch_entry_t recomp_dispatch_table[] = {\n')
        for a, n in sorted(entries):
            f.write('    { 0x%08Xu, %s },\n' % (a, n))
        f.write('};\nconst uint32_t recomp_dispatch_count = %d;\n'
                'const uint32_t drv_entry_va = 0x%08Xu;\n' % (len(entries), entry))

    try:
        import name_lift
    except ImportError:
        print('[*] names: no tools/lift/name_lift.py; functions keep their address names')
    else:
        named = name_lift.name_lift(args.out, name_lift.Image(EXE), {}, {})
        print('[*] names: %d of %d functions named from the binary\'s own evidence'
              % (sum(1 for f in named.values() if f.name), len(named)))

    lines = sum(sum(1 for _ in open(os.path.join(args.out, fn), encoding='utf-8', errors='replace'))
                for fn in os.listdir(args.out))
    stats = {'lifted': len(chosen), 'stubs': len(stubs), 'errors': errors,
             'no_terminator': dirty, 'files': idx, 'lines': lines}
    json.dump(stats, open(STATS, 'w'), indent=1)
    open(os.path.join(args.out, 'lift_stamp.txt'), 'w').write(lifter_stamp() + '\n')
    import filecmp, shutil
    os.makedirs(final_out, exist_ok=True)
    changed = 0
    staged = set(os.listdir(args.out))
    for fn in staged:
        src, dst = os.path.join(args.out, fn), os.path.join(final_out, fn)
        if not os.path.exists(dst) or not filecmp.cmp(src, dst, shallow=False):
            shutil.copyfile(src, dst)
            changed += 1
    for fn in os.listdir(final_out):
        if fn not in staged:
            os.remove(os.path.join(final_out, fn))
    print('[*] %d of %d generated files changed' % (changed, len(staged)))
    print('=' * 60)
    print('  lifted %d   not-lifted stubs %d   errors %d   no terminator %d'
          % (len(chosen), len(stubs), errors, dirty))
    print('  %s lines of C in %d files, %.1fs' % (format(lines, ','), idx, time.time() - t0))
    print('=' * 60)


if __name__ == '__main__':
    main()
