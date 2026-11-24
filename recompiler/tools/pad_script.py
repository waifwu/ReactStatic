#!/usr/bin/env python3
"""Turn a keyboard input script (probe format) into the same inputs on a scripted controller.

    tools/pad_script.py IN.txt OUT.txt [--player 1|2]

Each `press`/`down`/`up` of one of the player's game keys becomes the controller input the game
treats identically with cfg.cfg's default (identity) button assignment: the direction keys become
the d-pad, and the button keys N M , . J K L (player 2: Z X C V A S D) become buttons 0..6
(standard layout: south, east, west, north, LB, RB, LT). Everything else is copied unchanged, so
frame numbers, waits and dumps stay where they were.
"""
import re
import sys

KEYS = {
    1: {'UP': 'UP', 'DOWN': 'DOWN', 'LEFT': 'LEFT', 'RIGHT': 'RIGHT',
        'N': 'B0', 'M': 'B1', 'COMMA': 'B2', 'PERIOD': 'B3', 'J': 'B4', 'K': 'B5', 'L': 'B6'},
    2: {'T': 'UP', 'G': 'DOWN', 'F': 'LEFT', 'H': 'RIGHT',
        'Z': 'B0', 'X': 'B1', 'C': 'B2', 'V': 'B3', 'A': 'B4', 'S': 'B5', 'D': 'B6'},
}


def convert(lines, player):
    table = KEYS[player]
    out, n = [], 0
    for line in lines:
        body, sep, comment = line.partition('#')
        w = body.split()
        if len(w) >= 3 and w[1].lower() in ('press', 'down', 'up') and w[2].upper() in table:
            w[2] = f'PAD{player}.{table[w[2].upper()]}'
            n += 1
            line = ' '.join(w) + (('  ' + sep + comment) if sep else '\n')
            if not line.endswith('\n'):
                line += '\n'
        out.append(line)
    return out, n


def main():
    args = sys.argv[1:]
    player = 1
    if '--player' in args:
        i = args.index('--player')
        player = int(args[i + 1])
        del args[i:i + 2]
    if len(args) != 2:
        sys.exit(__doc__)
    with open(args[0]) as f:
        out, n = convert(f.readlines(), player)
    with open(args[1], 'w') as f:
        f.write(f'# {args[0]} with player {player} keys on scripted controller {player} (tools/pad_script.py)\n')
        f.writelines(out)
    print(f'{n} key steps moved to PAD{player}')


if __name__ == '__main__':
    main()
