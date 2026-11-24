#!/usr/bin/env python3
"""Training-mode input check (plan Phase 4): simultaneous presses and opposing directions,
on the keyboard and on the scripted controllers, for both players.

    tools/pad_training.py [--exe out/mbr_native] [--out out/pads/training]

Goes to Training Mode, then holds each combination below for 10 frames and dumps the game's
per-player input record (0x78e058, 0x21 bytes per player: byte 0 = direction in numpad
notation, | 0x80 on the frame it changed; bytes 1..32 = slots, bit 0 held, bit 1 pressed this
frame, bit 2 released this frame) while it is held. The same frames are run twice, keys and
controllers, with two virtual joysticks in both runs. Passes when every dump has the expected
direction and slots, and the keyboard and controller dumps are byte-identical.
"""
import argparse
import os
import subprocess
import sys

BASE = 2200   # Training Mode is running by frame 2140 with the navigation below
STEP = 20
NAV = """1250 press N 4
1330 press DOWN 4
1350 press DOWN 4
1370 press DOWN 4
1430 press N 4
1550 press N 4
1640 press N 4
1730 press N 4
1820 press N 4
"""
# (player, [controls], expected direction, expected held slots); controls are game names
CASES = [
    (1, ['DOWN', 'UP'], 2, []), (1, ['LEFT', 'RIGHT'], 4, []), (1, ['DOWN', 'LEFT', 'RIGHT'], 1, []),
    (1, ['UP', 'LEFT', 'RIGHT'], 7, []), (1, ['UP', 'RIGHT'], 9, []), (1, ['DOWN', 'RIGHT'], 3, []),
    (1, ['A', 'B', 'C'], 0, [0, 1, 2]), (1, ['A', 'B', 'C', 'D', 'AD', 'AB', 'ABC'], 0, [0, 1, 2, 3, 4, 5, 6]),
    (1, ['DOWN', 'UP', 'LEFT', 'RIGHT', 'A', 'D'], 1, [0, 3]),
    (2, ['DOWN', 'UP'], 2, []), (2, ['LEFT', 'RIGHT'], 4, []), (2, ['UP', 'LEFT'], 7, []),
    (2, ['A', 'B', 'C', 'D'], 0, [0, 1, 2, 3]), (2, ['RIGHT', 'B', 'ABC'], 6, [1, 6]),
]
KEYS = {1: {'UP': 'UP', 'DOWN': 'DOWN', 'LEFT': 'LEFT', 'RIGHT': 'RIGHT', 'A': 'N', 'B': 'M', 'C': 'COMMA', 'D': 'PERIOD',
            'AD': 'J', 'AB': 'K', 'ABC': 'L'},
        2: {'UP': 'T', 'DOWN': 'G', 'LEFT': 'F', 'RIGHT': 'H', 'A': 'Z', 'B': 'X', 'C': 'C', 'D': 'V', 'AD': 'A', 'AB': 'S', 'ABC': 'D'}}
PAD = {'UP': 'UP', 'DOWN': 'DOWN', 'LEFT': 'LEFT', 'RIGHT': 'RIGHT', 'A': 'B0', 'B': 'B1', 'C': 'B2', 'D': 'B3', 'AD': 'B4', 'AB': 'B5', 'ABC': 'B6'}


def script(kind):
    lines = [NAV]
    for i, (p, ctl, _, _) in enumerate(CASES):
        f = BASE + i * STEP
        names = [KEYS[p][c] if kind == 'keys' else f'PAD{p}.{PAD[c]}' for c in ctl]
        lines += [f'{f} down {n}\n' for n in names]
        lines.append(f'{f + 8} dumpmem 0x78e058 0x42\n')
        lines += [f'{f + 10} up {n}\n' for n in names]
    lines.append(f'{BASE + len(CASES) * STEP + 10} dump\n{BASE + len(CASES) * STEP + 11} exit\n')
    return ''.join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', default='out/mbr_native')
    ap.add_argument('--out', default='out/pads/training')
    a = ap.parse_args()
    game = next(p for p in ['../port-work/prefix/drive_c/Games/MeltyBloodReACT',
                            '../../../../port-work/prefix/drive_c/Games/MeltyBloodReACT'] if os.path.isdir(p))
    ok = True
    dumps = {}
    for kind in ('keys', 'pads'):
        d = os.path.join(a.out, kind)
        subprocess.run(['rm', '-rf', d])
        os.makedirs(d)
        with open(os.path.join(d, 'script.txt'), 'w') as f:
            f.write(script(kind))
        env = dict(os.environ, MBR_GAME_DIR=game, MBR_DRIVE_C=f'{game}/../..', MBR_OVERLAY=f'{d}/overlay', MBR_LOG=f'{d}/hle.log',
                   MBR_OUT=f'{d}/frames', MBR_HEADLESS='1', MBR_EPOCH='1795000000', MBR_INPUT=f'{d}/script.txt', MBR_PADS='2')
        r = subprocess.run([a.exe], env=env, capture_output=True, text=True)
        print(f'{kind}: {r.stderr.splitlines()[0] if r.stderr else r.returncode}')
        dumps[kind] = []
        for i in range(len(CASES)):
            with open(f'{d}/frames/mem_{BASE + i * STEP + 8:06d}_0078e058.bin', 'rb') as f:
                dumps[kind].append(f.read())
    print(f'{"case":40} {"want":>14}  keyboard            controller')
    for i, (p, ctl, want_dir, want_slots) in enumerate(CASES):
        row = []
        for kind in ('keys', 'pads'):
            rec = dumps[kind][i][(p - 1) * 0x21:(p - 1) * 0x21 + 0x21]
            held = [s for s in range(32) if rec[1 + s] & 1]
            good = (rec[0] & 0x0f) == want_dir and held == want_slots
            ok &= good
            row.append(f'{rec[0] & 0x0f} {held}{"" if good else " WRONG"}')
        same = dumps['keys'][i] == dumps['pads'][i]
        ok &= same
        print(f'P{p} {"+".join(ctl):37} {want_dir} {str(want_slots):>12}  {row[0]:18}  {row[1]:18} {"identical" if same else "DIFFERENT BYTES"}')
    print('RESULT:', 'pass' if ok else 'FAIL')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
