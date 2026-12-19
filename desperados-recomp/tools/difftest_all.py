#!/usr/bin/env python3
"""pcrecomp's function-level differential test over the whole exe, in parallel.

Every lifted function that starts on a 16-byte boundary (MSVC's real function
starts: no flags or stack carried in from a parent, so the harness can model
the entry) runs on Unicorn and as the lifted C, on the same random inputs; a
function whose result differs is listed in work/difftest/summary.txt.

Needs: unicorn (pip), clang (LLVM) and the VS C++ tools, which it finds itself.

    py -3 tools/difftest_all.py [--cases 30] [--jobs N] [--seed 1] [--all]
"""
import argparse, glob, json, os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PCRECOMP = os.path.join(ROOT, '..', 'pcrecomp')


def vs_env():
    vswhere = os.path.join(os.environ['ProgramFiles(x86)'], 'Microsoft Visual Studio', 'Installer', 'vswhere.exe')
    vs = subprocess.run([vswhere, '-latest', '-products', '*', '-property', 'installationPath'],
                        capture_output=True, text=True).stdout.strip()
    bat = os.path.join(vs, 'VC', 'Auxiliary', 'Build', 'vcvarsall.bat')
    out = subprocess.run('"%s" x64 >nul && set' % bat, shell=True, capture_output=True, text=True).stdout
    return dict(l.split('=', 1) for l in out.splitlines() if '=' in l)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cases', type=int, default=30)
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--all', action='store_true', help='every entry, not only aligned starts')
    ap.add_argument('--lo', type=lambda v: int(v, 16), default=0)
    ap.add_argument('--hi', type=lambda v: int(v, 16), default=0xFFFFFFFF)
    a = ap.parse_args()
    env = vs_env()
    if 'RECOMP_CC' not in env:
        for cc in (r'C:\Program Files\LLVM\bin\clang.exe',):
            if os.path.exists(cc):
                env['RECOMP_CC'] = cc
    fns = sorted(json.load(open(os.path.join(ROOT, 'work', 'desperados.exe.entries.json'))))
    fns = [f for f in fns if a.lo <= f < a.hi]
    if not a.all:
        fns = [f for f in fns if f % 16 == 0]
    out = os.path.join(ROOT, 'work', 'difftest')
    os.makedirs(out, exist_ok=True)
    chunks = [fns[i::a.jobs] for i in range(a.jobs)]
    procs = []
    for k, ch in enumerate(chunks):
        lst = os.path.join(out, 'chunk%02d.txt' % k)
        log = open(os.path.join(out, 'chunk%02d.log' % k), 'w')
        cmd = [sys.executable, '-u', os.path.join(PCRECOMP, 'tools', 'lift', 'difftest.py'),
               '--pe', os.path.join(ROOT, 'work', 'rebased', 'desperados.exe'),
               '--gen', os.path.join(ROOT, 'src', 'recomp', 'gen', 'desperados'),
               '--cases', str(a.cases), '--seed', str(a.seed)] + ['0x%08X' % f for f in ch]
        procs.append(subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=env, cwd=PCRECOMP))
    print('%d functions in %d jobs' % (len(fns), a.jobs), flush=True)
    for p in procs:
        p.wait()
    bad = []
    for path in sorted(glob.glob(os.path.join(out, 'chunk*.log'))):
        for line in open(path, errors='replace'):
            if line.startswith(('DIFF ', 'ERR', 'SKIP')) or 'does not build' in line:
                bad.append(line.rstrip())
    open(os.path.join(out, 'summary.txt'), 'w').write('\n'.join(bad) + '\n')
    print('%d functions differ or did not run; see work/difftest/summary.txt' % len(bad))


if __name__ == '__main__':
    main()
