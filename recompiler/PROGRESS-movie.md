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

### DirectShow HLE (`runtime/hle_dshow.c`)
- **One filter graph** with the six interfaces the game queries (IGraphBuilder, IMediaControl, IMediaEventEx, IVideoWindow, IMediaSeeking, IMediaPosition) as separate guest COM objects sharing one reference count, like the real filter graph manager's; a source filter with its `Output` pin; IEnumFilters with the S_OK/S_FALSE results the game's `Skip`/`Next` loops end on. Slots the game never calls are declared without an implementation, so a call would stop the run and name them.
- **The timeline is the HLE's own.** Duration: a walk over the head and tail 256 KB of the file's MPEG-1 packs (first PTS of either stream; video end = last PTS + 1/fps; audio end = last PTS + remaining payload at the bit rate) gives 86.418 s for `MBOP.mpg`. Position: the sound clock (real time when paced; virtual and creep-free when not) minus the clock at Run. `EC_COMPLETE` is raised when the position passes the duration and posted as the game's notify message (`hle_user32_post`).
- **Where the HLE looks**: the game presents no frames during the movie, so a per-frame hook never runs. `hle_dshow_poll()` is called from `PeekMessageA` (and the HLE's own pump in the limiter): it raises the completion, and while the video window is visible it presents the movie at 60 Hz, polls host input (so a key press reaches the game's skip check), handles a window close, and pumps the mixer. This is where a message posted by DirectShow's own thread would become visible to the game anyway.
- **Picture**: while the video window is visible, `present_surface` (hle_ddraw.c) and the poll present a movie render target instead of the game's surface. The game always places the window over its whole 640x480 client area, so the movie is scaled exactly as the game's frame is (window, canvas, and whatever the fullscreen work does to the canvas). Black when there is no picture.
- **Failure handling**: a missing file fails `AddSourceFilter` (0x80070002); a file that is not an MPEG program stream fails `Render` (VFW_E_UNSUPPORTED_STREAM); in both cases `Run` reports `EC_COMPLETE` at once. On Windows (and under Wine, §2) a graph without renderers never completes, and the game would wait for a key.
- **MBR_MOVIE**: `play` runs the movie's length; `end` completes at once. Unset: `play`, except in a paced run whose back end cannot open the file (nobody wants 86 s of black). Unpaced runs always use the timeline, so they are identical whether or not a decoder exists.

### Decoder back end (`runtime/movie_plmpeg.c`, `runtime/movie.h`)
- pl_mpeg decodes the MPEG-1 program stream (demuxer, MPEG-1 video, MP2 audio) in both builds. Data comes from `hf_open`/`hf_read` (the browser reads OPFS through `web/lib/vfs.js`; a read may suspend the wasm stack), through one 64 KB block of the sound arena held while the decoder is open.
- **Decoding only happens in paced runs** (or with `MBR_MOVIE_DECODE=1`), lazily at the first picture request, and only from the poll/present path (a guest call is in progress there, so a suspending read is allowed; the mixer never decodes).
- **Picture**: frames are decoded in order; the newest one whose time is <= the position is converted to RGBA on the CPU and written into the movie target (`gfx_target_write`).
- **Sound**: decoded 0.6 s ahead of the position into a 4 s ring of 16-bit stereo samples indexed by stream sample number. The mixer (`hle_dsound.c`, new extra-source hook `snd_set_extra_source`) adds `movie_be_mix(acc, t - t_run, n)` for the frames it renders, committed and speculative alike. The sound is therefore placed by the same clock as the picture and the timeline: sync by construction, no drift.
- pl_mpeg allocates with the host's malloc, outside guest memory. Nothing it does reaches guest state except the 64 KB read block in the sound arena; decoder on vs off was compared on the full state set with sound on and is identical (§4).

### Options considered for the browser (asked and decided 2026-11-24: A)
| Option | What | Measured / known | Verdict |
|---|---|---|---|
| A. pl_mpeg in the wasm | One C decoder in both builds, reading the imported `MBOP.mpg` | +~60 KB of wasm (measured below); no import change, nothing new stored; MIT | **Chosen** (user approved the download of `pl_mpeg.h` only) |
| B. Local transcode + `<video>` | `ffmpeg` H.264/AAC MP4 at CRF 20: 14.0 MB in 25.7 s; VP9/Opus WebM CRF 30: 10.1 MB in 37.3 s; macOS `avconvert` 640x480 preset: 33.5 MB in 6.2 s (all on an M2, local tools already installed) | Second copy in OPFS, a manual step, the video element's own clock, a separate overlay positioned over the canvas | Not done |
| B'. In-browser transcode | ffmpeg.wasm (~30 MB, LGPL/GPL) at import time | Minutes of encoding, a large download | Rejected |
| C. No decoder | Complete at once, or black for 86 s | | Kept as the fallback (`MBR_MOVIE=end`, missing file) |
| Native alternatives | AVFoundation decodes this file (checked with `avconvert`); Homebrew's libavcodec is installed | A second decoder and code path for native only | Not needed with A |
Browsers cannot decode MPEG-1 or MP2 natively (no `<video>` or WebCodecs support), so B needs a transcode and A needs a decoder in the page.

### pl_mpeg's MP2 level (local patch)
Upstream pl_mpeg (commit `c871f2b`) is off from ISO 11172-3 in its Layer II output level. Requantization divides by `levels + 1` instead of `levels`, so subbands are scaled by `levels/(levels+1)` (0.75 for 3 levels). The output divisor is 65·2^24 instead of 64·2^24. Against ffmpeg 9.1 and macOS AudioToolbox, which agree with each other to 0.25 LSB: upstream differs by a mean of about 560 LSB (1,000 in loud passages, relative gain 0.87–0.95 depending on the signal); with the requantization fixed the gain becomes a constant 0.9847 = 64/65; with both fixed, 1.77 LSB (max 50). The three-line patch is in `runtime/third_party/pl_mpeg/local.patch` with both SHA-256s in its README. It is the repository's **first third-party source file**; plan §9's list of what is shareable should mention it (MIT, attribution kept).

## 4. State and timing (fidelity) **[V]**
Native unpaced runs with `MBR_EPOCH=1700000000`, a fresh overlay and the full state set (`port-work/tools/stateset/stateset.txt`, `MBR_HASH=1`), idling from start-up through the movie:
- **Full playback vs `MBR_MOVIE=end`** (86.4 s of guest time vs none): identical on every piece for frames 1–8,499 and through the whole demo match (8,500–11,624), apart from piece `0xa473d0`, which holds the opening script's own counters (`0xa473e4`, `0xa477dc`: the number of interpreter passes, about 8,640 at 10 ms during the movie). At frame 11,625, when the demo ends and the title starts, the CRT `rand` state (`0x487714`) differs from then on: that scene change calls `srand(time(NULL))` (`FUN_0045d030`, called from `0x43835f`/`0x43864e`), and the wall clock is 86 s later after a full playback. So the movie's length reaches the random numbers only through the wall clock, exactly as on Windows; it does not affect the demo match.
- **Key skip** at 5 s and at 40 s: both go to the title (`0xa477b8 = 2`, scene 2) on the frame after the movie; `rand` differs between them for the same reason (the title seeds from the time).
- **Runs that never reach the movie** are unchanged: `make title` (frames 60–900 identical to the reference, 1,200 differs in the same 2 pixels as before) and `tools/web_check.sh chrome jspi` (start-up, a VS COM match, the VS04 replay, the sound capture: all identical to native, VS04 matching the reference playback 4,634/4,634).
- **A run through the movie is identical with or without the decoder** in unpaced mode (the decoder never opens there): row for row against a run made before `movie_plmpeg.c` existed.
- **What a real Windows machine would do differently**: its `Sleep(10)` lasts 10–15.6 ms depending on the timer resolution, so the number of pump passes during the movie (and the script counters above) would differ; the end comes from DirectShow's own clock and the audio renderer's drain, so it may land a few tens of milliseconds from 86.418 s. Neither reaches game state other than those counters and the wall clock.

## 5. Verification
| What | How | Result |
|---|---|---|
| Duration | the HLE's PTS walk vs ffprobe | 86.418 s; ffprobe: start 0.381944, audio to 86.795, video to 86.198 (+1 frame) |
| Picture content (decoded) | `MBR_MOVIE_DECODE=1 MBR_MOVIE_DUMP=0.5,10,30,60,85.5`; ffmpeg frames 15, 300, 900, 1800, 2565; `--imgdiff` | identical (black frames) or PSNR 46.5–49.7 dB, max 10 levels (YCbCr→RGB rounding); neighbouring ffmpeg frames 26–42 dB, so the frame shown at each position is the right one |
| Picture timing | the dump log: position vs picture time | picture time = position rounded down to the 1/30 s frame, within one pump pass (10 ms) unpaced; real time: largest lag 39.8 ms (native), 2,588 of 2,591 pictures shown |
| Sound content | capture (`MBR_SOUND=1 MBR_SOUND_CAPTURE`) vs ffmpeg's decode of the MP2 track, aligned by search | mean 1.77 LSB, max 50, aligned to the sample, no drift over 86 s (best offset 0 at 1 s … 80 s); equal to pl_mpeg's own standalone decode on 99.98 % of samples (the rest ±1, float rounding) |
| Sound continuity | counter of mixer requests for samples not yet decoded; the page's AudioWorklet counters | 0 (native real time; Chrome real time); worklet: 0 underruns, 0 silence over 264 s including the movie |
| Real time in Chrome | `webrun --paced --audio` (visible test window, gain 0), Chrome 158 JSPI | 2,591 pictures, largest lag 42.0 ms, `EC_COMPLETE` at 86.426 s; skip at 20 s (`MBR_MOVIE_KEY`): stopped on that pass, title on the next frame (`0xa477b8 = 2`) |
| Cost | host time in the decoder, native real time | 5.1 s over 86.4 s (6 % of a core), longest call 14.3 ms |
| Browser = native | Chrome 158 JSPI and Asyncify, Firefox 161, unpaced with decoding forced | `frames.log` identical, 45.9 MB capture byte-identical, movie dumps identical |
| Picture as presented | the dump reads the movie render target back from GL after the present; in the browser the page also captures the canvas itself right after it (`canvas_9000NN.png`) | target readback = decoded frame (identical); Chrome canvas 640x480 = the movie picture, identical (not flipped, not mis-scaled) |
| Decoder on vs off | unpaced, `MBR_SOUND=1 MBR_HASH=1 MBR_STATESET`, two full movie cycles to frame 26,000, `MBR_MOVIE_DECODE=1` vs `0` | identical on all 26,000 rows (the 64 KB read block and the decoder leave game state alone) |
| Second movie | the same runs: the attract loop plays the movie again at frame 23,647 | new graph, 2,591 pictures and 3,308 sound frames again, `EC_COMPLETE` at 86.420 s, 0 samples missing (after priming the decoder in `Run`; before that the second cycle missed 441 samples = one 10 ms pass at the start) |
| Browser, two cycles | Chrome 158 JSPI, same run as above | `frames.log` identical on all 26,000 rows (state set), 107 MB capture byte-identical, dumps identical |
| Wasm size | `make wasm-all` before/after | JSPI 3,224,546 → 3,269,572 bytes (+45 KB); Asyncify 4,023,064 → 4,087,730 (+65 KB) |
| Existing checks | `make title`, `make -C tests`, `tools/web_check.sh chrome jspi --headless` on the final code | pass: title frames 60–900 identical, 1,200 the same 2 pixels; lifter suite 0 FAIL; web_check all identical, VS04 4,634/4,634, capture and sound.log identical |

## 6. Not verified, and what to look and listen for
- **Nobody has watched or heard it.** The checks above compare against ffmpeg, not against a person. To see it: `make run` (or the game page), leave the title alone for about 2 min 50 s (with sound on); the logos show, then the movie. Look for: the picture filling the window like the game does, smooth 30 fps motion, no tearing or colour cast; lips/hits in sync with the sound; sound level comparable to the game's own BGM; that a button press skips straight to the title (only N, the default confirm key, was tested; which keys `FUN_00438b60` accepts was not read in full); that closing the window during the movie quits cleanly.
- **Safari** was not run (it would need the 2 GB import into your own Safari profile). The Asyncify build it uses was checked in Chrome.
- **A real `KeyboardEvent` during the movie in the browser** was not sent by the harness (its `--key` is per frame, and frames stop); the skip was tested with `MBR_MOVIE_KEY`, which goes through the same DirectInput read. The DOM key path is the page's ordinary one and the event loop runs every 10 ms during the movie, so it should work; try it.
- **A missing or unreadable movie file** (the `Run` completes-at-once path) was not run: the base game's files cannot be hidden from a run without changing the install.
- **Header review**: of `pl_mpeg.h` the API, the high-level layer, the buffer, the demuxer and the audio decoder were read; the video decoder was scanned for what it calls (only `memset`, `memcpy` and its own functions) and checked by its output, not read line by line.
- **`LICENSE`** is the standard MIT text with the author named as in the header; upstream's own LICENSE file was not downloaded (the approval covered `pl_mpeg.h` only).
- **Seeking/looping**: the game never seeks except to 0 and never loops (`VP` clears the flag). Backward seeks reopen the decoder; untested.
- **After a skip**, movie sound already mixed speculatively ahead of the committed position is replaced: `Stop` marks the speculation stale (`snd_set_extra_source`). Listen for a tail of movie sound after skipping anyway.
- **Windows itself**: no Windows machine was used; the reference (Wine) cannot render the file.

## 7. Corrections to the plan and notes
- §2.7 says the subtitled opening needs an MPEG-4 (XviD) filter and its file location is unknown: this exe's opening is the base game's MPEG-1 `MBOP.mpg`; there is no MPEG-4 movie in this install.
- §2.7's "IMediaControl and IMediaEvent globals likely near 0x696058–0x6960a0": they are at `0x696058`–`0x696084` (table in §1).
- §2.2 (draw slots): "one (`0x4190fe`) on the object at `0x696064` in the movie code" is `IVideoWindow::put_Owner` (+0x74), not a draw call.
- §4.3 / the movie bullet ("v1: report complete at once"): with no decoder, the game's natural path after `EC_COMPLETE` is the demo match, not the title; "as if skipped" would be the title. The port does the former (`MBR_MOVIE=end`).
- The brief's "basic audio" interface: the game uses IMediaPosition (`56a868b2`) and IMediaSeeking, no IBasicAudio; it sets `TIME_FORMAT_BYTE`, not media time.
- The brief suggested a `<video>` element and a module under `web/lib/`; with option A (approved) the browser needs neither: the wasm decodes and draws into the canvas, and `play.js`/`play.html` are untouched.
- Plan §9 (what is shareable) should list `recompiler/runtime/third_party/pl_mpeg/` (MIT, the first third-party source).

## 8. Next steps
- A person watching and listening (§6), and a Safari run.
- Offer the two-line MP2 level fix to pl_mpeg upstream (an outward-facing step for the user to decide).
- If the movie should look sharper when the window is scaled, upload it as a texture with linear filtering (it is presented with the game's nearest-neighbour scaling today).
