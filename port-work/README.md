# port-work: Phase 0 reference for the browser port

Working folder for Phase 0 of `../BROWSER_PORT_PLAN.md`: a reference copy of MELTY BLOOD ReACT (English v2.0) running under Game Porting Toolkit Wine, driven by a probe DLL.

| Path | What |
|---|---|
| `prefix/` | Dedicated Wine prefix. Game in `drive_c/Games/MeltyBloodReACT`, base game in `drive_c/Games/MeltyBlood`, replays in `…/MeltyBloodReACT/replay/` |
| `run_reference.sh` | Launch the game with the probe (audio off; see the script for why) |
| `tools/mbprobe/` | Probe DLL source and build (`dinput8.dll`). Settings are documented at the top of `mbprobe.c` |
| `tools/gen_match_script.py` | Generates a scripted VS COM match; `--save` saves its replay to slot VS00 |
| `tools/play_twice.sh` | Plays replay slot VS00 twice with hashing, then compares the runs |
| `tools/compare_hashes.py` | Compares two `frames.log` files; `--states 0,1` compares distinct-state sequences, `--scenes 1` keeps battle frames only, `--per-piece` checks every hashed piece separately |
| `tools/diff_mem.py` | Byte-diffs two `dumpmem` files, naming player and offset |
| `scripts/` | Input scripts (`press`/`down`/`up`/`dump`/`dumpmem`/`exit`/`waitfor`); `play_replay_slotN.txt` plays the Nth saved replay |
| `replays/vs00_seed1/`, `vs01_seed2/`, `vs02_seed3/` | Replays #1–#3 (slots VS00–VS02): `.rpd` files, recording logs, playback runs |
| `shots/` | Screenshots from the runs |
| `analysis/` | Ghidra pseudocode export and full disassembly of the English v2.0 `mbr.exe` |
| `logs/` | Wine logs |

## Common commands
Rebuild the probe:
```bash
cd tools/mbprobe && i686-w64-mingw32-gcc -O2 -Wall -shared -o dinput8.dll mbprobe.c -Wl,--kill-at -static-libgcc
```
Play normally (the launcher and the sound warning are answered automatically):
```bash
./run_reference.sh
```
Record a scripted match, hashing while it records, and save it to a slot. Slots VS00–VS02 are taken by replays #1–#3; saving over an occupied slot is untested, so use `--slot 3` or higher:
```bash
python3 tools/gen_match_script.py scripts/vs_com_record4.txt --seed 4 --battle-frames 3600 --save --p1-right 2 --stage-ups 3 --slot 3 --battle-dumpmem 0x7bfeec:0x5380
```
```bash
MBPROBE_HASH=3 MBPROBE_HASH_RANGES="0x7bfeec:0x5380:0x100" MBPROBE_INPUT=scripts/vs_com_record4.txt ./run_reference.sh
```
Moving the P1 cursor 4 places right (`--p1-right 4`) broke the pick sequence in one test; 2 works.
Check that the replay plays back the same way twice (player structures, distinct-state sequences):
```bash
MBPROBE_HASH_RANGES="0x7bfeec:0x29c0,0x7c28ac:0x29c0,0x7c526c:0x29c0,0x7c7c2c:0x29c0" tools/play_twice.sh replays/vs00_seed1 players
```
```bash
python3 tools/compare_hashes.py --states 0,1 replays/vs00_seed1/playback_A_players/frames.log replays/vs00_seed1/playback_B_players/frames.log
```

Nothing here may be published: it contains the game, the English patch and derived analysis (plan §9).
