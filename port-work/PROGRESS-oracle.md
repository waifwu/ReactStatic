# Phase 0 oracle: progress (ref-oracle session, 2026-11-23)

Scope: bring the Phase 0 reference oracle (plan §5 Phase 0) up to its acceptance bar. Everything here was measured under GPTK 1.1 Wine (wine-7.7) with audio disabled, using the main checkout's prefix through `MBREF_HOME`. Tool usage is in `README.md`, and the state-set evidence is in `tools/stateset/README.md`.

## Summary
- **Replays.** 13 replays are archived (5 earlier, 8 new); 11 of them (#3–#13) reproduce their recording frame for frame in the verified state, three of them over 3 rounds. #1 cannot be checked (its recording was not hashed). #2 fails (hashed without ID masks). Two of the new replays (#12, #13) were recorded at 24-bit precision.
- **State set.** The verified state set grows from the two player structures (21 KB) to **19 regions in 22 range lines, ~1.33 MB**:
  - all 4 actor slots;
  - 1,000 EFFECT and 5,000 EFFECT2 objects;
  - the RNG;
  - a per-actor history;
  - the sound-request table;
  - ten blocks of battle globals.

  Masks fall into three kinds: allocated IDs (strided, about 2,500 fields), volatile fields (timers, FPS, wall-clock fades) and mode-dependent fields. See `tools/stateset/`.
- **FPU.** x87 precision changes gameplay state. The game's damage formula (`FUN_0044fa50`) converts float products to integers with `_ftol`, and at 24-bit a hit can do one point more damage than at 53-bit (1,260 vs 1,259 in replay #7). Every 53-bit-recorded replay tested so far **desyncs** when played back at 24-bit: #5, #6 and #7–#11 diverge 286–1,040 battle frames in. Replays recorded at 24-bit: #12 and #13 play back identically at 24-bit (4,921/4,924 and 12,861/12,872 frames) and desync at 53-bit.
- **Inserted frames, explained.** There are two different mechanisms:
  - The round-intro fade advances by wall-clock time (QPC, 16 ms steps), not by frames. Its length in frames therefore varies with timing, even between two playbacks. This produces the 1–2 inserted frames after a round's first ~44 frames.
  - After a KO, the round end waits on a countdown that **any live key press skips**. The recording's inputs skip it, but nobody presses during a playback, so the playback shows the full KO sequence. This produces the ~95–180 frames at round changes.
- **Audio.** Options are listed below. Nothing was downloaded or installed.

## 1. Replays

Counts are matched battle frames / recording battle frames, from `compare_hashes.py --segments`. "53"/"24" is the FPU precision. **Bold** marks recording-vs-playback at the recording's own precision, the determinism check. Result files are in each folder (`compare*.txt`).

| # | Folder (slot) | Mode, matchup, stage | Rounds | Hash set while recording | Recording vs playback, same precision | Recording vs playback, other precision |
|---|---|---|---|---|---|---|
| 1 | `vs00_seed1` (VS00) | COM, Arcueid vs Sion; stage unknown (old menu bug) | 2 | none | **not verifiable**: the recording was not hashed. Playback A vs B: 7,239/7,250 | – |
| 2 | `vs01_seed2` (VS01) | COM, Mech-Hisui vs Akiha; stage unknown (menu bug) | 2 | P1–P4 raw | **0/5,383, failure**: hashed without the ID masks, so every frame differs in the ID fields. The recording's battle is also 130 frames shorter (KO skipped). Playback A vs B: 7,269/7,270 | – |
| 3 | `vs02_seed3` (VS02) | COM, Mech-Hisui vs Ciel | 2 | P1+P2, 84 × 256 B | **4,471/4,472** (80 pieces without the ID pieces) | – |
| 4 | `vs03_seed4` (VS03) | COM, Mech-Hisui vs Ciel | 2 | P1+P2, 84 × 256 B | **2,351/4,358**. The archived playback stops after 2,461 battle frames; every covered frame but the round transition matches | – |
| 5 | `vs04_seed5` (VS04) | COM, Mech-Hisui vs Ciel | 2 | P1+P2, ID-masked | **4,533/4,534** | 24: 1,177/4,534 (desync at 759) |
| 6 | `vs05_seed6_rescued` (VS05) | COM, Arcueid vs Warcueid, Tohno Mansion – Endless Battle Waltz | 2 | P1+P2, ID-masked, + page survey | **4,673/4,674** (playbacks A and B) | 24: 630/4,674 (desync at 391) |
| 7 | `vs06_com_seed7` (VS06) | COM, Akiha vs Len, Tohno Mansion – Shredded Earth | 2 | state set v1 (44 pieces) + page survey | **6,089/6,091** on 37 pieces (7 v1 pieces needed later fixes); all 44: 0 | 24: 306/6,091 (desync at 308) |
| 8 | `vs07_human3_ko_seed8` (VS07) | HUMAN (both scripted; P1 / P2 / both per round, inputs stop at KO), Shiki vs Hisui, Millennium Castle | **3** | v3 (121 pieces) | **11,436/11,439** (all pieces, `--tier rp`) | 24: 1,039/11,439 (desync at 1,040) |
| 9 | `vs08_human_both_seed9` (VS08) | HUMAN, both random every round, Ciel vs Warcueid, School Building – Front – Day | 2 | v3 | **9,608/9,613** (v4 tags) | 24: 387/9,613 |
| 10 | `vs09_com_seed10` (VS09, since overwritten; files archived) | COM, Kohaku vs Akiha, Bloodstained Back Alley | 2 | v3 | **4,917/4,920** | 24: 285/4,920 |
| 11 | `vs10_human3_seed11` (saved into VS09 by the slot mix-up) | HUMAN, P2 / P1 / both, Hisui & Kohaku vs Shiki, Intersection – Day | **3** | v3 | All pieces: 0. **9,021/9,027** without 4 constant config/pointer pieces (v5 masks the likely fields; not re-verified on this matchup) and actor slot 3 (the tag partner, which differs after round changes; the KO skip is the likely cause, see §4) | 24: 820/9,027 |
| 12 | `vs11_com_fpu24_seed12` (saved into VS09) | COM, **recorded at 24-bit**, Sion vs Akiha Vermillion, Back Alley | 2 | v3 | 24: all pieces 0/4,924. **4,921/4,924** without the config piece `0x789cf0` (v5 masks the likely fields; not re-verified on this matchup) | 53: 426/4,924 (desync at 427) |
| 13 | `vs12_human3_fpu24_seed13` (VS09) | HUMAN, **recorded at 24-bit**, P1 / P2 / both, inputs stop at KO; Warcueid vs Mech-Hisui, Kingdom in the Depths of the Earth | **3** | v5 | 24: **12,861/12,872** (all v5 pieces, `--tier rp`, no exclusions) | 53: 1,568/12,872 (desync at 1,569) |

**Tally.** 11 replays reproduce their recording frame for frame in their verified state, apart from battle frame 0 and round-transition frames: #3–#13. #4's playback is truncated, and #7, #11 and #12 have documented piece exclusions. #1 cannot be checked. #2 fails: it was hashed before the ID masks existed.

**Problems found while doing this, and their fixes.**
- **#6's save.** The win screen timed out before the scripted save. The round temporaries were renamed to `vs05_*.rpd` and the replay plays from there. The generator now guards the battle timeline with the scene byte.
- **Load list shifted by temporaries.** The first #6 playback picked VS04, because unsaved temporaries are listed first. `oracle_replay.sh` now refuses to run while they exist.
- **No round timer.** The first #8 attempt ran over 7,000 frames with no KO and was killed: VS HUMAN here has no timer, and P2's scripted walk went away from P1. Its round-1 dumps fed the byte survey. The generator now walks P2 toward P1, starts each round's inputs at the fight phase, and can stop inputs at the KO.
- **Save list pages.** The save list shows 10 slots per page and DOWN does not turn the page. #11 and #12, meant for VS10/VS11, were both saved into VS09; their files were copied out and renamed. #13 uses VS09 deliberately.

How each new replay was made:
1. `tools/oracle_replay.sh NAME SLOT …` records by script, hashing state set v1 (#7) or v3 (#8 on) while recording.
2. It checks the replay landed in its slot.
3. It plays the replay back at 53-bit and at 24-bit precision.
4. It compares each playback with the recording using `compare_hashes.py --segments all --tier rp`.

`tools/archive_replay.sh` copies the `.rpd` files, scripts, gzipped `frames.log` files and `compare_*.txt` into `replays/NAME/`.

**Overwriting an occupied slot:** **It works, without a confirmation prompt.** #11's save landed on the occupied VS09 because of the page limit above, and replaced #10's files with a 3-round replay; the game went straight back to character select. Use VS00–VS09 only, or turn the page first (the key for that was not explored). Replay files can also be renamed into any slot (#6, #11, #12). #6–#9 went to VS05–VS08; #10–#13 all ended in VS09, and every replay's files are archived in its folder.

## 2. State set

`tools/stateset/stateset.txt` (v6) is read by the probe through `MBPROBE_STATESET`, and the port's hasher can read it the same way. The method, a table of every range with its evidence, and the list of what is left out and why are in `tools/stateset/README.md`. Its key findings:
- **Actor layout.**
  - The actor slots start at `0x7bfee8`; the plan's `0x7bfeec` is 4 bytes in.
  - The EFFECT objects (`0x7cae18`, 1,000 × 0x2f4) use the same actor layout. Their ID list at +0x2ba differs between recording and playback by one constant per run, exactly like the players'.
  - The per-actor history at `0x9da368` (4 × 120 × 0x34, `FUN_00440fd0`) copies those IDs.
- **RNG.** It is the CRT `rand()` state at `0x487714`. `FUN_00445b70` reseeds it from the replay header at every round start. The state is unseeded at battle frame 0 of a match, so that one frame never matches.
- **Draw lists in `.data`.** These are render output and are excluded:
  - POLY_GT4 at `0x699930` (6,000 × 0xa4);
  - LINE_G at `0x78e900` (3,500 × 0x38);
  - POLY_GT3 at `0x929f18` (1,000 × 0x5c);
  - SPR_X at `0x883878` (500 × 0x40).

  They are the "volatile" pages around `0x699000`–`0x6ac000` that differed between runs in the plan's notes.
- **Explaining the earlier unknown pages.** `0x7be000` is real state (globals C, including game mode `0x7be6a0`). `0x7ca000`–`0x7cd000` is the start of the EFFECT array plus globals D, also real state. Pages `0x48a000`–`0x490000` are the stage background animation (`FUN_00402d50`), which differs between playbacks and is excluded.
- **Two comparison tiers.**
  - Playback vs playback is the Phase 6 gate and uses every piece.
  - Recording vs playback leaves out pieces tagged `[pp]`:
    - the history: it shifts on every tick, and the playback's extra KO-sequence ticks keep it different for ~120 ticks after a round change;
    - from v4, the frame-counting piece `0xa47390` and the round-end flags piece `0xa4a500`, which after a skipped KO sequence stay different for the rest of the match.

    Between two playbacks all three are deterministic.
- **Volatile fields that are not obvious.**
  - The frame counters `0x78b5fc` and `0x9e0d90` count the wall-clock fade frames.
  - The fade progress `0x9e2ed8` itself advances by wall-clock time.

  All three differ between two playbacks of the same replay, so they are masked.
- **Verification.**
  - #7 was recorded with v1, before the round-2 counters, the font-handle width and the fade were understood. On its 37 v1 pieces without those, it matches **6,089 of 6,091** battle frames.
  - Version 4 (the same pieces and masks as v3) verifies on **#8 (3 rounds), #9 and #10**: 11,436/11,439, 9,608/9,613 and 4,917/4,920 frames on every piece outside the `[pp]` tier. The unmatched frames are battle frame 0, the round-transition frames and the last frames at match end.
  - #11 and #12 showed four kinds of field that need masks: font handles, a heap pointer, a render float, and per-player config/input bytes. v5 masks them. Adding masks can only turn mismatches into matches, so v5 holds on #8–#10 as well.
  - v5 is verified directly on **#13** (24-bit, 3 rounds): **12,861/12,872**, with no exclusions.
  - **Playback vs playback (the Phase 6 tier, every piece including `[pp]`):** #8 was played back three times at 53-bit with the full set.
    - Every piece except one, `[pp]` pieces included, matches frame for frame between all three: **11,441/11,442** for `play53` vs `play53c`, and **11,439/11,440** for `play53b` vs `play53c`. The one unmatched frame is battle frame 0.
    - The runs were hashed with v3/v4/v5, so the five pieces whose masks changed in v5 are left out of these counts.
    - The exception is piece `0x7be6a0`–`0x7beaa0` (globals C). It takes one of a few values, constant for the whole match, and the value is not tied to the replay: the same value appears in runs of #8, #9, #10, #12 and #13.
    - Byte diffs of tick-paired dumps from runs with different values show **only** `0x7be6c1` differs. The dword at `0x7be6c0` is a heap pointer (`0x0254ee18`, `0x0254ed68`, `0x0254ede8`).
    - Up to v5 only its low byte was masked, because the first surveys only saw that byte change. **v6 masks the whole dword.** With that piece left out, all three playbacks match on every other piece. (A first guess, that the variant followed when the Wine window lost keyboard focus, was checked against all 30 runs and is wrong.)
- **Which hash version each archived log uses.** A port hasher reading the current `stateset.txt` (v6) is comparable with these logs only on pieces whose masks did not change:

  | Logs | Hashed with | Pieces that differ from v6 |
  |---|---|---|
  | #13 (`recording`, `play24`, `play53`) | v5 | `0x7be6a0` |
  | #8 `play53c` | v5 | `0x7be6a0` |
  | #8–#12, all other runs | v3 (≡ v4) | `0x7be6a0`, `0x789cf0`, `0x883738`, `0x883758`, `0x9e0ce8`, `0xa47330` |
  | #7 | v1 (44 coarser pieces) | not piece-compatible |
  | #1–#6 | P1/P2 slots only (or 256-byte pieces) | not piece-compatible |

  Use `compare_hashes.py --drop` with the listed pieces, or regenerate the logs (next steps).
- **Not covered.**
  - Heap state is outside the oracle: the probe only hashes the exe image.
  - Regions that stayed static in every match surveyed have no evidence either way: unused EFFECT slots, partner slots 3–4, the 0xc4-entry object array at `0x952388`.

## 3. FPU precision (Direct3D 7 behaviour)

**Probe option.**
- `MBPROBE_FPU_PC=24` wraps `DirectDrawCreateEx`'s IDirect3D7 (vtable copy, slot 4). Right after each successful `CreateDevice` it sets the creating thread's control word to 24-bit, round-to-nearest, keeping the exception masks: `027f` → `007f`.
- At every frame boundary it checks the word and sets it again if anything changed it.
- **Measured.**
  - The game creates the device twice, at about 1.6 s and 2.6 s after start, both on the main thread.
  - Wine's per-call save and restore in ddraw then keeps `007f`.
  - In every 24-bit run the `fpu_cw` column reads `007f` on all frames, and the re-force count is **0**.
- The CRT's math helpers (`0x46bc65`, used when the word is not `0x27f`) keep the caller's precision and only reset rounding and the exception masks. 24-bit therefore applies to libm too.
- Windows' behaviour itself is **modelled, not measured**: no Windows machine or Windows-recorded replay was available.

**Q1. Do replays recorded at 53-bit play back identically at 24-bit?** **No.**

| Replay | Recording vs 53-bit playback | Recording vs 24-bit playback |
|---|---|---|
| #5 (VS04) | 4,533 / 4,534 | 1,177 / 4,534. Diverges 759 battle frames in; matches again for ~400 frames after the round-2 reset, then diverges again |
| #6 (VS05) | 4,673 / 4,674 | 630 / 4,674. Diverges 391 battle frames in |
| #7 (VS06) | 6,089 / 6,091 | 306 / 6,091. Diverges 308 battle frames in |
| #8 (VS07) | 11,436 / 11,439 | 1,039 / 11,439. Diverges 1,040 battle frames in |
| #9 (VS08) | 9,608 / 9,613 | 387 / 9,613 |
| #10 (VS09) | 4,917 / 4,920 | 285 / 4,920 |
| #11 | 9,021 / 9,027 (5 pieces left out, see §1) | 820 / 9,027 |

(Counts are matched battle frames. #5 and #6 use the masked P1/P2 slots; #7 uses its 37 v1 pieces.)

**Q2. Do replays recorded at 24-bit play back identically at 24-bit?** **Yes**, measured on two replays recorded with `REC_FPU=24` (`MBPROBE_FPU_PC=24` during recording):
- **#12** (VS COM, 2 rounds): **4,921/4,924** at 24-bit, with one constant config piece left out (masked from v5). At 53-bit only 426/4,924 match; it diverges 427 frames in.
- **#13** (VS HUMAN, 3 rounds, recorded with v5): **12,861/12,872** at 24-bit on every piece. At 53-bit, 1,568/12,872.

So the replay mechanism is exactly as deterministic at 24-bit as at 53-bit, as long as the playback uses the recording's precision.

**Q3. Does gameplay state differ between the two modes for the same inputs?**

**Yes.** Replay #7 was played at 53-bit and at 24-bit, with whole-`.data` dumps paired by replay tick (`0x88babc`):
- **Up to tick 262 the two runs are identical** apart from the volatile and ID masks.
- **At tick 263** a P2 hit costs P1 **1,259 HP at 53-bit and 1,260 at 24-bit**:
  - P1 health at actor +0x58 (`0x7bff40`) goes 11,000 → 9,741 vs 9,740;
  - P2's damage-dealt stats at `0x6996e0`/`0x699700` read 1,259 vs 1,260.
- The difference persists. The P1 slot, globals C (`0x7be786`) and the per-player stats keep differing.

The damage comes from `FUN_0044fa50` (called from the hit handler `FUN_0044c890`). It chains float multiplications (health-threshold scaling against `0x789df4`, a per-character float table at `*(actor+0x2e0)+0x300`) and truncates with `_ftol`, so a product that lands near an integer rounds differently at 24 and 53 bits. As a positive control, the render pages (vertex array `0x55e000`–`0x56a000`) differ on every frame between the two modes, so the setting does reach the code.

**What this decides.**
- The port must model x87 precision control exactly, at least for multiplications that feed `_ftol`. 24-bit and 53-bit give different matches.
- If the target is "the game as it runs on Windows", the port should run gameplay at **24-bit** after `CreateDevice`, and the oracle must be run with `MBPROBE_FPU_PC=24`.
  - Replays recorded under Wine's default 53-bit (#1–#11) are only valid oracles for a 53-bit port. Their 24-bit playbacks are not valid for either mode, because they desync.
  - Replays #12–#13 (recorded at 24-bit) are the Windows-faithful oracles. #1–#11 are 53-bit oracles.
- **Limits.**
  - The Windows assumption (D3D7 sets single precision without `DDSCL_FPUPRESERVE` and keeps it) rests on documentation and Wine's code, not on a Windows run. One run on a Windows PC, or one replay recorded there, would settle it. Play it here at 24-bit and 53-bit and see which matches.
  - Only the main thread is forced. Loader threads run at 53-bit; they don't run gameplay.

## 4. Inserted frames (why playback differs in length)

The probe's watch columns now show four values: replay tick `0x88babc` (advances only while `0x9e0d94 != 0`), round index `0xa47354`, battle phase `0x9e0d94` and the pause flag `0x952238`. With them, the inserted frames come down to two mechanisms.

1. **Round-intro fade: 1–2 frames normally, up to ~30 after a stall; also between two playbacks.**
   - Battle phase 0 (`FUN_0044dc40` case 0) raises `0x9e2ed8` by `FUN_00437250(0x10) * 12` per frame until it reaches 0x200.
   - `FUN_00437250` returns the number of elapsed 16 ms periods from QueryPerformanceCounter (`FUN_00412ba0`, stamp `0x789dcc`).
   - The fade therefore lasts a variable number of frames: 45 or 46 at 60 fps, fewer after a stall (as few as 18 under heavy machine load). Many dumps during the fade shortened it by several frames.
   - The tick counter doesn't advance in phase 0, so the tick stays a reliable game-moment key.
   - **For the port:** if the HLE clock differs from Wine's, these frame counts differ. That is harmless for state, but `--segments` reports it as inserted frames.
2. **KO sequence: ~95–180 frames at round changes, recording vs playback only.**
   - After a KO, the round-end code (the function that calls `FUN_00454400`) waits while the countdown `0x699848` runs (set to 0x50).
   - It reads **live** input through `FUN_00438b60`, and any button press ends the wait and the round at once.
   - In the recordings, the scripted (or human) presses skip the sequence. The round file then holds only the ticks up to there: #7's round 1 header +0x0C = 0x0d48 = 3,400 ticks, and the recording's round 2 starts after tick 3,399.
   - In playback nobody presses, so the round runs on to tick 3,517: 118 extra frames.
   - The prediction was tested by #8 and #13, recorded with `--stop-at-ko` (no input once a KO starts): **confirmed**.
     - In #8, round 1 ends at replay tick 2,852 and round 2 at tick 4,256, in both the recording and the playback. #13's round 1 ends at tick 2,932 in both.
     - At those round changes the frame offset changes only through the fade:
       - 0–2 frames in #8;
       - 26 frames in #13, whose round-2 fade took 44 frames in the recording but 18 in the playback after a stall on the heavily loaded machine.
     - For comparison, the KO-skipped replays #6, #7, #9 and #10 add 97–180 frames at each round change.

   Skipping the KO sequence probably has a second effect. In #11 (Hisui & Kohaku, a two-character team, KO skipped), the partner's actor slot differs from the start of each later round. P1, P2, the EFFECTs and the RNG still matched. The KO skip is the likely cause (the inference has not been tested with `--stop-at-ko` on that matchup), so **oracle replays should be recorded with `--stop-at-ko`**.

   Related: a held key during playback also fast-forwards it (`FUN_00454820`), so oracle playbacks must not press anything.

The one unmatched frame at each round change is the transition frame itself: the round index is already advanced but the actors are not yet reset. Matching resumes on the next frame. It differs even without a KO skip (#8, #13), for reasons not investigated.

## 5. Audio

**Facts.**
- GPTK 1.1 asserts in its 32-on-64 memory manager when the CoreAudio driver starts its native thread (plan Phase 0). `winecoreaudio.drv` is the only audio driver in this build: there is no null or ALSA driver to fall back on.
- With the driver disabled, `DirectSoundCreate8` fails. The game then skips its whole sound path: no BGM streaming threads, no DirectSound buffers.

**Options.** None were installed or downloaded.
1. **A newer Wine with the new WoW64 mode**, such as Gcenx's [`macOS_Wine_builds`](https://github.com/Gcenx/macOS_Wine_builds/releases) (wine-devel/staging 10.x–11.x, built with `--enable-archs=i386,x86_64 --with-coreaudio`). 32-bit code then runs inside 64-bit Unix processes with no 32-bit Unix side. That is exactly the layer that crashes here, so CoreAudio should work. The `gcenx/wine` tap is already tapped on this Mac. **Cost:** a new prefix, and re-verifying that the game, the probe and determinism behave the same; FPU behaviour is to be re-checked. **Recommended first.**
2. **CrossOver** (commercial, [CodeWeavers](https://www.codeweavers.com/crossover)). It runs 32-bit Windows games on Apple Silicon and has a free trial. Its audio with this game is not tested here. **Cost:** licence; closed packaging around open Wine.
3. **Game Porting Toolkit 2.x/3.x** (Apple, based on newer CrossOver sources). It may not have the 1.1 bug. Not tested.
4. **No new Wine: a probe-side DirectSound.** Write a stand-in `dsound.dll`, built like the `dinput8.dll` probe. It would implement a null device (buffers, Lock/Unlock, Play, play cursor advancing with time, `IDirectSoundNotify` events) and write the mixed PCM to WAV. The game would take its real sound path, and the reference gains an **audio oracle** that needs no speakers. That is also the logic the port's DSound HLE needs (plan Phase 4). **Cost:** about a day.
5. **A Windows PC.** This also settles the FPU question.

The build options and release list come from the Gcenx release pages ([releases](https://github.com/Gcenx/macOS_Wine_builds/releases), [ecosyste.ms summary](https://awesome.ecosyste.ms/projects/github.com%2FGcenx%2FmacOS_Wine_builds)). Nothing was found that documents this exact GPTK 1.1 `alloc_pages_vprot` crash.

**Two notes for the plan.**
- The current reference runs **without** the sound code. If any sound code calls `rand()` (wrapper `0x45d060`, 280 callers), the port with audio and the silent reference could consume random numbers differently. Not checked yet. Options 1 and 4 remove the doubt.
- The sound-request table `0xa4cd00` is in the state set and matches in every comparison, so sound *requests* are already verified.

## 6. Corrections to the plan

| Plan text | Finding |
|---|---|
| §2.6a: the win screen "times out back to character select … within about 8,500 frames" | About **1,800 frames** after it appears. Replay #6 lost its scripted save that way |
| Phase 0: "P1 at `0x7bfeec` + i×0x29c0" | The actor slots start at **`0x7bfee8`**: the game's loops start there and end at `0x7ca5e8` |
| §2.6a: `+0x0C` "plausibly the round length in frames [A]" | It is the round length in **replay ticks** (`0x88babc`), not frames. #7 round 1: 0x0d48 = 3,400 |
| Phase 0: inserted frames "probably loading or waiting that only happens in playback [A]" | Two mechanisms, neither of them loading (section 4). The intro one also happens between two playbacks |
| §8 FPU risk "[A]" | Precision demonstrably changes gameplay (damage); every 53-bit replay tested desyncs at 24-bit. Windows' own mode is still an assumption |
| Phase 6 accept: "unmatched frames allowed only at pauses where even two reference runs differ (round intros, round changes, loading)" | Two reference playbacks differ only at intro fades (wall-clock). Round-change differences are recording-vs-playback only. A port playback should match the reference playback at round changes |
| §2.1 (limiter = one frame) | When `FUN_004438e0` returns 0, the main loop skips the limiter *and* the render (`0x883740`). In battle that is a float accumulator against `speed*0.025+1.0` (speed = `FUN_00436f90(1)`); at speed 0 every tick is presented. Per-frame hashing at the limiter misses ticks if the game-speed setting is non-zero |
| Phase 0 "the game itself doesn't reset" the FPU word | Correct, but note `CreateDevice` runs **twice** at start-up. On Windows the first call already switches the thread |
| README: "saving over an occupied slot is untested" | It works and asks nothing. The save list shows 10 slots per page; DOWN stops at VS09 |

## 7. What was not done / limits
- Only the main thread's FPU is forced, and Windows' real mode is not measured (section 3).
- Coverage.
  - Characters: Arcueid, Warcueid, Mech-Hisui, Ciel, Sion, Akiha, Akiha Vermillion, Len, Shiki Tohno, Hisui, Kohaku, Hisui & Kohaku.
  - Stages: 9 (both Tohno Mansion stages, Millennium Castle, School Building – Front – Day, Bloodstained Back Alley, Back Alley, Intersection – Day, Kingdom in the Depths of the Earth, Intersection – Night in a test).
  - Not covered: every character, joysticks, and the arcade and story modes.
- The 24-bit oracle set is two replays. Phase 6 needs more of them if the port targets 24-bit.
- The state set covers `.data` only, not the heap.
- **v6 has not been run end to end.** It only widens one mask (the `0x7be6c0` pointer), which can only turn mismatches into matches. Its evidence is the byte diffs above, not a fresh recording.
- **Archived logs use the hash set of their time.** They are comparable with a v6 hasher only on the pieces whose masks did not change; see the table "Which hash version each archived log uses" in section 2.
- The four mode-dependent pieces seen in #11/#12 were masked from their likely fields (v5), but only #13 re-verifies v5 on a new recording.
- The masks for a few mode-dependent bytes are named only roughly, as "differs recording vs playback, constant in battle".
- No `.rpd` from a real Windows machine was available.
- The Boxedwine spike was not touched (out of scope here).

## 8. Next steps
1. Decide the target precision. If Windows-faithful, record the Phase 6 replay set at 24-bit (`REC_FPU=24 tools/oracle_replay.sh …`). One Windows run settles the assumption.
2. The lifter must model the precision-control bits for `fmul`/`fadd`/`fdiv` feeding `_ftol` (lifter-tests already covers PC24/PC53 cases), and `FUN_0044fa50` is a good regression target.
3. Give the port a deterministic HLE clock for `FUN_00412ba0`. Then intro fades match the reference's frame counts, or `--segments` absorbs them, as it does for two reference playbacks.
4. Audio: try option 4 (probe DSound with PCM capture) or option 1 (new WoW64 Wine), with the user's go-ahead for any download.
5. Re-run the playbacks of #8–#13 with v6 to get a uniform v6 reference set for Phase 6. That is one `ref_run.sh` per replay and precision, with each replay's files renamed into a slot from 0–9.
6. Grow the state set to the heap if gameplay keeps state there. Check by hashing allocations through a `HeapAlloc` hook.
