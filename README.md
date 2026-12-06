# MELTY BLOOD Re·ACT Final Tuned — Static Recompiler

Static x86-to-C recompiler, Win32/DirectX HLE runtime, Wine reference oracle, and bring-your-own-files browser frontend for **MELTY BLOOD Re·ACT Final Tuned** (PC). The game executable is lifted offline to C once and compiled either natively (macOS / SDL2 / OpenGL) or to WebAssembly (JSPI + Asyncify / WebGL2 / AudioWorklet).

No game files, generated C, or build outputs are committed (`.gitignore` is an allowlist).

The companion web deployment — with pre-bundled hosting layout, mobile touch controls, move-list guide, and soundtrack player — lives at [waifwu/meltyreact](https://github.com/waifwu/meltyreact) and runs live at [meltyreact.pages.dev](https://meltyreact.pages.dev/).

## Target

- **Executable:** `mbr.exe` from the mirror moon English v2.0 patch — 585,728 bytes, SHA-256 `2dbfbf2fc32042cce18208c77373e716eebaca7dd487337f773972116691a9aa`. The unpatched disc executable (548,864 bytes) is not supported.
- **Game data:** 16 files total across Re·ACT (`mbr.exe`, `00.p`–`07.p`, `00ft.p`, `10.p`) and base MELTY BLOOD (`data00.p`–`data03.p`, `MBOP.mpg`), 2.05 GB on disk (~1.44 GB after the browser importer trims unreachable `.p` archive entries).

## Repository layout

| Path | Description |
|---|---|
| [`recompiler/`](recompiler/README.md) | Python x86→C lifter (`mbrecomp/`), Win32/DirectX C runtime (`runtime/`), differential instruction tests (`tests/`), and verification tools (`tools/`). |
| [`web/`](web/README.md) | Dependency-free ES-module browser frontend: OPFS asset importer (`index.html`), game runner (`play.html`), launcher settings (`settings.html`), key/gamepad remapper (`controls.html`), VFS (`lib/vfs.js`), and Node/browser tests. |
| [`port-work/`](port-work/README.md) | Wine reference runner (`run_reference.sh`), `dinput8.dll` instrumentation probe (`tools/mbprobe/`), oracle state-set definition (`tools/stateset/`), input scripts, and archived replay logs (`replays/`). |
| [`BROWSER_PORT_PLAN.md`](BROWSER_PORT_PLAN.md) | Original architecture and reverse-engineering plan. |

## Prerequisites

- **Lifter:** Python 3.11+ (`make venv` installs `iced-x86`).
- **Native macOS build:** Xcode CLI tools (`clang`) and SDL2 (`brew install sdl2`).
- **WebAssembly build:** Emscripten (`emcc`).
- **Web frontend & tests:** Node.js 20+.
- **Asset extraction (optional):** `7zz` (`brew install sevenzip`) and `bsdtar`.

## Quick start

Pass `GAME_DIR=/path/to/MeltyBloodReACT` (and `DRIVE_C=/path/to/drive_c` so `C:\Games\MeltyBlood` resolves) if your game files are not under `port-work/prefix/drive_c/Games/MeltyBloodReACT`.

```bash
# 1. Generate C from your mbr.exe and build native + WebAssembly targets
cd recompiler
make venv            # once
make gen             # mbr.exe -> out/gen/*.c
make build -j8       # -> out/mbr_native
make wasm-all -j8    # -> out/web/mbr-{jspi,asyncify}.{mjs,wasm}

# 2. Run natively (opens a 640x480 window, 60 fps, sound on)
make run

# 3. Serve the browser frontend (maps /build/ -> recompiler/out/web/)
node ../web/tools/serve.mjs
# Open http://localhost:8642/ to import your game files into OPFS,
# then open http://localhost:8642/play.html
```

To extract game files directly from your disc images and patch:

```bash
bash web/tools/extract.sh "/path/to/collection" "/path/to/output"
node web/tools/check-real.mjs "/path/to/output"
```

## Architecture notes

- **Lifting (`recompiler/mbrecomp/`):** Recursive-descent discovery from the PE entry point, `seeds.txt`, and code pointers in data sections, with jump-table and no-return analysis. Emits one C function per guest routine (`void f_XXXXXX(void)`), fused flag checks, x87 emulation (`-ffp-contract=off`), and static IAT dispatch.
- **Memory layout (`recompiler/runtime/layout.h`):** Fixed 480 MiB WebAssembly linear memory: 416 MiB guest address space (`0x00000000`–`0x1A000000`) plus 64 MiB host (`GLOBAL_BASE` is read from `layout.h` by the Makefile). Native builds reserve a 4 GiB `PROT_NONE` region and commit active segments. Game writes go exclusively to an overlay (`MBR_OVERLAY` natively, OPFS `mbr/user/` in the browser).
- **Graphics (`hle_ddraw.c`, `gfx_gl.c`):** DirectDraw 7 / Direct3D 7 translated to a single-shader OpenGL / WebGL2 renderer with GL state caching, draw batching, 16-bit dithered render targets, GPU colour-keyed blits, and sharp-bilinear / Catmull-Rom upscaling.
- **Audio (`hle_dsound.c`, `web/lib/audio-worklet.js`):** DirectSound 8 44.1 kHz integer mixer driven on the guest/sound clock with speculative look-ahead and an AudioWorklet playhead servo (25 ms default latency, no `SharedArrayBuffer` / COOP-COEP required).
- **Threads & pacing (`hle_thread.c`, `hle_frame.c`):** Cooperative fibers (`ucontext` natively, JSPI stack switching or Asyncify in WebAssembly) with time-sliced background loading and display-synced frame pacing.
- **Input & movie (`hle_input.c`, `hle_dshow.c`, `movie_plmpeg.c`):** DirectInput 8 keyboard and virtual joysticks (SDL2 / Gamepad API), plus DirectShow HLE backed by vendored `pl_mpeg` for `MBOP.mpg`.
- **Fast paths (`hle_fast.c`):** Bit-exact C implementations of `_ftol`, the MP3 synthesis window, and the `.p` byte-pair unpacker (with an entry cache); disable with `MBR_HLE_FAST=0` or cross-check against lifted code with `MBR_HLE_CHECK=1`.

## Verification

```bash
# Lifter differential tests against x86 (requires Wine + mingw-w64)
make -C recompiler/tests

# Browser vs native parity (title, VS COM match, VS04 replay)
cd recompiler && tools/web_check.sh chrome jspi --headless

# Web frontend unit & browser OPFS tests
node --test web/tests/node/
node web/tests/run-browser.mjs chrome firefox
```

## Further reading

- [`recompiler/README.md`](recompiler/README.md) — build flags, HLE internals, `MBR_*` environment variables, and controls config format.
- [`web/README.md`](web/README.md) — OPFS layout, archive trimming, `lib/vfs.js` API, URL parameters, and browser quirks.
- [`port-work/README.md`](port-work/README.md) — Wine reference setup, probe DLL, and oracle replay scripts.
- `recompiler/PROGRESS-*.md` — detailed design notes and measurements for graphics, audio, WebAssembly, gamepads, fullscreen, settings, movie playback, and lifter tests.
