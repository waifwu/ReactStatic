# recompiler: static x86 → C recompiler for ReACT's `mbr.exe`

Phase 2 of [`../BROWSER_PORT_PLAN.md`](../BROWSER_PORT_PLAN.md). It turns the user's own English v2.0 `mbr.exe` (SHA-256 `2dbfbf2fc32042cc…`) into C, one C function per guest function, and links it with a hand-written Win32/DirectX replacement layer ("HLE") into a native macOS program. The same C is meant to build to wasm later.

**Nothing generated here may be committed or shared.** The generated C, the build and the run output are derived from the game and live in `out/`, which `.gitignore` excludes (plan §9). Only this directory's source is tracked.

Current milestone: the native build runs from the PE entry point through the CRT start-up and `WinMain` to the game's first `DirectDrawCreateEx` call, and its API call log matches a Wine relay trace of the same span (see [Status](#status)).

## Requirements

- macOS with Xcode command-line tools (`clang`).
- Python 3.11+ for the generator; `make venv` installs `iced-x86` into `.venv/`.
- The user's `mbr.exe` and game folder. By default the Makefile uses the Phase 0 Wine install, `../port-work/prefix/drive_c/Games/MeltyBloodReACT` (it also finds it from a `.claude/worktrees/<name>` checkout). Override with `GAME_DIR=...`.
- Optional: the Ghidra export in `../port-work/analysis/mbr_ft_decomp` (extra discovery seeds; `GHIDRA=` to override or disable).
- For the comparison: a Wine `+relay` log of the reference start-up (below).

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

`make run` prints a summary and writes the full call log to `out/run/hle.log`:

```
stop: reached DDRAW.DLL.DirectDrawCreateEx (called from 0041837b)
  HLE calls: 254, unknown-target traps: 0, unimplemented imports called: 0
```

`make build EXTRA_CFLAGS=-DRT_COVERAGE` also counts the distinct guest functions entered; `-DRT_TRACE` keeps the last 64 entered functions and prints them on any trap.

### Compare with Wine

Capture the reference trace from the main checkout's `port-work/` (about 18 s and 200 MB; the log contains your environment variables and local paths, so it stays in the ignored `port-work/logs/`):

```bash
MBPROBE_EXIT_AT=2 WINEDEBUG="+relay,+seh,err+all,-coreaudio" ./run_reference.sh
```

Then, from this directory:

```bash
make compare REF_TRACE=../port-work/logs/reference_YYYYMMDD_HHMMSS.log
```

`tools/compare_trace.py` keeps only calls made from the game's `.text` (Wine `ret=` inside the exe) and the messages delivered to the window procedure `0x45d380`, up to the first `DirectDrawCreateEx`. It aligns both sequences by call name (`HeapAlloc` also by size) and lists the calls present on one side only. For the aligned calls it sorts every argument and return-value difference into known causes (handle numbering, heap addresses, HLE thunks, the environment, time zone, stack depth inside callbacks) and prints the rest in full as unexplained. It never copies Wine's string arguments into the report.

## Environment variables (runtime)

| Variable | Default | Meaning |
|---|---|---|
| `MBR_GAME_DIR` | `.` | Host folder that is the game's current directory (`mbr.exe`, `.p` archives, cfg files) |
| `MBR_EXE` | `$MBR_GAME_DIR/mbr.exe` | The exe; its SHA-256 must match the generated code |
| `MBR_DRIVE_C` | `$MBR_GAME_DIR/../..` | Host folder that is `C:\` (the base game is read from `C:\Games\MeltyBlood` via `_Path.dat`) |
| `MBR_GUEST_DIR` | `C:\Games\MeltyBloodReACT` | The game folder as the game sees it (`GetModuleFileNameA`) |
| `MBR_OVERLAY` | `out/run/overlay` | Every file the game writes goes here; reads check it first. The game folder is never modified |
| `MBR_LOG` | `out/run/hle.log` | Call log (`-` for stderr) |
| `MBR_STOP_AT` | `DirectDrawCreateEx` | Import or GetProcAddress name whose first call ends the run (empty: never) |
| `MBR_SOUND` | unset | `1`: `DirectSoundCreate8` reports no driver instead of the reference's `E_INVALIDARG` (DirectSound itself is not emulated yet) |
| `MBR_TRAP_CONTINUE` | unset | Log unknown indirect-call targets and continue as if they returned 0, instead of stopping |
| `MBR_INITIAL_ESP` | `0012FF00` | Initial stack pointer (hex); the default puts stack buffers at the same addresses as under Wine |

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
| `runtime/hle_*.c` | Win32/DirectX HLE: core (thunks, log, callbacks, COM), kernel32, user32/gdi32, the rest |
| `tools/compare_trace.py` | HLE log vs Wine relay trace |
| `out/` | Generated: `gen/` (C + `report.txt`), `build/`, `mbr_native`, `run/` (log, overlay), `compare.txt` |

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
- **Memory:** a 4 GB `PROT_NONE` reservation with only the used regions committed (`runtime/layout.h`): stack `0x30000–0x130000` (same top as Windows/Wine), HLE-owned guest data `0x140000–0x380000`, HLE thunks `0x380000–0x400000`, the image, guest heap from `0x1000000`, TEB/PEB at `0x7FFDE000`. `.text` is mapped read-only. Stray accesses fault with the guest address and function.
- **Thunks:** every import, `GetProcAddress` result and COM method has a unique address in the thunk range. The guest only ever calls through them.
- **Call log:** relay-shaped, `Call KERNEL32.CreateFileA(0047d03c "_Path.dat",…) ret=0042dd5d` and `Ret … retval=…`, with strings escaped like Wine's `debugstr_a`/`debugstr_w`. Window and dialog procedure calls are logged like Wine's (`Call window proc 0045D380 (hwnd=…,msg=WM_CREATE,…)`). COM calls are logged as `Call COM IDirectDraw::QueryInterface(…)`.
- **Callbacks:** `guest_call` pushes arguments and a sentinel return address, runs the guest procedure, checks it returned to the sentinel and preserved `ebx/esi/edi/ebp`. Window creation sends the message sequence Wine sent (`WM_NCCREATE` … `WM_WINDOWPOSCHANGED`, minus IME and macOS-driver resize messages). `DialogBoxParamA` runs the guest dialog procedure: `WM_INITDIALOG`, then `IDOK` if the procedure has not ended the dialog, like the Phase 0 probe.
- **Return values** follow the reference where the relay trace shows them: `GetVersion` 6.2.9200, code page 1252, standard handles 8/C/10, window handle `0002004A`, and so on. `DirectSoundCreate8` fails with `E_INVALIDARG` as in the audio-less reference; the game then shows "Sound card not found.", which the HLE answers with OK.
- **COM:** objects live in guest memory (vtable, refcount, class id). Interfaces are declared slot by slot with argument sizes; calling a slot without an implementation stops the run and names it. DirectInput8 (keyboard, mouse, no joysticks) and the DirectDraw objects that the DirectX version probe touches are implemented.
- **Threads:** `CreateThread` logs the entry point and does not run it (none is created before `DirectDrawCreateEx`).

## Status

Measured on 2026-11-22 against the English v2.0 exe:

- **Discovery:** 1,213 functions with the Ghidra seeds (1,194 and 93.93 % without them). Instruction bytes cover 94.11 % of `.text`. The other 27.5 KB are 7.3 KB alignment padding, 8.8 KB jump-table dwords and index bytes, and 11.4 KB of other bytes. The largest of those are a ~6 KB data block inside `.text` (`0x45db10`–`0x45f5xx`, referenced only from data) and ~3 KB of CRT x87 helper code nothing references (around `0x470627`).
- **Lifting:** every discovered function is lifted. One instruction is refused: `out 0x12, eax` at `0x463500` in `0x4634d0`. That function is reached only through the function table at `0x473e20`, and its bytes `E7 12 A6 00 00` sit where a `call` (`E8`) would be expected after three pushes; it traps if it ever runs. 26 jump tables are bounded by the scan (all in CRT `memcpy`/`memmove` plus two game tables), and one benign warning: `0x416e60` reads flags at entry (`pushfd` for the CPUID check). The generator output is byte-identical across runs.
- **Run:** CRT start-up, `WinMain`, window creation, the message pump, `_Path.dat`/cfg/archive table reads, DirectInput set-up, the failed DirectSound start-up and its message box, then the launcher dialog. Its `WM_INITDIALOG` runs the DirectX version probe, which calls `DirectDrawCreateEx` through `GetProcAddress` at `0x41837b`, where the run stops. That takes 254 HLE calls (235 Win32 API calls and 19 COM method calls) through 120 distinct guest functions, with no unknown-target trap and no unimplemented import. `Debug.txt` matches the reference's byte for byte up to that point, except the timestamp.
- **Against the Wine trace:** the comparator sees 389 Wine events and 254 recompiled ones. Each side counts API calls from the game's code plus window- and dialog-procedure calls; the recompiled side has 235 API calls and 19 procedure calls. 249 align by name, with `HeapAlloc` also matched by size, and all 231 aligned API calls come from the same call sites. Every value difference falls into a known class, and the comparator prints any that does not; there are none. The classes are the environment and time zone, Wine-internal messages, Wine's deeper call stacks, handle and heap numbering, and calls the probe DLL intercepts. The plan's Phase 2 note lists them.

## Next steps

- Run past `DirectDrawCreateEx`: DirectDraw 7 / Direct3D 7 HLE (Phase 3), then the main loop with `FUN_0040f8a0` as an HLE override.
- Cooperative threads for the five `CreateThread` entries.
- Instruction-level differential tests of the lifter (iced-x86 can encode test snippets) and x87 checks against the probe's FPU logging.
- Performance: fewer register syncs around calls, a direct-mapped dispatch table.
- wasm layout: the HLE data and stack sit below `0x400000`, where Emscripten puts its own data by default.
