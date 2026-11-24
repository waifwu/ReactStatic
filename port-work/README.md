# port-work: Phase 0 reference for the browser port

This is the working folder for Phase 0 of `../BROWSER_PORT_PLAN.md`. It holds a reference copy of MELTY BLOOD ReACT (English v2.0) that runs under Game Porting Toolkit Wine and is driven by a probe DLL. The state of the oracle and its measured results are in `PROGRESS-oracle.md`.

| Path | What |
|---|---|
| `prefix/` | Dedicated Wine prefix. The game is in `drive_c/Games/MeltyBloodReACT`, the base game in `drive_c/Games/MeltyBlood`, replays in `…/MeltyBloodReACT/replay/`. It exists only in the main checkout |
| `runs/` | Output of `tools/ref_run.sh` and `tools/oracle_replay.sh`: logs, page surveys, memory dumps. Local only, never committed |
| `run_reference.sh` | Launches the game with the probe, audio off (the script says why) |
| `tools/mbprobe/` | Probe DLL source and build (`dinput8.dll`). The settings are documented at the top of `mbprobe.c` |
| `tools/ref_run.sh` | One unattended run with a watchdog. It copies `probe_out` to an output folder and refuses to start while a `wineserver` is running |
| `tools/oracle_replay.sh` | Records one oracle replay and verifies it: record, check the slot, play back at 53-bit and at 24-bit, compare with `--segments` |
| `tools/archive_replay.sh` | Copies the committable part of a run (`.rpd`, scripts, `frames.log.gz`, comparisons) into `replays/NAME/` |
| `tools/gen_match_script.py` | Generates a recorded VS COM or VS HUMAN match: character and stage picks, seeded inputs, a per-round plan, dumps, the save, and the matching playback script |
| `tools/compare_hashes.py` | Compares two `frames.log` files (`.gz` too). The main check is `--segments all`: frame-for-frame matching that re-syncs after inserted frames. `--tier rp --stateset FILE` leaves out pieces tagged `[pp]`. `--map` converts frame numbers between the runs. `--states` / `--per-piece` are the older checks |
| `tools/classify_pieces.py` | Classes every hashed piece of two runs (static / match / mostly / differs) after aligning them on the player pieces. `--by-index` is the control for two *different* replays |
| `tools/survey_dumps.py` | Byte-level survey of paired whole-`.data` dumps: what changes, what differs, constant-delta (ID) test, nearest Ghidra symbol |
| `tools/build_stateset.py` | Drafts state-set ranges and masks from surveys |
| `tools/stateset/` | **The oracle state set** (`stateset.txt`) and its evidence (`README.md`) |
| `tools/archive_reads.py` | Which `.p` entries the game can ever read (its archive search order, statically) and which a set of runs did read, from `MBR_FILE_TRACE` traces of the recompiled build |
| `tools/trace_reads.sh` | Runs the recompiled build once per input script (plus an idle run), sound on, with a file-access trace each, for `archive_reads.py` |
| `tools/play_twice.sh`, `diff_mem.py`, `analyze_dumps.py` | Earlier tools: two playbacks of a slot, byte diff of two dumps, recording/playback ID analysis |
| `scripts/` | Input scripts (`press`/`down`/`up`/`dump`/`dumpmem`/`waitfor`/`guard`/`exit`). `scripts/oracle/` holds the generated record and playback scripts of the oracle replays |
| `replays/` | Archived replays: `.rpd` files, recording and playback logs, `compare_*.txt` results (index in `PROGRESS-oracle.md`) |
| `shots/` | Screenshots from earlier runs (local) |
| `analysis/` | Ghidra pseudocode export and full disassembly of the English v2.0 `mbr.exe` (local) |
| `logs/` | Wine logs (local) |

## Running from a git worktree
A worktree has no `prefix/`, `analysis/` or `logs/`. Point the scripts at the main checkout's `port-work`:
```bash
export MBREF_HOME="/path/to/main/checkout/port-work"
```
`run_reference.sh`, `ref_run.sh`, `oracle_replay.sh` and `archive_replay.sh` then use that prefix and write runs to `$MBREF_HOME/runs/`. Scripts, the state set and the probe DLL still come from the worktree, and `run_reference.sh` installs the worktree's `dinput8.dll` into the game folder on every run.

## Common commands
Rebuild the probe:
```bash
cd tools/mbprobe && i686-w64-mingw32-gcc -O2 -Wall -Wno-format-truncation -shared -o dinput8.dll mbprobe.c -Wl,--kill-at -static-libgcc
```
Play normally. The launcher and the sound warning are answered automatically:
```bash
./run_reference.sh
```
Record a new oracle replay into slot 9 and verify it. The run hashes the state set while recording, then plays the replay back at 53-bit and at 24-bit and compares each playback with the recording. This takes about 10 minutes:
```bash
tools/oracle_replay.sh vs09_example 9 --seed 21 --battle-frames 3600 --p1-moves DOWN --second-moves LEFT,UP --stage-ups 4
```
```bash
tools/archive_replay.sh vs09_example
```
Slots must be 0–9, because the save list's DOWN stops at VS09. `oracle_replay.sh` **deletes the target slot's files first**, so archive whatever is there before reusing a slot. Any archived replay can be put back into a free slot by copying its files under the name `vsNN_R.rpd`.
The same for a 3-round VS HUMAN match. P1 plays alone in round 1, P2 alone in round 2, both in round 3, and inputs stop at each KO. Use `--stop-at-ko` for oracle replays (see the menu facts below):
```bash
tools/oracle_replay.sh vs09_example 9 --mode human --rounds p1,p2,both --stop-at-ko --seed 22 --second-moves LEFT
```
Record at 24-bit precision (Direct3D 7 behaviour on Windows) instead of Wine's 53-bit:
```bash
REC_FPU=24 tools/oracle_replay.sh vs09_example 9 --seed 23
```
Compare two playbacks of the same replay on every state-set piece. This is the Phase 6 gate:
```bash
python3 tools/compare_hashes.py --segments all --scenes 1 runA/frames.log runB/frames.log
```
Compare a recording with its playback, leaving out the `[pp]` pieces:
```bash
python3 tools/compare_hashes.py --segments all --tier rp --stateset tools/stateset/stateset.txt --scenes 1 recording/frames.log play53/frames.log
```
Run a page survey: all of `.data` hashed in 4 KB pages into `pages.log`, then each page classified:
```bash
MBPROBE_PAGES=0x1000 MBPROBE_HASH=3 MBPROBE_STATESET=tools/stateset/stateset.txt MBPROBE_INPUT=scripts/oracle/play_slot05.txt tools/ref_run.sh "$MBREF_HOME/runs/example"
```
```bash
python3 tools/classify_pieces.py runA/pages.log runB/pages.log --ref 0x7c0000,0x7c1000,0x7c3000,0x7c4000
```

## Menu and replay facts the scripts rely on
- **Character select.** In VS COM, P1 confirms its character, then its mode (PC/AC). P1's keys then move the CPU's cursor, and P1 confirms the CPU character. In VS HUMAN, P2 picks with its own keys (T/G/F/H move, Z confirms). Stage select starts on Random. UP×1 is Church and UP×2 is Intersection – Night.
- **Win screen.** It times out back to character select about **1,800 frames** after it appears. Earlier notes said ~8,500, which is wrong. That is why the generator guards the battle timeline with the scene byte, so that late dumps cannot delay the save.
- **Unsaved round files.** While unsaved round files (`replay/_N.rpd`) exist, the load browser lists them as an extra, unlabelled **first** entry, which shifts every slot down by one. `oracle_replay.sh` refuses to run while they exist.
- **Save list.** It shows VS00–VS09 per page (10 pages), and DOWN stops at VS09 without turning the page. Saving over an occupied slot replaces it **without a confirmation prompt** (#11 replaced #10 that way).
- **Rescuing a match.** If a save fails, the temporaries can be renamed to `vsNN_R.rpd`, and they then play back from that slot (replay #6 was saved this way).
- **No round timer in VS HUMAN.** In these settings a round only ends by KO. Do not leave both sides idle.
- **Playback reads live input.** A key held during playback fast-forwards the replay (`FUN_00454820`), and a press after a KO skips the KO sequence. Scripted playbacks press nothing after the replay starts.
- **KO skips in recordings.** A press during a recording's KO sequence ends the round early, so playback shows ~100–180 extra frames at that round change. With a tag team it can also leave the partner's state different in later rounds. Record oracle replays with `--stop-at-ko`.
- **Replay tick.** `0x88babc` (replay tick) and `0xa47354` (round index) identify a game moment across runs. Frame numbers do not, because the round-intro fade runs on the wall clock. Pair dumps by tick (`waitfor 0x88babc:4 N`, `survey_dumps.py --by-tick`).

Nothing here may be published: it contains the game, the English patch and derived analysis (plan §9).
