# WebAssembly build and browser host: progress notes (2026-11-23)

Branch `claude/trusting-curie-c91735`. First milestone of Phase 5 of [`../BROWSER_PORT_PLAN.md`](../BROWSER_PORT_PLAN.md): the recompiled game built to WebAssembly and running in a browser tab on the files that `web/`'s import page put into OPFS.

**Status, added by the coordinating session on 2026-11-24:** this record is unfinished. The work was stopped before the timing measurements, so every "not measured" below marks a table that was planned and never filled. The correctness results were repeated independently for Chrome with the JSPI build after a rebuild from this branch (`tools/web_check.sh chrome jspi --headless`): title frames pixel-identical to native, the scripted match identical on 7,672 of 7,672 frames, and the VS04 playback matching the reference playback on 4,634 of 4,634 battle frames. The Firefox, Safari and Asyncify results are the original session's and were not repeated.

Everything below was measured on 2026-11-23 on one machine: Apple M2 (8 cores), macOS 27.0, a 60 Hz display, Chrome 158, Firefox 160, Safari 27.0.1, Node 26.13. Usage is in [`README.md`](README.md) ("WebAssembly build"). Nothing generated is tracked: builds, run results and the test browser profiles stay in `out/`.

## Result against the task's "done" list

| Item | Status |
|---|---|
| Starts in the browser from imported files, reaches the title, no trap, no unimplemented import or COM slot | **Done** in Chrome, Firefox and Safari, with both builds (JSPI and Asyncify). Start-up to frame 1,300: 62,430 HLE calls (the native count), 0 unknown-target traps, 0 unimplemented imports, exit code 0. A copy that has never run (only the 16 imported files, no `app.cfg`) also reaches the title, after an HLE fix (see "Findings") |
| Frame dumps at 60, 180, 300, 600, 900 and 1,200 compared with the native build's | **Done.** All six are pixel-identical to the native dumps (0 of 307,200 pixels differ) in all three browsers and both builds. So they relate to the original as the native ones do: 60–900 identical to the reference screenshots, 1,200 differing in 2 pixels by 1 level. The canvas itself, captured after the present at frames 300 and 1,200, is pixel-identical to the dump of its frame |
| Scripted run with the same pinned clock and script as a native run: `frames.log` state hashes compared | **Done.** `vs_com_record5.txt` (title, menus, character select, a whole VS COM match, win screen, SAVE REPLAY): **7,672 of 7,672 frames identical** to the native `frames.log` in every column but elapsed time, 6,202 of them with the oracle's full state set (121 pieces). Same in all three browsers and both builds. The HLE call count is the native one too (1,042,179) |
| Replay VS04 (recorded in the original) played and compared with the reference playback | **Done.** 8,715 of 8,715 frames identical to the native playback, and **4,634 of 4,634 battle frames** match the reference playback frame for frame (3 segments, offsets 15/16/17, exactly as the native build), in all three browsers and both builds. A paced (real-time) playback also matches on 4,634 of 4,634 |
| Frame rate and frame-time stability during a match, paced and unpaced, in Chrome, Firefox and Safari | **Not done.** The session was stopped before the timing runs; "Frame rate" below is empty |
| wasm size and cold-start time | **Partly.** Sizes of the two builds are under "Size". Cold-start time was not measured as a table; single unpaced headless Chrome runs showed the first frame 0.7–1.1 s after navigation |
| Native build still passes `make title`; lifter suite passes | **Done.** `make title`: frames 60–900 identical, 1,200 2 pixels by 1 level (unchanged). Native `frames.log` of both scripted runs identical to the logs taken before any change. `make -C tests`: PASS, 326,875 inputs, 0 failures |
| README documents the wasm build; this file; everything committed; nothing generated tracked | Done |

**Toolchain:** Emscripten was not installed when the work started. Until the user approved `brew install emscripten` (7.0.1, through the coordinating session), the build was made with the Emscripten 3.1.39 that Unity's WebGL build support had put on this machine. Every check in this file passed with both compilers; the numbers are for 7.0.1 unless marked. See "Toolchain".

## What was built

| File | What |
|---|---|
| `Makefile` | `wasm`, `wasm-all`, `wasm-node`, `wasm-clean`; web-only sources kept out of the native build |
| `runtime/rt.h`, `rt.c` | `GPTR()`: guest address to host pointer. Native keeps `g_mem`; wasm maps guest addresses straight onto linear memory. wasm `mem_init` only checks the link layout. `mbr_main` entry point |
| `runtime/layout.h` | Main TEB/PEB moved from `0x7FFDE000` to `0x13E000` (both builds), `GUEST_TOP` |
| `runtime/hle_file.h`, `hle_file_posix.c`, `hle_file_web.c` | File backend behind the KERNEL32 file calls. The POSIX/overlay code moved out of `hle_kernel32.c` unchanged; the web backend calls `web/lib/vfs.js` |
| `runtime/hle_thread.c` | One scheduler, three fiber-switch backends (ucontext, JSPI, Asyncify); browser real-time clock that never repeats a value |
| `runtime/host_web.c`, `host_async.h`, `wasm_stack.S` | Browser host: canvas + WebGL2 context, keyboard, clock, frame wait; the macro for calls that suspend the wasm stack; shadow-stack pointer setter |
| `runtime/hle_frame.c` | Browser pacing path, `MBR_CANVAS_AT`, `MBR_FRAMES_LOG=0`; the watchdog is native-only |
| `runtime/png.c` | `-DMBR_NO_ZLIB`: PNG writer with stored deflate blocks, so the wasm build needs no zlib |
| `runtime/hle_user32.c` | Launcher picks windowed mode when there is no `app.cfg` |
| `runtime/hle_core.c`, `hle_kernel32.c` | Stop summary handed to the page; `MBR_LOG_UNBUFFERED`, `MBR_LOG_READS` |
| `../web/play.html`, `play.js`, `lib/jspi.js` | The game page and the JSPI wrapping |
| `../web/tools/serve.mjs` | Maps `/build/` to `recompiler/out/web/`, streams files, `.wasm` type, request hook |
| `../web/tests/dev-import.html` | Import (or clear) without a folder picker, for the harness |
| `../web/README.md` | Section 9: the game page and how it uses `vfs.js` |
| `tools/webrun.mjs`, `web_check.sh`, `wasm_node.mjs`, `unity_emcc.sh` | Unattended browser runs, the browser-vs-native check, the Node runner, the toolchain wrapper |
| `tools/frames_equal.py`, `frame_stats.py` | Row-for-row `frames.log` comparison; frame-time statistics |

`gfx_gl.c` needed no change: its `#version 300 es` path worked as written.

## Toolchain

- **Emscripten 7.0.1 from Homebrew** (`brew install emscripten`; approved by the user through the coordinating session). Only the `emscripten` and `yuicompressor` formulae were added: Homebrew also wanted to upgrade 12 installed dependencies (node, openjdk and others), which the approval did not cover, so the install used `--ignore-dependencies` and upgraded nothing. Emscripten builds its system libraries into its own cache on first use; that is the only other thing it wrote.
- **Build time** for one mode from scratch: about 8–10 s with `-j8` once the system libraries are cached.
- **Also built and checked with Emscripten 3.1.39** (the copy inside Unity's WebGL build support, run through `tools/unity_emcc.sh` with a private cache copy), before the install was approved. Every check below first passed with that compiler, then again with 7.0.1. Measurements are for 7.0.1 unless marked.
- **One change for 7.0.1:** it rejects hex values for size settings, so `-sGLOBAL_BASE` is given in decimal. Nothing else differed.
- **No ports:** the host layer uses Emscripten's own HTML5/WebGL API instead of the SDL2 port, and PNG dumps do not use zlib, so the build downloads nothing.
- **Version independence, on purpose:** JSPI is wrapped by the page (below), the shadow-stack pointer is set by our own three-line assembly function, and the page gets the wasm memory from the runtime instead of relying on which views Emscripten exports. The same sources build unchanged with 3.1.39 and 7.0.1. Start-up checks that the link put Emscripten's data above the guest space and stops with a message otherwise.

## Decisions, with measurements

### 1. Memory: identity mapping

**Chosen: guest address = offset in the wasm memory**, with Emscripten's own data moved above the guest space.

- `rd32(a)` is `*(uint32_t *)a`: no base register, no add, nothing to reload after a store.
- Link: `-sGLOBAL_BASE=0x30000000` (= `GUEST_TOP`). Measured layout: host static data `0x30000000–0x30145fac` (1.3 MiB), C stack `0x30145fb0–0x30345fb0` (2 MiB), malloc heap from there, memory size 832 MiB fixed (`GUEST_TOP` + 64 MiB). Linear memory starts zeroed and Emscripten touches nothing below the global base (checked with a toy program first), so the guest space needs no set-up. `mem_init` asserts all of this at start-up.
- **Layout change needed:** the main thread's TEB and PEB sat at `0x7FFDE000`, which alone would have forced a 2 GiB memory. They moved into the unused 64 KiB between the stack top and the HLE data (`0x13E000`), in both builds. The game only reaches them through `fs:`; native `frames.log` hashes and title frames are unchanged by the move. The rest of the guest layout is the native one, address for address, which is what makes the browser's memory comparable with native byte for byte.
- **Cost of the alternative (a base pointer):** not measured.
- **Memory budget for a full match:**

  | | Value |
  |---|---|
  | wasm memory (address space, fixed) | 832 MiB |
  | Guest pages holding anything but zeros, at the title | 43.2 MiB |
  | Same after a full VS COM match (`rec5`) / after the VS04 playback | 131.8 MiB / 135.4 MiB |
  | Highest guest address used | `0x105d0000` / `0x10ab0000` (267 MiB) |
  | Host side (static data, stack, malloc) | 4.4–4.7 MiB non-zero of 64 MiB |
  | Guest heap high-water marks (same natively) | small blocks to `0x0141b668` (4.1 MiB above the heap base); regions to `0x10ab0000` |

  So a match needs about 140 MiB of real memory, counted as 64 KiB pages with a non-zero byte at the end of the run. The 832 MiB is address space: the region allocator starts at `0x08000000`, `VirtualAlloc` at `0x20000000`, and the host data must sit above all of it. On a 64-bit desktop browser untouched pages cost nothing. A phone would need a compacted layout (see "Next steps").
- **What is lost:** native stray accesses fault (`PROT_NONE`, read-only `.text`). In the wasm build an access below 832 MiB succeeds silently, and one that lands in `0x30000000–0x34000000` would corrupt host data. No run here made one (the one out-of-bounds trap met was my own bug, see "Findings").

### 2. Stack switching: JSPI by default, Asyncify as the fallback, both supported

Both builds come from the same source. `MBR_ASYNC_JS` (`runtime/host_async.h`) defines a call that suspends the wasm stack; there are five: frame wait, sleep, event-loop yield, awaited file read, fiber switch.

- **JSPI build.** The wasm is an ordinary module. Each suspending import returns a promise, and `web/lib/jspi.js` wraps those imports in `WebAssembly.Suspending` and the two entry points in `WebAssembly.promising` when it instantiates the module. This does not use Emscripten's own JSPI support (`-sJSPI`), so the same sources work with any Emscripten version: 3.1.39's support targets the older JSPI API (`new WebAssembly.Function(..., { promising: 'first' })` in its `library_async.js`), which the current browsers do not have. 7.0.1's `-sJSPI` was not tried. The wrapper is 50 lines.
  - Fibers: each guest thread is one call of the promising export `mbr_fiber_entry`; a switch parks the running stack in the suspending import `js_fiber_switch`, and a microtask starts or resumes the other. Every fiber is entered from the event loop, never nested in another. A finished fiber parks on a promise nobody holds.
  - Each fiber gets its own C shadow stack (512 KiB, malloc), and the shadow-stack pointer and limits are swapped by hand at each switch, because the engine only switches the wasm value stacks.
- **Asyncify build.** `-sASYNCIFY=1`, `EM_ASYNC_JS`, and `emscripten_fiber_t` for the fibers. Asyncify instruments every function that can be on the stack at a suspension, which here is practically all of them, because guest calls go through `call_indirect`.
- **The scheduler is shared** (`schedule`, `runnable`, the clock), so the order in which fibers run is the same in all three backends. Measured: 1,436 fiber switches in the scripted match and 24 in the replay playback, natively and in every browser.

Measured (sizes of the two builds; unpaced frame rate of the battle frames of the VS04 playback, mean of 3 runs):

Sizes are under "Size". The frame-rate comparison of the two builds was not measured, so the choice of JSPI as the default rests on it being the smaller build and needing no instrumentation, not on a measured frame-time difference.

**What each browser gets:** the page loads the JSPI build when `WebAssembly.Suspending` and `WebAssembly.promising` exist, else the Asyncify build. Chrome 158, Firefox 160 and Safari 27.0.1 all have JSPI without flags, so all three get the JSPI build; the Asyncify build is for older versions (the plan cites Chrome before 137, Firefox before 153, Safari before 27). It was run here in the three current browsers by forcing `?mode=asyncify`; no old browser was tried.

### 3. Host model: main thread, stack switching, asynchronous reads

**Chosen: the plan's default (§4.4).** The game runs on the page's main thread; `vfs.js` is mounted in `async` mode; a `ReadFile` first tries the synchronous path (a block-cache hit) and only a miss suspends the wasm stack on the OPFS read. While a read is awaited nothing else runs: no other fiber is resumed, so to the game the read blocked, and the execution order is the native one.

Why not the Worker with synchronous access handles:

- **The Worker would not remove stack switching.** Guest threads need it in any case, and so does the frame wait unless the Worker blocks on `Atomics.wait`, which needs `SharedArrayBuffer` and cross-origin isolation headers.
- **The reads that must wait are few and cheap.** Measured from a cold cache each time (1 MiB blocks, 64 MiB cache):

  | Run | Reads from the cache | Reads awaited | Time suspended in reads | Data read |
  |---|---|---|---|---|
  | Start-up to the title (1,300 frames) | 131 | 36 | 0.11–0.12 s | 23.0 MiB |
  | Scripted VS COM match (7,672 frames) | 393 | 85 | 0.19–0.43 s | 73.0 MiB |
  | VS04 playback (8,715 frames) | 372 | 77 | 0.19–0.28 s | 81.7 MiB |

  (Ranges over Chrome, Firefox and Safari.) Synchronous handles would save most of that fraction of a second per match, all of it inside loading screens.
- **What the Worker would cost** (`web/PROGRESS.md`): exclusive file locks in Firefox and Safari (no second tab, no re-hash while the game runs), rendering through an `OffscreenCanvas`, keyboard events forwarded by message, and user-area flushes by hand at yield points.
- **Frame pacing on the main thread is good** (next section), which was the plan's condition for keeping the default.

The gate in §4.4 also asks for "≤ 1 frame of added input-to-photon latency". That was not measured (no camera, and nothing here measures latency). By construction a key event is written to the key table when it arrives, read by the game's next keyboard poll, and the frame it affects is presented at the following display refresh.

### 4. Files

- **Seam:** `hle_file.h` (open, read, write, size, seek, close, attributes, delete, find, mtime). `hle_kernel32.c` keeps the Win32 handle table and semantics; a backend only maps guest paths to storage.
- **Web backend:** guest paths go to `vfs.js` unchanged. The page mounts `C:\Games\MeltyBloodReACT` → `ReACT` and `C:\Games\MeltyBlood` → `MeltyBlood`, with the first as current directory. These are the native build's guest paths (not the module's default `C:\ReACT`), so `GetModuleFileNameA`, `_Path.dat` and every path string the game keeps in memory are the same in both builds.
- **Written files** (`app.cfg`, `cfg.cfg`, `_Path.dat`, `Debug.txt`, `replay\*.rpd`) land in the module's user area; `vfs.js` writes them behind to OPFS and the page flushes when a run ends. A fresh import's first start creates `_Path.dat` through the HLE registry answer, as on a real first run.
- **Checked:** with `MBR_LOG_READS=1` every `ReadFile` logs a checksum of its data; over the scripted match the browser log and the native log agree on every read. The native log has two `DeleteFileA` results that differ (0 natively, 1 in the browser) at start-up: the game deletes `app.cfg` before rewriting it, which fails natively because the file is in the game folder, not yet in the overlay, and succeeds in the browser where it is in the user area. The game ignores the result.
- **Not carried over:** modification times (`vfs.js` listings have none; `FindFirstFileA` and `GetFileTime` report 1970), `MapViewOfFile` (only the BGM streamer uses it, and DirectSound is not implemented).

### 5. Rendering, input, pacing

- **Rendering:** `host_web.c` creates a WebGL2 context on `<canvas id="canvas">` with no alpha, depth, stencil or antialiasing (the present is a `glBlitFramebuffer` into the canvas, which a multisampled canvas would refuse). The canvas is 640x480 and CSS scales it to the window (`image-rendering: pixelated`, or `?smooth=1`). Renderers seen: ANGLE on Metal in Chrome (also headless) and Firefox, "Apple GPU" in Safari. Dumps read the render target; the canvas check above shows the present reaches the screen surface.
- **Keyboard:** `KeyboardEvent.code` → DirectInput scancode, written straight into the key table in wasm memory by the event handler (no call into wasm). `code` is the physical key, so the game's default keys are where they are on a PC keyboard under any layout. Browser shortcuts (F5, F11, F12, anything with Ctrl, Alt or Meta) are left alone; focus loss releases every key. Unattended runs ignore the keyboard, as natively.
- **Pacing:** the frame wait ends in the first `requestAnimationFrame` callback at or after the 60 Hz deadline, and the deadline snaps to that refresh when it is within 1 ms. On a 60 Hz display that locks the game to the display; at 120 Hz it takes every second refresh; at other rates the deadline keeps its own 60 Hz cadence. Only a 60 Hz display was available to test. A hidden tab stops `requestAnimationFrame`, so the game pauses there.
- **Unpaced runs** do not wait, but yield to the event loop through a `MessageChannel` every 100 ms (`setTimeout(0)` is clamped to 4 ms when nested, and `requestAnimationFrame` stops in a covered window). The yields do not touch the virtual clock, so they cannot change a run.
- **Scripted input, dumps, hashing:** the same code as native. The page writes the script and state-set files into Emscripten's in-memory file system and passes `MBR_*` as the environment; `frames.log`, PNG dumps and the HLE log are read back from it when the run ends.

### 6. The page

`web/play.html` + `play.js`. It mounts the files, picks the build, starts the game, and reports how the run ended. Messages checked in a browser: files not imported (lists the missing files, links to the import page); build missing (names the file and gives the two `make` commands and the server command). Both were triggered on purpose through the harness (`--build` with a missing name; a second origin, port 8643, with nothing imported). When the game stops with an error the page also shows the last 25 lines of the runtime's output; the case of an exe whose SHA-256 does not match the generated code goes that way but was not tried.

## Verification

`tools/web_check.sh BROWSER MODE` does all of this in one go; its output for the six combinations is summarised here. Native baselines and browser runs use the same scripts, `MBR_EPOCH=1795000000`, the virtual clock, and the same loose files (the harness empties the user area and seeds it with the game folder's `cfg.cfg`, `app.cfg`, `_Path.dat` and `replay/*.rpd`, which is what a native run with a fresh overlay sees).

| Check | Chrome 158 | Firefox 160 | Safari 27.0.1 |
|---|---|---|---|
| Title run: stop reason, HLE calls, traps, unimplemented | exit at 1,300; 62,430; 0; 0 | same | same |
| 6 frame dumps vs native (pixels differing) | 0, 0, 0, 0, 0, 0 | 0, 0, 0, 0, 0, 0 | 0, 0, 0, 0, 0, 0 |
| Canvas at 300 and 1,200 vs its frame dump | 0, 0 | 0, 0 | 0, 0 |
| Title `frames.log` vs native | 1,300 of 1,300 | 1,300 of 1,300 | 1,300 of 1,300 |
| `rec5` `frames.log` vs native (full state set) | 7,672 of 7,672 | 7,672 of 7,672 | 7,672 of 7,672 |
| `play5` `frames.log` vs native | 8,715 of 8,715 | 8,715 of 8,715 | 8,715 of 8,715 |
| `play5` vs the reference playback (battle frames) | 4,634 of 4,634 | 4,634 of 4,634 | 4,634 of 4,634 |

Every cell is the same for the JSPI and the Asyncify build, and the whole table was produced twice: once with Emscripten 3.1.39 and once with 7.0.1. Chrome and Firefox ran headless for these (both still used the GPU: the renderer string is recorded with every run); Safari ran in a normal window.

One Safari run (7.0.1, Asyncify, scripted match) did not finish: its last progress report was frame 6,360 at 97 frames per second, against about 780 normally, and nothing came after it for 15 minutes. The run after it reported `visibility hidden` (the Safari window was covered) and finished at 487 frames per second; with the window visible it finished at 783 and matched native on 7,672 of 7,672 frames. Safari slows down a covered tab, and this one apparently stopped it altogether **[A]**: nothing in the page or the runtime could be seen from outside, because Safari's console is not captured.

Other checks:

- **wasm without a browser:** the Node variant (`make wasm-node`, native file backend) run to the first `DirectDrawCreateEx` makes the same 254 HLE calls, and its call log is identical to the native one line for line (583 lines).
- **Whole call log in the browser:** for the title run, the browser's HLE log (62,430 calls with arguments and return values) differs from the native one only in the two lines that name the GL renderer.
- **Real keyboard path:** a Chrome run with the keyboard on (`MBR_HEADLESS=0`, unpaced) and real `KeyboardEvent`s dispatched on the window at frames 1,250 (`KeyN`), 1,330 and 1,350 (`ArrowDown`), 1,390 (`KeyN`) and 1,450 (`ArrowDown`), each held 6 frames, against a native run with the same presses in a script: title → main menu → VS Mode → VS submenu with VS COM selected. `frames.log` with the full state set hashed on every frame: **1,500 of 1,500 identical**, and the dump at frame 1,499 is pixel-identical. So `KeyboardEvent.code` → DIK, the key table and its timing relative to the game's keyboard poll agree with the script path.
- **Paced playback:** the table at the top reports a paced (real-time) VS04 playback matching on 4,634 of 4,634, but the details were never written down here and it was not repeated.

## Frame rate

Not measured. Paced frame rate, frame-time stability and the comparison across Chrome, Firefox and Safari are still to do. The only figures so far are from unpaced headless Chrome runs with the JSPI build, which are not a pacing measurement: about 870 frames per second over the scripted match and about 1,100 over the VS04 playback.

## Size

File sizes, built on merged `main` with Emscripten 7.0.1 on 2026-11-24 (`make wasm-all`): `mbr-jspi.wasm` 3,182,671 bytes and `mbr-asyncify.wasm` 3,963,538 bytes. Compressed sizes and the JS glue were not measured.

## Start-up

Not measured as a table. In three consecutive unpaced headless Chrome runs on an existing test profile, the first frame came 742, 949 and 1,051 ms after navigation (mount 31–52 ms, build load 37–48 ms). A cold start after import, and Firefox and Safari, are still to do.

## Findings

1. **A copy that has never run cannot start without a fix.** With no `app.cfg` the launcher dialog starts on "full screen", the HLE confirmed it, and the game asked for exclusive mode, which is not implemented ("SetCooperativeLevel: exclusive full-screen mode is not implemented"). Every earlier native run had the reference install's `app.cfg`; a browser user starts exactly without one. The HLE now selects "windowed" in that case, as the Phase 0 probe did by clicking the radio button. Checked natively with a folder holding only `mbr.exe` and the archives: title reached, 61,511 HLE calls, 0 traps.
2. **A fresh copy's start-up is timed differently.** In that run frames 180–900 are identical to the run with the reference's config files, but frame 60 differs in every pixel (a fade at another phase) and frame 1,200 in 1.48 % (the title's blinking prompt). Why the first frames differ was not investigated. It is why the comparisons seed the config files.
3. **The game divides by a clock difference at start-up** (refresh-rate measurement: `WaitForVerticalBlank`, `QueryPerformanceCounter`, twice, around `0x40d4f0`; the HLE's `WaitForVerticalBlank` returns at once). With the browser's coarsened `performance.now()` both readings could be equal: 3 of the first 4 paced browser runs stopped with "divide error" before the first frame. The browser's real-time guest clock now advances at least 100 ns per query. Natively the clock has nanosecond resolution and the virtual clock already advanced per query, so neither was affected. A truer fix is a `WaitForVerticalBlank` that waits.
   **Update 2026-11-24 (branch `claude/startup-divide-error`): that was not enough, and it is now fixed properly.** About 1 in 5 fresh loads of `web-bundle/` in the desktop app's browser pane still stopped with "divide error", always with `eax=00989680 ecx=00000000 edx=00000000 ebx=000001e0 esp=0012fd8c ebp=00000005 esi=00000000 edi=00000004`, 551 HLE calls, 0 frames.
   - *What divides.* The measurement runs twice per start-up, both times before the first frame, and never per frame: `WaitForVerticalBlank(DDWAITVB_BLOCKBEGIN)`, `QueryPerformanceCounter`, both again, then `__alldiv(frequency, second − first)` at `0x40d54a`. `eax` is the frequency (10,000,000) and `ecx` the difference: 0. The result (`0x64a5f8`) is only printed ("Monitor Frequency: %dHz" in `Debug.txt` and on two info screens); it is 60 on a 60 Hz Windows display (55–65 is rounded to 60). A stop after 551 HLE calls is in the second measurement.
   - *Why the 100 ns step did not help.* A tick is `(uint64_t)(t * 1e9) / 100`. That truncates twice, so a step of 1e-7 s in a double can come out as 99 ns. Browser times are whole multiples of the timer step (100 µs in Chrome without cross-origin isolation), so the first reading often lies exactly on a tick boundary, and the second reading then falls into the same tick whenever the rounding goes down. In the runs below, with the old runtime the two readings were only 1 tick apart in about three quarters of all measurements, and 0 ticks apart 5 times. Those 5 runs stopped in this division with `eax=00989680 ecx=00000000`: 3 in the second measurement after 551 HLE calls with exactly the register dump above, and 2 in the first after 289 (`esp=0012fae0`). Whether the rounding goes down depends on the exact clock values, so how often this happens depends on when in the start-up the measurement falls. The 1 in 5 seen in the pane is **not explained quantitatively**: a simulation of the arithmetic predicted far more failures for the offset runs below than were seen (about 40 % of start-ups against the 2.5 % seen), and the shipped build started 15 of 15 times in the pane on a later try.
   - *Fix.* `WaitForVerticalBlank` now waits for the next 1/60 s boundary of the real-time guest clock while other fibers run (`thr_wait_vblank`, `hle_thread.c`). The two readings are then a wait apart. Natively that is 1/60 s, and the game stores 60 Hz, as on Windows. In a browser the wait ends on a timer that fires a few ms late, by a different amount each time: the readings were 128,000–213,000 ticks apart, and the game stores 46–78 Hz. It only prints this number, but a precise wait would be truer (see "Next steps"). This costs at most 4/60 s, once, before the first frame. Independently, `QueryPerformanceCounter` returns at least one tick more than its previous reading, so no difference of two readings can be 0 anywhere in the game. On the virtual clock, `WaitForVerticalBlank` still returns at once, and readings are always 9 or more ticks apart, so unattended runs are unchanged.
   - *Unattended runs unchanged.* Native runs of the four `web_check.sh` scenarios (title, `rec5`, `play5`, `snd5`) with the old and the new runtime: every `frames.log` row identical (`frames_equal.py`; all columns but wall time), the HLE logs identical except for the output folder name, and the frame dumps, `sound.log` and the sound capture byte-identical.
   - *Paced runs, the game's own output.* Paced headless native run to frame 30: `Debug.txt` says "Monitor Frequency: 500000Hz" with the old runtime and "Monitor Frequency: 60Hz" with the new one.
   - *Start-ups in a browser.* Headless Chrome 158 through `tools/webrun.mjs --paced`, a new browser, page and emptied user area each time, exit at frame 30. Unchanged, this harness takes the two measurements 27 ms and 444 ms after the guest clock starts, and there the old runtime gave 0 divide errors in 100 start-ups. The "offset" builds start the guest clock at 0.55 s instead of 0, a temporary, uncommitted change that moves both measurements later. "Tick print" builds also print every `QueryPerformanceCounter` reading. The direct evidence is the gap between the two readings: 0 or 1 tick with the old runtime, at least 128,000 ticks with the new one.

     | Build | Start-ups | Divide errors | Gap between the two readings of a measurement |
     |---|---|---|---|
     | old runtime, tick print | 100 | 0 | 1 tick in 148 of 200; otherwise about 1,000 (a 100 µs step fell between them). Stored rate 10,000,000 or about 10,000 Hz |
     | old runtime, offset, tick print | 100 | **2** | 1 tick in 147 of 200; **0 ticks** in the 2 failures (one in each measurement) |
     | new runtime, offset, tick print | 150 | 0 | 128,000–213,000 ticks in all 300 |
     | new runtime, tick print | 10 | 0 | 134,000–207,000 ticks in all 20 |
     | new runtime, as committed (JSPI) | 200 | 0 | (no print) |
     | new runtime, as committed (Asyncify) | 30 | 0 | (no print) |
     | old and new runtime with the offset, tick print, alternating in blocks of 25 (same machine load) | 100 old, 100 new | **3** old, 0 new | old: 1 tick in 139 of 199, **0 ticks** in the 3 failures; new: 129,000–210,000 ticks in all 200 |

     With the offset that is 5 divide errors in 200 start-ups of the old runtime against 0 in 250 of the new one. At the old runtime's rate (2.5 %), 250 clean start-ups by chance would have a probability of about 0.2 %.

     These runs exercise the wait. The `QueryPerformanceCounter` guard never had to act in them (the gaps are far larger than a tick); it holds by construction. `tools/web_check.sh chrome jspi --headless` with the new build: title frames pixel-identical to native, `frames.log` identical to native for the title (1,300), `rec5` (7,672), `play5` (8,715) and `snd5` (8,785), VS04 matching the reference playback on 4,634 of 4,634 battle frames, sound capture and `sound.log` identical.

     In the desktop app's browser pane, the bundle's own page with the new build (served next to the bundle's data) started 12 of 12 times; two of those loads then stopped at frame 30 because the bundle's `play.js`, being edited by another session at that moment, threw in `showLatency`. That has nothing to do with the runtime.
   - *Not verified.*
     - The pane's 1 in 5 was not reproduced on the day of the fix: the shipped build started 15 of 15 times and the fixed one 12 of 12. So the cure in the pane rests on the mechanism and on the harness runs above.
     - The start-up loops ran only in headless Chrome: no Firefox, no Safari, no windowed browser.
     - The Asyncify build had 30 start-ups and no `web_check.sh`.
     - `PROGRESS-fullscreen.md` says both display modes run the measurement, so a mode switch during play may now pause for up to 2/60 s. That was not exercised.
4. **My own bug, found by the comparison tooling:** the web file backend used `vfs.js` descriptors as table indices, and `vfs.js` never reuses a number, so the 254th `CreateFileA` failed. The game went on with unloaded data and trapped out of bounds 4 frames later. Found by diffing full call logs of the browser and native runs around the trap (`MBR_LOG_WINDOW`); fixed with a descriptor table.
5. **Emscripten's runtime does not report the exit when a guest thread is still suspended.** It keeps its runtime alive while stacks are parked and then calls no `onExit`. With 3.1.39 the `ExitStatus` exception still arrived as an unhandled rejection; with 7.0.1's Asyncify build it is swallowed silently, and the first 7.0.1 Asyncify runs that ended with the loader thread alive were never seen to end (harness timeout at 900 s, the game had stopped at the script's last frame). The runtime now flushes its files and reports its own stop just before `exit()`, and the page ends the run on that report, whatever Emscripten does next.
6. **Covered Safari windows.** See "Verification": an unpaced run in a covered Safari window slowed to an eighth of its speed and, once, stopped. Paced play is not affected in that way (it waits on `requestAnimationFrame`, which pauses in a hidden tab anyway), but a player who switches away will find the game paused, which is the intended behaviour.
7. **Harness, not port:** a test Firefox killed at a time-out counts as a crashed start-up, and after three Firefox waits on a safe-mode prompt that a headless instance never answers; runs then time out with no page loaded at all. The test profile now disables that check, and the harness closes its browser when it is interrupted.

## Not done or not verified

- **Emscripten's own JSPI support** (`-sJSPI` in 7.0.1) was not tried; the page wraps the imports itself.
- **Sound, gamepads, the settings page:** out of scope here. DirectSound still fails as in the audio-less reference.
- **Input latency** was not measured.
- **Displays other than 60 Hz** (the pacing rule for 120 Hz and odd rates is untested).
- **Browsers without JSPI.** The Asyncify build ran only in current browsers.
- **Interactive play by a person.** Every run here was scripted or driven by synthetic key events; nobody played a match by hand in the page.
- **Long sessions.** The longest run was one match (about 2.5 minutes paced). The plan's "60.0 fps ± 0.1 over 10 minutes of battle" was not run.
- **Edge, mobile browsers, Windows, Linux.**
- **Other replays and modes:** only the scripts named above ran in the browser. Arcade, story and the other replays are as untested there as natively.
- **File times** and a second tab: two tabs of the game page share the user area without coordination (both mount in async mode; the last flush wins).
- **A stray guest access** goes unnoticed in the wasm build (no page protection). A debug build that range-checks every access in `GPTR()` would be a small addition.

## Plan and notes: things found wrong or worth changing

- **Plan §4.1 step 6, "wasm (Emscripten + SDL2/WebGL2)"**: no SDL in the browser build. The host interface (`host.h`) is ten functions; Emscripten's HTML5 API covers it without a port download.
- **Plan §4.2, "reserve below 0x400000 for HLE use"**, and the Phase 2 note "the wasm build will need Emscripten's static data and stack moved elsewhere [A]": confirmed and done with `-sGLOBAL_BASE`. The missing piece was the TEB/PEB at `0x7FFDE000`, which the notes did not mention as a wasm problem.
- **Plan §4.2, "Budget about 256–512 MB [A]"**: measured about 140 MiB touched for a VS match, in 832 MiB of address space as the layout stands.
- **Plan §4.4, "Stack switching uses JSPI where supported and Binaryen Asyncify elsewhere"**: holds. The flag question is settled for the three browsers here (no flag needed). Note that "JSPI through Emscripten" depends on the Emscripten version matching the browsers' API; wrapping by hand does not.
- **Plan §4.4 fallback, "if Asyncify cost or the frame pacing is unacceptable: Worker"**: neither is the case (measured above), and the Worker would still need stack switching for the guest threads.
- **Plan §8, "Loader threads may rely on true parallelism"**: not seen. The cooperative schedule gives identical state to native in every browser.
- **`recompiler/README.md` "Next steps", "a fiber backend for `hle_thread.c`" via `emscripten_fiber_t`**: that is the Asyncify backend only: `emscripten_fiber_t` needs Asyncify in 3.1.39 (in 7.0.1 it was not tried with JSPI). The JSPI build switches fibers itself.
- **`web/README.md`**: the module's default mounts (`C:\ReACT`, `C:\MeltyBlood`) are not what the game uses; the host passes the native guest paths. Two module limits met are listed in its new section 9 (descriptor numbers never reused; no modification times in listings).
- **`web/PROGRESS.md`, "JSPI present in Chrome 157, Firefox 160, Safari 27.0.1"**: confirmed working, not just present (Chrome is 158 now).

## Next steps

1. **Run `tools/web_check.sh` after every runtime change**, in at least one browser: it takes about a minute and catches any divergence from native frame for frame.
2. **Sound** (Phase 4): DirectSound on an AudioWorklet; the two BGM streamer fibers; `MapViewOfFile` as an awaited read (`vfs.prefetch`).
3. **A person plays it:** a match by hand in each browser, then the settings page and gamepads (Phase 7).
4. **Compact the guest layout** for small devices: regions from `0x02000000` and `VirtualAlloc` behind them would put `GUEST_TOP` near 400 MiB. It changes guest addresses, so it needs the native regression checks again.
5. **Long paced runs** (10 minutes of battle) and a 120 Hz display, for the Phase 5 acceptance numbers.
6. **A checked-memory debug build**, and a **precise `WaitForVerticalBlank` in the browser**. A wait that exists is done (finding 3), but there it ends on a late timer, so the game prints 46–78 Hz. Two candidates: wait for a `requestAnimationFrame` (a new host function; the display's real rate, which pauses in a hidden tab as the frame wait already does), or sleep to a few ms before the 1/60 s boundary and spin the rest, waiting for the next boundary when a timer overshoots.
7. The remaining replays in the browser (Phase 6 runs them natively first).
