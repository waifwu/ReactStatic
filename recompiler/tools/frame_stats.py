#!/usr/bin/env python3
"""Frame-rate and frame-time statistics of a browser run (recompiler/tools/webrun.mjs).

  frame_stats.py RUN_DIR [--scene 1] [--from FRAME --to FRAME]

Reads RUN_DIR/frametimes.json (frame, presented, performance.now() in ms, recorded when
each frame ended in the limiter) and RUN_DIR/frames/frames.log (the scene column says
which frames are battle frames: scene 1). Prints, for the selected frames, the mean frame
rate, the distribution of frame intervals and the long frames. The time stamps have the
browser's timer resolution (stated in the output from the smallest non-zero step).
"""
import argparse
import json
import os
import statistics


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('run')
    ap.add_argument('--scene', type=int, default=None, help='only frames whose scene byte has this value (1 = battle)')
    ap.add_argument('--from', dest='lo', type=int, default=None)
    ap.add_argument('--to', dest='hi', type=int, default=None)
    a = ap.parse_args()
    flat = json.load(open(os.path.join(a.run, 'frametimes.json')))
    t = {int(flat[i]): flat[i + 2] for i in range(0, len(flat), 3)}
    scene = {}
    p = os.path.join(a.run, 'frames', 'frames.log')
    if os.path.exists(p):
        for line in open(p):
            if line.startswith('#') or not line.strip():
                continue
            f = line.split()
            scene[int(f[0])] = int(f[5])
    frames = sorted(t)
    sel = [f for f in frames if (a.scene is None or scene.get(f) == a.scene)
           and (a.lo is None or f >= a.lo) and (a.hi is None or f <= a.hi)]
    iv = [(f, t[f] - t[f - 1]) for f in sel if f - 1 in t and (a.scene is None or scene.get(f - 1) == a.scene)]
    if len(iv) < 2:
        print('not enough frames selected')
        return
    d = sorted(x for _, x in iv)
    steps = sorted(set(round(x, 4) for x in d if x > 0))
    res = min((b - c for b, c in zip(steps[1:], steps)), default=0)
    total = sum(d)
    n = len(d)
    q = lambda p: d[min(n - 1, int(p * n))]
    print('frames %d..%d, %d intervals, %.2f s' % (sel[0], sel[-1], n, total / 1000))
    print('mean %.3f ms = %.2f fps; median %.2f ms; stdev %.2f ms' % (total / n, 1000 * n / total, statistics.median(d), statistics.pstdev(d)))
    print('percentiles: 1%% %.2f  5%% %.2f  50%% %.2f  95%% %.2f  99%% %.2f  99.9%% %.2f  max %.2f ms' % (q(.01), q(.05), q(.5), q(.95), q(.99), q(.999), d[-1]))
    for lim in (20, 25, 34, 50, 100):
        c = sum(1 for x in d if x > lim)
        print('  intervals over %3d ms: %d (%.3f %%)' % (lim, c, 100 * c / n))
    worst = sorted(iv, key=lambda x: -x[1])[:8]
    print('longest: ' + ', '.join('frame %d %.1f ms' % w for w in worst))
    print('timer step seen: %.3f ms' % res)


if __name__ == '__main__':
    main()
