# Graphics HLE: progress notes (2026-11-22)

Branch `claude/graphics-hle-0b6d3d`. This takes the native build from its first `DirectDrawCreateEx` (milestone 1) to the game's screens: the warning screen, the title, the menus, character select, live VS COM matches and replay playback.

Measurements below are from the commits on this branch. They were run headless and unpaced unless stated otherwise, against the English v2.0 exe and the Phase 0 Wine reference in `../port-work/`. Nothing generated is tracked; dumps and logs stay in `out/`.

## Result against the task's "done" list

| Item | Status |
|---|---|
| `make run` reaches the title with 0 unknown-target traps, no unimplemented slot or import, and exits cleanly at a chosen frame | **Done.** `MBR_EXIT_AT=1300`: 62,427 HLE calls, 0 traps, 0 unimplemented imports or COM slots, exit code 0. The same holds for every scripted run listed below |
| Warning screen (ref frame ~300) and title (ref ~1,200) compared with the reference | **Done.** Frames 60, 180, 300, 600 and 900 are pixel-identical to `port-work/shots/run7_frame_*.png`. Frame 1,200 differs in 2 of 307,200 pixels, by 1 level in one or two channels (x=494, y=158 and y=171, inside the copyright text: blend rounding). Reproduce with `make title` |
| Stretch: title → main menu → VS COM → character select → battle, scripted, with dumps | **Done**, using the reference's own scripts unchanged (below). Menus match the reference; battles render fully; state comparisons are in "Verification" |
| README updated; this file; everything committed; nothing generated tracked | Done |

## What was built (all under `runtime/`)

| File | What |
|---|---|
| `hle_ddraw.c` | DirectDraw 1/2/7, surfaces 1/3/4/7, clipper, palette, Direct3D 7, IDirect3DDevice7. Every vtable slot is declared; unimplemented slots stop the run and name themselves |
| `gfx.h`, `gfx_gl.c` | Renderer at GLES 3.0 / WebGL2 level. One program for every draw: two D3D7 texture stages (all `D3DTOP_*` ops up to BLENDCURRENTALPHA, `D3DTA_*` with COMPLEMENT/ALPHAREPLICATE), specular add, alpha test, a D3DBLEND→GL table (BOTHSRCALPHA overrides DESTBLEND). Plus FBO render targets, `glReadPixels` readback and `glBlitFramebuffer` present |
| `host.h`, `host_sdl.c` | SDL2 window with a GL 3.3 core context, keyboard → DirectInput scancodes, clock, hidden-window mode |
| `hle_frame.c` | HLE override of `FUN_0040f8a0`: frame counter, probe-compatible script engine, PNG dumps, `frames.log` with optional hashing, message pump, pacing, present, `0x647dd4` = 0 |
| `hle_thread.c` | Guest threads as cooperative fibers (ucontext), plus the guest clock |
| `png.c` | PNG writer and reader (zlib only); `mbr_native --imgdiff` |
| `rt.h` | `ENTER_FN` override hook: `RT_IS_OVERRIDE(addr)` folds to 0 in every other function, so it costs nothing there |

**Windowing library: SDL2.** Installed: SDL2 2.32.74 (through sdl2-compat over SDL3 3.4.20), SDL3, libpng. Not installed: GLFW, ANGLE, Emscripten. SDL2 is what the plan names (§4.1), and Emscripten ships an SDL2 port, so the host layer can carry over to the browser build. The GL context is desktop GL 3.3 core (macOS gives 4.1). The shader body is GLSL ES 3.00-compatible and is prefixed with `#version 330 core` natively or `#version 300 es` under Emscripten.

### Design decisions
- **Surfaces** are CPU buffers in the guest heap (what `Lock` returns), freed on the last `Release`. A surface used as a texture is converted to RGBA8 on the CPU and uploaded at draw time when its dirty flag is set; 4444 converts exactly, 1555/565 use round(v·255/31). Surfaces a 3D device renders to are GL render targets, read back on `Lock` when the GPU copy is newer. COLORFILL `Blt` on a target is a clear; other `Blt`s copy on the CPU with optional source colour key; a `Blt` to the primary is a present.
- **Pre-transformed vertices**: `ndc = (pos + 0.5) / size · 2 − 1` (D3D samples pixel *i* at *i*, GL at *i* + 0.5), rows stored top-down, `w = 1/rhw`, **depth clamped to [0,1], not clipped** (see "Plan claims").
- **Enumerations** offer the reference's lists, names and formats. The `D3DDEVICEDESC7` capability bits and the device description strings are this HLE's choice: the trace doesn't show them, and nothing observed depends on them beyond the device order and T&L flag.
- **Gaps stop the run.** Besides unimplemented COM slots and imports, these stop the run and name themselves: `Blt` without a source, `Blt` across formats, complex/flip `CreateSurface`, exclusive `SetCooperativeLevel`, `SetDisplayMode`, `GetDC` on a surface, unsupported pixel formats, a `waitfor` timeout (non-zero exit), infinite waits on DirectSound events, and `WaitForMultipleObjects` for "any". No run reported here hits any of them (the logs were grepped).
- **Thread handles** carry the fiber slot's generation, so a wait on the handle of a finished thread whose slot was reused returns at once instead of waiting on the new thread.
- **Render-target alpha** stays 1 (colour mask), because the game's targets are X8R8G8B8.
- **Limiter override contract**: `[esp+4]` is the mode. It sets `cpu.ret_addr` from `[esp]`, pops it, returns `eax` = 1 (0 before DirectDraw exists, as the original does), and writes 0 to `0x647dd4`. Order follows the probe's `pre_frame`: frame++ → `frames.log` → script → dump → exit check, then pump messages → yield to fibers → pace → present.
- **Threads**: one fiber per `CreateThread`, each with its own 8 MB host stack, guest stack (from the guest heap), CPU state, TEB and last-error. They switch only at `Sleep`, waits, `ExitThread`, thread return and the limiter. No TLS, `SetEvent` or `ResumeThread` is imported, so none is needed.
- **Guest clock** (`hle_clock`). Paced runs use real time. Unpaced runs use a virtual clock: 1/60 s per frame, a jump to the next wake-up when every fiber is blocked, and 1 µs per query so clock busy-waits end. `QueryPerformanceCounter`, `GetTickCount`, `timeGetTime`, `rdtsc` and `Sleep` all use it. Without this, a headless run raced through character select before the loader fiber had loaded the portraits.
- **Wall clock**: real time, unless `MBR_EPOCH` pins it. The game seeds its RNG from the date.

## Verification (measured)

### Start-up and Debug.txt
`Debug.txt` matches the reference's line for line in the [DirectX Informarion], [DirectDraw] (driver name, file, version) and [Direct3D] sections: "DirectX Version: 8.0 or Higher", the same three devices with T&L HAL picked, the same Z list (16 picked), the same 14 texture formats (1555 picked), video memory, 8 stages, max texture 16384. It also matches CPU vendor/feature/family and Language. It differs in three places:
- **Started** timestamp.
- **Drive List**: C: only, where the reference listed D:–I: as removable (Wine's drive mappings).
- **Monitor Frequency**: 500000 Hz vs 63694 Hz. The global `0x64a5f8` is measured at start-up; not investigated.

### Pixel comparisons
- **Title span** (`make title`): see the table above.
- **Pacing**, visible window, at HEAD: frames 60–348 at 60.00 fps, max gap 23 ms, 4 gaps over 20 ms. An earlier build measured 59.98 fps over frames 30–330.
- **Window close**: SIGTERM, which SDL turns into a close, gives `WM_CLOSE` → `DefWindowProc` destroys the window → the game's `WM_DESTROY` handler posts `WM_QUIT` → `exit: WM_QUIT at frame 348`, exit code 0. The game also released 98 of its 103 surfaces.
- **`port-work/scripts/menu_explore.txt`**, fresh overlay, vs `port-work/shots/menu_explore/` (mean abs diff per channel; share of pixels differing):

| Frame | Screen | Mean | Differing | Cause |
|---|---|---|---|---|
| 1550 | replay browser | 8.93 | 8.00 % | environment: the reference folder now holds replays VS00–VS04 recorded after that screenshot, and they are listed |
| 1640 | main menu | 0.000 | 2 px | (as the title) |
| 1770 | character select | 3.06 | 13.4 % | background streaks at seed-dependent positions (measured below); otherwise matches by eye |
| 1860 | character select | 2.98 | 12.5 % | same |
| 1950 | character select | 20.3 | 42.3 % | P2's portrait still sliding in here but already in place in the reference: native runs 24 frames behind (measured below) |
| 2070 | character select | 0.64 | 6.2 % | streaks |
| 2220–2820 | battle | 76–90 | 90–98 % | the stage is "Random", which the game draws from its date-seeded RNG: a different stage and a different fight |

- **Streaks are seed-dependent (measured).** Two native runs with different `MBR_EPOCH` differ from each other at 1770/1860/2070 by 11.7/12.1/5.4 % of pixels, the same size as native vs reference (11.4/14.5/6.4 % in that pair of runs). With the same epoch, two runs are identical.
- **Frame 1950 lag (measured).** Among native frames 1930–2010, reference frame 1950 best matches native frame 1974 (mean diff 1.03, next best 1975 and 1973). Why native character select runs 24 frames behind at this point was not established then. Probably (not checked against the reference) the portrait loader's sleeps: thread 0x4039e0 reads five pictures per character and the unpacker sleeps 1 ms about five times in each, and on the virtual clock every one of those sleeps takes a whole frame, 30 frames where Windows takes about 6. Real-time runs now take such sleeps out of the loader's time slice (`hle_thread.c`, `sleep_in_slice`); the virtual clock is unchanged, so this comparison still shows the lag. Only sleeps of up to 4 ms are taken that way (since 2026-11-27): the first version took any sleep that fitted the slice, and the BGM fade-out thread's `Sleep(14)` fits a 14.67 ms slice, so two volume steps could run back to back (found in review; in one real-time native run from character select into a fight 2 such sleeps had fitted). With the limit a character's five pictures arrive at the same frames as before it (+12 to +20 after the key, 139 sleeps taken out of slices in both runs). The VS COM run's loading screen is 24 frames *shorter* natively (27 vs 51) **[A: probably the same loader timing]**.
- **Not pixel-verified:** no frame containing A1R5G5B5 textures, fighter sprites or effects has been compared pixel for pixel with the reference, because no reference battle shot shares a seed with a native run. They are checked by eye only: fighters, shadows, hit sparks, combo counter, HUD.
- **Scene sequence**: identical up to the battle. Title 962 frames, menus 718, character select 459, loading 27, then battle; the reference's recording of `vs_com_record5.txt` also shows title 962, menus 508, character select 459.

### `port-work/scripts/vs_com_record5.txt` (full VS COM match, P1 scripted)
- Runs to the script's exit: VS COM match, win screen, SAVE REPLAY to slot VS04. Writes go to the overlay; the game folder is untouched. 697 of 1,213 guest functions entered (`RT_COVERAGE` build).
- **Scene lengths** vs the reference recording:

| Scene | Native | Reference |
|---|---|---|
| title | 962 | 962 |
| menus | 508 | 508 |
| character select | 459 | 459 |
| loading | 27 | 51 |
| battle | 4,485–4,886 (varies with the RNG seed) | 4,534 |
| win screen | 522 | 522 |
| character select | 749 | 749 |

- **Player structures**, masked as in the plan, `compare_hashes.py`:
  - Battle frame 0 is **identical** to the reference (both pieces; `diff_mem.py`: 23 of 21,376 bytes differ, all inside the masked ID fields).
  - P1 (scripted) matches frame for frame for 166 battle frames, with the same 1-frame insertion after 44 frames the reference has.
  - P2 (CPU) differs from frame 1. That is expected: the RNG is seeded from the date.
- **Repeatability**: with `MBR_EPOCH=1795000000` and a fresh overlay, two runs give byte-identical `frames.log` files (7,672 frames, hashes included, elapsed ms aside). Without `MBR_EPOCH` they diverge at P2's first battle frame.

### Replay playback: first fidelity finding
`port-work/scripts/play_replay_slot5.txt` plays the reference-recorded replay VS04, natively, with the same hashing.
- **Against the reference playback** (`replays/vs04_seed5/playback_A`): 166 of 4,634 battle frames match frame for frame (2 segments, the same insertion), then nothing matches.
- **First difference**: P2 at battle row 166, P1 at row 178.
- **Match length**: battle 4,632 vs 4,634 frames, win screen 1,804 vs 1,804.
- **Not the clock**: paced in real time (`MBR_PACE=1`) it diverges at the same rows.
- **Repeatable**: two native playbacks are identical.

- **Reproduces without Wine.** A match recorded natively (`vs_com_record5.txt`, `MBR_EPOCH` pinned, which saves slot VS04 to the overlay) and then played back natively (`play_replay_slot5.txt`, same overlay) matches frame for frame for only 147 battle frames. P2 diverges at battle row 147 and P1 at 177. The reference's own recording and playback match for 99.98 % of frames.

*Superseded on 2026-11-23 (last section): this was the HLE heap's placement of large blocks, not a gameplay divergence.* So this is an execution-fidelity difference (lifter, x87, or an HLE answer the game reads, e.g. uninitialised heap contents). It is the first concrete target for Phase 6. Because it reproduces natively, the cheapest next step is native-vs-native: dump around battle row 147 in the recording and the playback and diff. Handed over in the shared notes (`graphics-hle.md`).

### Coverage and volume
- **Distinct guest functions entered** (`-DRT_COVERAGE`): 351 to the title, 645 for `menu_explore.txt`, 697 for the full VS COM match.
- **COM methods actually called**, 50 in all:
  - DirectDraw 7: QI, Release, CreateClipper, CreateSurface, EnumDisplayModes, GetAvailableVidMem, GetDeviceIdentifier, GetDisplayMode, SetCooperativeLevel, WaitForVerticalBlank.
  - Surface 7: Blt, GetSurfaceDesc, Lock, Unlock, Release, SetClipper, SetColorKey.
  - Direct3D 7: CreateDevice, EnumDevices, EnumZBufferFormats, EvictManagedTextures, Release.
  - Device 7: BeginScene, EndScene, DrawIndexedPrimitive, EnumTextureFormats, GetCaps, Release, SetRenderState, SetTexture, SetTextureStageState, SetTransform, SetViewport.
  - The probe's v1/v2 objects, the clipper, and DirectInput.
- **Never called**: SetPalette, GetDC, Flip, Clear, DrawPrimitive.
- **Speed**: unpaced, the full match (7,984 frames, hashing on) runs in 11.7 s wall, about 680 fps.
- **One battle frame**: about 36 `DrawIndexedPrimitive` calls, no texture locks.

## Not done or not verified
- **DirectSound** is still absent (`E_INVALIDARG`, as the audio-less reference). The BGM threads never start. An infinite wait on a DirectSound event stops the run with a message.
- **Fullscreen** (exclusive cooperative level, Flip chains) is logged and not implemented. The launcher answer (windowed) never asks for it.
- **GDI on surfaces**: `GetDC` stops the run (never called in these runs). `TextOutA` on other DCs draws nothing.
- **Message pump**: `PeekMessageA` is not a yield point (the task named it); fibers run at the limiter, `Sleep` and waits, which was enough for every run here. `GetMessageA` on an empty queue still stops the run.
- **Live keyboard** in the window is wired (SDL scancodes → DIK) but was not exercised; every run here used scripts.
- **The default overlay** (`out/run/overlay`) persists between runs, and the game rewrites `cfg.cfg` and saves replays there. For comparisons, use a fresh `MBR_OVERLAY`.
- **Z-buffer**: none is created. `ZENABLE` set nonzero is logged, but the reference never does it.
- **The Emscripten build** is not attempted. GL calls stay within GLES3 (`EXT_depth_clamp` is avoided by clamping in the shader), and the host is SDL2.
- **The replay divergence** above: found and fixed on 2026-11-23 (last section).
- **Battle screenshots** were not compared pixel for pixel, because no reference battle shot shares our RNG seed. The `record2` / `vs_com_record` shots come from runs with their own date seeds.
- **`EnumDisplayModes`** offers Wine's 42 modes (14 sizes × 32/16/8 bpp) for fidelity; the windowed game ignores them.
- **Monitor Frequency** line in Debug.txt (above).

## Plan claims found wrong or imprecise
1. **"16-bit RGB555 display, 16-bit Z-buffer, ARGB1555 textures"** (task brief, from Debug.txt). These are only the enumeration picks the game prints. In the Wine trace and natively:
   - the display, primary and back buffer are **X8R8G8B8**;
   - **no Z surface** is created (`GetAttachedSurface(ZBUFFER)` finds none, `ZENABLE` stays 0);
   - textures are created with explicit formats: **A4R4G4B4** (most), **A8R8G8B8**, and from character select on **A1R5G5B5**. Counts over `menu_explore.txt`: 234 / 87 / 152 of 483 surfaces; the other 10 are X8R8G8B8 primaries and 640x480 targets.
2. **§2.2 / §7: pre-transformed draws are "screen-space 2D"**, but the fighters and their shadows are drawn at **z ≈ 484–533 with rhw = 1/500**. A renderer that clips depth to [0,1] drops every fighter. Depth must be clamped or ignored: the Wine reference shows the fighters, so it does not clip them (how Wine does it was not checked).
3. **§2.5 thread roles.** Entering character select starts `0x4039e0` (labelled "battle-scene loader"): frame 1,681 in the `menu_explore.txt` run, 1,471 and again 6,924 in the VS COM run. `0x414cf0` (labelled "character-select loader") starts at the battle load: frame 2,140 and 1,930 respectively. The labels look swapped, or both serve both scenes. Only these two threads run in a VS COM match without sound.
4. **§2.2: `SetPalette` on the primary/back surfaces "runs only when the display depth is not 16-bit"**: with a 32-bit display it is never called either. The condition is more likely "8-bit display" **[A]**.
5. **§8: "apply D3D's −0.5 pixel-centre offset"**. The working mapping adds +0.5 to the D3D position before converting to GL normalised coordinates (GL samples pixel *i* at *i* + 0.5). That is what makes the frames pixel-identical; the opposite sign would shift everything by a pixel.
6. **Milestone 1 (README)**: CPUID "only MTRR among the features the game prints". The game's feature-name table at `0x47af28` is **off by one** from bit 4: the strings "Page Size Extension" and "Time Stamp Counter" are a single entry. *Corrected on 2026-11-23:* the reference's single line "Memory Type Range Registers" comes from the **extended** leaf, `0x80000001`.EDX bit 11 (SYSCALL), because `0x416f10` reads the extended leaf whenever it exists. The first fix on this branch (leaf 1 EDX = bit 11 only) printed the same line for the wrong reason and removed TSC, which the clock measurement needs.
7. **Milestone 1: the FPU control word**. Real x87 reads reserved bit 6 back as 1. The CRT's `fldcw` of `0x023F` showed as `023f` in native `frames.log` against `027f` in the reference. `fldcw` now keeps bit 6 set; precision is unchanged.
8. **§4.3: "1555 → RGBA5551, 4444 → RGBA4444"**: everything is converted to RGBA8 on the CPU instead. This is simpler, exact for 4444, and uses the same upload path everywhere.

## Lifter
No lifter change was needed for the graphics milestone. The 2026-11-23 replay work found and fixed one lifter bug (last section).

## Next steps
1. ~~Locate the replay divergence natively.~~ Done on 2026-11-23 (last section).
2. **DirectSound → host audio** (Phase 4): buffers, notifications, the two streaming fibers (`WaitForMultipleObjects` on notify events is still a stop).
3. **Emscripten build**: an `emscripten_fiber_t` backend for `hle_thread.c`, the `#version 300 es` path, and the HLE data and stack below `0x400000` (README "Next steps").
4. **Opt-in hiding of replays and cfg**, so reference comparisons don't depend on what the reference folder holds today (currently: use a fresh `MBR_OVERLAY`; replays in the game folder are still listed).
5. **GDI text on surfaces** if a debug overlay is wanted.

## 2026-11-23: replay-playback divergence, found and fixed

Task from the coordinating session: a match recorded natively and played back natively matched for only 147 battle frames. Work done after merging `main` (`b9af975`), so the lifter fixes, the lifter test suite and the oracle's state set v6 are included.

### Result

All counts are battle frames matched frame for frame (`compare_hashes.py --segments`). `MBR_EPOCH=1795000000`, fresh overlays, headless.

| Check | Before | After |
|---|---|---|
| Native recording (`vs_com_record5.txt`) vs native playback (`play_replay_slot5.txt`), full state set, `--tier rp` | 146 of 4,445 | **4,443 of 4,445**, 2 segments. Unmatched: battle frame 0 (the RNG before the round's `srand`, as in every reference run) and frame 4470 at the round change. Paired by (round, tick), only the four `[pp]` pieces differ, and only after the round change, as the oracle documents for recording vs playback |
| Reference-recorded VS04, native playback vs reference `playback_A` (P1/P2, masked as `playback_A` was hashed) | 166 of 4,634 | **4,634 of 4,634**, 3 segments (offsets 15/16/17: the wall-clock intro-fade frames) |
| Same native playback vs the reference recording | – | **4,533 of 4,534**: the same count the reference's own playback gets |
| Replay #8 (VS07, VS HUMAN, 3 rounds; `scripts/oracle/play_slot07.txt`), native playback vs reference `play53c` (v5), every piece but four* | – | **11,420 of 11,421**, 2 segments; unmatched only battle frame 0. Paired by tick, no other piece differs on any of 11,306 rows |
| Same native playback vs the reference recording, `--tier rp`* | – | **11,436 of 11,439**: the same count and the same unmatched frames (2225, 5123, 9425) as the reference's own recording vs `play53` |
| `make title` | – | unchanged: frames 60–900 identical, frame 1,200 2 pixels by 1 level |
| Two recordings, same `MBR_EPOCH`, fresh overlays | – | `frames.log` identical apart from elapsed ms (7,672 frames, 121 state-set pieces) |
| Lifter suite `make -C tests` | – | PASS, 326,875 inputs, including the new regression test |
| Second seed: native recording vs playback with `MBR_EPOCH=1800000000` | – | **4,301 of 4,381**, 2 segments; unmatched: battle frame 0 and a block of 79 recording frames at the round change (next row) |
| The oracle's replay #8 script (`scripts/oracle/rec_vs07_human3_ko_seed8.txt`, VS HUMAN, 3 rounds, inputs stopped at each KO by `guard`), recorded natively, played back natively | – | **11,449 of 11,452**, 3 segments; unmatched: battle frame 0 and one frame at each of the 2 round changes. The reference's own #8: 11,436 of 11,439. No tick is only on one side |
| Milestone 1 (`MBR_STOP_AT=DirectDrawCreateEx`) and `make compare` against the Wine relay trace | – | unchanged: 254 HLE calls; 249 calls aligned, 0 unexplained differences |

\* Left out: `0x7be6a0`, whose mask changed v5→v6, and the three pieces whose masks change in v7 (`0x789cf0`, `0x7bf2a0`, `0x7bf6a0`; see cause 3). The recording comparison also leaves out the five pieces v5 re-masked, because that log is v3.

### Cause 1: large heap blocks were placed differently from Windows (the 147-frame divergence)

How it was found:
- **Full state set.** `hle_frame.c` now reads the oracle's state-set file (`MBR_STATESET`) and watch columns (`MBR_WATCH`). With the replay tick `0x88babc` and round `0xa47354` as watch columns, the first differing row was tick 102 (battle row 147), and **only actor slot 1 (P2) differed**. Over the whole match, paired by tick, only the actor slots and the first EFFECT piece ever differed. The RNG, EFFECT2, every block of battle globals and the sound requests matched on every row. So no gameplay value diverged.
- **Bytes.** `MBR_DUMPMEM`/`MBR_DUMPMEM_AT` dumped the actor slots at ticks 101–103 in both runs. The only bytes outside the state set's masks that differed were P2 `+0x2b8..+0x2b9`.
- **Who writes them.** A `-DRT_WATCH=0x7c2b60` build placed P2's first change in frame 2103, inside `FUN_0042e7e0`. The code addresses an actor at slot + 4 (the plan's `0x7bfeec` convention), so slot `+0x2b8` is the code's `actor+0x2b4`. `FUN_0042e7e0`, called for each of the 4 slots every frame from `0x449ec0`, resolves the actor's current animation pattern from its character-data base (`actor+0x2b8`). It stores pointers into that data at `actor+0x2b4..+0x2d4`. At `0x42e856` it writes `pattern + [pattern+0xc]` into `+0x2b4`, or 0 when that offset is −1. At tick 102 P2 entered a pattern that has that sub-table, so the pointer appeared there for the first time.
- **What those bytes are.** `+0x2b8..+0x2e3` is a list of 11 dword heap pointers, not the 16-bit "(ID, value) pairs" the Phase 0 notes inferred. Every pointer points into a large CRT `malloc` block (`HeapAlloc` from `0x468750`) of 0xb3530–0xe42770 bytes: the per-character data. In the recording P2's first pointer was `0x0627d0b8`, in the playback `0x072ee7f8`; all eleven differ by the same `0x1071740`.
- **Why the reference never saw it.** Windows' heap, and Wine's, which copies it, gives every block of 0x7F000 bytes or more its own 64 KB-aligned virtual allocation and returns base + 0x20. The reference's pointers read `0x089b0020`, `0x08ad0020`. The low 16 bits of a pointer into such a block are therefore (0x20 + offset), the same in every run. That is why the oracle saw "value halves identical, ID halves shifted by a constant", and its mask starts at `+0x2ba`: it covers the high halves and every later pointer, but not the first pointer's low half at `+0x2b8`.
- **Why native runs differed.** The HLE heap packed large blocks at 8-byte granularity. Their low bits then depended on allocation history, which differs between a recording (reached through character select) and a playback (through the replay browser).

Fix (`runtime/hle_kernel32.c`):
- Blocks of 0x7F000 bytes or more (threshold **[A]**: recalled from Windows/Wine, not measured; every block involved is 0xb3530 bytes or more) are now 64 KB-aligned regions at base + 0x20: zeroed, lowest fit, released on free, reallocated in place when they fit.
- HLE-internal guest memory (surface pixels, fiber stacks) uses the same region allocator, so it no longer shifts the game's own small blocks.
- Heap use at the end of a full match: small blocks to `0x0141b668` of a `0x08000000` limit; regions peak at `0x10ab0000` of `0x20000000`.

### Cause 2: lifter bug, functions entered at the wrong block

A function that pulls in code below its entry, such as `0x453950: mov ecx, 0xa4cb90; jmp 0x41a890` (a constructor wrapper jumping into the constructor body), was emitted in address order and started at the lowest block. So the entry's own instructions were skipped.
- **Six functions affected:**
  - `0x453950` and `0x453970`: the constructor and destructor wrappers of the global object at `0xa4cb90`, whose methods sit with the BGM streaming code;
  - four CRT functions: `0x46caf0`, `0x46dbe1`, `0x46dbee`, `0x46eefa`.
- **Effect:** the object at `0xa4cb90` was never constructed; its constructor ran with whatever `ecx` the CRT's `_initterm` loop left. Natively `+0x1c` (`0xa4cbac`) stayed 0 instead of the static `0x40` from `0x47bc86`, which made state-set piece `0xa4cab0` differ from the reference on every frame. Where the misdirected constructor stores landed was **not determined**: `ecx` there is whatever the preceding C initializers left. The fixed build matches the reference on every piece it can be compared on.
- **How it was found:**
  - lldb's hardware watchpoints did not fire on the guest mapping, so a debug build option was added: `-DRT_WATCH=0xADDR` reports value changes between guest function entries;
  - it showed the field never changed;
  - a watch on `0x47bc84` showed the static word was `0x40` all along, so the constructor had written elsewhere.
- **Fix** (`mbrecomp/lift.py`): when the lowest-address instruction is not the entry, the function starts with `goto L_<entry>`.
- **Regression test** (`tests/cases/control.py`, "ctl/entry above a pulled-in lower block"): fails on all 20 inputs with the old lifter, passes with the fix.

### Cause 3: environment answers and state-set masks (port vs reference only)

These do not affect native record/playback. They came from comparing native playback of replay #8 with the reference playback on the full state set. After causes 1 and 2, four pieces still differed on every row, constant through the battle. Whole-`.data` dumps from the reference's own runs (`runs/vs04_pages_B` and 9 others), paired with native dumps at the same battle moment, explained them:

- **`0x789cf0` (the system-information page text).**
  - "CPU Clock: 0.000 MHz" natively. The clock measurement (`0x4172f0`, `rdtsc` over `Sleep(200)`) is gated on CPUID leaf 1 TSC, which the earlier CPUID answer lacked.
  - "System Memory: 2047.9 MB" natively vs "2048.0 MB".
  - Fixed in `rt.c` and `hle_kernel32.c`:
    - CPUID now has leaf 1 FPU|TSC and the extended leaves 0x80000000/0x80000001 (SYSCALL|NX|LM, which still prints the reference's "Memory Type Range Registers");
    - `GlobalMemoryStatus` reports total physical memory as `0x7FFFFFFF` **[A: taken to be Wine's cap for a non-large-address-aware exe; Wine's source was not checked]**.
  - The page now reads 1.000 GHz. The reference itself reads 1.002, 1.003 or 1.005 GHz across its 10 runs, so the value is volatile: v7 masks the whole number and unit.
- **`0x7bf2a0`, `0x7bf6a0` (the 5 `.p` archive contexts, `FUN_0042d820`).**
  - `+0x0` is the `CreateFileA` handle and `+0x118` the `malloc`'d entry table.
  - The reference's own runs disagree on them: the handles read `cc`/`d0` and `c8`/`cc`, and the table pointer at `0x7bf488` takes 7 different values in 10 runs. Natively they differ again (handle numbering, heap layout).
  - v7 masks both dwords in all five contexts. v6 masked 2 bytes at `0x7bf488`.
  - The fifth context's pointer `0x7bf6c0` happens to be constant (`024e0c88`) across the 10 reference runs; it is masked as the same field.
- **`0xa4cab0`**: cause 2.

State set **v7** (`port-work/tools/stateset/stateset.txt`, history in its README) carries those masks. Archived reference logs are v3–v6, so comparing them with v7 logs needs `--drop 0x789cf0,0x7bf2a0,0x7bf6a0` (plus `0x7be6a0` for v3–v5), until they are regenerated under v7 (that needs Wine runs).

### The second seed's 79 frames
`vs_com_record5.txt` keeps sending P1 inputs through the KO. The oracle found that any live key press skips the KO countdown, so the recording skips it and the playback shows it in full (`PROGRESS-oracle.md` §1).
- **The second seed:** the playback has 119 ticks the recording does not. The 79 unmatched recording frames run from the KO (round 0, tick 2239) to round 1 tick 30.
- **What differs there,** paired by tick: only the `[pp]`-tier pieces, `0x883858` on 3 rows at the KO, and the effect-processing temporaries `0x697df0` for round 1 ticks 0–30. From tick 31 everything matches again.
- **The first seed** had a 76-tick KO insertion and only 1 unmatched frame.
- **The #8 script stops inputs at the KO,** and natively it matches with no tick on only one side.

So the block comes from the script's inputs, not the port **[A: the residue in `0x697df0` after a skipped KO is not reproduced in a reference run; the reference archive has no recording with a skipped KO hashed with the full set]**.

### Ruled out on the way
- **x87:** the lifter-tests session's two x87 fixes were already merged and did not change the count. No x87 value differs in the state.
- **The guest clock:** the same playback paced in real time (`MBR_PACE=1`) diverged at the same rows. This answers the coordinating session's question about the virtual clock's 1 µs creep only for this divergence. The fade counters that do follow the clock are already masked as volatile; nothing else was checked.
- **RNG consumption:** the RNG piece is equal on every tick-paired row of both runs.
- **Ticks without a limiter call:** pairing by replay tick instead of frame number gives the same picture.

### Tooling added
- **`hle_frame.c`, matching the probe:** `MBR_STATESET`; `MBR_WATCH`; the probe's newer script features (`waitfor ADDR:2|:4`, `!V`, `max skip`, `guard`); `MBR_DUMPMEM`/`MBR_DUMPMEM_AT`.
- **`hle_kernel32.c`:** `MBR_LOG_BIGALLOC`.
- **`rt.h`/`rt.c`:** the `RT_WATCH` debug build.

### Not done
- Where the misdirected constructor writes landed before the lifter fix (above).
- Whether the four CRT functions with the same lifter bug (`0x46caf0`, `0x46dbe1`, `0x46dbee`, `0x46eefa`) are ever entered: not checked.
- **Other replays:** only VS04 (#5) and #8 were played natively against the reference. #3–#13 are untested natively.
- **24-bit replays:** #12 and #13 were recorded at 24-bit precision. The native build has no option to switch the FPU to 24-bit at `CreateDevice` (the probe's `MBPROBE_FPU_PC`), so they cannot be checked yet.
- **v7 in the reference:** the reference's archived logs were not regenerated under v7.

## 2026-12-03: what a draw costs in GL calls

Asked for: no GL state set twice, no vertex buffer allocated per draw, consecutive draws merged, 32-bit textures uploaded without a CPU pass, and only the changed part of the keyed copy's source uploaded. Each was measured before it was built; two were built.

**Built (`gfx_gl.c`).**
- **State is set where it differs.** A draw set the framebuffer, viewport, program, vertex array, eight uniforms, two textures with their samplers, blending, the colour mask and the scissor every time, and put three of them back: 27 or 28 GL calls for an indexed draw. `gl` and `un` now hold what was last set. Everything that is not a draw (uploads, clears, readbacks, the keyed copy, present) begins with `gl_leave_draw()`, which restores what a draw used to restore itself (scissor test off, all four channels written, the driver's dither on) and forgets the bindings; so those functions run in the GL state they always had. Every entry starts as "not known", the blend factors too: they first started at 0, which is a real pair (`GL_ZERO`, `GL_ZERO`), so a first blended draw asking for exactly that would have been left with GL's own start (`GL_ONE`, `GL_ZERO`). Found in review, not in a picture: the runs below are the same with either start.
- **Draws are collected and sent together.** `gfx_draw` copies the vertices, indices and state into arrays; the next call that is not a draw uploads the two arrays once and issues the draws in their order, each with its own state. GL gets the same commands in the same order, except that all vertex data is there before the first draw. Before, every draw replaced both buffers (`glBufferData` twice).

| Unattended run | Draws | Buffer uploads before | Now |
|---|---|---|---|
| Recorded VS COM match (`vs_com_record5.txt`, 7,672 frames) | 192,839 | 385,678 | 15,368 (7,684 lots) |
| Story (`trace_story.txt`, 11,250 frames) | 2,059,403 | 4,118,806 | 22,880 (11,440 lots) |

Time for the whole run in headless Chrome 159 (JSPI, unpaced, no dumps, machine otherwise idle, Apple M2): Story **8.39 and 8.51 s before, 2.59 and 2.74 s now**; the match 6.40 s before, 5.91 s now (one run each; the match is mostly the game's own code and its loads).

**Measured and not built.**
- **Merging draws:** of those 192,839 and 2,059,403 draws not one had the same target, state and textures as the draw before it. Every sprite, tile and glyph is its own texture, so only an atlas could merge them. All draws are triangle lists (plus 520 line lists in the match): no strips or fans to convert.
- **A ring of `glBufferSubData`:** not used for the collected upload. A write into a buffer that earlier draws still read from makes a tile-based GPU copy or wait, and WebGL2 has no unsynchronised mapping; one fresh allocation per lot has no such case, and there are one or two lots a frame.
- **32-bit uploads without the CPU swizzle** (BGRA taken as RGBA and swapped in the shader): the swizzle of every A8R8G8B8 upload of a run took **6.4 ms in the match (72 uploads, 8.1 Mpx) and 8.1 ms in Story (164 uploads, 12.9 Mpx)** in Chrome, in total. The 16-bit formats, which that would not touch, took 13.4 and 60.8 ms. Against that: a format branch in the fragment shader for every pixel of every draw.
- **Partial upload of the keyed copy's source** (`blt_on_gpu`): the source was rebuilt 26 times in the Story run (10,018 keyed copies) and once in the match: 7.0 ms of conversion and 1.7 ms of upload for the whole run. The game's `Lock` rectangles are not tracked today; doing so would buy at most that.

**Checked.** Five unattended runs (title, the recorded match, the VS04 replay, the match with sound, Story), 537 frame dumps: every dump pixel-identical and every `frames.log` identical to the build before, natively and in headless Chrome with the JSPI and the Asyncify build; the two canvas captures of the title run identical as well. (Run again, with the same result, after the blend factors' start was corrected.)

The game's 16-bit full-screen mode (`MBR_FULLSCREEN=1 MBR_COLOR_DEPTH=16`: an R5G6B5 target, the shader's dither, the driver's dither off for draws and on again for everything else, which is now part of the shadow) was run natively with the binary from before and the new one: the same match, 198 dumps, all pixel-identical.

**Not checked.** Firefox, Safari, a phone; the 16-bit mode in a browser; the opening movie (it presents through `gfx_present`, which leaves draw state first).
