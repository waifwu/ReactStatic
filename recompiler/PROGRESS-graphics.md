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
- **Frame 1950 lag (measured).** Among native frames 1930–2010, reference frame 1950 best matches native frame 1974 (mean diff 1.03, next best 1975 and 1973). Why native character select runs 24 frames behind at this point is not established. The VS COM run's loading screen is 24 frames *shorter* natively (27 vs 51) **[A: probably the same loader timing]**.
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

So this is an execution-fidelity difference (lifter, x87, or an HLE answer the game reads, e.g. uninitialised heap contents). It is the first concrete target for Phase 6. Because it reproduces natively, the cheapest next step is native-vs-native: dump around battle row 147 in the recording and the playback and diff. Handed over in the shared notes (`graphics-hle.md`).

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
- **The replay divergence** above is open.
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
6. **Milestone 1 (README)**: CPUID "only MTRR among the features the game prints". The game's feature-name table at `0x47af28` is **off by one** from bit 4: the strings "Page Size Extension" and "Time Stamp Counter" are a single entry. So the reference's "Memory Type Range Registers" line is EDX **bit 11**. With bit 12 the native Debug.txt printed "Page Global Enable".
7. **Milestone 1: the FPU control word**. Real x87 reads reserved bit 6 back as 1. The CRT's `fldcw` of `0x023F` showed as `023f` in native `frames.log` against `027f` in the reference. `fldcw` now keeps bit 6 set; precision is unchanged.
8. **§4.3: "1555 → RGBA5551, 4444 → RGBA4444"**: everything is converted to RGBA8 on the CPU instead. This is simpler, exact for 4444, and uses the same upload path everywhere.

## Lifter
No lifter change was needed; `mbrecomp/` is untouched on this branch.

## Next steps
1. **Locate the replay divergence natively.** Record with `MBR_EPOCH`, play back with the same overlay, `dumpmem` both at battle rows 140–150, `diff_mem.py`, then trace the first differing field back. Wine dumps of `playback_A` frames ~1890–1898 are a second source.
2. **DirectSound → host audio** (Phase 4): buffers, notifications, the two streaming fibers (`WaitForMultipleObjects` on notify events is still a stop).
3. **Emscripten build**: an `emscripten_fiber_t` backend for `hle_thread.c`, the `#version 300 es` path, and the HLE data and stack below `0x400000` (README "Next steps").
4. **Opt-in hiding of replays and cfg**, so reference comparisons don't depend on what the reference folder holds today (currently: use a fresh `MBR_OVERLAY`; replays in the game folder are still listed).
5. **GDI text on surfaces** if a debug overlay is wanted.
