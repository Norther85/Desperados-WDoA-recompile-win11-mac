#!/usr/bin/env python3
"""Find the function whose lift breaks the game, by halving.

The host runs the original exe natively (--native) with only the functions in
the given address ranges lifted (--lift-range LO HI). A set "crashes" if any of
RUNS runs (of SECONDS each) ends in a fault: exit 3 (the host's crash
report) or an NTSTATUS such as 0xC0000374 (heap corruption). Only a run the
watchdog ends (exit 4) is clean; any other exit (the game quitting early, a
hang past the timeout) proves nothing and is run again, and three of those in
a row count as a crash. Each step lifts half of
the candidates; when neither half crashes alone the bug needs both, so one
half stays lifted while the other is halved.

    py -3 tools/bisect_lift.py [--runs 3] [--seconds 30] [--lo 0x401000 --hi 0x619000]
"""
import argparse, json, os, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def ranges(fns, spans):
    """Index spans [i, j) of fns as address ranges."""
    out = []
    for i, j in spans:
        if i < j:
            out.append((fns[i], fns[j] if j < len(fns) else fns[-1] + 1))
    return out


def crash(fns, spans, a):
    args = []
    for lo, hi in a.also:
        args += ['--lift-range', '%X' % lo, '%X' % hi]
    for lo, hi in ranges(fns, spans):
        args += ['--lift-range', '%X' % lo, '%X' % hi]
    if len(args) // 3 > 16:
        sys.exit('more than 16 ranges')
    k = odd = 0
    while k < a.runs:
        try:
            p = subprocess.run([os.path.join(ROOT, 'build', 'desperados.exe'), '--run', '--game', 'game',
                                '--watchdog', str(a.seconds)] + args, cwd=ROOT, capture_output=True,
                               timeout=a.seconds + 20, text=True, errors='replace')
            rc = p.returncode
        except subprocess.TimeoutExpired:
            rc = -1
        if rc == 3 or (rc & 0xFFFFFFFF) >= 0xC0000000:
            where = [l.strip() for l in p.stderr.splitlines() if 'in lifted' in l or 'fault 0x' in l][:2]
            print('      run %d: crash 0x%X  %s' % (k + 1, rc & 0xFFFFFFFF, ' | '.join(where)), flush=True)
            return True
        if rc != 4:
            odd += 1
            print('      run %d: ended early (exit %d), not counted' % (k + 1, rc), flush=True)
            if odd >= 3:
                print('      three early ends: counted as a crash', flush=True)
                return True
            continue
        print('      run %d: ok' % (k + 1), flush=True)
        k += 1
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--runs', type=int, default=3)
    ap.add_argument('--seconds', type=int, default=30)
    ap.add_argument('--lo', type=lambda v: int(v, 16), default=0)
    ap.add_argument('--hi', type=lambda v: int(v, 16), default=0xFFFFFFFF)
    ap.add_argument('--also', nargs=2, action='append', default=[], metavar=('LO', 'HI'),
                    type=lambda v: int(v, 16),
                    help='a range lifted in every trial (the partner of what is searched)')
    a = ap.parse_args()
    fns = sorted(set(json.load(open(os.path.join(ROOT, 'work', 'desperados.exe.entries.json')))))
    fns = [f for f in fns if not any(lo <= f < hi for lo, hi in a.also)]
    i0 = next(i for i, f in enumerate(fns) if f >= a.lo)
    i1 = next((i for i, f in enumerate(fns) if f >= a.hi), len(fns))
    keep, cand, t0 = [], (i0, i1), time.time()
    while cand[1] - cand[0] > 1:
        i, j = cand
        m = (i + j) // 2
        lo, hi = (i, m), (m, j)
        print('[%4.0f min] %d candidates 0x%08X-0x%08X, %d kept spans' % ((time.time() - t0) / 60, j - i, fns[i], fns[j - 1], len(keep)), flush=True)
        print('    lift 0x%08X-0x%08X' % (fns[lo[0]], fns[lo[1] - 1]), flush=True)
        if crash(fns, keep + [lo], a):
            cand = lo
            continue
        print('    lift 0x%08X-0x%08X' % (fns[hi[0]], fns[hi[1] - 1]), flush=True)
        if crash(fns, keep + [hi], a):
            cand = hi
            continue
        print('    neither half alone: keeping the upper half lifted', flush=True)
        keep.append(hi)
        cand = lo
    print('=> sub_%08X (kept lifted with it: %s)' % (fns[cand[0]], ranges(fns, keep)), flush=True)


if __name__ == '__main__':
    main()
