# recompiler: static x86 → C recompiler for ReACT's `mbr.exe`

Phase 2 of [`../BROWSER_PORT_PLAN.md`](../BROWSER_PORT_PLAN.md). It turns the user's own English v2.0 `mbr.exe` (SHA-256 `2dbfbf2fc32042cc…`) into C, one C function per guest function, and links it with a hand-written Win32/DirectX replacement layer ("HLE") into a native macOS program. The same C also builds to WebAssembly and runs in a browser tab from the files imported by [`../web/`](../web/README.md) (see [WebAssembly build](#webassembly-build-browser)).

**Nothing generated here may be committed or shared.** The generated C, the build and the run output are derived from the game and live in `out/`, which `.gitignore` excludes (plan §9). Only this directory's source is tracked.

Current milestones: the wasm build runs in Chrome, Firefox and Safari with game state identical to the native build frame for frame ([`PROGRESS-wasm.md`](PROGRESS-wasm.md)). Both builds have sound: DirectSound 8 is emulated, with BGM, voices and effects ([`PROGRESS-audio.md`](PROGRESS-audio.md), and [Sound](#sound) below). The native build runs the game in a window: warning screen, title, menus, character select, VS COM matches and replay playback, through a DirectDraw 7 / Direct3D 7 replacement on OpenGL. Frames 60–900 of the start-up are pixel-identical to the Wine reference's screenshots, and the title at frame 1,200 differs in 2 pixels (see [Status](#status) and [`PROGRESS-graphics.md`](PROGRESS-graphics.md)). Milestone 1, start-up to the first `DirectDrawCreateEx` with a call log matching a Wine relay trace, still holds.

## Requirements

- macOS with Xcode command-line tools (`clang`), and SDL2 (`brew install sdl2`; the Makefile uses `sdl2-config`). OpenGL and zlib come with macOS.
- Python 3.11+ for the generator; `make venv` installs `iced-x86` into `.venv/`.
- The user's `mbr.exe` and game folder. By default the Makefile uses the Phase 0 Wine install, `../port-work/prefix/drive_c/Games/MeltyBloodReACT` (it also finds it from a `.claude/worktrees/<name>` checkout). Override with `GAME_DIR=...`.
- Optional: the Ghidra export in `../port-work/analysis/mbr_ft_decomp` (extra discovery seeds; `GHIDRA=` to override or disable).
- For the comparison: a Wine `+relay` log of the reference start-up (below).
- For the wasm build: Emscripten (`emcc`), Node 20 or newer, and a browser with OPFS. See [WebAssembly build](#webassembly-build-browser).

## Run it

```bash
make venv
```
```bash
make gen
```
```bash
make build -j10
```
```bash
make run
```

`make run` opens a 640x480 window paced at 60 fps and plays, with sound (keyboard: arrows, N M , . J K L, as the game's defaults). It runs until the window is closed or `MBR_EXIT_AT` is reached. It writes the call log to `out/run/hle.log` and `frames.log` plus any dumps to `out/run/frames/`, and prints a summary when it stops:

```
stop: exit: MBR_EXIT_AT reached at frame 1300
  HLE calls: 62430, unknown-target traps: 0, unimplemented imports called: 0
  frames: 1300; surfaces created 119, freed 12, live 107; locks 4144; draws 3571 (22906 triangles); texture uploads 317
```

Unattended runs: `MBR_HEADLESS=1` hides the window and runs unpaced on a virtual clock (1/60 s per frame). `MBR_INPUT` plays a keyboard script in the Phase 0 probe's format, so the scripts in `../port-work/scripts/` drive both builds and frame numbers mean the same thing:

```bash
MBR_HEADLESS=1 MBR_INPUT=../port-work/scripts/menu_explore.txt make run
```

`make title` runs to frame 1,300 headless, dumps frames 60–1,200, and diffs them against the reference screenshots (`REF_SHOTS`, by default `../port-work/shots`). `out/mbr_native --imgdiff REF.png TEST.png [DIFF.png]` compares any two PNGs (mean and maximum channel difference, share of differing pixels, PSNR, and a diff image).

`make build EXTRA_CFLAGS=-DRT_COVERAGE` also counts the distinct guest functions entered; `-DRT_TRACE` keeps the last 64 entered functions and prints them on any trap; `-DRT_WATCH=0xADDR` prints, at guest function entries, every change of the dword at ADDR with the functions between which it happened (a poor man's watchpoint: lldb's hardware watchpoints did not fire reliably on the guest mapping). Rebuild with `make -B build` when changing these flags.

### Compare with Wine

Capture the reference trace from the main checkout's `port-work/` (about 18 s and 200 MB; the log contains your environment variables and local paths, so it stays in the ignored `port-work/logs/`):

```bash
MBPROBE_EXIT_AT=2 WINEDEBUG="+relay,+seh,err+all,-coreaudio" ./run_reference.sh
```

Then, from this directory, run the native build to the same point and compare:

```bash
MBR_STOP_AT=DirectDrawCreateEx make run
```
```bash
make compare REF_TRACE=../port-work/logs/reference_YYYYMMDD_HHMMSS.log
```

`tools/compare_trace.py` keeps only calls made from the game's `.text` (Wine `ret=` inside the exe) and the messages delivered to the window procedure `0x45d380`, up to the first `DirectDrawCreateEx`. It aligns both sequences by call name (`HeapAlloc` also by size) and lists the calls present on one side only. For the aligned calls it sorts every argument and return-value difference into known causes (handle numbering, heap addresses, HLE thunks, the environment, time zone, stack depth inside callbacks) and prints the rest in full as unexplained. It never copies Wine's string arguments into the report.

## Sound

DirectSound 8 is emulated (`runtime/hle_dsound.c`); design, measurements and checks are in [`PROGRESS-audio.md`](PROGRESS-audio.md).

- **On or off.** `MBR_SOUND=1` turns it on and `MBR_SOUND=0` off. Unset, it is on when the game runs in real time (`make run`, the game page) and off in unpaced runs (`MBR_HEADLESS=1`, `make title`, `tools/web_check.sh`'s first three checks), so every unattended run that existed before sound behaves exactly as it did: `DirectSoundCreate8` fails with `E_INVALIDARG` as in the audio-less Wine reference, and the game shows "Sound card not found." and skips its sound code.
- **Sound changes the game's timing, not its gameplay.** With sound on, the VS screen before a battle waits for its jingle to end (as on Windows), so a live match draws a different round seed and plays out differently from the same script without sound; replays are not affected. Measured in `PROGRESS-audio.md` ("Fidelity").
- **Unpaced runs with sound** (`MBR_SOUND=1 MBR_HEADLESS=1`) mix on the virtual clock and open no audio device; with `MBR_SOUND_CAPTURE` they write the exact output, which is identical between runs and between the native and the browser builds.
- **Checks.** `.venv/bin/python tools/sound_check.py RUN_DIR [--bgm --game DIR --base-game DIR]` checks a run's capture and `sound.log`: every effect against the frame's sound-request table, levels and clipping, and with `--bgm` the BGM sample by sample against macOS's own MP3 decoder (needs `numpy` in `.venv`: `.venv/bin/pip install numpy`). `tests/audio/check_mp3.sh` runs the game's MP3 decoder and BGM refill on real x86 under Wine and compares them with the lifted ones byte for byte ([`tests/audio/README.md`](tests/audio/README.md)).

| Variable | Default | Meaning |
|---|---|---|
| `MBR_SOUND` | on when paced, off when unpaced | `1` emulate DirectSound; `0` fail `DirectSoundCreate8` as the audio-less reference |
| `MBR_SOUND_OUT` | on when paced | `0`: mix (and capture) without opening the audio device |
| `MBR_SOUND_LATENCY` | 30 natively, 25 in the browser | ms the device plays behind the game's mix |
| `MBR_SOUND_AHEAD` | 300 | ms of speculative mix written ahead of that, played through main-thread stalls |
| `MBR_SOUND_SPEC_CHECK` | | `1`: a test of the speculative mix: every frame it wrote ahead is kept and compared with the committed mix of the same position where nothing audible changed in between; the stop summary gives the count and how many differed (none should) |
| `MBR_SOUND_CAPTURE` | | Write the mixed output (44,100 Hz stereo 16-bit) to this WAV file. It is derived from the game: keep it in `out/` |
| `MBR_SOUND_LOG` | | `1`: `sound.log` next to `frames.log`: buffer creation, play, stop, end, volume, refills, notifications and each frame's sound requests, with the output sample of each |
| `MBR_SOUND_STREAM_DUMP` | | Debugging: every byte the game unlocks in its BGM buffer, in order |
| `MBR_SOUND_DEBUG_SNAPSHOT` (`_AFTER`) | | Debugging: guest memory before the first BGM refill after frame N, for `tests/audio/mp3_oracle.c refill` |

## Controllers

Game controllers work in both builds, through the game's own DirectInput joystick code, and keys and buttons can be remapped. Findings about the game's input code, the design and what was verified: [`PROGRESS-gamepads.md`](PROGRESS-gamepads.md).

- **Defaults.** Pad 1 is player 1, pad 2 player 2 (in the order they are connected; unplugging and replugging during play works). The d-pad, a hat switch and the left stick move; with a standard layout (SDL game controllers, and pads the browser maps as "standard"): south = A, east = B, west = C, north = D, LB = A+D, RB = A+B, LT = A+B+C, Start = Pause. Opposite directions held together resolve as on the keyboard: down beats up, left beats right.
- **What the game sees.** At start-up the game is offered `MBR_PADS` joysticks (default 2; 0 in unattended runs unless the script drives a controller, so those runs are exactly as before), because it enumerates controllers only once. Physical pads attach to them as they come and go and are read once per frame, at the frame boundary. The game reads only two axes and the first ten buttons.
- **Button assignment** is the game's own setting in `cfg.cfg` (encrypted; the original set it in its launcher). Change it with `node ../web/tools/cfgcfg.mjs set OVERLAY/cfg.cfg 1 A=4 D=1` (buttons 1–10; `show`, `reset`), or on the controls page in the browser. Never edit the file by hand: the game resets a file that fails its checks and exits.
- **Keys, which pad is which player, stick and d-pad** are host settings: a text file given as `MBR_CONTROLS=path` (the browser keeps the same settings in localStorage and makes this text from them; the controls page shows it):

```
key P1.A 0x10        # physical key (DirectInput scancode, hex) for P1.UP DOWN LEFT RIGHT A B C D AD AB ABC,
key PAUSE 0x19       #   P2.*, or PAUSE; several lines per action allowed; "none" = no key; unmentioned keys keep the game's
pad 1 auto           # auto (next free pad) | none | id TEXT (first pad whose name contains TEXT)
deadzone 0.40        # left stick neutral radius (0..0.95)
stick on             # on | off
dir 2 up b12         # extra direction source for a non-standard pad: bN button, aN+ / aN- axis side
```

- **Variables.** `MBR_PADS=N` (0–4) joysticks offered; `MBR_PADS_HOST=0|1` read physical pads (default 1 interactive, 0 headless); `MBR_CONTROLS=path`; `MBR_LOG_PADS=1` logs every change of what each joystick reports.
- **Scripts.** `PAD1.A` (south), `PAD1.B`, `PAD1.X`, `PAD1.Y`, `LB RB LT RT BACK START LS RS HOME`, `UP DOWN LEFT RIGHT` (d-pad), `B0`..`B31` work wherever a key name does (`1250 press PAD1.START 4`); `N axis PAD1.LX -0.8` moves a stick (`LX LY RX RY`). `tools/pad_script.py` turns a keyboard script into the same inputs on a controller.
- **Checks.** `tools/pad_check.sh` (a whole VS COM match by keyboard and by controller, with and without joysticks, frame for frame; `BASE=frames.log` adds a baseline), `tools/pad_training.py` (Training Mode: simultaneous presses and opposite directions, keyboard against controller, both players), and in the browser `webrun.mjs --pads FILE` with injected Gamepad API states (`tools/pad_timeline.py` makes them from a native run).
- **Try a real controller (native).** Connect it (USB, or Bluetooth: pair it in System Settings and switch it on), then `make run`. The call log says `input: pad 0 (NAME, standard layout) is player 1`; a pad SDL does not know is listed without "standard layout" and uses raw buttons, hat and axes. If the d-pad does not move, add `dir 1 up b11`-style lines (find the numbers with `MBR_LOG_PADS=1`, which logs what the game receives) or turn the stick off.

## Fullscreen

The game's own full-screen mode and host fullscreen. Findings, design and measurements are in [`PROGRESS-fullscreen.md`](PROGRESS-fullscreen.md); the page side is in [`../web/README.md`](../web/README.md) (section 11).

- **The game's mode.**
  - With "full screen" in the launcher (`app.cfg` +0 = 1, +4 = 16 or 32), the game takes DirectDraw exclusive mode, sets a 640×480 display mode and renders into the back buffer of a flip chain. `hle_ddraw.c` implements that path.
  - 16-bit modes render at 16-bit precision (R5G6B5 GL targets, with the game's dither).
  - 8 bits is reachable only by hand-editing `app.cfg`, and the game then exits: no 3D device renders to 8 bits.
  - On the oracle's state set, game state is identical to windowed except for `app.cfg`'s own bytes. Replays match the reference playback in every mode.
- **Choosing it.**
  - With no `app.cfg` the game starts windowed, as before; an `app.cfg` that says full screen is honoured.
  - `MBR_FULLSCREEN=0|1` and `MBR_COLOR_DEPTH=16|32` override the launcher.
  - A test overlay can also hold its own `app.cfg`. Never edit the game folder's.
- **Host fullscreen.**
  - Natively the window goes to desktop fullscreen (a resize, not a display-mode change) when the game takes exclusive mode, and back when it leaves it.
  - **Alt+Enter** toggles it at any time, and Enter with Alt held does not reach the game. Escape always goes to the game natively, which quits on it as the original does (in the browser Esc is Pause instead: `web/lib/controls-model.js`, `PAGE_PAUSE`).
  - The cursor is hidden in fullscreen.
  - Unattended runs (`MBR_HEADLESS=1`) never go fullscreen.
  - In the browser a page may only go fullscreen during a gesture, so the page does it (`web/lib/fullscreen.js`).

| Variable | Default | Meaning |
|---|---|---|
| `MBR_FULLSCREEN` | from `app.cfg` | `1`: the launcher's "full screen"; `0`: windowed |
| `MBR_COLOR_DEPTH` | from `app.cfg` | `16` or `32`: the launcher's colour depth (full-screen mode only) |
| `MBR_DISPLAY16` | `565` | `555`: 16-bit display modes are X1R5G5B5 instead of R5G6B5 (exercises the game's RGB 555 code) |
| `MBR_DITHER` | `1` | `0`: no dither on 16-bit targets |
| `MBR_HOST_FULLSCREEN` | `1` | native: `1` the window follows the game's mode; `0` only Alt+Enter; `2` start fullscreen |
| `MBR_INTEGER_SCALE` | `0` | native: `1` scales by whole multiples only |
| `MBR_SMOOTH` | `0` | `1` bilinear scaling instead of nearest; `2` sharp bilinear (nearest to the next whole multiple, then bilinear: even pixels at any size); `3` upscale (sharpened Catmull-Rom: smooth curves, crisp edges; falls back to `2` if its shader does not compile). In the browser `2` and `3` also mean the page sizes the canvas's drawing buffer (`2` is the game page's default) |
| `MBR_LOW_LATENCY` | `0` | browser: `1` asks for a canvas the browser shows without waiting for the page's own compositing (WebGL's `desynchronized` hint; the game page's `?lowlatency=1`). The stop log says whether the browser granted it; where it does, the picture may tear |

## Opening movie

The game plays the base game's `MBOP.mpg` (MPEG-1, 640x480, 30 fps, MP2 sound, 86.4 s) through DirectShow as its attract-mode opening: after the title has been left alone for about two minutes (frame ~8,500 in an unpaced run; ~10,300 with sound on), the logos show again and the movie starts. A key press skips it to the title; when it plays to the end the game shows a CPU demo match. Findings, design and measurements: [`PROGRESS-movie.md`](PROGRESS-movie.md).

- **DirectShow** is emulated in `runtime/hle_dshow.c`: the filter graph and the six interfaces the game uses. The movie's timeline is the HLE's own: its duration comes from the file's timestamps, its position from the sound clock, and `EC_COMPLETE` reaches the game's window when the position passes the end. So every build ends the movie on the same frame, decoder or not.
- **Picture and sound** come from `runtime/movie_plmpeg.c`, which uses [pl_mpeg](runtime/third_party/pl_mpeg/README.md) (MIT, vendored with a small fix to its MP2 level) to decode the file through the HLE's file layer. The picture replaces the game's surface in the present while the video window is up (so it is scaled with the window or canvas like the game); the sound is mixed into the DirectSound mixer by stream position, so both follow the sound clock. Without DirectSound ("Sound card not found", or `MBR_SOUND=0`) the movie is silent.
- **While the movie plays the game presents no frames**: its main loop skips the frame limiter and sleeps 10 ms per message-pump pass. `frames.log` therefore jumps across the movie (e.g. frame 8,499 to 8,500 across 86 s), and frame-numbered scripted input (`MBR_INPUT`) cannot act during it; the HLE presents the movie and polls the keyboard from `PeekMessageA`.
- **Unpaced runs** (`MBR_HEADLESS=1`, `make title`, `tools/web_check.sh`) never open the decoder: the movie runs its length on the virtual clock (about 8,600 pump passes, a second or two of CPU) with a black window.

| Variable | Default | Meaning |
|---|---|---|
| `MBR_MOVIE` | `play` (`end` in a paced run that cannot decode the file) | `play`: run the movie for its length; `end` (or `0`): report it finished as soon as it starts (the game then continues as after a full playback: demo match) |
| `MBR_MOVIE_KEY` | | Test aid: `SEC[:DIK]` holds key DIK (default `0x31`, N) for 0.2 s from movie position SEC, to test the skip path in unattended runs |
| `MBR_MOVIE_DECODE` | | Test aid: `1` decodes in unpaced runs too (with `MBR_SOUND=1 MBR_SOUND_CAPTURE=...` the capture holds the movie's sound) |
| `MBR_MOVIE_DUMP` | | Test aid: comma-separated movie positions in seconds; the picture shown there is written to `MBR_OUT/movie_<ms>.png` (derived from the game: keep it in `out/`) |

## WebAssembly build (browser)

The same generated C and runtime, compiled with Emscripten. Decisions, measurements and what was verified are in [`PROGRESS-wasm.md`](PROGRESS-wasm.md).

### Build

```bash
make gen
```
```bash
make wasm-all -j8
```

`make wasm` builds one mode into `out/web/`: `mbr-jspi.mjs` + `mbr-jspi.wasm` (default), or with `WASM_MODE=asyncify` `mbr-asyncify.*`. `make wasm-all` builds both, so the page can pick by browser. Like everything in `out/`, these files are generated from your exe and must never be committed or hosted.

- **Emscripten.** `emcc` is taken from `PATH`; `EMCC=/path/to/emcc` overrides it. No Emscripten port is used (no SDL2, no zlib), so nothing is downloaded during the build.
- **Tested with Emscripten 7.0.1** (Homebrew) and, before that was installed, with 3.1.39 (the copy that Unity's WebGL build support ships, run through `tools/unity_emcc.sh` with a private copy of its library cache). The build uses no version-specific feature on purpose (JSPI is wrapped by the page, see below).
- **Modes.** `jspi`: the wasm is a plain module, and the page wraps the few suspending imports and the entry points with `WebAssembly.Suspending` / `WebAssembly.promising` ([`../web/lib/jspi.js`](../web/lib/jspi.js)). `asyncify`: Binaryen's Asyncify transformation (`-sASYNCIFY=1`), for browsers without JSPI; about 25 % larger.
- **Other variables:** `WASM_GENOPT` (optimisation of the generated code, `-O1`), `WASM_OPT` (link, `-O2`), `WASM_HOST_MB` (memory above the guest space, 64), `WASM_SUFFIX` and `WASM_LDEXTRA`/`EXTRA_CFLAGS` for experiment builds (`WASM_SUFFIX=-names WASM_LDEXTRA=--profiling-funcs` keeps function names in traps).

### Serve and play

```bash
node ../web/tools/serve.mjs
```

It serves `web/` at `http://localhost:8642/` and maps `/build/` to `recompiler/out/web/`. Import your files once on the import page (`/`, see [`../web/README.md`](../web/README.md)), then open `http://localhost:8642/play.html`.

- The page loads the JSPI build when the browser has JSPI and the Asyncify build otherwise (`?mode=jspi|asyncify` forces one). It says so plainly when the files have not been imported or the build is missing.
- Keys are the game's defaults by physical key position: Player 1 arrows and `N M , . J K L` (`N` confirms). The picture is 640x480, scaled to the window with sharp bilinear: the canvas has a buffer in device pixels and the runtime scales into it (`?scale=2` for a fixed size, `?scaling=pixels` for a 640x480 canvas with nearest CSS scaling, `?smooth=1` for bilinear).
- Files the game writes (`cfg.cfg`, `app.cfg`, `_Path.dat`, `Debug.txt`, replays) go to the import module's user area (`mbr/user/ReACT/` in OPFS). The imported files are never modified.
- **Sound** plays once you click or press a key in the page (browsers start audio only after a gesture); until then a button in the bar says so. The game runs meanwhile; nothing it does depends on when audio starts. `?sound=0` turns sound off, `?mute=1` mutes it while the output still runs, `?audioLatency=MS` sets how far the audio plays behind the game (default 25). It goes from the game's mixer on the main thread to an AudioWorklet by message, so no cross-origin isolation is needed. Controllers and remapping: see [Controllers](#controllers).
- OPFS belongs to the origin, port included: import and play on the same host and port.

### Unattended runs and checks

`tools/webrun.mjs` starts a real browser on the page with a run configuration (the same `MBR_*` variables and scripts as the native build) and collects `frames.log`, the frame dumps, the HLE log, the stop summary, frame times and read statistics into `out/webrun/<name>/`. Chrome and Firefox run with their own profiles under `out/browser-profiles/`; Safari has no separate profile, so its runs open tabs in your Safari and use its storage for `localhost:8642`.

```bash
node tools/webrun.mjs import --browser chrome --headless
```
```bash
node tools/webrun.mjs run --browser chrome --headless --name title --env MBR_EXIT_AT=1300 --env MBR_DUMP_AT=60,180,300,600,900,1200
```
```bash
tools/web_check.sh chrome jspi --headless
```

- `import` fills that browser's OPFS from your game folders through the import worker and its checks, without a folder picker (once per browser profile; about 17 s).
- `run` is unpaced on the virtual clock by default, like `MBR_HEADLESS=1` natively; `--paced` runs in real time and needs a visible window. Before each run the user area is emptied and seeded with `cfg.cfg`, `app.cfg`, `_Path.dat` and `replay/*.rpd` from the game folder, so the game sees the same files as a native run with a fresh overlay (`--no-seed`, `--keep-user` change that). The header of `tools/webrun.mjs` lists every option.
- `tools/web_check.sh BROWSER [jspi|asyncify]` runs the start-up, a scripted VS COM match and the playback of the reference replay VS04 natively and in the browser, and compares them: frame dumps pixel for pixel (`--imgdiff`), `frames.log` row for row (`tools/frames_equal.py`), and the replay against the reference playback (`compare_hashes.py --segments`).
- `tools/frame_stats.py out/webrun/<name> --scene 1` prints frame rate and frame-interval statistics for the battle frames of a run.
- `make wasm-node` builds the same wasm with the native file backend for Node; `tools/wasm_node.mjs` runs it up to the first frame (there is no canvas), e.g. with `MBR_STOP_AT=DirectDrawCreateEx` to compare the call log with the native build's.

## Launcher settings

The original's launcher ("Startup Menu", dialog 101, and its "Detailed configuration", dialog 106) is answered by the HLE in place of a user ([`runtime/hle_launcher.c`](runtime/hle_launcher.c)); the full inventory, the file formats and how they were checked are in [`PROGRESS-settings.md`](PROGRESS-settings.md). In the browser, [`../web/settings.html`](../web/settings.html) edits the same choices.

- **The choices come from `app.cfg`**, as in the original: the game loads it before the launcher and the dialog procedure sets its buttons from it, so video mode, colour depth, the six texture depths and "Problem evasion check" reach the game through its own code. With no `app.cfg` (or no `cfg.cfg`: either missing resets both) the game uses its first-start defaults.
- **Full screen** in `app.cfg` is honoured: the game runs its own full-screen mode (see "Fullscreen"). With no `app.cfg` the original's first-start default of full screen becomes windowed, and `MBR_FULLSCREEN` / `MBR_COLOR_DEPTH` override the stored choice.
- **Game speed** is not kept by the game from one start to the next (it resets it to 60 after loading `cfg.cfg`), so it is passed at every start: `MBR_GAME_SPEED=N` opens "Detailed configuration", types N into "Game speed (1-1000)" and confirms it, and the game's own code stores it. Real-time pacing and the virtual clock follow it (1/N s per frame).
- Natively, put an `app.cfg` and `cfg.cfg` (from the settings page's export, a Windows install or an earlier run) in `MBR_OVERLAY` to start with them. The overlay falls back to `MBR_GAME_DIR`'s own files, so a fresh overlay over the Wine install is not a first start.

| Variable | Default | Meaning |
|---|---|---|
| `MBR_GAME_SPEED` | | The launcher's game speed, 1–1000 frames per second (the dialog clamps it); unset leaves it at 60 |
| `MBR_LAUNCHER` | | Tests: comma-separated control IDs clicked in dialog 101 (e.g. `1002,1004`: windowed, 32-bit), as the probe's `MBPROBE_LAUNCHER` under Wine |
| `MBR_LAUNCHER_DETAIL` | | Tests: control IDs clicked in dialog 106 (e.g. `1041,1053`), as `MBPROBE_DETAIL` |

Checks: `node ../web/tools/check-settings-files.mjs RUNS` compares the web codec with config files the original wrote; `node ../web/tests/settings-page.mjs RUNS` drives the settings page in Chrome and compares what it writes ([`PROGRESS-settings.md`](PROGRESS-settings.md), "Verification", says how the reference runs are made).

## Environment variables (runtime)

| Variable | Default | Meaning |
|---|---|---|
| `MBR_GAME_DIR` | `.` | Host folder that is the game's current directory (`mbr.exe`, `.p` archives, cfg files) |
| `MBR_EXE` | `$MBR_GAME_DIR/mbr.exe` | The exe; its SHA-256 must match the generated code |
| `MBR_DRIVE_C` | `$MBR_GAME_DIR/../..` | Host folder that is `C:\` (the base game is read from `C:\Games\MeltyBlood` via `_Path.dat`) |
| `MBR_GUEST_DIR` | `C:\Games\MeltyBloodReACT` | The game folder as the game sees it (`GetModuleFileNameA`) |
| `MBR_OVERLAY` | `out/run/overlay` | Every file the game writes goes here; reads check it first. The game folder is never modified |
| `MBR_LOG` | `out/run/hle.log` | Call log (`-` for stderr) |
| `MBR_STOP_AT` | empty | Import or GetProcAddress name whose first call ends the run (`DirectDrawCreateEx` gives milestone 1's span) |
| `MBR_SOUND` and `MBR_SOUND_*` | | Sound: see [Sound](#sound) |
| `MBR_PADS`, `MBR_PADS_HOST`, `MBR_CONTROLS`, `MBR_LOG_PADS` | | Controllers and key remapping: see [Controllers](#controllers) |
| `MBR_TRAP_CONTINUE` | unset | Log unknown indirect-call targets and continue as if they returned 0, instead of stopping |
| `MBR_INITIAL_ESP` | `0012FF00` | Initial stack pointer (hex); the default puts stack buffers at the same addresses as under Wine |
| `MBR_HEADLESS` | `0` | `1`: hidden window (GL still renders, dumps work); keyboard only from the script; unpaced by default |
| `MBR_PACE` | `1`, `0` if headless | `1`: real time, 60 fps; `0`: as fast as possible on the virtual guest clock |
| `MBR_SCALE` | `1` | Window size = 640x480 × scale (aspect-fit, nearest) |
| `MBR_OUT` | `out/run/frames` | Folder for `frames.log`, `frame_NNNNNN.png` dumps and `mem_*.bin` memory dumps |
| `MBR_EXIT_AT` | `0` | End the run cleanly (exit code 0) after this frame |
| `MBR_DUMP_AT` / `MBR_DUMP_EVERY` | | Dump the render target at these frames (comma-separated) / every N frames |
| `MBR_INPUT` | | Keyboard script, the probe's format (`press`/`down`/`up`/`dump`/`dumpmem`/`waitfor`/`guard`/`exit`; `waitfor ADDR:4 !V max skip`; see `port-work/tools/mbprobe/mbprobe.c`) |
| `MBR_HASH`, `MBR_HASH_RANGES`, `MBR_HASH_MASK` | | Per-frame hashes in `frames.log`, same semantics and output as the probe's `MBPROBE_HASH*`, so `port-work/tools/compare_hashes.py` reads both |
| `MBR_STATESET` | | The oracle's state-set file (`port-work/tools/stateset/stateset.txt`): hash its ranges with its masks, as the probe's `MBPROBE_STATESET` does |
| `MBR_WATCH` | | Up to 8 `ADDR:SIZE` values logged as extra `frames.log` columns (as `MBPROBE_WATCH`), e.g. `0x88babc:4,0xa47354:1` (replay tick, round index) |
| `MBR_DUMPMEM`, `MBR_DUMPMEM_AT` | | Dump `ADDR:LEN[,ADDR:LEN]` of game memory to `mem_FRAME_ADDR.bin` at these frames, without changing the script's timing |
| `MBR_LOG_BIGALLOC` | | Print every `HeapAlloc` of 64 KB or more with its address range (debugging heap placement) |
| `MBR_FILE_TRACE` | | Write every file open, read (with its offset), file-mapping view, `GetFileAttributesA` and `FindFirstFileA` to this file, one tab-separated line each, for the whole run. `../port-work/tools/archive_reads.py` maps the reads to `.p` archive entries and `../port-work/tools/trace_reads.sh` runs every input script with it |
| `MBR_EPOCH` | | Pin the wall clock to this Unix time plus the guest clock. The game seeds its RNG from the date, so this, with a fresh `MBR_OVERLAY`, makes runs repeat exactly |
| `MBR_LOG_FRAMES` | `3` | Log every HLE call until this frame, then each entry point only for its first `MBR_LOG_REPEAT` (20) calls |
| `MBR_LOG_WINDOW` | | `A-B`: log frames A..B in full again, including every draw's state |
| `MBR_WATCHDOG` | `20` if headless | Seconds without a frame before the run stops and prints every fiber's state (native only; in the browser the harness times out) |
| `MBR_FRAMES_LOG` | on | `0`: write no `frames.log` (the game page sets it for interactive play) |
| `MBR_CANVAS_AT` | | Browser only: frames at which the page also captures the canvas itself, after the present (`canvas_NNNNNN.png` next to the dumps) |
| `MBR_LOG_READS` | | One log line per `ReadFile` with a checksum of the data, to compare the file backends |
| `MBR_THREAD_SLICE` | on in real-time runs | `0`: no time slices for background threads. With them (`runtime/hle_thread.c`, "time slices") the battle loader hands back to the main thread when the frame's time is up, its downloads wait without stopping the picture (browser), a thread the main thread waits for skips its sleeps, large music views fill behind the game (`runtime/hle_kernel32.c`), a new track's first buffer is decoded by the stream thread instead of in the frame that starts the track (playback begins when its first half is written), and a stream thread joined in the middle of a refill ends where it sleeps (`runtime/hle_fast.c`). Never on the virtual clock, so unattended runs are unchanged |
| `MBR_THREAD_SLICE_CALLS` | | Tests: on either clock, a background thread hands back after every N system calls instead of by time (repeatable; N=1 is every interleaving the slices can produce) |
| `MBR_THREAD_GAPS` | | `1`: the stop summary reports the longest stretch a background thread ran between two system calls (the least a time slice can be) |
| `MBR_VIEW_LATE` | | Tests: every large file view is read whole, then its tail is hidden and given back only as late as a background fill may ever be. A sound capture equal to the one without it shows the game reads nothing a fill has not delivered |
| `MBR_VIEW_CHECK` | | `1`: when a background fill of a file view has ended, the view is compared with the file (stderr and the stop summary) |
| `MBR_HLE_FAST` | on | `0`: run the lifted code of the three routines that `runtime/hle_fast.c` rewrites by hand (`_ftol`, the MP3 synthesis window, the archive's byte-pair unpacker), remember no unpacked entries, start music tracks as the game does, and leave the music's decode buffer uncleared (so a track with an encoder tag begins, and loops, with 52 ms of whatever that buffer held: [`PROGRESS-audio.md`](PROGRESS-audio.md), "The decoder"). The rewritten routines leave exactly what the lifted ones leave (registers, FPU, stack frames, output), in every kind of run |
| `MBR_HLE_CHECK` | | `1`: run both versions of each rewritten routine on every call and compare everything they leave behind; the stop summary counts calls and differences. `2`: the unpacker's calls from loader threads too (without their sleeps) |
| `MBR_UNPACK_CACHE_MB` | `64` | Unpacked archive entries kept for the next time the game unpacks the same packed bytes (the pictures of one screen are unpacked again for the next; a rematch unpacks everything again). `0`: none. The game page sets 24 on a phone |
| `MBR_PROFILE` | | Native only. `A-B`: sample the program counter 10,000 times a second during frames A..B and list the host functions seen most in the stop summary (`f_ADDRESS` is the guest function at that address) |
| `MBR_UNPACK_LOG` | | `1`: one line on stderr per archive entry that is really unpacked (frame, name, packed and unpacked size) |
| `MBR_LOG_TIMES` | | `1`: every call-log entry starts with the host time in ms (where a long frame's time goes) |
| `MBR_LOG_UNBUFFERED` | | Write the call log unbuffered, so nothing is lost when a run dies in a trap |

In the browser the same variables come from the run configuration (`tools/webrun.mjs --env`); the page sets `MBR_EXE`, `MBR_LOG`, `MBR_OUT` and `MBR_GUEST_DIR` itself, and `MBR_GAME_DIR`, `MBR_DRIVE_C` and `MBR_OVERLAY` have no meaning there (files come from `web/lib/vfs.js`).

## Layout

| Path | What |
|---|---|
| `mbrecomp/pe.py` | PE32 loader (sections, imports) |
| `mbrecomp/discover.py` | Recursive-descent code discovery, jump tables, no-return analysis |
| `mbrecomp/lift.py` | x86 → C lifter |
| `mbrecomp/__main__.py` | Generator driver: seeds, discovery, lifting, report |
| `mbrecomp/winapi_argbytes.txt` | stdcall argument sizes of every export of the DLLs involved, from the mingw-w64 import libraries (public API metadata; regenerate with `tools/gen_argbytes.py`) |
| `seeds.txt` | Known entry points that are only reached through pointers (plan §2.5) |
| `runtime/rt.h`, `rt.c` | CPU state, guest memory, dispatch, traps, x87 helpers, `main()` |
| `runtime/layout.h` | Guest address-space layout |
| `runtime/hle_*.c` | Win32/DirectX HLE: core (thunks, log, callbacks, COM), kernel32, user32/gdi32, `hle_ddraw.c` (DirectDraw/Direct3D 7), `hle_dsound.c` and `hle_sound.h` (DirectSound 8 and the mixer), `hle_frame.c` (limiter override, scripts, dumps), `hle_thread.c` (fibers, guest clock, sound clock), the rest |
| `runtime/hle_file.h`, `hle_file_posix.c`, `hle_file_web.c` | File backend behind the KERNEL32 file calls: host folders with an overlay (native, Node), or `web/lib/vfs.js` (browser) |
| `runtime/gfx.h`, `gfx_gl.c` | Renderer, GLES 3.0 / WebGL2 feature level (one shader) |
| `runtime/host.h`, `host_sdl.c`, `host_web.c` | Window or canvas, GL context, keyboard, clock, frame wait: SDL2 natively, the browser's own APIs in the wasm build |
| `runtime/host_async.h`, `wasm_stack.S` | Browser build: calls that suspend the wasm stack (JSPI or Asyncify), and the shadow-stack pointer setter for JSPI fibers |
| `runtime/png.c` | PNG writer/reader for dumps and `--imgdiff` |
| `PROGRESS-graphics.md` | What the graphics milestone did, how it was checked, plan corrections |
| `PROGRESS-wasm.md` | The WebAssembly build and browser host: decisions, measurements, verification |
| `PROGRESS-audio.md` | Sound: inventory, design, measurements, fidelity, what to listen for |
| `PROGRESS-fullscreen.md`, `runtime/host_display.c` | Full-screen mode and host fullscreen: findings, design, verification; the host side (native SDL2, browser hook) |
| `tools/sound_check.py`, `tests/audio/` | Capture and BGM checks; the game's MP3 decoder on real x86 |
| `tools/compare_trace.py` | HLE log vs Wine relay trace |
| `tools/webrun.mjs`, `web_check.sh`, `wasm_node.mjs` | Unattended browser runs, the browser-vs-native check, the Node runner |
| `tools/sound_servo_sim.mjs` | The page's sound worklet (`../web/lib/audio-worklet.js`, loaded as it is) against a model of the sound device and the game's commits: a start, the device losing time, a stall, devices that take more at a time, a start before the mix's first frame, a worklet clock in coarse steps. Measured: `PROGRESS-audio.md`, last two sections |
| `tools/frames_equal.py`, `frame_stats.py` | Row-for-row comparison of two `frames.log` files; frame-time statistics of a browser run |
| `out/` | Generated: `gen/` (C + `report.txt`), `build/`, `mbr_native`, `run/` (log, overlay), `compare.txt`; `build-wasm/`, `web/` (the wasm builds), `webrun/` (browser run results), `browser-profiles/` |

## How it works

### Discovery (`discover.py`)
- **Seeds:** the PE entry point; `seeds.txt`; Ghidra's function starts if given; every `.text` address used as a `push`/`mov` immediate in discovered code (iterated to a fixpoint); and code pointers stored in `.rdata`/`.data`. A data pointer is accepted only if it is part of a table of code pointers, or an isolated 16-byte-aligned address in undiscovered space; either way it must decode cleanly up to a `ret`/`jmp`. That rule rejects pointer-looking ASCII strings and floats.
- **Functions:** a function is its entry plus everything reachable through jumps. A jump to another function's entry is a tail call; a jump into the middle of another function pulls those instructions in as well (they are emitted twice). Calls to functions that never return (fixpoint over "has a reachable `ret`", plus `ExitProcess` and friends) end the path.
- **Jump tables** `jmp [idx*4+table]`: the index bound comes from the preceding `cmp idx, N` / `and idx, M`, including MSVC's byte-table indirection. MSVC's hand-written `memcpy`/`memmove` uses offset and negative table indices; those tables are bounded by scanning the run of code pointers around the displacement, and reported.

### Lifting (`lift.py`)
- One `void f_XXXXXX(void)` per function. The eight registers are C locals, loaded from the global `cpu` struct on entry and after every call, stored before every call and return (`SYNC_IN`/`SYNC_OUT`). Guest memory is `rd8/16/32`/`wr*` on 32-bit guest addresses.
- **Flags** are C locals. A backward liveness pass decides which flags each instruction must compute; dead flag computations are not emitted. A `jcc`/`setcc` right after its flag setter is fused into a direct comparison (`cmp eax, ebx; jl` → `if ((int32_t)fa < (int32_t)fb)`). Flags normally do not cross calls; where a caller branches on flags right after a direct call (the CRT function `0x46bc95` returns its result in ZF), the callee stores them in `cpu.flags` at `ret` and the caller reloads them.
- **Calls:** `call` pushes the real return address, then calls the C function. Every `ret` records the address it popped, and the caller checks it (`CHECK_RET`), so a wrong stack adjustment or argument count is caught at the first function boundary. Direct calls are C calls; indirect calls and unresolved jumps go through `call_indirect`/`jump_indirect`, which look up the guest-function table or an HLE thunk. An unknown target is a logged trap.
- **Imports** resolve statically (`call [IAT]` → `CALL_IMPORT(n)`). The IAT is also filled with thunk addresses, so `mov reg,[IAT]; call reg` and `GetProcAddress` results dispatch the same way.
- **x87:** an eight-entry stack of IEEE doubles with TOP, status and control words. Precision control 24-bit rounds every result to `float`; 53- and 64-bit keep the double, so 64-bit mode is approximated. `fist`/`fistp`/`frndint` honour the rounding-control bits, which `_ftol` sets to truncate. Results are not rounded to other rounding modes. The build uses `-ffp-contract=off`, because x87 never fuses multiply-add and arm64 clang otherwise would. Transcendentals use libm, which can differ from x87 in the last bits.
- Instructions the lifter cannot handle become a trap that names them, and are listed in `out/gen/report.txt`.

### Runtime and HLE
- **Memory:** a 4 GB `PROT_NONE` reservation with only the used regions committed (`runtime/layout.h`): stack `0x30000–0x130000` (same top as Windows/Wine), the main thread's TEB/PEB at `0x13E000`, HLE-owned guest data `0x140000–0x380000`, HLE thunks `0x380000–0x400000`, the image, guest heap `0x1000000–0x1A000000` (small blocks, regions, `VirtualAlloc`, sound arena). `.text` is mapped read-only. Stray accesses fault with the guest address and function.
- **Memory in the wasm build:** guest address = offset in the wasm memory, so an access is a plain load or store. Emscripten's own data, C stack and heap are linked above the guest space (`-sGLOBAL_BASE` = `GUEST_TOP`, `0x1A000000`, read from `runtime/layout.h` by the Makefile); start-up checks that and stops otherwise. The memory is a fixed 480 MiB of address space (416 MiB of guest space and 64 MiB for the host side), of which a match touches 140 to 260 MiB. The browser has to find that as one block when the build starts, which is why the heap areas are sized from measured peaks (PROGRESS-wasm.md, "Compacted guest layout"). Nothing is protected there: a stray access below 480 MiB goes unnoticed, one above it traps. A heap area that fills up stops the run with a message.
- **Thunks:** every import, `GetProcAddress` result and COM method has a unique address in the thunk range. The guest only ever calls through them.
- **Call log:** relay-shaped, `Call KERNEL32.CreateFileA(0047d03c "_Path.dat",…) ret=0042dd5d` and `Ret … retval=…`, with strings escaped like Wine's `debugstr_a`/`debugstr_w`. Window and dialog procedure calls are logged like Wine's (`Call window proc 0045D380 (hwnd=…,msg=WM_CREATE,…)`). COM calls are logged as `Call COM IDirectDraw::QueryInterface(…)`.
- **Callbacks:** `guest_call` pushes arguments and a sentinel return address, runs the guest procedure, checks it returned to the sentinel and preserved `ebx/esi/edi/ebp`. Window creation sends the message sequence Wine sent (`WM_NCCREATE` … `WM_WINDOWPOSCHANGED`, minus IME and macOS-driver resize messages). `DialogBoxParamA` runs the guest dialog procedure: `WM_INITDIALOG`, then `IDOK` if the procedure has not ended the dialog, like the Phase 0 probe.
- **Return values** follow the reference where the relay trace shows them: `GetVersion` 6.2.9200, code page 1252, standard handles 8/C/10, window handle `0002004A`, and so on. With sound off, `DirectSoundCreate8` fails with `E_INVALIDARG` as in the audio-less reference; the game then shows "Sound card not found.", which the HLE answers with OK.
- **COM:** objects live in guest memory (vtable, refcount, class id) and are recycled when released. Interfaces are declared slot by slot with argument sizes; calling a slot without an implementation stops the run and names it. Implemented: DirectInput8 (keyboard from the host and the script, mouse, virtual joysticks from SDL, the Gamepad API and scripts: see [Controllers](#controllers)), DirectDraw 1/2/7, surfaces 1/3/4/7, clipper, palette, Direct3D 7 and its device, DirectSound 8 with its buffers and notify object. DirectMusic (probe only) is a stub object.
- **Sound:** buffers are PCM rings in guest memory, in an arena of their own (`0x17000000`–`0x1A000000`) so turning sound on moves none of the game's allocations. An integer mixer renders 44,100 Hz stereo on the main thread up to the *sound clock* (real time when paced; unpaced, the virtual clock without its per-query creep), fires notification events as play cursors pass them and wakes the streaming fiber, which the scheduler runs first because the game raised its priority. Events are real auto-/manual-reset objects; `WaitForMultipleObjects` waits for any or all. `MapViewOfFile` (the BGM streamer's window on an MP3 entry) reads a copy into the arena, an awaited read in the browser. The audio device only plays frames already mixed: committed ones and a speculative stretch beyond them that covers main-thread stalls.
- **Heap:** one allocator for every heap handle. Like Windows' and Wine's heaps, large blocks are separate 64 KB-aligned, zeroed regions at base + 0x20 (threshold 0x7F000 bytes **[A]**: recalled, not measured; the blocks involved are 0xb3530 bytes or more); the game keeps pointers into such blocks in its actor structures, so their low bits must not depend on allocation history. HLE-internal memory (surface pixels, fiber stacks) comes from the same region allocator, outside the game's own heap.
- **Graphics:** surfaces are CPU buffers in guest memory, uploaded as RGBA8 textures when dirty, or GL render targets when a device draws to them (read back on `Lock`). Every draw is pre-transformed (`XYZRHW`); positions get D3D's pixel-centre mapping (+0.5), depth is clamped rather than clipped (the fighters are drawn at z ≈ 500), and one shader does the two texture stages, specular add and alpha test. The enumerations offer the lists, names and formats the Wine reference offered (the device capability bits are this HLE's choice); the game picks the T&L HAL device, windowed `DDSCL_NORMAL`, and a 640x480 X8R8G8B8 back buffer.
- **Frame limiter:** `FUN_0040f8a0` is replaced by an override (`RT_IS_OVERRIDE` in `rt.h`, zero cost elsewhere). Per call: frame counter, `frames.log`, script, dumps, message pump, fibers, pacing, present of the back buffer (`0x64837c`), last HRESULT `0x647dd4` = 0.
- **Threads:** each `CreateThread` becomes a cooperative fiber with its own host stack, guest stack, CPU state and TEB. Fibers switch at `Sleep`, waits, `ExitThread` and the limiter. The guest clock (QPC, `GetTickCount`, `timeGetTime`, `rdtsc`, `Sleep`) is real time when paced, and virtual (1/60 s per frame) when not. The scheduler is shared by three switch backends: `ucontext` natively; in the JSPI build one `WebAssembly.promising` call per fiber, parked in a suspending import, each with its own C shadow stack; `emscripten_fiber_t` in the Asyncify build.
- **Browser host:** everything runs on the page's main thread. The game's code returns to the event loop only by suspending its wasm stack, at three kinds of call: the frame wait in the limiter (ended by the `requestAnimationFrame` callback that carries the next 60 Hz deadline; unpaced runs instead yield through a `MessageChannel` every 100 ms), a file read that misses the block cache (awaits the OPFS read; no other fiber runs meanwhile, so to the game the read blocked), and a fiber switch. Keyboard events only write the key table in wasm memory.
- **Launcher default:** with no `app.cfg` (a copy that has never run, which is what a fresh import is) the launcher dialog starts on "full screen"; the HLE picks "windowed" there, as the Phase 0 probe did. An `app.cfg` that asks for full screen is honoured (see [Fullscreen](#fullscreen)).

## Status

Measured on 2026-11-22 against the English v2.0 exe (details in [`PROGRESS-graphics.md`](PROGRESS-graphics.md)):

- **Discovery:** 1,213 functions with the Ghidra seeds (1,194 and 93.93 % without them). Instruction bytes cover 94.11 % of `.text`. The other 27.5 KB are 7.3 KB alignment padding, 8.8 KB jump-table dwords and index bytes, and 11.4 KB of other bytes. The largest of those are a ~6 KB data block inside `.text` (`0x45db10`–`0x45f5xx`, referenced only from data) and ~3 KB of CRT x87 helper code nothing references (around `0x470627`).
- **Lifting:** every discovered function is lifted. One instruction is refused: `out 0x12, eax` at `0x463500` in `0x4634d0`. That function is reached only through the function table at `0x473e20`, and its bytes `E7 12 A6 00 00` sit where a `call` (`E8`) would be expected after three pushes; it traps if it ever runs. 26 jump tables are bounded by the scan (all in CRT `memcpy`/`memmove` plus two game tables), and one benign warning: `0x416e60` reads flags at entry (`pushfd` for the CPUID check). The generator output is byte-identical across runs.
- **Start-up (milestone 1):** 254 HLE calls from the entry point to the first `DirectDrawCreateEx`, matching the Wine relay trace (all value differences classed; see the plan's Phase 2 note).
- **Graphics milestone:**
  - **Title:** reached with 0 unknown-target traps and 0 unimplemented imports or COM slots. Frames 60, 180, 300 (warning screen), 600 and 900 are pixel-identical to the reference screenshots. Frame 1,200 (title) differs in 2 of 307,200 pixels, by 1 level. 351 distinct guest functions are entered by frame 1,300.
  - **Scripts:** the reference's `menu_explore.txt` and `vs_com_record5.txt` run unchanged: menus, replay browser, character select, a full VS COM match, the win screen and SAVE REPLAY (697 functions entered).
  - **Scene lengths** match the reference recording for the title (962 frames), menus (508), character select (459) and win screen (522). Loading takes 27 frames against 51.
  - **Battle state:** battle frame 0 is byte-identical to the reference in the player structures, outside the masked ID fields.
  - **Replays (2026-11-23):** a match recorded natively plays back natively frame for frame (4,443 of 4,445 battle frames on the full state set, the two others being battle frame 0 and a round change, as in the reference). The reference-recorded VS04 plays back natively matching the reference playback on 4,634 of 4,634 battle frames. Replay #8 (3 rounds) matches the reference playback on 11,420 of 11,421 frames on every state-set piece except four that hold handles, heap pointers or masks that changed between state-set versions. See `PROGRESS-graphics.md`.
  - **Pacing:** 60.00 fps paced (frames 60–348). Unpaced it runs about 680 fps, and repeats exactly with `MBR_EPOCH`. Closing the window ends the run cleanly: `WM_CLOSE` → `WM_DESTROY` → the game's `WM_QUIT` → exit code 0.
  - **Debug.txt** matches the reference in the DirectX, DirectDraw and Direct3D sections.
- **Browser milestone (2026-11-23, [`PROGRESS-wasm.md`](PROGRESS-wasm.md)):** measured in Chrome 158, Firefox 160 and Safari 27.0.1 on an Apple M2, with both the JSPI and the Asyncify build.
  - **Title:** reached from imported files with 62,430 HLE calls (the native count), 0 traps, 0 unimplemented imports. Frame dumps at 60, 180, 300, 600, 900 and 1,200 are pixel-identical to the native dumps, and the canvas shows the same pixels.
  - **State:** the scripted VS COM match gives a `frames.log` identical to the native one on 7,672 of 7,672 frames (full state set). The reference replay VS04 plays back identically to native on 8,715 of 8,715 frames and matches the reference playback on 4,634 of 4,634 battle frames.
  - **Speed:** STATUS-SPEED
  - **Size and memory:** STATUS-SIZE
  - **Toolchain caveat:** built with Emscripten 3.1.39 only (the copy inside Unity's WebGL support); no current Emscripten was available.

## Next steps

- Sound: a person listening (`PROGRESS-audio.md`, "What to listen for"); Safari's output measured (it needs a click on the page).
- Rebuild the wasm with a current Emscripten and rerun `tools/web_check.sh`.
- A person playing in the page; settings page (Phase 7); a physical controller (none was connected when controllers were added: [`PROGRESS-gamepads.md`](PROGRESS-gamepads.md)).
- Instruction-level differential tests of the lifter are in `tests/`; x87 checks against the probe's FPU logging are still open.
- Performance: fewer register syncs around calls, a direct-mapped dispatch table.
- A smaller wasm memory still, for small devices (480 MiB of address space now). What is left to take: 32 MiB of the host side's 64 (about 11 MiB used in a fight; not measured during the opening movie), and the regions' headroom (304 MiB for a worst measured peak of 193 MiB).
