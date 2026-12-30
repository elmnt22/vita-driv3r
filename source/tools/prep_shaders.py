# SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
"""Merge recorded shader pairs and prepare their render-state variants.

Keeps observed vertex/pixel-body pairings and cube-sampler defines. Expands
fog on/off and alpha testing off/observed functions; viewport clipping is
expanded only for pairings that have already used that clipping mode.
Output hashes and define order match d3d9gl_dev.c's ps_object/shsrc_new.
"""
import argparse
from itertools import product
from pathlib import Path
import re

MAX_PAIRS = 4096  # d3d9gl_dev.c GL9_PAIRS_MAX


def source_hash(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return f'{value:08x}'


def split_pixel(data):
    lines = data.splitlines(keepends=True)
    cubes, fog, alpha, clip = [], False, 0, False
    while lines and lines[0].startswith(b'#define '):
        raw = lines.pop(0)
        line = raw.rstrip(b'\r\n')
        if re.fullmatch(rb'#define CUBE(?:[0-9]|1[0-5])', line):
            cubes.append(line)
        elif line == b'#define FOG':
            fog = True
        elif re.fullmatch(rb'#define ATEST [1-7]', line):
            alpha = int(line[-1:])
        elif line == b'#define VCLIP':
            clip = True
        else:
            # Defines in the translated source itself (such as LOWRES) are
            # part of its body, after ps_object's variant prefix.
            lines.insert(0, raw)
            break
    body = b''.join(lines)
    if not body or b'void main(' not in body:
        raise ValueError('pixel shader has no main function')
    return tuple(cubes), body, fog, alpha, clip


def pixel_variant(cubes, body, fog, alpha, clip):
    # Same prefix order as ps_object(): CUBEn, FOG, ATEST, VCLIP.
    prefix = b''.join(line + b'\n' for line in cubes)
    if fog:
        prefix += b'#define FOG\n'
    if alpha:
        prefix += f'#define ATEST {alpha}\n'.encode('ascii')
    if clip:
        prefix += b'#define VCLIP\n'
    return prefix + body


def prepare(roots, max_pairs=MAX_PAIRS):
    pairs, sources = set(), {}
    for root in roots:
        for number, line in enumerate((root / 'pairs.txt').read_text().splitlines(), 1):
            if not line.strip():
                continue
            if not re.fullmatch(r'[0-9a-fA-F]{8}\s+[0-9a-fA-F]{8}', line.strip()):
                raise ValueError(f'{root}/pairs.txt:{number}: invalid pair')
            pairs.add(tuple(line.lower().split()))
        for path in sorted((root / 'src').iterdir()):
            if path.suffix not in ('.vs', '.fs'):
                continue
            data = path.read_bytes()
            if source_hash(data) != path.stem:
                raise ValueError(f'{path}: source hash does not match filename')
            if path.name in sources and sources[path.name] != data:
                raise ValueError(f'{path}: conflicting shader source')
            sources[path.name] = data
    original = len(pairs)
    families, alphas = {}, {0}
    for vs, ps in sorted(pairs):
        for name in (vs + '.vs', ps + '.fs'):
            if name not in sources:
                raise ValueError(f'missing source: {name}')
        cubes, body, fog, alpha, clip = split_pixel(sources[ps + '.fs'])
        # Round-trip each recorded prefix before generating additional ones.
        if pixel_variant(cubes, body, fog, alpha, clip) != sources[ps + '.fs']:
            raise ValueError(f'{ps}.fs: noncanonical variant prefix')
        families.setdefault((vs, cubes, body), set()).add(clip)
        alphas.add(alpha)
    for (vs, cubes, body), clips in families.items():
        for fog, alpha, clip in product((False, True), sorted(alphas), sorted(clips)):
            data = pixel_variant(cubes, body, fog, alpha, clip)
            ps = source_hash(data)
            name = ps + '.fs'
            if name in sources and sources[name] != data:
                raise ValueError(f'hash collision: {name}')
            sources[name] = data
            pairs.add((vs, ps))
    if len(pairs) > min(max_pairs, MAX_PAIRS):
        raise ValueError(f'{len(pairs)} pairs exceed preparation limit {min(max_pairs, MAX_PAIRS)}')
    referenced = {name for vs, ps in pairs for name in (vs + '.vs', ps + '.fs')}
    return pairs, {name: sources[name] for name in sorted(referenced)}, original


def write_bundle(output, pairs, sources):
    (output / 'src').mkdir(parents=True, exist_ok=True)
    for name, data in sources.items():
        (output / 'src' / name).write_bytes(data)
    # Publish the list after every referenced source exists.
    temporary = output / 'pairs.txt.tmp'
    temporary.write_bytes(b''.join(f'{vs} {ps}\n'.encode('ascii') for vs, ps in sorted(pairs)))
    temporary.replace(output / 'pairs.txt')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--recording', type=Path, action='append', default=[])
    ap.add_argument('--output', type=Path,
                    default=Path(__file__).resolve().parents[1] / 'vita/shaders')
    ap.add_argument('--dry-run', action='store_true')
    args = ap.parse_args()
    pairs, sources, original = prepare([args.output, *args.recording])
    if not args.dry_run:
        write_bundle(args.output, pairs, sources)
    print(f'{original} recorded pairs -> {len(pairs)} prepared pairs, '
          f'{len(sources)} sources; {"preview only" if args.dry_run else "bundle written"}')


if __name__ == '__main__':
    main()
