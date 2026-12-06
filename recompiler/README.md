# recompiler — x86 → C Recompiler & Runtime (`mbr.exe`)

Static recompiler and Win32/DirectX HLE runtime for MELTY BLOOD Re·ACT Final Tuned (`mbr.exe`, English v2.0, SHA-256 `2dbfbf2fc32042cc…`). Generates C into `out/gen/` and compiles either a native macOS binary (`out/mbr_native`) or WebAssembly modules (`out/web/mbr-{jspi,asyncify}.{mjs,wasm}`).

Everything under `out/` is derived from `mbr.exe` and is excluded by `.gitignore`.

## Requirements

- **Native macOS:** Xcode CLI tools (`clang`), SDL2 (`brew install sdl2`), Python 3.11+ (`make venv` installs `iced-x86`).
- **WebAssembly:** Emscripten (`emcc`, tested with 7.0.1) and Node.js 20+.
- **Game files:** Pass `GAME_DIR=/path/to/MeltyBloodReACT` (defaults to `../port-work/prefix/drive_c/Games/MeltyBloodReACT`). `DRIVE_C` defaults to `$(GAME_DIR)/../..` so `C:\Games\MeltyBlood` resolves via `_Path.dat`.

## Make targets

| Target | Output / action |
|---|---|
| `make venv` | Create `.venv/` and install Python dependencies (`requirements.txt`). |
| `make gen` | Lift `$(GAME_DIR)/mbr.exe` to C in `out/gen/` + `out/gen/report.txt`. |
| `make build -j8` | Compile `out/mbr_native`. |
| `make run` | Run `out/mbr_native` in a 640×480 window at 60 fps with sound and pads enabled. |
| `make title` | Headless run to frame 1,300; diffs frames 60–1,200 against `REF_SHOTS`. |
| `make compare REF_TRACE=…` | Compare `out/run/hle.log` against a Wine `+relay` trace up to `DirectDrawCreateEx`. |
| `make wasm -j8` | Build WebAssembly into `out/web/` (`WASM_MODE=jspi` default, or `asyncify`). |
| `make wasm-all -j8` | Build both `mbr-jspi` and `mbr-asyncify`. |
| `make wasm-node` | Build a headless Node wasm binary (`WASM_FILES=posix`) for `tools/wasm_node.mjs`. |
| `make clean` / `make wasm-clean` | Remove native / WebAssembly build artifacts under `out/`. |

Useful build overrides: `EXTRA_CFLAGS=-DRT_COVERAGE` (count entered guest functions), `-DRT_TRACE` (64-entry call ring printed on traps), `-DRT_WATCH=0xADDR` (log guest dword writes), `WASM_SUFFIX=-names WASM_LDEXTRA=--profiling-funcs`.

## Directory layout

| Path | Responsibility |
|---|---|
| `mbrecomp/pe.py` | PE32 section & import loader. |
| `mbrecomp/discover.py` | Recursive-descent discovery, jump-table bounds, no-return analysis. |
| `mbrecomp/lift.py`, `forms.py` | x86 → C lifter and instruction-form classification. |
| `mbrecomp/__main__.py` | Generator CLI (`python -m mbrecomp --exe … --out …`). |
| `mbrecomp/winapi_argbytes.txt` | stdcall stack-cleanup sizes (regenerate with `tools/gen_argbytes.py`). |
| `seeds.txt` | Entry points only reached indirectly (callbacks, thread procs, vtables). |
| `runtime/rt.h`, `rt.c` | CPU/x87 state, guest memory helpers, indirect dispatch, traps, `main()`. |
| `runtime/layout.h` | Guest address-space constants (480 MiB total wasm memory: 416 MiB guest up to `0x1A000000` + 64 MiB host). |
| `runtime/hle_core.c` | Import thunks, Wine-compatible call logging, guest callbacks, COM object pool. |
| `runtime/hle_kernel32.c`, `hle_user32.c`, `hle_misc.c` | Win32, registry, dialog/window messaging, DirectInput8/DirectMusic stubs. |
| `runtime/hle_ddraw.c`, `gfx.h`, `gfx_gl.c` | DirectDraw 7 / Direct3D 7 HLE over OpenGL / WebGL2 (batched draws, state cache, scaling shaders). |
| `runtime/hle_dsound.c`, `hle_sound.h` | DirectSound 8 HLE and 44.1 kHz stereo integer mixer with speculative look-ahead. |
| `runtime/hle_dshow.c`, `movie_plmpeg.c` | DirectShow HLE and vendored `pl_mpeg` decoder for `MBOP.mpg`. |
| `runtime/hle_input.c`, `host_pad.c` | Keyboard/virtual joystick input (SDL2 / Gamepad API / scripts). |
| `runtime/hle_frame.c` | Frame-limiter override (`FUN_0040f8a0`), scripts, frame/memory dumps, state hashing. |
| `runtime/hle_thread.c` | Cooperative fiber scheduler (`ucontext`, JSPI, Asyncify), guest/sound clocks, time slicing. |
| `runtime/hle_launcher.c` | Answers the Startup Menu (`101`) and Detailed Configuration (`106`) dialogs from `app.cfg`. |
| `runtime/hle_fast.c` | Bit-exact C overrides for `_ftol`, MP3 synthesis window, and `.p` unpacker (+ cache). |
| `runtime/hle_file_*.c` | File backends: host folder + overlay (`posix`) or `web/lib/vfs.js` (`web`). |
| `runtime/host_sdl.c`, `host_web.c`, `host_display.c`, `host_async.h`, `wasm_stack.S` | Native SDL2 and browser WebGL2/JSPI/Asyncify host glue. |
| `tests/` | Differential lifter test suite against Wine x86 (`make -C tests`) and `tests/audio/` MP3 oracle. |
| `tools/` | `webrun.mjs`, `web_check.sh`, `compare_trace.py`, `sound_check.py`, `pad_check.sh`, `pace_sim.mjs`, `sound_servo_sim.mjs`. |

## Architecture highlights

- **Lifting:** Registers are local C variables synced across calls (`SYNC_IN`/`SYNC_OUT`). A backward liveness pass eliminates dead flag computations and fuses `cmp`/`test` + `jcc`/`setcc`. `call` checks popped return addresses (`CHECK_RET`) to catch calling-convention mismatches immediately. Unknown indirect targets trap with address and context.
- **x87:** 8-slot IEEE double stack; 24-bit precision control rounds results to `float`, and `fist`/`fistp`/`frndint` honor rounding bits. Compiled with `-ffp-contract=off` to match x87 non-fused arithmetic.
- **Wasm memory & stack switching:** Guest address equals linear-memory offset (`0x0`–`GUEST_HEAP_HI`). `GLOBAL_BASE` is extracted from `runtime/layout.h` so Emscripten's heap and stack sit strictly above guest memory (`ALLOW_MEMORY_GROWTH=0`). In `jspi` mode the wasm stays plain and `web/lib/jspi.js` wraps suspending imports; `asyncify` uses Binaryen's transform.
- **Audio & pacing:** The mixer runs on the main thread up to the sound clock and writes a speculative look-ahead buffer to absorb stalls. Paced frames present before waiting for vsync; a hitch resets the cadence. Background loader fibers run in time slices during real-time play (`MBR_THREAD_SLICE`). Unattended runs (`MBR_HEADLESS=1`) execute deterministically on a virtual 1/60 s clock with sound off by default.

## Runtime environment variables

Pass via shell natively or `--env KEY=VAL` with `tools/webrun.mjs`:

| Variable | Default | Purpose |
|---|---|---|
| `MBR_GAME_DIR` / `MBR_EXE` / `MBR_DRIVE_C` | `.` / `$MBR_GAME_DIR/mbr.exe` / `../..` | Game folder, exe path (SHA-256 checked), and virtual `C:\` root (native). |
| `MBR_OVERLAY` / `MBR_OUT` / `MBR_LOG` | `out/run/{overlay,frames,hle.log}` | Write-overlay folder, frame/hash output folder, and HLE call log (`-` for stderr). |
| `MBR_HEADLESS` / `MBR_PACE` | `0` / `1` (`0` if headless) | Headless offscreen mode / real-time vs virtual-clock pacing. |
| `MBR_EXIT_AT` / `MBR_STOP_AT` | `0` / unset | Stop cleanly at frame N, or on first call to a named Win32 import. |
| `MBR_EPOCH` | unset | Pin wall clock (Unix timestamp) for deterministic RNG and replays. |
| `MBR_INPUT` | unset | Input/dump script in probe format (`press`/`down`/`up`/`waitfor`/`guard`/`dump`/`exit`). |
| `MBR_DUMP_AT` / `MBR_DUMP_EVERY` | unset | Save back-buffer PNGs (`frame_NNNNNN.png`) at listed frames or every N frames. |
| `MBR_STATESET` / `MBR_HASH` / `MBR_WATCH` | unset | Per-frame memory hashing (`frames.log`) compatible with `port-work/tools/compare_hashes.py`. |
| `MBR_SOUND` / `MBR_SOUND_OUT` | on when paced, off unpaced | Emulate DirectSound (`1`/`0`) / open audio device (`1`/`0`). |
| `MBR_SOUND_LATENCY` / `MBR_SOUND_AHEAD` | `30` native, `25` web / `300` | Audio target lag and speculative mix horizon (ms). |
| `MBR_SOUND_CAPTURE` / `MBR_SOUND_LOG` | unset | Capture 44.1 kHz stereo WAV / write `sound.log`. |
| `MBR_FULLSCREEN` / `MBR_COLOR_DEPTH` | from `app.cfg` | Override launcher exclusive fullscreen (`0`/`1`) and depth (`16`/`32`). |
| `MBR_SMOOTH` / `MBR_SCALE` / `MBR_INTEGER_SCALE` | `0` (`2` in web) / `1` / `0` | Scaling (`0` nearest, `1` bilinear, `2` sharp bilinear, `3` Catmull-Rom upscale), native scale, integer lock. |
| `MBR_GAME_SPEED` | `60` | Launcher frame rate (1–1000 fps). |
| `MBR_MOVIE` | `play` | `play` or `end` (skip `MBOP.mpg` immediately for unattended runs). |
| `MBR_PADS` / `MBR_PADS_HOST` / `MBR_CONTROLS` | `2` (`0` headless) / `1` (`0` headless) / unset | Virtual DirectInput joysticks, physical pad polling, and key/pad mapping file. |
| `MBR_HLE_FAST` / `MBR_HLE_CHECK` | `1` / `0` | Toggle hand-written hot paths / cross-check every call against lifted code. |
| `MBR_THREAD_SLICE` / `MBR_UNPACK_CACHE_MB` | `1` paced / `64` | Time-sliced background threads / unpacked archive entry cache size. |
| `MBR_LOG_FRAMES` / `MBR_LOG_WINDOW` / `MBR_PROFILE` | `3` / unset / unset | Call-log verbosity and native PC profiler (`A-B` frame range). |

### Controls config (`MBR_CONTROLS=path`)

```text
key P1.A 0x10        # DirectInput scancode (hex) for P1.*/P2.* (UP DOWN LEFT RIGHT A B C D AD AB ABC) or PAUSE
pad 1 auto           # auto | none | id TEXT
deadzone 0.40        # left-stick neutral radius (0..0.95)
stick on             # on | off
dir 2 up b12         # extra direction binding for non-standard pads (bN, aN+, aN-)
```

Button mappings stored in encrypted `cfg.cfg` can be edited via `node ../web/tools/cfgcfg.mjs set OVERLAY/cfg.cfg 1 A=4 D=1` (never edit `cfg.cfg` manually; invalid checksums reset it).

## Testing & verification

```bash
# Instruction-level lifter tests against Wine x86
make -C tests

# Audio & MP3 decoder oracle
.venv/bin/python tools/sound_check.py out/run/snd --bgm --game "$GAME_DIR" --base-game "$DRIVE_C/Games/MeltyBlood"
tests/audio/check_mp3.sh

# Headless browser import + native-vs-browser verification
node tools/webrun.mjs import --browser chrome --headless
tools/web_check.sh chrome jspi --headless

# Controller parity (keyboard vs virtual controller)
tools/pad_check.sh

# Compare native frames or PNGs directly
out/mbr_native --imgdiff ref.png test.png diff.png
```

Deep-dive design notes and historical measurements live in `PROGRESS-*.md` in this folder.
