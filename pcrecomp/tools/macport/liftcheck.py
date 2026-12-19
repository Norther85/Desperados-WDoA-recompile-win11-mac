"""Functions the lift is missing: addresses the program holds as data (vtables,
callback tables) or loads as immediates (push/mov of an address), that start
where a function would (after int3/nop padding or a ret, 16-byte aligned or
not), are not entries, and decode as code. Usage: missing_fns.py exe entries.json gen_dir"""
import glob, json, re, struct, sys
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
exe, entries_json, gen = sys.argv[1:4]
d = open(exe, 'rb').read()
e = struct.unpack_from('<I', d, 0x3c)[0]
base = struct.unpack_from('<I', d, e + 52)[0]
n = struct.unpack_from('<H', d, e + 6)[0]
so = e + 24 + struct.unpack_from('<H', d, e + 20)[0]
secs = []
for i in range(n):
    name, vs, va, rs, ro = struct.unpack_from('<8sIIII', d, so + 40 * i)[:5]
    ch = struct.unpack_from('<I', d, so + 40 * i + 36)[0]
    secs.append((name.rstrip(b'\0').decode(), base + va, vs, ro, rs, ch))
text = [s for s in secs if s[5] & 0x20000000][0]
cs, ce = text[1], text[1] + min(text[2], text[4])
def off(v):
    for name, va, vs, ro, rs, ch in secs:
        if va <= v < va + min(vs, rs): return ro + v - va
entries = set(json.load(open(entries_json)))
aligned16 = sum(1 for a in entries if a % 16 == 0)
insn, imms = set(), {}
for f in glob.glob(gen + '/**/*.c', recursive=True):
    for m in re.finditer(r'/\* 0x([0-9A-F]{8}): ([a-z]+) ([^*]*)\*/', open(f, errors='replace').read()):
        a = int(m.group(1), 16)
        insn.add(a)
        if m.group(2) in ('push', 'mov'):
            for h in re.findall(r'0x([0-9a-f]{6,8})\b', m.group(3)):
                v = int(h, 16)
                if cs <= v < ce and '[' not in m.group(3).split(',')[-1]:
                    imms.setdefault(v, set()).add(a)
md = Cs(CS_ARCH_X86, CS_MODE_32)
def plausible(t):
    o = off(t)
    if o is None or t in entries: return False
    before = d[o - 1]
    if not (t % 16 == 0 or before in (0xCC, 0x90, 0xC3)): return False
    ins = list(md.disasm(d[o:o + 32], t))
    if len(ins) < 3 or ins[0].mnemonic in ('add', 'int3', 'nop') or ins[0].bytes[:2] == b'\0\0': return False
    return True
cands = {}
for name, va, vs, ro, rs, ch in secs:
    if ch & 0x20000000 or name in ('.rsrc', '.reloc', '.idata'): continue
    for k in range(0, min(vs, rs) - 3, 4):
        v = struct.unpack_from('<I', d, ro + k)[0]
        if cs <= v < ce and plausible(v): cands.setdefault(v, []).append('data %08X' % (va + k))
for v, sites in imms.items():
    if plausible(v): cands.setdefault(v, []).append('imm at ' + ' '.join('%08X' % s for s in sorted(sites)[:3]))
print('%d entries, %d of them 16-byte aligned; %d candidates' % (len(entries), aligned16, len(cands)))
for v in sorted(cands):
    ins = list(md.disasm(d[off(v):off(v) + 16], v))[:3]
    where = 'decoded' if v in insn else 'NOT decoded'
    print('%08X %-11s %-40s %s' % (v, where, '; '.join(i.mnemonic + ' ' + i.op_str for i in ins), ', '.join(cands[v][:3])))
