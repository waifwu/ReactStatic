#!/usr/bin/env python3
"""Gamepad API states for a browser run, from the scripted-controller steps of a native run.

    tools/pad_timeline.py HLE_LOG OUT.json [--layout standard|hat] [--player 1]
    tools/pad_timeline.py HLE_LOG OUT.json --pads 1:standard,2:hat     (one controller per player)

Reads the "frame N: key 0x1NN down|up" lines a run with a PADn script logs (hle_frame.c) and
writes the same presses as a timeline of injected Gamepad API states (web/lib/controls-host.js,
webrun.mjs --pads): at each frame where something changed, the full state of one controller.

  standard  mapping "standard": buttons 0..16, the d-pad as buttons 12..15 (how Chrome and
            Firefox report XInput and most known pads)
  hat       no mapping: the same face buttons, no d-pad buttons, and the d-pad as Chrome's
            "hat axis" (axis 9: -1 up ... 0.714 left, 1 up-left, 3.2857 at rest), with the
            stick axes 0/1 centred; the runtime has to learn the hat from its resting value

The script's own steps (waits, dumps, exit) are not needed in the browser run: give it a
script with only the exit frame, and MBR_PADS=2 MBR_PADS_HOST=1.
"""
import json
import re
import sys

HAT = {frozenset(): 3.2857, frozenset({'U'}): -1.0, frozenset({'U', 'R'}): -0.714286, frozenset({'R'}): -0.428571,
       frozenset({'D', 'R'}): -0.142857, frozenset({'D'}): 0.142857, frozenset({'D', 'L'}): 0.428571,
       frozenset({'L'}): 0.714286, frozenset({'U', 'L'}): 1.0}


def main():
    args = sys.argv[1:]
    layout, player = 'standard', 1
    if '--layout' in args:
        i = args.index('--layout'); layout = args[i + 1]; del args[i:i + 2]
    if '--player' in args:
        i = args.index('--player'); player = int(args[i + 1]); del args[i:i + 2]
    pads = [(player, layout)]
    if '--pads' in args:
        i = args.index('--pads')
        pads = [(int(x.split(':')[0]), x.split(':')[1]) for x in args[i + 1].split(',')]
        del args[i:i + 2]
    log, out = args
    held = {p: set() for p, _ in pads}
    snap = lambda: [state(held[p], lay) for p, lay in pads]
    timeline = [{'frame': 0, 'pads': snap()}]
    last_exit = None
    for line in open(log, errors='replace'):
        m = re.match(r'frame (\d+): key (0x[0-9a-f]+) (down|up)', line)
        if not m:
            continue
        f, code, what = int(m.group(1)), int(m.group(2), 16), m.group(3)
        p = (code - 0x100) // 64 + 1
        if code < 0x100 or p not in held:
            continue
        b = (code - 0x100) % 64
        (held[p].add if what == 'down' else held[p].discard)(b)
        s = {'frame': f, 'pads': snap()}
        if timeline[-1]['frame'] == f:
            timeline[-1] = s
        else:
            timeline.append(s)
        last_exit = f
    json.dump(timeline, open(out, 'w'))
    print(f'{len(timeline)} states, last change at frame {last_exit}, pads {pads}')


def state(held, layout):
    if layout == 'standard':
        return {'id': 'Injected standard pad (Vendor: 045e Product: 028e)', 'mapping': 'standard',
                'buttons': [1 if b in held else 0 for b in range(17)], 'axes': [0, 0, 0, 0]}
    dirs = frozenset(d for d, b in (('U', 12), ('D', 13), ('L', 14), ('R', 15)) if b in held)
    if 'U' in dirs and 'D' in dirs:   # a hat cannot report opposite directions: keep what the game's keyboard rule keeps
        dirs = dirs - {'U'}
    if 'L' in dirs and 'R' in dirs:
        dirs = dirs - {'R'}
    axes = [0.0] * 10
    axes[9] = HAT[dirs]
    return {'id': 'Injected generic USB pad (Vendor: 0079 Product: 0006)', 'mapping': '',
            'buttons': [1 if b in held else 0 for b in range(12)], 'axes': axes}


if __name__ == '__main__':
    main()
