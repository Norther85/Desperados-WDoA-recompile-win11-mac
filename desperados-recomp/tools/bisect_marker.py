#!/usr/bin/env python3
"""Bisect the lift on a log line instead of a crash.

A trial runs the original code with a set of functions lifted (--native
--lift-range) and reads the game's output: BAD text means the lifted set
misbehaves, GOOD text means it ran right. Deterministic misbehaviour (a
decoder that fails) narrows in seconds, where a crash bisection needs many
runs a step.

    py -3 tools/bisect_marker.py --bad "corrupt stream" --good "is Vorbis" [--lo 401000 --hi 619000]
"""
import argparse, json, os, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def trial(spans, a):
    args = []
    for lo, hi in spans:
        args += ['--lift-range', '%X' % lo, '%X' % hi]
    try:
        p = subprocess.run([os.path.join(ROOT, 'build', 'desperados.exe'), '--run', '--game', 'game',
                            '--watchdog', str(a.seconds), '--native'] + args, cwd=ROOT,
                           capture_output=True, timeout=a.seconds + 20, text=True, errors='replace')
        out = p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        out = (e.stdout or b'').decode(errors='replace') + (e.stderr or b'').decode(errors='replace')
    if a.bad in out:
        return 'bad'
    if a.good in out:
        return 'good'
    return 'none'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--bad', required=True)
    ap.add_argument('--good', required=True)
    ap.add_argument('--seconds', type=int, default=12)
    ap.add_argument('--lo', type=lambda v: int(v, 16), default=0)
    ap.add_argument('--hi', type=lambda v: int(v, 16), default=0xFFFFFFFF)
    a = ap.parse_args()
    fns = sorted(f for f in set(json.load(open(os.path.join(ROOT, 'work', 'desperados.exe.entries.json'))))
                 if a.lo <= f < a.hi)
    def span(i, j):
        return (fns[i], fns[j] if j < len(fns) else fns[-1] + 1)
    i, j, t0 = 0, len(fns), time.time()
    r = trial([span(i, j)], a)
    print('all %d: %s' % (j - i, r), flush=True)
    if r != 'bad':
        sys.exit('the whole range does not show the bad text')
    while j - i > 1:
        m = (i + j) // 2
        rl = trial([span(i, m)], a)
        print('[%3.0fs] 0x%08X-0x%08X (%d): %s' % (time.time() - t0, fns[i], fns[m - 1], m - i, rl), flush=True)
        if rl == 'bad':
            j = m; continue
        rh = trial([span(m, j)], a)
        print('[%3.0fs] 0x%08X-0x%08X (%d): %s' % (time.time() - t0, fns[m], fns[j - 1], j - m, rh), flush=True)
        if rh == 'bad':
            i = m; continue
        print('neither half alone; stopping with 0x%08X-0x%08X' % (fns[i], fns[j - 1]))
        return
    print('=> sub_%08X' % fns[i])


if __name__ == '__main__':
    main()
