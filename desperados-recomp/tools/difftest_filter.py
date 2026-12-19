#!/usr/bin/env python3
"""The real divergences in work/difftest/chunk*.log (tools/difftest_all.py).

Drops the harness's known artifact: a piece of a larger function that pops
its parent's registers and returns, where the CPU's `ret` lands on one of the
harness's random arguments while the lift returns to its caller. Everything
else is listed per function, with the fields that differ.
"""
import glob, os, re, sys
from collections import defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
real = defaultdict(list)
for path in sorted(glob.glob(os.path.join(ROOT, 'work', 'difftest', 'chunk*.log'))):
    lines = open(path, errors='replace').read().splitlines()
    i = 0
    while i < len(lines):
        l = lines[i]
        if l.startswith('FAIL '):
            fn = l.split()[1]
            args = lines[i + 1].split()[1:] if i + 1 < len(lines) and 'args' in lines[i + 1] else []
            j = i + 2
            det = []
            while j < len(lines) and lines[j].startswith(' ') and 'args' not in lines[j]:
                det.append(' '.join(lines[j].split())); j += 1
            artifact = (len(det) == 1 and det[0].startswith('stop lifted ret cpu ')
                        and (det[0].split()[-1] in args or det[0].split()[-1].startswith('1000')))
            if not artifact:
                real[fn].append((l.split(':', 1)[1].strip() if ':' in l else '', det))
            i = j
            continue
        i += 1
for fn, cases in sorted(real.items()):
    fields = sorted({d.split()[0] for _, det in cases for d in det})
    print('%s  %d case(s): %s' % (fn, len(cases), ' '.join(fields)))
    for d in cases[0][1][:6]:
        print('      ' + d)
print('%d functions with real divergences' % len(real), file=sys.stderr)
