# Opening movie: findings, design, verification

Work of the `movie` session (branch `claude/opening-movie-aacaad`), 2026-11-24. Addresses are in the English v2.0 `mbr.exe`; disassembly from `port-work/analysis/ft.asm`. Status markers as in the plan: **[V]** verified (run or read in the code), **[A]** assumed.

## 1. When and how the game plays its movie

### Trigger **[V]**
- The movie is the **attract-mode opening**: it is never shown on a first start. After the title has been left alone for about 110 s (native unpaced run: title from frame 963, demo request at frame 7,536), the game shows the two logos again (`FUN_00447e60`, 300 frames each) with `0xa477c4` set, and after the second logo it enters scene state `0xa473e0 = 5`, which runs the script `.\scrop.txt` (string at `0x47d278`, read from the archives by `FUN_00438d90`; "OPSCR NotFound" if missing) through the interpreter `FUN_00449010` → `FUN_00447fe0`.
- In the idle run the movie starts at frame **8,499**.
- `scrop.txt` (read from guest memory at run time; game data, not reproduced beyond its commands): twenty `PV n 0` lines, then `VI`, `VLP .\mbop.mpg`, `VP`, `VW`, `VS`, `VE`, `ED`.

### Script commands (interpreter `FUN_00447fe0`, first char `V`, cases at `0x448995`–`0x448b3b`) **[V]**
| Command | Code | Does |
|---|---|---|
| `VL[P] file` | `0x4489a0` | Frees the scene's textures (`FUN_0043dac0`), creates the filter graph (`FUN_00418c30(hwnd, 0x402)`), builds the path (`P`: prefixed with the base-game folder at `0x883764`, `C:\Games\MeltyBlood\`), loads it (`FUN_00418ed0`). Path opened: `C:\Games\MeltyBlood\.\mbop.mpg` |
| `VP` | `0x448a74` | Loop flag `0x47bc70 = 0` (`FUN_00418e30(ebx = 0)`; the flag's static value is 1), `IMediaControl::Run` (`FUN_00418e80`), pump "movie mode" on (`FUN_0045cf30(1)` → `0xa5248c = 1`) |
| `VW` | `0x448ade` | `0xa47450 = 1`: from now on each interpreter pass yields while `0x696080` (running) is set; when it clears, reloads the scene's textures (`FUN_0043db20`) and goes on |
| `VS` | `0x448ab2` | Pump movie mode off, `Stop`, release everything and `CoUninitialize` (`FUN_00418b40`) |
| `VE` | `0x448b09` | Pump movie mode off, hide the video window, release (again; all pointers are already null after `VS`) |
| `ED` | `0x4480bd` | End of script: `0xa477b8 = 1` |

So ReACT English **plays the base game's `MBOP.mpg`**, an MPEG-1 file. No XviD/MPEG-4 file is involved in this install: the readme's "subtitled opening needs an MPEG-4 DirectShow filter" does not apply to the movie this exe opens. The exe contains no other movie name (`MBOP.mpg` at `0x47c5d8` is only the importer's file list; no `.avi`).

### DirectShow use **[V]** (IIDs checked against mingw-w64's `uuids.h`/`strmif.h`/`control.h`)
Globals: `0x696058` IGraphBuilder, `0x69605c` IMediaControl, `0x696060` IMediaEventEx, `0x696064` IVideoWindow, `0x696070` IMediaSeeking, `0x696074` IMediaPosition, `0x696078` previous source filter, `0x69607c` new source filter, `0x696080` running, `0x696084` loaded, `0x696028` last HRESULT, `0x69602c` owner window.

| Function | Calls |
|---|---|
| `FUN_00418c30(hwnd, msg)` create | `CoInitialize`; `CoCreateInstance(CLSID_FilterGraph, IID_IGraphBuilder)`; QI for the five interfaces above; `IMediaEventEx::SetNotifyFlags(0)` (+0x38); `SetNotifyWindow(hwnd, 0x402, 0)` (+0x34) |
| `FUN_00418ed0(path)` load | `IMediaControl::Stop`; `MultiByteToWideChar`; `IGraphBuilder::AddSourceFilter(w, w, &src)` (+0x38); `IBaseFilter::FindPin(L"Output")` (+0x2c); `Stop`; `EnumFilters` (+0x14) and `IEnumFilters::Skip(1)` until it fails, `Reset`, `Next(1)` until it fails; for each filter `RemoveFilter` (+0x10) and, unless it is the previous source, `AddFilter(f, NULL)` (+0x0c); `Render(pin)` (+0x30) or, with no pin, `RenderFile` (+0x34); `IMediaSeeking::SetTimeFormat(TIME_FORMAT_BYTE)` (+0x24); if rendered, `IMediaPosition::put_CurrentPosition(0.0)` (+0x20); `IVideoWindow::put_Visible(0)` (+0x4c), `put_WindowStyle(WS_CHILD|WS_CLIPSIBLINGS|WS_CLIPCHILDREN)` (+0x24), `put_Owner(hwnd)` (+0x74), `SetWindowPosition(0, 0, 640, 480)` (+0x9c), `put_Visible(-1)`, `SetWindowForeground(-1)` (+0x94) |
| `FUN_00418e80` run | `IMediaControl::Run` (+0x1c), `0x696080 = 1` |
| `FUN_00418e50` stop | `IMediaControl::Stop` (+0x24), `0x696080 = 0` |
| `FUN_00418eb0` hide | `IVideoWindow::put_Visible(0)` |
| `FUN_00418d70` events | from the window procedure's `0x402` handler `0x43da80` (registered at `0x44605f`): `GetEvent(..., 0)` (+0x20) until it fails, `FreeEventParams` (+0x30); on `EC_COMPLETE` (1) or `EC_USERABORT` (2): with the loop flag, `IMediaPosition::put_CurrentPosition(arg)` (and stop+run if that fails); without it, stop |
| `FUN_00418b40` release | stop, hide, `SetNotifyWindow(0, 0, 0)`, release all, `CoUninitialize` |

No IBasicAudio, IBasicVideo or IMediaEvent::WaitForCompletion. Sound is DirectShow's own (its audio renderer); the game's DirectSound device is not involved **[A: on Windows the DirectShow audio renderer opens its own DirectSound device]**.

### What the game does while the movie runs **[V]**
- `VL`, `VP` and `VW` set `0x883740 = 1` and `0x7be6ac = 1`. The main loop (`0x446194`…) then **skips the render and the frame limiter** (`0x4467f5`: `cmp [0x883740], 0; jne 0x446838`). **No frame is presented and the limiter is not called for the whole movie**: native `frames.log` goes from frame 8,499 to 8,500 across 86 s of guest time.
- With `0xa5248c = 1` the message pump `FUN_0045cf40` changes mode: per main-loop pass it re-activates the game window if needed, `Sleep(10)`, and handles at most one message. So the loop runs at about 100 passes per second, and each pass runs the scene: the interpreter yields (`VW`) and `FUN_00438b60` reads the controls for a skip.
- **End**: `EC_COMPLETE` → the `0x402` message → `FUN_00418d70` → stop → `0x696080 = 0` → `VW` ends → `VS`, `VE`, `ED` → `0xa477b8 = 1`. The game then sets scene `0x7cae0c = 0`, `0x7ca5e8 = 1` and plays a **CPU demo match** (scene 8 then 1, frames 9,027–11,624 in the idle run), then returns to the title.
- **Skip**: any button read by `FUN_00438b60` while the script runs sets `0xa477b8 = 2` (`0x44923b`) → pump mode off, stop, hide, release, reload textures (`0x449256`–`0x44926e`) → `0x9e04ea = 1`, `0x7cae0c = 2`: **straight back to the title**, no demo match.

### The file **[V]** (ffprobe, and the HLE's own scan)
- `MBOP.mpg`, 42,405,892 bytes: MPEG-1 system stream (program stream, MPEG-1 pack headers).
- Video: MPEG-1, 640×480, 4:3, 30 fps (sequence header frame rate code; ffprobe's `r_frame_rate` says 60, its average 30), 4:2:0, progressive.
- Audio: MPEG-1 Layer II, 44,100 Hz, stereo, 160 kbit/s.
- Timestamps: first 0.381944 s, last video frame ends 86.215 s, audio ends 86.800 s: **86.418 s** of stream time.

## 2. What happened before this work **[V]**
- Native: at frame 8,499 `CoCreateInstance` returned the HLE's generic stub object, its `QueryInterface(IID_IMediaControl)` failed, `FUN_00418c30` returned 0, and `FUN_00418ed0` dereferenced the null IMediaControl: `FAULT (signal 10): guest address 00000000, in guest function 00418ed0`. Any session that idles on the title for about two minutes crashed the port.
- The browser build has the same HLE, so it would have trapped at the same point (not run: the outcome follows from the same code path).
- No scripted run had reached it: they all leave the title within 110 s.

### The Wine reference does not play it either **[V]**
Run 2026-11-24 (`port-work/tools/ref_run.sh`, `MBPROBE_EXIT_AT=8800`, `WINEDEBUG=+quartz,+strmbase,+winegstreamer`; output `port-work/runs/movie_ref1`, log `port-work/logs/reference_20261124_135515.log`, both local):
- quartz creates the graph, `AddSourceFilter` loads `C:\Games\MeltyBlood\.\mbop.mpg` as `MEDIATYPE_Stream` / `MEDIASUBTYPE_MPEG1System`, and the game's whole set-up sequence runs as read above (FindPin, the EnumFilters dance, ...).
- `Render` fails with `0x80040218` (VFW_E_CANNOT_RENDER): "Failed to create filter for GStreamer splitter filter / MPEG-I Stream Splitter, hr 0x8007000e". The GPTK prefix's `winegstreamer` has no GStreamer behind it.
- `Run` succeeds on a graph without renderers. quartz sends only `EC_CLOCK_CHANGED` (0x0d), which the game frees, and never `EC_COMPLETE`. The game waits in `VW` with no frames: `frames.log` stops at frame 8,499 and the run was killed at the 600 s timeout. The probe's scripted keys are per frame, so it could not press one; a real key press would have skipped (the code path above).
- So the reference gives no picture, no sound and no timing to compare with. What the port does at the end of the movie is checked against the game's code, not against a run.

## 3. Design

(see below; written as the work proceeds)
