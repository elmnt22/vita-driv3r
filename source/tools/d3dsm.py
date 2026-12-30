# SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
"""d3dsm.py - list D3D9 shader-model 1/2 bytecode: opcode census or disassembly.

  python d3dsm.py census FILE...      # .bin shaders, or an exe to scan for blobs
  python d3dsm.py dis FILE.bin

Used to scope the GLSL translator in src/d3d9gl/shader.c.
"""
import struct
import sys
from collections import Counter

OPS = {0: 'nop', 1: 'mov', 2: 'add', 3: 'sub', 4: 'mad', 5: 'mul', 6: 'rcp', 7: 'rsq', 8: 'dp3', 9: 'dp4',
       10: 'min', 11: 'max', 12: 'slt', 13: 'sge', 14: 'exp', 15: 'log', 16: 'lit', 17: 'dst', 18: 'lrp',
       19: 'frc', 20: 'm4x4', 21: 'm4x3', 22: 'm3x4', 23: 'm3x3', 24: 'm3x2', 25: 'call', 26: 'callnz',
       27: 'loop', 28: 'ret', 29: 'endloop', 30: 'label', 31: 'dcl', 32: 'pow', 33: 'crs', 34: 'sgn',
       35: 'abs', 36: 'nrm', 37: 'sincos', 38: 'rep', 39: 'endrep', 40: 'if', 41: 'ifc', 42: 'else',
       43: 'endif', 44: 'break', 45: 'breakc', 46: 'mova', 47: 'defb', 48: 'defi', 64: 'texcoord',
       65: 'texkill', 66: 'tex', 67: 'texbem', 68: 'texbeml', 69: 'texreg2ar', 70: 'texreg2gb',
       71: 'texm3x2pad', 72: 'texm3x2tex', 73: 'texm3x3pad', 74: 'texm3x3tex', 76: 'texm3x3spec',
       77: 'texm3x3vspec', 78: 'expp', 79: 'logp', 80: 'cnd', 81: 'def', 82: 'texreg2rgb', 83: 'texdp3tex',
       84: 'texm3x2depth', 85: 'texdp3', 86: 'texm3x3', 87: 'texdepth', 88: 'cmp', 89: 'bem', 90: 'dp2add',
       91: 'dsx', 92: 'dsy', 93: 'texldd', 94: 'setp', 95: 'texldl', 96: 'breakp', 0xFFFD: 'phase'}
REG = {0: 'r', 1: 'v', 2: 'c', 3: 'a', 4: 'rast', 5: 'attr', 6: 'o', 7: 'const_i', 8: 'oC', 9: 'oDepth',
       10: 's', 14: 'const_b', 15: 'aL', 19: 'p'}
SRCMOD = {1: 'neg', 2: 'bias', 3: 'bias_neg', 4: 'sign', 5: 'sign_neg', 6: 'comp', 7: 'x2', 8: 'x2_neg',
          9: 'dz', 10: 'dw', 11: 'abs', 12: 'abs_neg', 13: 'not'}


def tokens(code):
    """Yield (opcode, token, params) for each instruction; code is a list of u32 after the version token."""
    i = 0
    major = None
    while i < len(code):
        t = code[i]
        op = t & 0xFFFF
        if op == 0xFFFF:
            return
        if op == 0xFFFE:
            i += 1 + ((t >> 16) & 0x7FFF)
            continue
        if op == 81:      # def: dst + 4 raw floats
            n = 5
        elif op in (47,):
            n = 2
        elif op == 48:
            n = 5
        else:
            n = (t >> 24) & 0xF
            if not n:     # SM1: parameters have bit 31 set
                n = 0
                while i + 1 + n < len(code) and code[i + 1 + n] & 0x80000000:
                    n += 1
        yield op, t, code[i + 1:i + 1 + n]
        i += 1 + n


def regname(p):
    rt = ((p >> 28) & 7) | ((p >> 8) & 0x18)
    return '%s%d' % (REG.get(rt, 'reg%d_' % rt), p & 0x7FF)


def census(files):
    ops, mods = Counter(), Counter()
    per_ver = Counter()
    for code in shaders(files):
        ver = code[0]
        per_ver['%s_%d_%d' % ('ps' if ver >> 16 == 0xFFFF else 'vs', (ver >> 8) & 0xFF, ver & 0xFF)] += 1
        kind = 'ps' if ver >> 16 == 0xFFFF else 'vs'
        for op, t, ps in tokens(code[1:]):
            name = OPS.get(op, 'op%d' % op)
            ops['%s %s%s' % (kind, name, '+coissue' if t & 0x40000000 else '')] += 1
            if op in (81, 47, 48, 31):
                continue
            for k, p in enumerate(ps):
                if k == 0:
                    dm = (p >> 20) & 0xF
                    if dm & 1: mods[kind + ' dst _sat'] += 1
                    if dm & 2: mods[kind + ' dst _pp'] += 1
                    if dm & 4: mods[kind + ' dst _centroid'] += 1
                    sh = (p >> 24) & 0xF
                    if sh: mods[kind + ' dst shift %d' % (sh if sh < 8 else sh - 16)] += 1
                else:
                    sm = (p >> 24) & 0xF
                    if sm: mods[kind + ' src ' + SRCMOD.get(sm, str(sm))] += 1
                    if p & 0x2000: mods[kind + ' src relative'] += 1
                mods['%s reg %s' % (kind, regname(p).rstrip('0123456789'))] += 1
    for k, v in sorted(per_ver.items()): print('%-10s %d' % (k, v))
    print()
    for k, v in sorted(ops.items()): print('%-28s %d' % (k, v))
    print()
    for k, v in sorted(mods.items()): print('%-28s %d' % (k, v))


def shaders(files):
    for f in files:
        data = open(f, 'rb').read()
        if f.lower().endswith('.bin'):
            yield list(struct.unpack('<%dI' % (len(data) // 4), data))
            continue
        seen = set()
        for off in range(0, len(data) - 8, 4):    # scan an exe for version tokens
            v = struct.unpack_from('<I', data, off)[0]
            if v not in (0xFFFE0101, 0xFFFE0200, 0xFFFF0101, 0xFFFF0103, 0xFFFF0104, 0xFFFF0200):
                continue
            end = data.find(b'\xff\xff\x00\x00', off + 4, off + 65536)
            while end != -1 and (end - off) % 4:
                end = data.find(b'\xff\xff\x00\x00', end + 1, off + 65536)
            if end == -1:
                continue
            blob = data[off:end + 4]
            if blob in seen:
                continue
            seen.add(blob)
            yield list(struct.unpack('<%dI' % (len(blob) // 4), blob))


def dis(f):
    code = next(shaders([f]))
    print('%x' % code[0])
    for op, t, ps in tokens(code[1:]):
        if op == 81:
            print('def %s, %s' % (regname(ps[0]), ', '.join('%g' % struct.unpack('<f', struct.pack('<I', x))[0] for x in ps[1:])))
            continue
        print('%s%s %s' % ('+' if t & 0x40000000 else '', OPS.get(op, op), ', '.join('%s(%08x)' % (regname(p), p) for p in ps)))


if __name__ == '__main__':
    if sys.argv[1] == 'census':
        census(sys.argv[2:])
    else:
        dis(sys.argv[2])
