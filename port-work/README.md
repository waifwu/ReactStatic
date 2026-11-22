# port-work: Phase 0 reference for the browser port

Working folder for Phase 0 of `../BROWSER_PORT_PLAN.md`: a reference copy of MELTY BLOOD ReACT (English v2.0) running under Game Porting Toolkit Wine, driven by a probe DLL.

| Path | What |
|---|---|
| `prefix/` | Dedicated Wine prefix. Game in `drive_c/Games/MeltyBloodReACT`, base game in `drive_c/Games/MeltyBlood`, replays in `…/MeltyBloodReACT/replay/` |
| `run_reference.sh` | Launch the game with the probe (audio off; see the script for why) |
| `tools/mbprobe/` | Probe DLL source and build (`dinput8.dll`). Settings are documented at the top of `mbprobe.c` |
| `tools/gen_match_script.py` | Generates a scripted VS COM match; `--save` saves its replay to slot VS00 |
| `tools/play_twice.sh` | Plays replay slot VS00 twice with hashing, then compares the runs |
| `tools/compare_hashes.py` | Compares two `frames.log` files. `--segments 0,1` is the main check: frame-for-frame matching that re-syncs after inserted frames. `--states 0,1` compares distinct-state sequences, `--per-piece` checks every hashed piece separately, `--scenes 1` keeps battle frames only |
| `tools/diff_mem.py` | Byte-diffs two `dumpmem` files, naming player and offset |
| `tools/analyze_dumps.py` | Pairs a recording's and a playback's dumps and classifies each differing 16-bit field (constant shift = allocated ID; varying = real difference) |
| `scripts/` | Input scripts (`press`/`down`/`up`/`dump`/`dumpmem`/`exit`/`waitfor`); `play_replay_slotN.txt` plays the Nth saved replay |
| `replays/vs00_seed1/` … `vs04_seed5/` | Replays #1–#5 (slots VS00–VS04): `.rpd` files, recording logs, playback runs |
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
Record a scripted match, hashing while it records, save it to a slot, and write the matching playback script. Slots VS00–VS04 are taken by replays #1–#5; saving over an occupied slot is untested, so use `--slot 5` or higher:
```bash
python3 tools/gen_match_script.py scripts/vs_com_record6.txt --seed 6 --battle-frames 3600 --save --p1-right 2 --stage-ups 3 --slot 5 --battle-dumpmem 0x7bfeec:0x5380 --emit-playback scripts/play_replay_slot6.txt --playback-frames 7000
```
Run both with the player structures hashed and the allocated-ID fields masked:
```bash
export MBPROBE_HASH=3 MBPROBE_HASH_RANGES="0x7bfeec:0x29c0,0x7c28ac:0x29c0" MBPROBE_HASH_MASK="0x7c009e:2,0x7c01a2:0x2a,0x7c2a5e:2,0x7c2b62:0x2a"
```
```bash
MBPROBE_INPUT=scripts/vs_com_record6.txt ./run_reference.sh
```
Copy `prefix/drive_c/Games/MeltyBloodReACT/probe_out` aside, then run the playback the same way and compare:
```bash
MBPROBE_INPUT=scripts/play_replay_slot6.txt ./run_reference.sh
```
```bash
python3 tools/compare_hashes.py --segments 0,1 --scenes 1 recording/frames.log playback/frames.log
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
