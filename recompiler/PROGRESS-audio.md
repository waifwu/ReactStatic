# Sound: progress notes (2026-11-24)

Branch `claude/suspicious-archimedes-048dbb`. Phase 4 of [`../BROWSER_PORT_PLAN.md`](../BROWSER_PORT_PLAN.md) (audio), for the native build and the browser build. Usage is in [`README.md`](README.md) ("Sound").

Everything was measured on one machine: Apple M2, macOS 27.0, Chrome 158, Firefox 160, Safari 27.0.1, the English v2.0 `mbr.exe` and the Phase 0 install. Nothing generated is tracked: captures, decodes, snapshots and logs stay in `out/`. Captured audio is derived from the game; `.gitignore` now also refuses `*.wav`, `*.mp3` and `*.raw`.

## Result against the task's "done" list

| Item | Status |
|---|---|
| Native: BGM, voices and effects through title, menus, character select and a full match | **Done.** The scripted VS COM match (`vs_com_record5.txt`) runs with sound to its end: 263 buffers, 444 plays, 5 BGM tracks. In its capture every effect starts on the first sample of the frame whose sound-request table asks for it, and every checkable BGM sample matches an independent decode of the MP3 entry within 2 LSB (below, "Checks of the sound itself"). Played in real time through the Mac's audio device: **0 underruns** over the whole match |
| 30 minutes of looping BGM without underrun or gap | **Done on the virtual clock** (capture of 1,826 s at character select: 78.9 million samples verified against the decode, 28 seamless loops, 0 stale blocks). **Real time** on the Mac's device: 1,828 s, 1,077 refills, 0 stale blocks, 0 clipped samples; **one dropout of 0.14 s** at 853.7 s, caused by my own 10-way parallel rebuild starving the game of CPU (a 493 ms stall, beyond the 300 ms speculation). See "30 minutes in real time" |
| Browser: the same in Chrome, Firefox and Safari | **Chrome and Firefox: done.** The capture of a sound-on match is byte-identical to native in both, with both builds (JSPI and Asyncify). In real time, with the output muted (the worklet runs, the speakers get gain 0): **0 underruns** in both over a whole match. **Safari: not run.** Its correctness run needs a second 2 GB import into Safari's storage for this port, and its output cannot start without a real click in the page, which the harness cannot give |
| Fidelity questions answered with numbers | **Done** ("Fidelity"). Sound changes the game's timing (the VS screen waits for its jingle), and through it a live match's random seed. It does not change gameplay: replays play back frame for frame with sound on |
| Sound off exactly as before; `web_check.sh`, `make title`, lifter suite pass | **Done.** Sound off (the unpaced default) gives `frames.log`, frame dumps and the call log identical to the binary before this work. `make title`: unchanged. `make -C tests`: PASS, 326,875 inputs, 0 failures. `web_check.sh`: all checks identical in Chrome and Firefox, JSPI and Asyncify, including a new fourth check with sound on |
| README, this file, committed, nothing generated tracked | Done |

## Inventory

From the full disassembly and the Ghidra export, checked against calls logged in runs.

### Imports, interfaces, methods

- **DSOUND:** ordinal 11 only (`DirectSoundCreate8`), called once from `FUN_00419c20`. No `DirectSoundEnumerate`, no capture, no 3D, no `DirectSoundCreate`.
- **Every indirect call** in the sound wrapper `0x419150`–`0x41b440` was listed (all registers; register calls are import pointers loaded in the prologue). Nothing outside the wrapper touches a DirectSound pointer (`0x6960a0`, `0x696090`, `0x696094`, `0x6962f8`, `0x6960d0`, `0x6962fc[]`, `0x6961f0[]`).

| Interface | Method (vtable offset) | Call sites | Calls in a whole VS COM match |
|---|---|---|---|
| IDirectSound8 `0x6960a0` | CreateSoundBuffer (+0x0c) | `0x419357` silent buffer, `0x419cb0` primary, `0x419d97` effects, `0x41a791` BGM, `0x419ba9` WAV BGM (dead) | 263 |
| | SetCooperativeLevel (+0x18) | `0x419c61` (`DSSCL_PRIORITY`) | 1 |
| | Release (+0x08) | `0x419213`, `0x419c2c` | 0 |
| IDirectSoundBuffer | QueryInterface (+0x00) for IDirectSoundNotify | `0x41a7d0` BGM, `0x419be1` WAV BGM | 5 |
| | GetStatus (+0x24) | `0x41a132` (`FUN_0041a100`, "is this effect playing") | 0 |
| | Lock (+0x2c) | `0x41938a`, `0x4196b3`, `0x419fe6`, `0x41a2a8`, `0x41b175` | 338 |
| | Play (+0x30) | `0x419408`, `0x4195b0`, `0x419d29`, `0x41a0ad`, `0x41ad48` | 444 |
| | SetCurrentPosition (+0x34) | `0x41959f`, `0x41a097`, `0x41ac58` | 442 |
| | SetFormat (+0x38) | `0x419d0e` (primary: 44,100 Hz, stereo, 16-bit) | 1 |
| | SetVolume (+0x3c) | `0x41a188` effects, `0x41ad8d` BGM | 261 |
| | Stop (+0x48) | 11 sites | 807 |
| | Unlock (+0x4c) | `0x4193f7`, `0x4198e5`, `0x41a05a`, `0x41a302`, `0x41b3a2` | 338 |
| | Release (+0x08) | 13 sites | 5 |
| IDirectSoundNotify `0x696094` | SetNotificationPositions (+0x0c) | `0x41acc3` BGM, `0x419528` WAV BGM | 5 |
| | Release | | 4 |

Not used anywhere: GetCaps, DuplicateSoundBuffer (the 64-entry array at `0x6961f0` meant for duplicates is only ever released, never filled), GetCurrentPosition, GetFormat, GetVolume, GetPan, GetFrequency, SetPan, SetFrequency, Restore, the DirectSound 8 FX methods, and no 3D interface (no buffer has `DSBCAPS_CTRL3D`). Every slot of IDirectSound8, IDirectSoundBuffer8 and IDirectSoundNotify is declared in `hle_dsound.c`; calling an unimplemented one stops the run and names it.

### Buffers

| Buffer | Flags | Format, size | Use |
|---|---|---|---|
| primary `0x6960d0` | `DSBCAPS_PRIMARYBUFFER` | SetFormat 44,100 Hz stereo 16-bit | Play looping; never locked |
| silent `0x6962f8` | `0x80e0` (volume, pan, frequency, global focus) | 44,100 Hz stereo 16-bit, 352,800 bytes (2 s), zeroed | Play looping for the whole run: keeps the device busy |
| BGM `0x696090` | `0x181e8` (+ position notify, software, GetCurrentPosition2) | 44,100 Hz stereo 16-bit, 589,824 bytes = 2 halves of 64 MP3 frames (1.67 s each) | Notifications at 294,912 (half), 589,823 (end) and `DSBPN_OFFSETSTOP`; a new buffer per track |
| effects `0x6962fc + 4·slot` | `0x80e0` | from each WAV's fmt chunk | One static buffer per sound id (slot = id + 100, 1,724 slots); Stop, SetCurrentPosition(0), Play(0) to (re)start; SetVolume |

Effect formats met in the runs: 22,050 Hz mono 8-bit (232 buffers in a match), 22,050 Hz mono 16-bit (11), 44,100 Hz mono 16-bit (13). 8-bit PCM is unsigned. A match holds 8.8 MiB of sound buffers at most.

### How the game drives them

- **Start-up** (`FUN_00453a70` → `FUN_00419430`): create the device, `SetCooperativeLevel(hwnd, DSSCL_PRIORITY)`, the primary and the silent buffer, then `bgm.txt` (`FUN_00453980`). BGM mode is set to MP3 once (`FUN_00453ae0(1)` at `0x4460b8`) and never changed.
- **Effects and voices** are requested during the frame (`FUN_004540b0(id)` sets a byte in the table at `0xa4cd64`, 43 callers) and started by `FUN_004540d0` right after the frame limiter returns (`0x44683e`), which restarts every requested buffer and clears the table. Voices can also be loaded and started at once (`FUN_00453b50`). Character voices are loaded per character (150 slots each, `0x405acb`): from the archives, else from a loose `.wav` through `OpenFile`, which never finds one in this install (121 failing calls per match).
- **BGM** (`FUN_00453c20`): find `.\bgm\NN.mp3` in the 5 archive contexts at `0x7bf138`, map that entry (`FUN_0041a1a0`: `CreateFileMappingA` + `MapViewOfFile` of a 64 KB-aligned window), set up the decoder (`FUN_0041a310`: new BGM buffer, 3 events, two 294,912-byte PCM buffers with `GlobalAlloc`), then `FUN_0041ac20` decodes the first two halves on the calling thread, sets the notifications, starts the streamer thread `0x41b3c0` with `SetThreadPriority(+1)` and plays looping.
- **The streamer** `0x41b3c0` loops on `WaitForMultipleObjects(3, events, FALSE, INFINITE)`: event 0 or 1 refills that half (`FUN_0041ada0`: 64 MP3 frames, `Sleep(4)` after each), event 2 (the stop point) ends the thread with `ExitThread(99)`. A track that does not loop is followed by silence; the end flag `0xa4cd60` then counts two more notifications without refilling, and on the third the thread stops the buffer and exits with 3.
- **Stopping BGM** (`FUN_0041aba0`): `Stop`, then wait for the streamer thread, infinitely and in a loop. Only the stop-point event wakes it, so **every `Stop` must signal `DSBPN_OFFSETSTOP` events** (Wine does that too).
- **Fade-out** thread `0x453e60` (`FUN_00453f20`): lowers the BGM volume in `n` steps 14 ms apart (`Sleep(14)`), then stops the BGM.
- **The decoder** is a built-in MPEG audio decoder of the mpg123/mpglib family (layer I, II and III paths; `0x45f5d0`–`0x468199`, 77 functions with the CRT math it uses; no SIMD). The MP3 entries in `10.p` and `data00.p` are raw MPEG-1 Layer III, 128 kbit/s, 44.1 kHz joint stereo, without the RIFF/RMP3 wrapper that `FUN_0041a310` can also parse.
- **WAV-mode BGM** (`FUN_00419970`, `FUN_00419a20`, streamer `0x419900`, `.\bgm\%02d.wav`) is dead code: the mode is never 0.

### Where the game reads sound state back

These are what can make sound change the game:

| Query | Read by | Effect without sound (always "not playing") | Effect with sound |
|---|---|---|---|
| `FUN_00453d20` "current BGM, or -1 if none" | `FUN_004151d0` (VS screen before a battle) | leaves as soon as loading is done | waits until a button is pressed or the jingle has ended |
| | `FUN_00456050` (an ending sequence, `0xa4d68c == 0`) | goes to scene 3 at once | waits for the BGM to end |
| | `FUN_0044dc40` case 2 | reloads the BGM every time | reloads only if the track differs |
| | `FUN_00436d80` (debug overlay) | prints -1 | prints the track |
| `FUN_00454090` "is effect N playing" (GetStatus) | `FUN_00433cf0` script opcode 0x21 | the condition "no voice of this character playing" is always true | a character script waits until its voices end |

Opcode 0x21 did not occur in the VS COM match measured here (no `GetStatus` call at all).

## Design, with measurements

### 1. Two cursors and the sound clock

Everything the game can observe (play cursors, `GetStatus`, notification events, the stop event) follows the **sound clock** (`hle_sound_clock`, `hle_thread.c`). The host's audio device never touches guest state; it only plays frames already mixed.

- **Paced runs:** real time.
- **Unpaced runs:** the virtual clock without its per-query creep. The virtual clock adds 1 µs per query so busy-waits end. Those creeps depend on how many times code asks for the time, which differs between, say, a recording and its playback. The sound clock subtracts them, so it moves only with presented frames (1/60 s each) and scheduler jumps. Within a frame it stands still, so every effect starts exactly 735 samples after the previous frame's start (measured: all 440 requests of a match).
- **Wake-ups:** when every fiber is blocked and one waits on events, the scheduler computes when the next notification will fire and jumps (virtual) or sleeps (paced) to it.

### 2. Mixer

- Integer only, so an unpaced capture is the same in every run and in every build.
- 32.32 fixed-point cursors and linear interpolation for 22,050 Hz sources.
- Volume from a table of 10^(v/2000) built by repeated IEEE multiplication (no libm).
- Sums with saturation to 16-bit, like DirectSound's software mixer.
- Notifications fire on the output frame whose source range covers the offset, as in Wine (`DSOUND_CheckEvent`).
- A one-shot buffer that reaches its end stops, rewinds to 0 and signals its stop events.
- Buffers live in guest memory in an arena of their own (`0x28000000`–`0x30000000`, `hle_kernel32.c`), apart from the game's heap and the regions, so turning sound on moves none of the game's allocations. `VirtualAlloc` now stops at `0x28000000`; it never got past `0x20000000` in any run.

### 3. Events, waits, priority, file views

- **Events** are real auto- and manual-reset objects (`SetEvent` is not imported; only DirectSound signals them). `WaitForSingleObject` on an event and `WaitForMultipleObjects` (any or all) are a wait set in the scheduler. Waits on threads alone keep the old path, so sound-off runs schedule exactly as before.
- **Priority:** a raised thread runs first at each switch. Only the streamer is raised, so sound-off runs are unchanged.
- **`MapViewOfFile`** reads a copy of the window into the arena through a descriptor of its own: the archive handle's file pointer does not move, and the handle may be closed while the view lives. In the browser this is an awaited read (the five maps of a match: 0.15–5.6 MB each).
- **`OpenFile`/`_llseek`/`_lread`/`_lclose`** were logged stubs returning 0. They now go through the file backend and return `HFILE_ERROR` for a missing file. Without that, the loose-voice fallback would read garbage.

### 4. Output: write-ahead

The first version fed a plain 60 ms FIFO. In a paced native match it had **171 underruns, 1.0 s of silence in 57 s**, all during loading: the main thread stalls 100–290 ms there (start-up, BGM loads, the VS screen, returning to character select), and the mixer runs on the main thread. Real DirectSound keeps mixing on its own thread.

Now, like DirectSound's write cursor:

- The mixer writes **committed** frames at absolute positions, plus a **speculative** stretch of 300 ms beyond them, mixed from a copy of the voices with no side effects.
- The device plays about 30 ms (native) or 40 ms (browser) behind the commit.
- Committed frames replace speculative ones before they are heard.
- Any audible change (Play, Stop, position, volume, a buffer created or destroyed) restarts the speculation from the commit.
- During a stall the guest cannot change anything, so the speculation is exactly what the committed mix will be.
- The device side steers its lag by resampling within ±0.5 %, skips ahead after a stall longer than the speculation, and waits if it ever runs ahead of the mix.

Measured, whole scripted match (`vs_com_record5.txt`) in real time:

| | Native (SDL, CoreAudio) | Chrome 158 (JSPI) | Firefox 160 (JSPI) |
|---|---|---|---|
| Device callbacks / worklet quanta | 23,970 × 256 frames | 45,500 × 128 | 49,133 × 128 |
| Underruns | **0** | **0** | **0** |
| Least audio written ahead of the device | 173 ms | 169 ms | 158 ms |
| Device behind the mix: mean (target), range | 48 ms (30), −127..163 | 40 ms (30*), −132..101 | 53 ms (40), −142..102 |
| Device or context latency | 5.8 ms buffer | 5.4 ms base + 32 ms output | 31 ms output |
| Context rate | 44,100 | 44,100 | 44,100 |
| Drift resampling | 0.9986–1.0050 | 0.9967–1.0036 | 0.9968–1.0031 |

\* The Chrome run used 30 ms before the browser's default became 40 ms.

The game also stalled up to 291 ms during these runs. Browser runs were muted (gain 0 and the browsers' own mute), so the counters are real while nothing was heard. Main-thread frame rate during the browser runs: 58.9 fps overall, loading included.

### 30 minutes in real time

`charsel_30min` (the menu path to character select, then 108,000 frames of its looping BGM), paced, on the Mac's own device, audible, started 12:47:58.

| | |
|---|---|
| Mixed | 1,828.0 s; 1,077 notifications, 1,080 refills, 0 stale blocks; minimum refill margin 0.262 s; 0 clipped samples (peak 31,489) |
| Device | 314,902 callbacks; device on average 29.9 ms behind the mix (target 30); drift ratio 0.9985–1.0018; 181 speculations |
| Underruns | **25 callbacks, all at 853.66–853.80 s: 6,225 frames (0.14 s) of silence**, then none |
| Cause | Frames 51,107–51,109 took 117, 149 and 493 ms (the only frames over 125 ms after start-up). They fall at 13:02:10–13:02:12, when I started `make build -j10` in the same checkout (its first object file is stamped 13:02:35). The stall outlasted the 300 ms speculation, so the device played 0.14 s of silence and resumed in time |

Other work ran alongside it: two paced browser runs, unpaced native runs, a wasm build and the Wine decoder check, besides that rebuild. Apart from the rebuild none of them caused an underrun. So the real-time half of the 30-minute criterion is met for the game alone, and the run also shows the limit: a main-thread stall longer than `MBR_SOUND_AHEAD` (300 ms) is heard as a gap. `MBR_SOUND_AHEAD=600` would have covered this one.

### 5. Browser: messages, not shared memory

The worklet gets the frames by `postMessage`, batched per wasm suspension (a microtask runs only when the wasm stack suspends: frame wait, awaited read, fiber switch). The numbers above show 0 underruns with the speculation covering every stall, so **shared memory was not needed**, and the page needs no cross-origin isolation headers.

Every current browser here has JSPI, so all three get the JSPI build. The Asyncify build's sound output is the same code. The context is created on the first click or key press anywhere on the page, or the "Sound is off" button in the bar. Until then the game runs and mixes, and the last second is handed over when the context starts. The tab's visibility suspends and resumes the context.

## Fidelity

All with `MBR_EPOCH=1795000000`, fresh overlays, unpaced unless stated. "Full state set" is the oracle's v7 (`port-work/tools/stateset/stateset.txt`).

| Question | Answer |
|---|---|
| Sound off: unchanged? | **Yes.** Title run, scripted match and VS04 playback give `frames.log` identical to the binary before this work (title 1,300 rows, match 7,672, playback 8,715), identical frame dumps, and the same call log except two lines: the reworded "sound off" note and the count of implemented imports (150 → 157) |
| Reference replay VS04 with sound on vs the reference playback | **4,634 of 4,634** battle frames, 3 segments, as without sound. The battle starts 354 frames later (offsets −354..−352), because the VS screen waits for its jingle. **Paced** (the real-time sound clock that play uses; `MBR_PACE=1 MBR_SOUND=1 MBR_SOUND_OUT=0`, so silent): also **4,634 of 4,634**, 2 segments, offsets −361/−362 |
| Native recording with sound on → native playback with sound on | **5,180 of 5,182** battle frames, full state set (rp tier) without the BGM streamer object; unmatched: battle frame 0 and the round change, as without sound (4,443 of 4,445). With the streamer object included: 0, because it holds decoder positions that depend on where the music is |
| Cross: sound-on recording → sound-off playback; sound-off recording → sound-on playback | **5,180 of 5,182** and **4,443 of 4,445**: replays are portable both ways |
| Scripted match, state hashes sound on vs off | **Not identical, by design of the game.** Frames 1–1,956, with the state set's range `0xa4cab0` split into the BGM streamer object `0xa4cb90` (0x1d4 bytes) and the rest: **122 of 123 pieces identical on every frame**, the sound-request table included; the BGM object differs from frame 1,472, when the first track loads (dumps show its events, state, view pointer and decoder fields). From frame 1,957 the scenes differ |
| Why | The VS screen lasts 27 frames without sound and 403 with it (it waits for the 6.45 s jingle `97.MP3`). From frame 1,992 it calls `rand()` every frame. At battle frame 0 the RNG is exactly the sound-off value advanced by **5,100** `rand()` calls (the same LCG stream). A recording draws its round seed with `rand()`, so the CPU opponent plays a different match (P2 differs from battle row 147) |
| Does the sound code consume random numbers? | **No.** None of the 170 functions reachable from the sound wrapper, the sound manager and the decoder calls `rand` (`0x468841`) or its wrapper (`0x45d060`) |
| Is the sound-request table the same? | **Yes.** With the BGM object split out of range `0xa4cab0` into its own piece, the rest of the range (the request table among it) matches in every recording/playback pair above |

So, plainly: **sound changes the game's state through timing.** The VS screen before a battle and an ending sequence wait for their music, and character scripts may wait for voices (opcode 0x21, not met here). The original on Windows does the same; the silent Wine reference does not. Replays are unaffected because playback reseeds from the file. Live scripted runs with sound on cannot be compared frame for frame with silent ones, or with the silent reference. Those comparisons stay at `MBR_SOUND=0` (the unpaced default).

## Checks of the sound itself

There is no audio reference, so these check what can be checked.

- **The MP3 decoder against real x86** (`tests/audio/check_mp3.sh`, `tests/audio/mp3_oracle.c`). The game's own BGM set-up and refill code, run from a pristine image under Wine (Rosetta 2), produces a stream **byte-identical** to the lifted one: 70 refills, 20.6 MB, 117 s of `99.MP3` (by hand); the script prints `compared 10616832 bytes (36 halves, 60.2 s of audio): IDENTICAL`. One refill from a snapshot of the lifted run's memory is identical too. The decoder's start-up tables match real x86 except three floats near cos(π/2) (6.1230e-17 against 6.1232e-17: Intel's 66-bit π, as the lifter notes describe).
- **The MP3 decoder against an independent decoder.** Against macOS's `afconvert`, the game's decode is the same signal with **the opposite sign**, 529 samples later (the standard decoder delay), within ±1 LSB on 99.99 % of the track's 5.76 million samples (max 8). The sign is inaudible; it is how this decoder writes its output. (A correlation search that looks only for positive peaks finds no match at all, which first looked like a broken decoder.)
- **`tools/sound_check.py`** on a run's capture and `sound.log`:
  - **Effects:** 440 requests in 378 frames of a match; 437 effect plays, every one on the first sample of its requesting frame. 1 voice is loaded and started directly (`FUN_00453b50`); 0 unrequested plays, 0 requested and loaded but not played. The VS04 playback: 383 requests, 379 plays, same result.
  - **BGM:** each track found from the mapped window and the archive table, decoded with `afconvert`, and followed sample by sample wherever no effect plays. Max error 2 LSB in every track of the match and the playback (`99`, `97`, `16`, `98`).
  - **30 minutes of `99.MP3` at character select** (virtual clock, 80.5 million frames): **78.9 million samples verified, max error 5 LSB.** 28 loops, each from the last decoded sample straight into source sample 1,681 (frame 1 after the decoder delay), every 2,878,848 samples (65.280 s). No silence, no repeat.
  - **The non-looping jingle** `97.MP3` ends, then the 0.223 s of silence the game writes, then a **stale tail of 5.6 ms (match) and 12.7 ms (playback)**: an older half of the buffer, played between the third notification after the end and the game's `Stop`. On the virtual clock the streamer can react only at the next frame, so up to one frame (735 samples) can play. Real DirectSound signals notifications on its own mixing period (about 10 ms in Wine), so a similar tail is likely on Windows; it was not measured there.
  - **Streaming counters** (mixer): 0 stale blocks in every run (a block of the BGM buffer played twice without a refill would count). Minimum refill margin 0.589 s: a refill lands 0.59 s before the cursor reaches it.
  - **Levels:** the game plays effects at 0 dB and BGM at −5 dB (`-500`), and DirectSound sums them with saturation. In a match the sum reaches 2.3 times full scale; 0.18 % of samples (23,800) sit at the rails, in loud moments with several voices. RMS −13.5 dBFS. The 30-minute BGM-only capture has 2 clipped samples, from the menu effects at its start. This is the game's own mix; the HLE does not attenuate it.
- **Determinism:** two unpaced sound-on runs give the same capture (MD5), `sound.log` and `frames.log`. The capture of the scripted match (25,915,852 bytes) is byte-identical between native and Chrome and Firefox, JSPI and Asyncify (`web_check.sh`, fourth check).

## What to listen for

`make run` natively, or `web/play.html` (click or press a key once; the bar says when sound is on).

1. **Title and main menu:** menu effects on cursor moves and confirm. No run here mapped a BGM track before character select, so these screens were silent apart from effects (the title code can start track 70 under a condition that was not met).
2. **Character select:** BGM `99.MP3`, which loops every 65.28 s. **Listen at the loop point** for a click, gap or stutter; the capture says it is seamless.
3. **Leaving character select:** the music fades out in steps (the fade thread, 14 ms steps). Listen for zipper noise; the steps are the game's.
4. **VS screen:** the 6.45 s jingle `97.MP3`. The battle starts when it ends (or on a button press). **At its very end listen for a short blip** (5–13 ms) of an earlier part of the jingle: the game's end-of-stream logic and the scheduler's frame granularity.
5. **Battle:** stage BGM (`16.MP3` in the scripted match), voices and hit effects. **Listen for harshness in busy moments**: the game's mix clips about 0.2 % of samples. Check the balance of music against effects against your memory of the original, and pitch (22 kHz effects are resampled linearly to 44.1 kHz; Windows' resampler sounds slightly different in the highs).
6. **Win screen:** `98.MP3` and the winner's quote.
7. **Loading screens:** no dropouts should be heard. Stalls up to 300 ms are covered; a longer stall would leave a gap and then resume in time.
8. **Browser:** the same, plus: sound starts on the first key press without a click from the start of the music; switching tabs pauses the game and the sound together and resumes both.
9. **Latency:** in a fight, press a button and listen for how late the hit sound is. About 50 ms natively and 75–85 ms in the browser (device lag plus the browser's output latency). Lower is possible (`MBR_SOUND_LATENCY`, `?audioLatency=`) now that stalls are covered by the speculation, but was not measured.

## Not done or not verified

- **Safari:** neither the correctness checks nor the real-time output were run (see the first table). The page's code paths are the same; Safari's AudioWorklet and `AudioContext({sampleRate})` were not exercised.
- **Listening.** Nobody has listened to it yet; the checks above cover what the captures can show.
- **The original's own sound** is still not available as a reference: the Wine reference runs without audio. The decoder is verified against real x86 and an independent decoder, the mixing against the logic of DirectSound/Wine, not against a Windows capture.
- **Opcode 0x21** (scripts waiting for voices) was not met in the measured match. Arcade and story modes, where intros and endings are likelier to use it, were not run with sound.
- **The ending sequence** that waits for its BGM (`FUN_00456050`) was not reached.
- **Pan, frequency, duplicates, 3D:** not used by the game, so not implemented (their slots stop the run).
- **Latency tuning:** the device ran 8–18 ms behind its target on average. After stalls the lag recovers slowly (at most 0.5 % speed-up); lower targets were not tried.
- **The stale tail** at the end of non-looping tracks could be removed by waking the streamer at the exact notification time instead of the next frame boundary. Not done: it would change the scheduler's order in sound-on runs, and the Windows behaviour is not known.
- **The gesture prompt** was not exercised with a real click or key press: every real-time browser run started the sound by autostart (`webrun --audio`). Its code path is a few lines; it was not driven by hand.
- **The Asyncify build in real time:** not run (its capture is byte-identical to native unpaced; the output code is the same).
- **Paced harness runs now have sound on by default** (`webrun --paced`, `MBR_PACE=1` natively), because sound follows "paced". A paced check from before this work needs `MBR_SOUND=0` to mean what it meant then.
- **Two oddities seen once and not explained:** a Firefox paced run reloaded its page mid-run and then reported no imported files (the rerun was clean); a paced native run ended by `WM_QUIT` (it was the user closing it). SDL's `dummy` audio driver ran ahead of real time, so it is no use for silent timing tests.

## Plan and notes: things found wrong or worth changing

1. **§2.3 "buffer methods seen on the BGM buffer: Lock, Unlock, Play, Stop, SetCurrentPosition, SetVolume; others are likely on sound-effect buffers [A]".** The effects use no other method: GetStatus is the only addition (and only on effects), plus QueryInterface and Release. No SetPan, SetFrequency, GetCurrentPosition, DuplicateSoundBuffer or 3D anywhere.
2. **§2.3 "SetNotificationPositions(3, …): half-buffer refill points plus a stop point [A: meaning]":** confirmed: offsets size/2, size−1 and `DSBPN_OFFSETSTOP`.
3. **§2.3 and §2.5 "`FUN_004194c0` starts the BGM streamer `0x419900`":** that streamer (WAV-mode BGM) never runs; the mode is set to MP3 at start-up and never changed.
4. **§2.5's third thread "Loader (polls `DAT_00a4d670`, `Sleep`, `ExitThread`)", `0x453e60`:** it is the **BGM fade-out** thread. And `0x41b3c0` is "BGM streamer" only, not "BGM / voice": voices are static buffers.
5. **§2.3 "MP3 (`10.p`, `data00.p`)":** raw MPEG-1 Layer III without a RIFF wrapper, though the set-up code accepts RIFF/WAVE and RMP3 too. The decoder is mpg123-like and outputs opposite-sign samples.
6. **§4.3 "DSound buffers become ring buffers mixed in an AudioWorklet":** the mix runs in the wasm on the main thread (it must, to keep everything the game observes on the guest clock); the worklet only plays.
7. **`port-work/PROGRESS-oracle.md` §5, "if any sound code calls `rand()`, the port with audio and the silent reference could consume random numbers differently":** no sound code calls `rand()`. The difference arises anyway, through scene timing: the VS screen's length depends on the jingle, and that screen calls `rand()` every frame.
8. **`recompiler/README.md`, "an infinite wait on a DirectSound event … and `WaitForMultipleObjects` for 'any'" stop the run;** `PROGRESS-wasm.md`, "`MapViewOfFile` is not implemented in the web file backend":** all implemented now (the view goes through the file backend, so both backends have it).
9. **The task brief's "the sound-request table at `0xa4cd00` is in the state set":** the oracle's range `0xa4cab0`+`0xbb0` also covers the BGM streamer object (`0xa4cb90`–`0xa4cd64`). With sound on, that object differs between any two runs that are at different places in the music (a recording and its playback). For sound-on comparisons the range should be split (as `out/`-local `stateset_split` here) and the object left out or masked.
10. **`OpenFile`/`_lread` and friends** were logged stubs returning 0 (success-looking). Harmless without sound; with sound the voice fallback calls `OpenFile` 121 times per match.

## Next steps

1. **Listen** (the list above), natively and in each browser.
2. **Safari:** import into Safari for this origin, run `web_check.sh safari`, and one real-time run with a click on the page.
3. **State set:** split the sound range (`0xa4cb90`, 0x1d4 bytes, the BGM object) into its own piece so sound-on recordings can be compared with the full set.
4. **Lower latency:** try 15–20 ms device lag natively and 25 ms in the browser now that the speculation covers stalls; measure the controller's recovery after stalls.
5. **Arcade and story with sound:** they exercise opcode 0x21 and the ending that waits for its BGM; check they behave and still match their silent runs where they should.
6. **A reference with audio** (`PROGRESS-oracle.md` §5 options) would allow comparing captures with the original. The probe-side `dsound.dll` option is now easy: `hle_dsound.c` is that logic.
