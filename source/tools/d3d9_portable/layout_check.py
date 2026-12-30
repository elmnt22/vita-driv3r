# SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
"""Compares d3d9_portable.h's structures with the Windows SDK's: writes a probe
printing each one's size and field offsets, builds it against each header
with MSVC x86, and diffs the output."""
import os, subprocess, re
HERE = os.path.dirname(os.path.abspath(__file__))
HDR = os.path.join(HERE, '..', '..', 'src', 'd3d9gl', 'd3d9_portable.h')
src = open(HDR).read()

# every typedef struct { ... } NAME; in the header, with its field names
structs = {}
for m in re.finditer(r'typedef struct \{(.*?)\} (\w+);', src, re.S):
    body, name = m.group(1), m.group(2)
    if name in ('LARGE_INTEGER',):
        continue
    body = re.sub(r'union \{.*?\};', '', body, flags=re.S)       # D3DMATRIX: checked by size
    fields = []
    for decl in body.split(';'):
        decl = decl.strip()
        if not decl:
            continue
        decl = re.sub(r'\[[^\]]*\]', '', decl)
        parts = decl.split(None, 1)
        if len(parts) < 2:
            continue
        for f in parts[1].split(','):
            f = f.strip().lstrip('*')
            if re.match(r'^\w+$', f):
                fields.append(f)
    structs[name] = fields
structs['D3DMATRIX'] = ['_11', '_44']

bs = chr(92)
body = ''.join('S(%s)\n' % s + ''.join('F(%s,%s)\n' % (s, f) for f in fs) for s, fs in structs.items())
for which, inc in (('sdk', '#include <windows.h>\n#include <d3d9.h>\n'), ('ours', '#include "%s"\n' % HDR.replace(bs, '/'))):
    c = (inc + '#include <stdio.h>\n#include <stddef.h>\n'
         '#define S(t) printf("%s %u' + bs + 'n", #t, (unsigned)sizeof(t));\n'
         '#define F(t,f) printf("  %s.%s %u' + bs + 'n", #t, #f, (unsigned)offsetof(t,f));\n'
         'int main(void){\n' + body + 'return 0;}\n')
    open(os.path.join(HERE, 'lay_%s.c' % which), 'w').write(c)
    r = subprocess.run(['cmd', '/c', os.path.join(HERE, 'cl.cmd'), 'lay_%s.c' % which], capture_output=True, text=True, cwd=HERE)
    if 'error' in r.stdout:
        print(which, 'build failed:\n', '\n'.join(l for l in r.stdout.splitlines() if 'error' in l)[:3000])
        raise SystemExit(1)
    out = subprocess.run([os.path.join(HERE, 'lay_%s.exe' % which)], capture_output=True, text=True).stdout
    open(os.path.join(HERE, 'lay_%s.txt' % which), 'w').write(out)
a = open(os.path.join(HERE, 'lay_sdk.txt')).read().splitlines()
b = open(os.path.join(HERE, 'lay_ours.txt')).read().splitlines()
diff = [(x, y) for x, y in zip(a, b) if x != y]
print(len(structs), 'structures,', len(a), 'checks,', len(diff), 'differences')
for x, y in diff:
    print('  sdk:', x, '| ours:', y)
