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
- **The streamer's sleeps in real time** (`hle_thread.c`, `sleep_when_due`): as a fiber the streamer woke once a frame, so a refill's 64 `Sleep(4)` took 64 frames: 1.07 s of the 1.67 s it has at 60 frames a second (the 0.59 s margin below), and too long below 38 frames a second. At a steady 60 the old build was clean in Story (11,250 frames, 97 refills, no margin under 0.58 s), so whether this is what a player heard break there is not established; track changes inside Story and its fights were not run in real time. Measured at a forced 30 (`MBR_GAME_SPEED=30`, Story Mode's first track): 2,183 stale blocks in 17 runs in Chrome, 63 natively. Each sleep now ends when it would have had the one before ended on time, at most one frame's worth behind; a refill takes about 0.28 s at 60 frames a second and 0.41 s at 30 (from the margins). After: 0 stale blocks at 30 in Chrome (JSPI and Asyncify) and natively, margin 1.25–1.29 s; at 60 the margin is 1.39 s. The virtual clock is unchanged (frames.log and capture identical).
- **The streamer** `0x41b3c0` loops on `WaitForMultipleObjects(3, events, FALSE, INFINITE)`: event 0 or 1 refills that half (`FUN_0041ada0`: 64 MP3 frames, `Sleep(4)` after each), event 2 (the stop point) ends the thread with `ExitThread(99)`. A track that does not loop is followed by silence; the end flag `0xa4cd60` then counts two more notifications without refilling, and on the third the thread stops the buffer and exits with 3.
- **Stopping BGM** (`FUN_0041aba0`): `Stop`, then wait for the streamer thread, infinitely and in a loop. Only the stop-point event wakes it, so **every `Stop` must signal `DSBPN_OFFSETSTOP` events** (Wine does that too).
- **Fade-out** thread `0x453e60` (`FUN_00453f20`): lowers the BGM volume in `n` steps 14 ms apart (`Sleep(14)`), then stops the BGM.
- **The decoder** is a built-in MPEG audio decoder of the mpg123/mpglib family (layer I, II and III paths; `0x45f5d0`–`0x468199`, 77 functions with the CRT math it uses; no SIMD). The MP3 entries in `10.p` and `data00.p` are raw MPEG-1 Layer III, 128 kbit/s, 44.1 kHz joint stereo, without the RIFF/RMP3 wrapper that `FUN_0041a310` can also parse.
- **Frames the decoder leaves out (2026-11-27, found by ear in Story Mode: "a sudden noise when the track changes").** The refill decodes each of its 64 frames into a 4,608-byte slot of a staging buffer (`GlobalAlloc(GMEM_FIXED, 0x48000)`, two per track, not zeroed) and copies all 64 slots without asking what a frame decoded to. 23 of the 65 tracks begin with a frame that only carries the encoder's tag (LAME) and 416 bytes that are no frame: 22 of the base game's 30 in `data00.p` (`01`–`07`, `09`, `11`–`15`, `81`–`88`, `96`) and `15.MP3` of `10.p`. For those the decoder gives silence for the tag and nothing for the next two calls (three in `03.MP3`), so two slots keep what the block held before: 52 ms, starting 26 ms after the track starts and again at every loop. The blocks are the ones the track before has just freed, so each such track began with 52 ms of what its block last held, at full volume (peaks 2,900–13,400 after a change of track in a Story run; 18,425, full scale at −5 dB, in the first track of a run; that it is the previous track's music was not established: it does not correlate with the last 8 s that track played, which may only mean it was decoded ahead of where the track stopped), and at its loop a track repeated 52 ms of the refill before, 1.67 s earlier (`88.MP3`: correlation 0.99). It is in the committed mix on every clock and in every build, with or without the time slices. The game's code on real x86 in a new process (`tests/audio/mp3_oracle.c`, `83.MP3`, `84.MP3`) has zeros in those slots because its blocks are new; what Windows' heap hands a second track was not measured. **Now `runtime/hle_fast.c` clears the staging buffer before every refill**, so a slot the decoder leaves out is silence (`MBR_HLE_FAST=0` leaves it as the game does). Checked on a Story run through nine track starts and a battle (`MBR_EPOCH` fixed, old against new binary): `frames.log` (but for its elapsed time) and `sound.log` identical, and the captures differ only in those slots, 2,304 samples after each tagged track's start (3,456 for `03.MP3`), all zero now but for an effect playing over one; with `88.MP3` left to loop, 2,304 more at its loop point. `tests/audio/check_mp3.sh` (`99.MP3`, no tag): still identical. In the browser (the bundle in headless Chrome, the worklet's output recorded): before, the burst is played as mixed (peaks 18,419 at the first track, 12,863 and 12,897 after two track changes); after, 0 in those slots at all three (JSPI, 17,500 frames of Story in real time, 0 underruns) and at the first track with the Asyncify build. Not run after this change: `tools/web_check.sh`, the lifter suite (the change is in the runtime only), Firefox, Safari, and nobody has listened yet. `tools/sound_check.py --bgm` does not see any of this: it lists the burst as "not checkable", and it reports a discontinuity about a second into each tagged track that is not one (the game's output is 1,152 samples later than `afconvert`'s there, the tag frame's worth, and the tool only notices when the silence these tracks open with ends).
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
- Buffers live in guest memory in an arena of their own (`GUEST_ARENA_LO`–`GUEST_HEAP_HI` of `layout.h`, `0x17000000`–`0x1A000000` since the layout was compacted on 2026-11-27; `0x28000000`–`0x30000000` before), apart from the game's heap and the regions, so turning sound on moves none of the game's allocations. `VirtualAlloc` stops where the arena starts; the game never called it in any run.

### 3. Events, waits, priority, file views

- **Events** are real auto- and manual-reset objects (`SetEvent` is not imported; only DirectSound signals them). `WaitForSingleObject` on an event and `WaitForMultipleObjects` (any or all) are a wait set in the scheduler. Waits on threads alone keep the old path, so sound-off runs schedule exactly as before.
- **Priority:** a raised thread runs first at each switch. Only the streamer is raised, so sound-off runs are unchanged.
- **`MapViewOfFile`** reads a copy of the window into the arena through a descriptor of its own: the archive handle's file pointer does not move, and the handle may be closed while the view lives. In the browser this is an awaited read (the five maps of a match: 0.15–5.6 MB each).
- **`OpenFile`/`_llseek`/`_lread`/`_lclose`** were logged stubs returning 0. They now go through the file backend and return `HFILE_ERROR` for a missing file. Without that, the loose-voice fallback would read garbage.

### 4. Output: write-ahead

The first version fed a plain 60 ms FIFO. In a paced native match it had **171 underruns, 1.0 s of silence in 57 s**, all during loading: the main thread stalls 100–290 ms there (start-up, BGM loads, the VS screen, returning to character select), and the mixer runs on the main thread. Real DirectSound keeps mixing on its own thread.

Now, like DirectSound's write cursor:

- The mixer writes **committed** frames at absolute positions, plus a **speculative** stretch of 300 ms beyond them, mixed from a copy of the voices with no side effects.
- The device plays about 30 ms (native) or the page's latency (browser: 25 ms by default since 2026-12-03, 40 before; the last section) behind the commit.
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
9. **Latency:** in a fight, press a button and listen for how late the hit sound is. About 50 ms natively. In the browser it is the page's latency plus the browser's own output latency (5 + 32 ms in the Chrome measured): 75–85 ms at the earlier default of 40 ms, about 60 ms at 25 ms (2026-12-03, the last section, which also measures what lower settings cost).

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

## 2026-12-03: the speculation is mixed where the game waits, not at every sound call

**What it did.** `snd_advance()` (called by every sound call and by the scheduler's passes) mixed up to the sound clock and then brought the speculative stretch up to date. Any audible change restarts the speculation, and a sound effect is `SetCurrentPosition`, `SetVolume` and `Play`: three restarts, each mixing the whole 300 ms again (700 ms on a phone) and writing it to the host 1,024 frames at a time. Measured over the recorded match (`vs_com_record5.txt`, paced, headless Chrome, JSPI): **1,892 restarts and 712 s of speculative mixing for 144 s of sound.**

**What it does now (`hle_dsound.c`).**
- `snd_advance()` mixes and commits only. `snd_pump()` is that plus the speculation, and it is called where the main thread is about to wait: the frame wait (`hle_frame.c` `pace`), a sleep or timed wait (`hle_thread.c` `clock_wait_until`, before the first wait and after each 4 ms piece), an awaited file read and a wait for a download (`hle_file_web.c`). Those are all the places the wasm stack is suspended for the event loop; a fiber switch is not one.
- A long stretch with no wait in it still has `snd_advance()` calls, and there the speculation is topped up once the committed mix has used half of it. The first version did not do this and a paced run had 7 underruns (877 frames) 0.34 s after the output started: at start-up the game runs that long without waiting, and the test page posts every write at once, so the old code's mixing at every call had covered it.
- One speculative stretch is one write to the host (it was 13 to 31).
- **Playing voices are a list** (`act[]`, in buffer order so events and `sound.log` keep their order), not a scan of all 2,048 buffer slots for each 1,024-frame chunk (and again for each chunk of the speculation, and for the next wake-up time).
- **The inner loop is per format.** A voice's frames between events (a notification offset, the buffer's end, a streaming block's edge) are mixed by a loop specialised for 8 or 16 bits, mono or stereo, and a step of exactly one source frame (44,100 Hz sources: no interpolation); the per-frame code with all its checks runs only for the frame an event falls on.

**Measured** (the same match, paced, headless Chrome 159, muted, machine otherwise idle; one run each):

| | Before (JSPI) | Now (JSPI) | Now (Asyncify) |
|---|---|---|---|
| Sound played | 144.1 s | 126.2 s | 137.4 s |
| Restarts of the speculation | 1,892 | 295 | 352 |
| Speculative mixing | 712.3 s | 209.8 s | 237.0 s |
| ... per second played | 4.9 s | 1.7 s | 1.7 s |
| Underruns | 0 | 0 | 0 |
| Least audio written ahead of the device | 284.8 ms | 299.4 ms | 290.6 ms |
| Messages to the worklet (the test page posts each write) | 71,840 | 28,359 | 30,718 |
| Frame rate overall | 59.3 | 59.4 | 59.5 |

A paced match is not frame-exact (its loads take as many frames as they take), so the runs differ in length and the rows are to be read per second played. What is left of the speculative mixing is its floor: one second per second played, plus one stretch for each sound that starts.

**The speculation is still exact.** `MBR_SOUND_SPEC_CHECK=1` keeps every speculated frame and compares the committed mix of the same position with it wherever nothing audible changed in between: **5,525,956 of 5,567,431 committed frames compared, 0 different** (JSPI); 6,004,991 of 6,057,139, 0 different (Asyncify).

**The mix is unchanged.** Unpaced, the match with sound: `capture.wav` (147 s, 444 plays) and `sound.log` are byte-identical to the build before, natively and in headless Chrome with the JSPI and the Asyncify build.

**The page (`web-bundle/lib/audio.js`, `audio-worklet.js`; not in the repository).** Each stretch of frames collected between two suspensions was a new 16 KiB array plus a cut-to-size copy, two stretches a frame. Now the arrays are 8,192-sample blocks that go round (no sample storage is allocated in play; a returned block gets a new view object): a message transfers its block whole with the count of frames in it, and the worklet returns blocks eight at a time. A stretch longer than a block (a restarted speculation) gets an array of its own. What has collected also goes out as it is when 100 ms have passed without a suspension, which is what makes the top-up above reach the device in a long stretch (the microtask queued meanwhile then posts only what came after it: a commit goes out once). A start that fails with the worklet already made (the context will not run) leaves the output without a port, so the game's sound is dropped and no longer posted to an output that plays nothing: the page before posted on, 242 messages in the two seconds measured. The tracked test page (`web/lib/audio.js`) is unchanged: it posts every write.

**Seen while checking, not changed then (changed since: the next section): where the sound starts.** The worklet starts 40 ms behind the commit it has at its first block. Making the first sound output of a browser blocks the page for 115 to 150 ms (headless Chrome 159), the device then takes a few more blocks to pull steadily, and the commit runs on meanwhile: the sound starts 50 to 65 ms behind instead of 40, and the worklet works that off at 0.5 % at most, which takes about half a minute. The same after a long stall (a load): it left the sound some 35 ms further behind, for as long. Both builds do it, and no difference between them was found: cold starts taken in pairs read 50 to 65 ms in the first two seconds for either build, and the first of a pair read about 7 ms higher whichever build it was (the order, not the build). Both settle at 40. The page's Sound readout shows it. A fix belongs in the worklet (`lib/audio-worklet.js`).

**Not checked.** Natively with the device open (the speculation's top-up path runs there too; the unattended native runs have no device), Firefox, Safari, a phone at 700 ms.

## 2026-12-03: the worklet holds the sound at its latency, and the default latency is 25 ms

Asked for: place the playhead again once the first steady commits have arrived after a start or a resume, raise the worklet's gain from 0.05 to about 0.35 inside the same ±0.5 % limit, and lower the default latency (40 → 20–25 ms on a desktop, 60 → 35–40 ms on a phone). Page code only (`web/lib/audio-worklet.js`, and the bundle's copy, which differs in how a write arrives); the wasm is unchanged.

**What it did.** The worklet placed its playhead `latency` behind the commit it had at its first block and then resampled by `1 + 0.05 × (lag − latency)`, limited to ±0.5 %: a 20 s time constant. Two things left the sound far behind its latency for a long time (the recorded match, paced, headless Chrome 159 on macOS, JSPI, target 40 ms, two runs):

- **The start.** The commit the first block sees is old: the page is busy making the output, the device is not yet pulling steadily, messages are on their way. The sound started 14 ms (one run) and 54 ms (the other) further behind than asked, and was more than 8 ms off for 6 s and for 37 s. On the bundle's page a cold start read 90 ms against 40, 72 ms after 12 s, 48 ms after 32 s.
- **The device losing time.** In one run the lag went from 40 to 141 ms 44 s in, and was more than 8 ms off for the next 60 s. Later runs recorded what happens at such a moment (three more times in the 21 runs here, about 100 ms each): the device goes 110 to 115 ms between two blocks and the game's frame at that moment is as long (110 to 119 ms), while the worklet's own message handling takes 0 to 1 ms. The whole browser stops for a tenth of a second, not the page alone, and the device goes on from where it was, so the playhead is left that far behind. **Why the browser stops was not found.** It happened once in the scene before the battle and twice on the win screen (both times 123.0 s after the page's start), in headless Chrome with the output muted, and may belong to that setup. A stall of the *game* alone (the main thread held 300 ms) leaves nothing behind: the device plays the speculation through it.

**What it does now.**

- **Where it starts.** The playhead is placed when the last three commits have arrived in step with the device's own clock, with silence until then: 17 to 81 ms in the runs below, 0.2 s at most, after which it is placed as before. The raw lag is a sawtooth one frame high (the commit moves once a frame, the device pulls every few ms) and the latency is its mean, so the place is `latency + half a frame − the commit's age` behind the commit. `resync` (the tab shown again, the context running again) does the same.
- **How it steers.** `1 + 0.35 × (smoothed lag − latency)`, the same ±0.5 % limit. The lag is smoothed over 0.2 s first because of the sawtooth: on the raw lag a gain of 0.35 moves the ratio by 0.59 % sixty times a second, where the old gain moved it 0.085 % (the model below, with a copy of the old worklet at each gain; that copy is not kept). Measured, the ratio now moves 0.04 to 0.06 % within a half second (median), against 0.107 % before. Above 14 ms of error the limit decides, 5 ms a second, whatever the gain.
- **When the device has lost time.** Not asked for, added because the limit makes any steering take 6 s for 30 ms and 20 s for 100 ms: when each of the last three commits in step found the playhead more than 30 ms (`LATE`) and one pull of the device further behind than it should be, it is put back at once, crossfaded over one block (2.9 ms). That skips up to 150 ms of sound in one step instead of playing half a percent fast for many seconds. Beyond 150 ms the worklet already jumped; that jump is crossfaded too now, and a start fades in over one block.
- **What the device pulls at a time.** Also not asked for. A device takes one block of 128 frames at a time or several (5.3 ms here: one or two; a 10 ms buffer: three or four; phones and wireless outputs can take more), and its clock, as a commit's message sees it, moves in steps of that size. "In step" and "further behind" are therefore judged to within one pull, which the worklet counts from the blocks that come within the same millisecond of `Date.now()` (`pullT`). With a fixed 6 ms tolerance, as first written, the model's devices that take 5.3 and 10 ms passed, one that takes 4 blocks (11.6 ms) passed only after 0.34 s, and those that take 8 blocks or more never did: they started after the whole wait, and a 120 ms loss was left to the steering. **In a browser this has run on one device only**: headless Chrome 159 on this Mac, where the worklet counted 5.8 ms. Larger pulls are the model's; Firefox, Safari and a phone were not run. (What stood here about a worklet whose `Date.now()` is coarse was wrong in part: the next section.)

**Measured** (the same match and browser; `tools/webrun.mjs --paced --audio --audio-latency MS`). Old: two runs. Now: four runs at 40 and at 20 ms and five at 25 ms with the new steering; the last at 40 and at 20 and the last two at 25 with the worklet as it is, the others with earlier states of it (a fixed tolerance; the first two of each before `changed` was counted).

| | Old, 40 ms | Now, 40 ms | Now, 25 ms | Now, 20 ms |
|---|---|---|---|---|
| Lag, mean of the run | 56.6, 47.6 | 39.8, 39.9, 40.7, 39.9 | 25.2, 25.2, 24.9, 25.2, 25.1 | 19.8, 19.9, 19.9, 19.9 |
| First half second | 54.5, 94.2 | 38.9, 41.2, 45.9, 43.3 | 23.2, 25.7, 25.3, 27.5, 23.5 | 15.5, 17.1, 20.4, 23.4 |
| Half seconds within 3 ms of the target | 72 / 284, 159 / 282 | 276 / 281, 254 / 258, 246 / 267, 269 / 275 | 279 / 297, 249 / 263, 273 / 277, 253 / 269, 278 / 297 | 264 / 272, 249 / 256, 272 / 277, 280 / 286 |
| Longest stretch more than 8 ms off | 60 s, 37 s | none, none, 3.5 s, 0.5 s | 3.5 s, 2 s, none, 0.5 s, 2.5 s | none |
| Ratio, median swing within a half second | 0.107 % | 0.056 to 0.061 % | 0.054 to 0.062 % | 0.056 to 0.062 % |
| Underruns, silence | 0 | 0 | 0 | 0 |
| The device lost about 100 ms | once | twice (put back) | no (37 ms once, put back) | no |
| Frames that arrived behind the playhead (`dropped`) | 103, 0 | 957, 428, 668, 316 | 3,728, 3,920, 4,472, 3,706, 4,488 | 7,436, 6,463, 4,707, 5,569 |
| ... of them different from what was played (`changed`) | | –, –, 0, 0 | –, –, 0, 0, 0 | –, –, 0, 0 |

Asyncify at the page's default (no `--audio-latency`; it read 25 ms), three runs, the last with the worklet as it is: mean lag 25.3, 24.9 and 25.2 ms, within 3 ms in 257 of 273, 263 of 266 and 282 of 289 half seconds, 0 underruns, `dropped` 6,743, 7,923 and 7,229, `changed` 0 (the last two; the first was before the count).

**The put-back in a match.** Three times. Twice in 40 ms runs, both on the win screen: the device went 113 and 115 ms between two blocks, the lag read 155 ms, and three commits later the playhead was put back by 106 and 108 ms (4,679 and 4,761 frames). After the first (the worklet with the fixed tolerance) the sound was 19 ms behind its place and was steered back in 3.5 s; after the second it was within 9 ms in the same half second. Once in a 25 ms run, in the fight: a loss just over the threshold, put back by 37 ms, which left the sound 6.5 ms *ahead* of its place for 3 s. A new place is good to about ±8 ms (the tolerance of "in step"); the steering takes the rest. The version without the put-back met the same loss once (98 ms, in the scene before the battle) and took 19.6 s; the old worklet took 60 s.

**The bundle's page** (`web-bundle/tools/page-check.mjs --only lag`: headless Chrome, the sound started by a key press on the title screen, lag by half seconds; the old worklet once at 40 ms, the new one once at 40 ms, at the default and in the Asyncify build at the default):

| | Old, 40 ms | Now, 40 ms | Now, 25 ms (Asyncify) |
|---|---|---|---|
| Playhead placed | at the first block | after 70 ms, steady | after 49 ms (61 ms), steady |
| First half second | 90.3 | 46.0 | 29.3 (30.1) |
| After 5 s | 87 | 40.3 | 24.6 (25.1) |
| After 10 s, 20 s, 30 s | 75, 60, 55 | 40.7, 40.1, 37.6 | 26.0, 25.1, 21.9 (26.4, 24.8, 21.4) |
| After the page was held for 300 ms | no change | no change | no change |
| The tab hidden for 2 s and shown: first half second, 2 s later | 49.8, 37.5 | 42.9, 43.1 | 31.7, 26.9 |
| The device stopped 44 to 48 ms, the worklet not told | (not run) | put back by 36 ms | put back by 38 ms (38 ms) |
| ... 75 to 77 ms | | put back by 71 ms | put back by 70 ms (74 ms) |
| ... 255 ms | | the old jump, 263 ms | the old jump, 254 ms (257 ms) |

A new place is good to about ±8 ms and is on the target about 3 s later. On this page it read 3 to 8 ms far in its first second each time: the placement errs on the far side by half of what the device pulls at a time (3 ms here; the model shows the same), and an output that has just started loses a few ms more. (In the matches the first half second read between 4.5 ms near and 6 ms far.) About 49 s after the sound's start the title screen's own load costs the device time on this page, in every run (39 to 43 ms between two blocks): 30 ms with the old worklet, of which 25 were still there 4.5 s later; 33 and 34 ms with the new one at 25 ms (both builds), of which 9 and 12 were left 4.5 s later; 37 ms at 40 ms, which is over the threshold and was put back at once. Two of the three new runs also met a smaller loss 43 s in (14 and 20 ms, steered back in 5 s); the old run and the Asyncify run did not, and matches show such losses of 10 to 20 ms now and then with either worklet. In all of it: 0 underruns, `changed` 0. The page's other checks pass with the new worklet in both builds (`--only desktop,sound`: 0 underruns in 15 s, no arrays allocated, the gesture listeners on and off with the sound's state, the Sound readout 65 to 67 ms in the first 15 s and 61 ms at the end of the lag check, against 76 to 78 ms at 40 ms).

**What a lower latency costs: nothing that was heard, in this match.** Not underruns: the speculation covers those at any setting. A frame the game mixes late arrives after the device has played that position, and the worklet drops it. What the device played there was the speculation, so the frame is lost to the ear only if it differs from it: a sound that began in between loses its first milliseconds. `dropped` counts every late frame and grows as the latency falls (the table); `changed` counts those that differed, and it was **0 in all nine runs that counted it** (40, 25 and 20 ms, JSPI and Asyncify). The late frames are in the first second (the sound is started while the game is still starting up in these runs: 1,600 to 3,700 frames at 25 ms), at the changes of scene before the battle (frames of 82 ms at 17 s and 26 s and of 48 ms at 33 s), and where the test script itself makes a frame long by saving a picture or a piece of memory (the battle scene's first frames and its 150th, six times from the win screen on). None fell in the fight between, in any run: there the frames are 16.7 ms and the playhead is 33 ms behind (25 ms and half a frame). The old worklet dropped less at "40" because it was in fact 48 to 57 ms behind.

**Defaults.** 25 ms (`web/lib/settings-store.js`, and the bundle's; 40 ms there on a touch device, was 60). 20 ms measured as well as 25 here; 25 keeps 5 ms more for a machine whose frames are less even. A latency saved in Settings stays as saved (the page saves every field, so anyone who has saved Settings keeps 40 or 60 until they change it).

**The phone's 40 ms is modelled, not measured** (no phone here). What decides it is how much the phone's device takes at a time: what it has taken cannot be changed, so a sound that begins just after loses its start when the latency is less than about that much. In the model below, with the game at an even 60 frames a second: at 25 ms nothing is lost with a device that takes up to 23 ms at a time, and a sound started in the first instant of a frame loses up to 8.5 ms in 17 % of frames with one that takes 46 ms; at 40 ms nothing is lost up to 46 ms (and, with every tenth frame twice as long, up to 7.5 ms in 1.7 % of frames at 46 ms); at 60 ms, the old default, nothing up to 93 ms. A device that takes several blocks at a time also plays about half of what it takes further behind than a small one at the same setting (10 ms more at 23 ms, 22 ms at 46 ms): the worklet holds the mean of its blocks at the latency, as it always did.

**The model: `tools/sound_servo_sim.mjs [audio-worklet.js] [latency ms]`.** Loads the worklet's file as it is and runs it against a device that pulls on a clock and a game that commits once a frame: a start with the device losing 10 to 25 ms, losses of 35, 60 and 120 ms while running, a 300 ms stall of the game, a pause, devices that take 5.3 ms, 10 ms and 4 to 32 blocks at a time, the game at 30 and 120 frames a second, and the starts of new sounds (above). It shows what the rules do with a disturbance, not which disturbances a browser makes. With the worklet as it is: every device places its playhead on steady commits (after 52 to 93 ms; the model's commits begin with the device); a 35 ms loss is steered back (8 s), a 60 ms loss is put back with devices that take up to 23 ms at a time and steered with larger ones (their threshold is 30 ms and a pull), a 120 ms loss is put back or, with 93 ms pulls, taken by the old jump; the game at 30 or 120 frames a second and a 300 ms stall cause no jump.

**For looking at a run.** `tools/webrun.mjs --audio-latency MS`; the report's `audio.trace` has a row per half second (lag mean, least and most, ratio, counts, the device's longest gap between blocks, `changed`). The worklet's statistics message carries `recent` (that half second), `smoothed`, `pull`, `anchors`, `anchorsUnsteady`, `anchorWait`, `putBack` and `changed` beside the totals it had.

## 2026-12-03: a playhead before the mix's first frame, and a worklet clock in coarse steps

Two findings from a review of the section above. Both were confirmed, the second also in a browser, and both are fixed in `web/lib/audio-worklet.js` and the bundle's copy.

**1. A place before position 0 read as "not placed".** The worklet kept "no place yet" as a read position below 0. A playhead placed `latency` behind the commit *is* below 0 when the mix is younger than the latency, so every block took it for unplaced and placed it again, until the commit had passed the latency.

- **When.** The page can make the sound's output only once the game has opened it, and making it takes Chrome 150 to 210 ms here (the context alone 125 to 170 ms), so the mix is at least that old at the first commit the worklet sees: 188, 218 and 259 ms in three starts at the first possible moment. It takes a key or click in the game's first moments (or `autostart`) and a latency above 200 to 300 ms; Settings allow up to 500. The checks of the section above never met it: the lag check starts the sound 1.5 s into the game, and in the unattended runs the mix was already older than the latency when the output came up (one at 300 ms, before the fix: placed once).
- **In the page** (`web-bundle/tools/page-check.mjs --only early --query audioLatency=500`, new: keys from the page's load on, so the first one after the game opens its output starts the sound): the mix was 188 ms old and the playhead was **placed 65 times**; with the fix, 218 ms old and placed once, the lag 503 ms in the first half second and 499.5 in the second, 0 underruns, nothing held. In the model (the sound there before the mix): 7, 89 and 158 times at 60, 300 and 500 ms; once now.
- **What was heard: nothing wrong.** Positions below 0 fall on ring slots nothing has been written to yet (the mix is younger than the latency, the ring holds 3 s), so the device got silence either way: the loudest sample from before the mix is 0 in the model with either worklet, and only with a ring filled by hand does the old code play what is in it. What it cost was the placement done again each block (the count `anchors`, the smoothed lag and the measured tops reset, the fade restarted). The worklet from before the latency work had the same test and also placed anew each block, with nothing to show for it.
- **The fix.** Whether the playhead has a place is a flag of its own (`placed`); the position may be below 0, plays silence there and counts nothing missing; the crossfade's read is guarded the same way. The review's first suggestion, to clamp the place at 0, was run in the model and not taken: the sound then starts closer than the latency asked and is steered out at half a percent, 53 ms too close at 100 ms (7 ms still after 10 s) and 137 ms too close at 300 and 500 ms (40 ms still after 20 s).

**2. A coarse `Date.now()` in the worklet.** The pull is counted from the blocks that come within the same millisecond. Where a browser gives the worklet's thread a clock in coarse steps (to hide its timers), the blocks of many pulls come "together", and a 6 ms device counts as one of 100 ms. The section above said this only loosened "in step" and raised the put-back's threshold. It also goes into the place, as the review said: half the counted pull, about 48 ms too far at every placement. Measured in Chrome by serving a copy of the bundle whose worklet rounds `Date.now()` down to 100 ms (`page-check.mjs --only lag --old-root <copy>`, default latency 25 ms):

| | Plain clock, now (two runs) | 100 ms clock, before | 100 ms clock, now |
|---|---|---|---|
| The pull as the worklet takes it | 5.8 ms | 101.6 ms | 17.4 to 20.3 ms |
| Cold start: first half second, after 5 s, after 10 s | 31.0, 24.8, 26.3 and 30.7, 24.9, 26.6 | 56.1, 33.0, 27.6 | 35.9, 25.8, 26.2 |
| The tab hidden 2 s and shown: the first two seconds, 5 s later | 27.5 to 34.6, then 26 | 41 to 77, then 53 (32 after 10 s) | 31 to 38, then 27 |
| The device stopped 44 to 48 ms, the worklet not told | put back by 39 and 41 ms | (it stopped only 24 ms in this run: steered) | put back by 39 ms, a second later |
| ... 73 to 80 ms | put back by 68 and 66 ms | not put back: 97.5, and 60.6 after 8 s | put back by 60 ms at once |
| ... 255 ms | the old jump | the old jump, to 76 ms; 39 after 8 s | the old jump, to 28 to 32 ms |

- **The fix.** The pull is taken as no more than the device's own clock has stepped from one commit to the next (the largest of the last four such steps that were not 0). Every such step is whole pulls, so that is never less than a pull; a device that takes less than a frame at a time steps about a frame between commits (14.5 to 17.4 ms at 60 frames a second), and that is what a coarse clock leaves: a 3 or 6 ms pull reads as 17 instead of 100. The sound is then placed 9 to 11 ms far and is on its place 5 s later, and a loss is put back from about 47 ms on instead of 36.
- **A fixed cap, which the review suggested, was run in the model and not taken.** At 0.1 s it changes nothing for a 100 ms clock (34 blocks are 99 ms). At 50 ms it halves the error of the place (24 ms instead of 50) and still leaves a 60 ms loss to the steering, and it moves a device that really takes 93 ms at a time off its place, which the bound above does not (the model's rows for that device are the same at every clock).
- **With a plain clock nothing changes.** Every earlier row of the model is identical with and without the bound, the devices that take one or two and three or four blocks in turn included; in the browser the pull reads 5.8 ms counted and 5.8 taken (the statistics message now carries both: `pull`, `pullCounted`).
- **Not established.** No browser with a coarse worklet clock of its own was run: the 100 ms clock was put into Chrome by a line in the served copy. Whether Firefox with `resistFingerprinting` gives a worklet such a clock, and in which steps, was not checked. A game running slower than 60 frames a second steps further between commits, so the bound is weaker there (about 33 ms at 30 frames a second; not run).

**Checks after both changes.** The model: all earlier rows unchanged, and two new groups (the sound there before the mix; the worklet's clock in steps of 1, 17, 33 and 100 ms with devices that take 1 block, 5.3 ms and 32 blocks). An unattended run at 300 ms: placed once, mean lag 299.8 ms. The recorded match at 25 ms: mean lag 24.9 ms, within 3 ms of it in 282 of 287 half seconds, no stretch more than 8 ms off, 0 underruns, `dropped` 3,710, `changed` 0. The bundle's page: `--only desktop,sound` passes (0 underruns, no arrays allocated, the gesture listeners on and off with the sound's state); `--only lag` twice at the default as in the table's first column (placed once after 55 and 61 ms, steady); `--only early` at 25 ms: placed once, the mix 259 ms old.
