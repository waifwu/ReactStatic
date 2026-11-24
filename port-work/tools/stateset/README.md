# Oracle state set

`stateset.txt` is the set of game memory the Phase 0 oracle hashes every frame, and that the port must reproduce frame for frame (plan §5, Phase 6). The probe reads it with `MBPROBE_STATESET=tools/stateset/stateset.txt`. The port's hasher should read the same file and hash the same pieces the same way (`hash_words` in `tools/mbprobe/mbprobe.c`, masks zeroed in a copy).

Version 7 covers about 1.33 MB of `.data`: 19 regions in 22 range lines (121 hashed pieces, one `frames.log` column each), with 36 mask lines,. Strided masks cover about 2,500 ID fields.

Small blocks whose differences were not yet localized are split into 16- or 32-byte pieces, so that a failure shows which bytes are involved and the other pieces still verify: `0x883738`, `0x9e2ed0`, `0xa47130`, `0xa4a500`.

History:
- **v1**: first cut, from the VS04 pp survey and the round-1 rp survey of #6.
- **v2**: finer pieces; the frame counters split off.
- **v3**:
  - the frame counters `0x78b5fc` and `0x9e0d90`, and the fade progress `0x9e2ed8`, are masked as volatile, because a tick-paired dump survey showed they differ between two playbacks: they count the wall-clock-driven fade frames;
  - the font-handle mask is widened to a dword;
  - two per-player config bytes from #8 are added;
  - the history is tagged `[pp]`.
- **v4**: the pieces `0xa47390` (0x20) and `0xa4a500` (0x10) are tagged `[pp]`. In #9 every other piece re-synced after the round change, but these two stayed different for the rest of the match:
  - `0xa47394` is the `FUN_00445560` fade counter and `0xa47398` is +1 per frame in `FUN_004456a0`; both count frames, including the playback-only KO-sequence frames;
  - `0xa4a500`/`0xa4a508`/`0xa4a50c` are flags tested by the round-end code.

  v4 has the same pieces and masks as v3, so logs recorded with v3 compare unchanged.
- **v5**: new masks from #11 (Hisui & Kohaku, a two-character team) and #12. In those replays a few pieces differed by a constant through the whole match:
  - the font handles `0x883750`–`0x88375b`, which also differed between #11's two playbacks;
  - the heap pointer `0xa47330` (`malloc` of 0x12c000);
  - the render scratch float `0xa47338`;
  - the per-player input source `0x9e0dd0` + i×4 for all 4 players (the partner too);
  - per-player config fields +0x04, +0x1c..+0x23 and +0x28..+0x2f of every `0x789cfc` + i×0x34 entry (strided).

  These masks change the hashes of 5 pieces (`0x789cf0`, `0x883738`, `0x883758`, `0x9e0ce8`, `0xa47330`). Logs recorded with v3/v4 (#8–#12) are compared with their own version and `--drop` for those pieces; #13 is recorded with v5.
- **v6**: `0x7be6c0` is masked as a whole dword. It is a heap pointer, and v1–v5 masked only its low byte. Across 30 runs piece `0x7be6a0` took a few constant values, independent of the replay, and tick-paired dumps differ in `0x7be6c1` only. This changes the hash of piece `0x7be6a0`.
- **v7** (graphics-hle session, from the native build's comparisons with replay #8 and VS04):
  - the 5 `.p` archive contexts at `0x7bf138` + k×0x11c (`FUN_0042d820`) get their file handle (`+0x0`) and their `malloc`'d entry-table pointer (`+0x118`) masked as dwords, replacing the 2-byte mask at `0x7bf488`. Evidence: whole-`.data` dumps from 10 reference runs in `runs/` show the handles at `0x7bf370`/`0x7bf5a8` as `cc`/`c8` or `d0`/`cc`, and the pointer at `0x7bf488` taking 7 different values; the native build's handle numbering and heap layout differ from Wine's, so these were its only differing fields in replay #8's playback;
  - the CPU clock on the system-information page, `0x789e51` (9 bytes, "1.005 GHz"), replaces the 1-byte mask at `0x789e55`. It is measured with `rdtsc` over `Sleep(200)` (`0x4172f0`); the same 10 reference runs read 1.002, 1.003 and 1.005 GHz.

  v7 changes the hashes of pieces `0x789cf0`, `0x7bf2a0` and `0x7bf6a0`: compare v7 logs with older ones using `--drop` on those pieces.

## Method

1. **Page survey.** `MBPROBE_PAGES=0x1000` hashes all of `.data` (1,513 pages of 4 KB) every frame into `pages.log`.
   - `tools/classify_pieces.py` aligns two runs frame for frame on the player pages, then classes every page:
     - `static`: one value throughout;
     - `match`: changes, and is equal at every aligned frame;
     - `mostly`: equal at ≥ 99 % of aligned frames;
     - `differs`: anything else.
2. **Byte survey.** `tools/survey_dumps.py` pairs whole-`.data` dumps of two runs taken at the same game moment. A pair is used only if the masked player structures are byte-identical. For every byte it records whether it changed during battle (*dynamic*) and in how many pairs the runs disagree. A differing 16-bit field with one constant delta in every pair is an allocated ID or a pointer.
3. **Naming.** Each region is named from the Ghidra export (`analysis/all_ft.c`) by the code that reads or writes it. Array bounds come from the loops that walk the arrays.
4. **Pairing by game moment.** Dumps must be paired by game moment, not by frame number. The round-intro fade advances by wall-clock time (`FUN_00437250`), so stalls from the dumps themselves change how many frames it lasts. Pairs are therefore keyed by (round index `0xa47354`, replay tick `0x88babc`), taken from the probe's watch columns (`survey_dumps.py --by-tick`). Playback dump scripts can wait for an exact tick with `waitfor 0x88babc:4 N`.
5. **Two tiers of evidence:**
   - **pp**: two playbacks of the same replay (VS04 / replay #5). 24 dump pairs, plus 4,633 page-hashed frames in one segment.
   - **rp**: a recording and its playback:
     - replay #6: 18 dump pairs from round 1, plus 4,673 of 4,674 page-hashed frames in 3 segments;
     - replay #8's round 1 (VS HUMAN): 9 tick-paired dump pairs.

   A byte that differs in pp is volatile: timing, a pointer, or a value set in the menus. A byte that is equal in pp but differs in rp is mode-dependent: VS mode versus REPLAY mode, or an allocated ID.
6. **Control.** Every kept range was compared between two *different* replays (VS04 against #6, rows paired by index from the battle start). All 19 differ (0–60 % of frames equal), so none is trivially constant. The weakest is `0x94e9c0`, which is equal on 99.9 % of frames. It is kept but carries little evidence.

## What is in the set (gameplay state)

| Range | What | Evidence |
|---|---|---|
| `0x487714` (4) | CRT `rand()` state (`rand` 0x468841, wrapper 0x45d060 with 280 callers). `FUN_00445b70` seeds it at every round start from the replay header `0x88bab0` | dyn; = pp, rp. The only difference is battle frame 0, the frame before that `srand` |
| `0x697df0`–`0x699930` | Battle globals A: effect-processing temporaries (`0x697df4` current effect, `0x697e5c`…), background scroll/camera `0x6994b0/b4` (passed to `FUN_00403570` by the main loop), per-player table `0x699608`+i×0x90 (`FUN_00442b80`), timers `0x699848` | dyn; = pp; = rp after 2 masks |
| `0x789cf0`–`0x78b610` | Battle globals B: per-player config `0x789cfc`+i×0x34, rounds to win `0x78a5dc`, slow-motion counter `0x78a5d8` | dyn; = after masks |
| `0x7be6a0`–`0x7bfee8` | Battle globals C: game mode `0x7be6a0`, per-player input source `0x7be6b0`, … | dyn; = after masks |
| `0x7bfee8`–`0x7ca5e8` | 4 actor slots of 0x29c0 (players). The loops start at `0x7bfee8`; the plan's "P1 at 0x7bfeec" is +4 into the slot | dyn; = pp; rp only with the ID masks (replay #4: 242 dump pairs) |
| `0x7ca5e8`–`0x7cae18` | Battle globals D, including the scene byte `0x7cae0c` | dyn; = after 1 mask |
| `0x7cae18`–`0x883738` | EFFECT actors: 1,000 × 0x2f4 (counted as "EFFECT" by the debug overlay `FUN_00436990`). Same actor layout as the players | dyn; = pp; rp: ID list at +0x2ba differs by a constant in entries 0–5 → masked in all 1,000 |
| `0x883738`–`0x883878` | Battle globals E: render-skip flag `0x883740`, … | = after 2 masks |
| `0x94e9c0`–`0x94e9f0` | Battle globals F | rarely changes (weak) |
| `0x957018`–`0x9cc320` | EFFECT2 objects: 5,000 × 0x60 ("EFFECT2" in `FUN_00436990`) | dyn; = pp and rp with no mask |
| `0x9da340`–`0x9da368` | Winner flag `0x9da34c`, countdown `0x9da354` | = after the FPS mask |
| `0x9da368`–`0x9e04e8` | Per-actor history, 4 × 0x1860: `FUN_00440fd0` keeps 120 entries of 0x34 per player and copies the actor's ID fields at +0x18..+0x33 of every entry | dyn; rp: constant delta → strided mask |
| `0x9e04e8`–`0x9e0e40` | Battle globals H: round-end flags `0x9e04e9/ea`, frame counter `0x9e0d90`, battle phase `0x9e0d94` (`FUN_0044dc40`), slow motion `0x9e0dc0`, pause `0x9e0e20/28` | dyn; = after 2 masks |
| `0x9e2ed0`–`0x9e2fc8` | `0x9e2ed8`…, the 200-byte replay settings block `0x9e2ef0` | = after masking the GT4 counter |
| `0x9e3540` (0x20) | small dynamic block | dyn; = |
| `0xa46600` (0x120), `0xa47130`–`0xa47440` | Battle globals I: round index `0xa47354`, frame-skip accumulator `0xa4733c` (float, `FUN_004438e0`), pause-menu state `0xa47358` | dyn; = after 5 masks |
| `0xa4a500` (0x70) | Battle globals J: intro skip-fade counter `0xa4a514` | dyn; = |
| `0xa4cab0`–`0xa4d660` | Sound requests: per-sound flags `0xa4cd00`+id (played and cleared every frame by `FUN_004540d0`), table `0xa4cd64` | dyn; = pp, rp |

## Masks

- **Allocated IDs (constant shift).** These are masked by stride:
  - actor slots +0x1b6 and +0x2ba (0x2a bytes), in the 4 player slots and the 1,000 EFFECT slots. The EFFECT +0x1b6 mask is by analogy with the players;
  - history entries +0x18 (0x1c bytes), 480 entries.
- **Volatile (differs between two playbacks):**
  - `0x789dcc`, `0x78b608`: millisecond time stamps;
  - `0x78b5fc`, `0x9e0d90`: frame counters that include the wall-clock fade frames;
  - `0x9e2ed8`: intro fade progress (wall-clock steps);
  - `0xa47330`, `0x7be6c0`: heap pointers; `0xa47338`: a render scratch float;
  - `0x9da360`: FPS counter;
  - `0x9e2fb8`: POLY_GT4 count (render);
  - `0xa47178`: a seed drawn in the menus;
  - `0xa472f0`: 4 dwords, timing.
- **`[pp]` (whole range, recording-vs-playback checks only).**
  - The per-actor history `0x9da368` shifts on every tick. Playback has extra ticks at a round change, because the recording skipped the KO sequence (see `PROGRESS-oracle.md` §4), so the history differs between recording and playback for ~120 ticks afterwards. Between two playbacks it is deterministic.
  - The frame counters in `0xa47390`–`0xa473af` and the round-end flags in `0xa4a500`–`0xa4a50f` are tagged for the same reason, but stay different for the rest of the match.
- **Mode-dependent (equal in pp, different in rp, constant during battle):**
  - game mode `0x7be6a0` (VS against replay);
  - per-player input source `0x7be6b0`;
  - replay mode `0x78b605`;
  - replay round length `0x88386c` (playback only);
  - the per-player menu/config fields in `0x789cfc`+i×0x34, and `0x789e55`;
  - the font handles `0x883750`–`0x88375b`;
  - the per-player input source `0x9e0dd0`+i×4;
  - two 26-dword tables `0x699850` and `0xa471e8`;
  - single bytes at `0x7bf488`, `0x7bf6c4`, `0x7cae10`, `0x94e9cc`, `0xa4734c`, `0xa4738c`.

  Their meaning is not decoded beyond what the table says. They are constant through the battle in both runs, so they hold no evolving gameplay state.

## What is left out, and why

| Range | What | Why |
|---|---|---|
| `0x476000`–`0x487714`, … | constants, strings, CRT data | static. `0x476930` is a float transform scratch |
| `0x48a700`–`0x490200`, `0x49ff44` | stage background animation objects (`FUN_00402d50`, data at `*0x49ff44`) | differ between two playbacks on almost every frame (0.02–20 % equal). Not gameplay |
| `0x55d000`–`0x566000` | Direct3D enumeration results and the vertex array `0x55f070` (FVF 0x2c4) | render |
| `0x622000`–`0x697dec` | DirectDraw/Direct3D/texture tables (heap pointers), QPC timing, frame-limiter state, DirectSound buffers and events (`0x6960c0`, `0x6962fc`…) | system; differ between runs |
| `0x699930`–`0x789cf0` | POLY_GT4 draw list, 6,000 × 0xa4 (count `0x9e2fb8`, reset every frame) | render output |
| `0x78e054`–`0x78e900` | input buffers (`0x78e058`) | differ rec/play (raw keyboard against replay feed) |
| `0x78e900`–`0x7be6a0` | LINE_G draw list, 3,500 × 0x38 | render output |
| `0x883878`–`0x88b6b8` | SPR_X draw list, 500 × 0x40 | render output |
| `0x88baa8`–`0x929e90` | replay buffer: header `0x88bab0` (round seed, length), tick counter `0x88babc`, the run-length input stream | mode-dependent. In playback the whole round's inputs are loaded ahead of time. The tick counter is logged as a watch column instead |
| `0x929f18`–`0x940678` | POLY_GT3 draw list, 1,000 × 0x5c | render output |
| `0x940678` | frames-since-start counter | volatile |
| `0x94b2a4`–`0x95226c` | replay browser (`FindFirstFileA` handle `0x94b308`, `WIN32_FIND_DATA` `0x952240`) | menus |
| `0x952388`–`0x957018` | object array, 0xc4 per entry (cleared with field 0x24 = −1) | static in every run so far: no evidence |
| `0x9cc320`–`0x9da340` | loaded tables (stride 0xd8, read from files) | static |
| `0x9e0e40`–`0x9e2ed0` | character-select tables (`0x9e1088`…), `0x9e1408`… | differ in pp and rp, constant in battle |
| `0x9e3004`–`0x9e31ec`, `0x9e3270` | a string buffer; time accumulators | volatile |
| `0xa4d660`… | loader-thread handshake (`0xa4d670`, polled by thread 0x453e60) | timing-dependent |
| `0xa4e000`… | file/system buffers | differ between runs |

## Limits

- **Coverage.**
  - The surveys cover two matches (VS04: Mech-Hisui vs Ciel; #6: Arcueid vs Warcueid), and round 1 only for rp. Regions that stay static in these matches have no evidence either way (unused EFFECT slots, partner slots 3–4).
  - Other characters, or a 3-round match, may touch state outside the set. A mask may also be missing for an ID field these matches never set.
  - The replays recorded with this set (#7 onward) test it. See `../../PROGRESS-oracle.md`.
- **Heap.** Only the exe image's `.data` is hashed. Values that look like heap pointers (the stage data at `*0x49ff44`, the texture tables) point at state the probe cannot see. Anything gameplay keeps on the heap is outside the oracle.
- **Mixed versions in the archive.** Archived logs were hashed with v1–v5; `PROGRESS-oracle.md` §2 lists which pieces differ from v6.
- **Battle frame 0.** Every match's first battle frame differs in the RNG piece (pre-`srand`). `--segments` reports it as one unmatched frame.
- **Precision.** The set is precision-sensitive by design. A 24-bit playback of a 53-bit recording differs within a few hundred battle frames: P1 health and the damage stats, from `FUN_0044fa50`. See `PROGRESS-oracle.md` §3.
