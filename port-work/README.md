# port-work — Wine Reference & Replay Oracle

Reference environment for running the original Windows `mbr.exe` (English v2.0) under Game Porting Toolkit Wine with a `dinput8.dll` instrumentation probe (`mbprobe`), used to validate the recompiler's graphics, sound, and frame-for-frame replay determinism.

Local-only folders (`prefix/`, `runs/`, `logs/`, `shots/`, `analysis/`) are excluded by `.gitignore` and must never be committed.

## Layout

| Path | Purpose |
|---|---|
| `run_reference.sh` | Launch the reference game under Wine with `mbprobe` loaded (auto-answers launcher dialogs). |
| `tools/mbprobe/mbprobe.c` | `dinput8.dll` hook DLL (scripted input, back-buffer dumps, per-frame memory hashing, FPU precision control). Options are documented at the top of `mbprobe.c`. |
| `tools/ref_run.sh` | Unattended single run with watchdog; copies probe output to a target run directory. |
| `tools/oracle_replay.sh`, `tools/archive_replay.sh` | Record a deterministic replay, verify 53-bit and 24-bit playback, and archive committable `.rpd`/logs into `replays/`. |
| `tools/gen_match_script.py` | Generate scripted VS COM / VS HUMAN match recording and playback scripts. |
| `tools/compare_hashes.py`, `classify_pieces.py`, `survey_dumps.py`, `build_stateset.py` | Compare `frames.log` hashes (`--segments all`), classify memory regions, and build the oracle state set. |
| `tools/stateset/` | Oracle state-set definition (`stateset.txt`) and derivation notes (`README.md`). |
| `tools/archive_reads.py`, `tools/trace_reads.sh` | Map `MBR_FILE_TRACE` logs to `.p` entries and verify reachable archive bytes. |
| `scripts/`, `replays/` | Input scripts and archived reference replay logs/comparisons (indexed in `PROGRESS-oracle.md`). |

## Common commands

Rebuild the probe DLL (requires `i686-w64-mingw32-gcc`):

```bash
cd tools/mbprobe && i686-w64-mingw32-gcc -O2 -Wall -Wno-format-truncation -shared -o dinput8.dll mbprobe.c -Wl,--kill-at -static-libgcc
```

Run interactively under Wine:

```bash
./run_reference.sh
```

Record and verify an oracle replay (slots `0`–`9`; deletes existing files in that slot):

```bash
tools/oracle_replay.sh vs09_example 9 --seed 21 --battle-frames 3600 --p1-moves DOWN --second-moves LEFT,UP --stage-ups 4
tools/archive_replay.sh vs09_example
# 24-bit Direct3D FPU precision recording:
REC_FPU=24 tools/oracle_replay.sh vs09_example 9 --seed 23
```

Compare two `frames.log` files (re-syncs across inserted frames):

```bash
python3 tools/compare_hashes.py --segments all --scenes 1 runA/frames.log runB/frames.log
python3 tools/compare_hashes.py --segments all --tier rp --stateset tools/stateset/stateset.txt --scenes 1 recording/frames.log play53/frames.log
```

## Key script & replay constraints

- **Worktrees:** Export `MBREF_HOME="/path/to/main/port-work"` to reuse the main checkout's `prefix/` and write runs to `$MBREF_HOME/runs/`.
- **Unsaved rounds (`replay/_N.rpd`):** Their presence adds an unlabelled first entry to the replay browser and shifts all slot indices; `oracle_replay.sh` refuses to run until they are removed.
- **Save list:** Shows `VS00`–`VS09` per page (`DOWN` stops at `VS09`) and overwrites occupied slots without confirmation.
- **Playback & KO timing:** Keys held during playback fast-forward it, and inputs during KO sequences end rounds early (use `--stop-at-ko` for oracle recordings). Win screens time out after ~1,800 frames.
- **Cross-run alignment:** Pair memory dumps by replay tick (`0x88babc:4`) and round index (`0xa47354:1`), not raw frame numbers.
