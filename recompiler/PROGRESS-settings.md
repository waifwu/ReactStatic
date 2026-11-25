# Settings: the original launcher in the port

Work of 2026-11-24 on branch `claude/settings-page-d67177` (plan Phase 7, "HTML settings replacing the launcher dialogs"). The original shows a launcher before the game starts; this records what it does, where every choice lands, what the port does with each one, the settings page that replaces it in the browser, and how all of that was checked.

Everything here was read from the user's own English v2.0 `mbr.exe` (resources decoded from `.rsrc`, dialog procedures read in the disassembly and the Ghidra export in `port-work/analysis/`, which stay untracked) and confirmed by running the original under Wine. Addresses are guest virtual addresses.

## Summary

- The launcher is three dialogs: **101 "Startup Menu"** (video mode, colour depth, three controller buttons, "Detailed configuration"), **106 "Detailed configuration"** (texture colour depth in six groups, "Problem evasion check", "Game speed (1-1000)") and **105** (controller button assignment, which belongs to the gamepads work).
- Its choices reach the game through **`app.cfg`** (44 bytes, plain: video mode, colour depth, the six texture formats, problem evasion) and through memory: the **game speed** is never kept from one start to the next (the game resets it to 60 after loading `cfg.cfg`).
- The page `web/settings.html` reads and writes `app.cfg` in the browser's user area exactly as the game does, keeps the game speed and a full-screen wish itself (with the port's own display and sound settings, in `localStorage`), shows the in-game options read-only, and exports and imports settings as a zip.
- The HLE now answers the launcher from the stored files instead of a fixed answer, drives "Detailed configuration" when a game speed is set, and paces the game to that speed, in both builds (`runtime/hle_launcher.c`).
- Checked: for 11 launcher choice sets, the original under Wine, the native port and the page write **byte-identical `app.cfg`**, the two games write identical `cfg.cfg` plaintext and hold the same values in memory; the page's first-start `cfg.cfg` is byte-identical to the game's given the same seed; the browser and native builds started from the files the page wrote agree frame for frame; the existing checks pass unchanged.

## The launcher, step by step

`FUN_00446040` (the start-up sequence) does, in order:

1. `FUN_004381c0`: loads `_ex.cfg` (`FUN_004370f0`), then `app.cfg` into `0xa47148..0xa47173`, then `cfg.cfg` into `0x9e2fc0..0xa461ff` (format below). If `app.cfg` **or** `cfg.cfg` cannot be opened it calls `FUN_004386a0`, the first-start defaults, which resets **both** areas (video mode, textures, options, key map, unlocks, records). If a `cfg.cfg` checksum does not match it resets, saves (`FUN_00438420`) and exits. After a good load it sets the game speed `0x9e3264` back to 60.
2. DirectInput and DirectSound set-up, then `FUN_0043db20` checks the archives.
3. `FUN_0045d0f0(hwnd, 101, 0x4449c0)`: `DialogBoxParamA` with the launcher procedure `0x4449c0`. A result of 0 (Cancel) ends the game.
4. `FUN_00408aa0(hwnd, [0xa47148] != 0, 0, 640, 480, [0xa4714c])`: DirectDraw / Direct3D with the chosen screen mode and depth.
5. `FUN_00438420` saves `app.cfg` and `cfg.cfg` (so the launcher's choices are written right after Direct3D is up, not when the dialog closes), then `FUN_0040d140([0x9e3264])` sets the frame limiter's rate `0x476a14`.

The same save runs again from the in-game Options menu (`FUN_004566a0`), after matches and in several other places (`0x4142b0`, `0x414920`, `0x449b60`, `0x446cf0`, `0x44fed0`, `0x45a230`), always writing both files from memory. A running game therefore overwrites both files with its own values.

### Dialog 101 "Startup Menu" (procedure `0x4449c0`)

`WM_INITDIALOG` builds the information text (CPU, clock, memory, video card, driver, video memory, "Melty Blood Path -> ..."), runs a DirectX probe (`FUN_00408aa0` with fixed arguments, then released), checks Shift (DIK 0x2a / 0x36: holding it toggles `0xa4618c`, "Controller input is disconnected during the startup dialogue") and one more key (code 0x10 through the game's key table; held, it skips one probe step), starts a 200 ms timer unless `0xa4618c` is set, and sets the radios from `0xa47148` and `0xa4714c`. Two capability checks can override: if the desktop depth is neither 16 nor 32 it forces full screen and disables "windowed"; if the device offers no 32-bit texture format (`0x55e9fc == 0`) it forces 16-bit, disables 32-bit and stores `0x9e2fc8 = 0` (else `1`; `0x9e2fc8` is in `cfg.cfg`). The English layout has one read-only edit (1035) for the information text; the procedure also sets the text of IDs 1005, 1006, 1009–1012, 1014, 1015 and 1019, which this dialog does not have (presumably the original Japanese layout's separate fields), so those calls do nothing.

`WM_TIMER`: unless a sub-dialog is open (`0xa472ec`), polls controller 1 (`FUN_00438800`, then `FUN_0043da10(0)` / `FUN_0043da40(0)`, the menu confirm and cancel buttons) and sends itself OK or Cancel. So the original launcher could be confirmed with a pad.

| ID | Control (resource text) | What the procedure does | Stored | Values (first start) |
|---|---|---|---|---|
| 1001, 1002 | radios "Use full screen mode" / "Use windowed mode" | OK: `[0xa47148] = IsDlgButtonChecked(1001)` | `app.cfg` +0x00 | 1 full screen, 0 windowed (1) |
| 1003, 1004 | radios "16-bit color" / "32-bit color (Req. 64MB VRAM)" | OK: `[0xa4714c] = 16` or `32` for whichever is checked | `app.cfg` +0x04 | 16, 32 (16) |
| 1017, 1018 | "Controller 1 config", "Controller 2 config" | `[0x78e050] = 0/1`, `DialogBoxParamA(105, 0x444520)` | `cfg.cfg` | see dialog 105 |
| 1042 | "Controller defaults" | MessageBox "Return controller button configuration to initial settings." Yes/No; Yes: `FUN_004443b0(-1)` clears the button map of all four controllers | `cfg.cfg` | |
| 1039 | "Detailed configuration" | `DialogBoxParamA(106, 0x4440a0)` | | |
| 1035 | read-only edit | information text | | |
| 1 / 2 | OK / Cancel | `EndDialog(1)` (after the reads above) / `EndDialog(0)`: the game exits | | |

### Dialog 106 "Detailed configuration" (procedure `0x4440a0`)

`WM_INITDIALOG` (`0x443ee0`) sets each radio pair from its dword (a value it does not know leaves both unchecked) and the game speed field from `0x9e3264` (clamped to 1..1000). It does **not** set the "Problem evasion check" box, so OK in this dialog clears the stored choice unless the box is ticked again every time (an original quirk; the HLE ticks it when `app.cfg` had it on). The spin control (1058) sends `WM_VSCROLL`, handled by `0x443e40` (reads 1057, clamps, writes back).

| ID | Group (resource text) | OK stores | 16-bit value | 32-bit value | First start | "Default" button |
|---|---|---|---|---|---|---|
| 1040 / 1041 | Common graphics | `app.cfg` +0x08 (`0xa47150`) | `0x10000000` | `0x20000000` | 16 | 32 |
| 1043 / 1044 | Battle background 1 | +0x0c (`0xa47154`) | `0x50000000` | `0x20000000` | 32 | 16 |
| 1051 / 1052 | Battle background 2 | +0x10 (`0xa47158`) | `0x10000000` | `0x20000000` | 32 | 32 |
| 1045 / 1046 | Battle character | +0x18 (`0xa47160`) | `0x50000000` | `0x20000000` | 16 | 16 |
| 1047 / 1048 | Battle character effect | +0x1c (`0xa47164`) | `0x10000000` | `0x20000000` | 16 | 32 |
| 1049 / 1050 | Battle character effect 2 | +0x20 (`0xa47168`) | `0x10000000` | `0x20000000` | 16 | 32 |
| 1053 | Problem evasion check | +0x28 (`0xa47170`) bit 0 | | | off | off |
| 1057 (+ spin 1058) | Game speed (1-1000) | `0x9e3264` (in `cfg.cfg`, but reset to 60 at every load), clamped to 1..1000 | | | 60 | 60 |
| 1042 | Default | writes the column above at once (even if the dialog is then cancelled) | | | | |
| 1 / 2 | OK / Cancel | `EndDialog(1)` after the reads / `EndDialog(0)` | | | | |

The dwords are texture format flags passed to the texture loaders (`FUN_004391c0`, `FUN_00439110`, `FUN_004094c0`, ...): `0x20000000` 32-bit, `0x10000000` and `0x50000000` two 16-bit variants. `+0x14` is never written; `+0x24` is only set by the first-start defaults (`0x10000000`).

"Problem evasion check" (bit 0 of `0xa47170`) switches `FUN_00439020` and `FUN_0043be70` to load and draw an image as one large texture (1024 × 1024, 32-bit when the device has a 32-bit format) instead of the usual path. Their callers are Story Mode's novel part (`story\bg\bg%02d.bmp` backgrounds, event images, the type logo: `0x414920`, `0x447e60`, `0x447fe0`, `0x448c40`, `0x450aa0`, `0x450e20`).

Game speed: `FUN_0040d140` stores it at `0x476a14`, the frame limiter's frames per second (`FUN_0040f8a0` waits `1/rate` s per frame). That function has one caller (`0x446187`, the start-up above) and is the only writer of `0x476a14`, so the rate is fixed for a run and is 60 unless the launcher changed it: the port's pacing and virtual clock, which now read it, behave as before at default settings.

### Dialog 105 (controller configuration, procedure `0x444520`)

Owned by the gamepads work (its `web/controls.html` and `web/lib/cfgcfg.js`); summarised for completeness. Edits 1054–1061 show the button of each function, checkboxes 1063–1065 "Do not use." switch off the macros A+D, A+B, A+B+C (bits of `0xa46174`, one byte per controller), Abort (1018), OK (1). The map is `0x9e2fd0 + 10 × controller` (four controllers, identity 0..9 by default) with the menu confirm / cancel copies at `0x9e2ff8 + 2 × controller`, all in `cfg.cfg`.

### The in-game Options menu (`FUN_004566a0`)

Not duplicated by the page; shown there read-only from `cfg.cfg`.

| Option | Address | Values (default) |
|---|---|---|
| Difficulty | `0x9e2fc0` | 0–4, shown as five steps (2) |
| Damage | `0xa46188` | 0–4 (2) |
| Rounds | `0x9e2fc4` | 1–3 (2) |
| BG Rendering | `0xa4614c` | 0 Normal, 1 Simple (0) |
| Retries (novel part) | `0xa46178` | 0, 2, 4 (2) |
| Message speed (novel part) | `0xa4617c` | 0 Normal, 1 Fast, 2 Instant (0) |
| BGM volume | `0xa46184` | 0–15 attenuation steps of 2.5 dB, 15 silent (2) |
| Sound effects volume | `0xa46180` | 0–15 (0) |
| Default Settings | | the defaults above |

## File formats

**`app.cfg`** (44 bytes): the eleven little-endian dwords at `0xa47148`, as in the tables above. The first start writes (hex dwords) `0 / 10 / 10000000 / 20000000 / 20000000 / 0 / 50000000 / 10000000 / 10000000 / 10000000 / 0` with windowed chosen (the probe and the HLE choose windowed; the original's own default is full screen).

**`cfg.cfg`** (406,100 bytes): the 0x63240 bytes at `0x9e2fc0` (options, key map, `0x9e2fc8`, game speed, unlocks, records), XORed with the low byte of the CRT's `rand()` (`s = s × 0x343fd + 0x269ec3`, byte `(s >> 16) & 0xff`) after `srand(seed)`. Layout: body bytes `0..0x4f4f`, then five dwords (`c0 = −Σ`, `c1 = Σ`, `c2 = c3 = Σ even-indexed − Σ odd-indexed`, all over the plain body, 32-bit wrap-around; then the seed), then body bytes `0x4f50..`. The seed is a fresh `rand()` value at every save, so the file's bytes change at every save even when nothing else does; encrypted again with the seed it was read with, a body gives the same file. The first-start body is all zero except the defaults of `FUN_004386a0`, the identity key map, and `0x9e2fc8 = 1`. The codec is `web/lib/cfgcfg.js` (written by the gamepads session, the same algorithm found independently here; copied unchanged) behind `web/lib/gamecfg.js`.

**`_ex.cfg`**: 4 bytes and 199 bytes at `0x9e2ef4`, loaded by `FUN_004370f0` (defaults `FUN_00437150`); its writer `0x4370b0` has no direct caller. Not a launcher file; the page leaves it alone.

## What each option means in the port

| Option | Decision | Why |
|---|---|---|
| Video mode | Stored in `app.cfg` and kept as a page setting; the game runs windowed | On this branch the DirectDraw HLE has no exclusive mode, so `hle_launcher.c` answers "windowed" (as before, now also when `app.cfg` asks for full screen) and sets `hle_launcher_fullscreen_requested`; the game then saves "windowed". The page keeps the wish (`pageSettings().fullscreen`) for the full-screen work, which implements exclusive mode on its own branch (merge notes below). |
| Colour depth | Supported (stored) | Used by the original only for the full-screen display mode. In windowed mode it changes nothing: frame dumps with 16 and 32 are identical (title, menus, character select, a match). |
| Texture depth (6 groups) | Supported; the port starts at 32-bit | The HLE keeps the formats the game asks for, so the choice is visible: all-32-bit against the first-start mix differs by up to 23 levels per channel in character select and battle; all-16-bit by up to 16 in battle. 16-bit saves nothing here (every texture is expanded to RGBA8 for WebGL), so a first start in the browser gets 32-bit colour and textures (below). |
| Problem evasion | Supported | Changes how Story Mode images are loaded and drawn; both paths render correctly in the port (differences up to 76 levels, mostly at edges). |
| Game speed | Supported, as a page setting | The original forgets it at every start; the page keeps it and the HLE enters it in dialog 106 at each start (`MBR_GAME_SPEED`), so the game's own code stores it. The limiter override and the virtual clock follow `0x476a14`. Above the display rate the browser runs frames without waiting for a refresh. |
| Controller 1/2 config, Controller defaults | Not here: gamepads work | `web/controls.html` (gamepads branch) edits the same `cfg.cfg` bytes. |
| Controller input during the launcher (Shift) | Not applicable | There is no launcher window; nobody presses a pad there. Shown read-only if set. |
| Information text, DirectX probe | Not applicable | The HLE runs the procedure, so the probe still runs; the text has no one to read it. |
| OK / Cancel | Not applicable | The HLE confirms; leaving the page is the browser's "Cancel". |
| In-game options | Not duplicated | Changed in the game; shown read-only. |

Port settings with no launcher equivalent, kept apart from the game's files (`localStorage` key `mbr.settings.v1`, `web/lib/settings-store.js`): picture size (`fit` or 1–4 × 640x480), smooth or sharp scaling, sound on or off (`MBR_SOUND`), master volume (a gain node on top of the game's own volumes), audio latency. A separate "60 Hz pacing" switch was not added: pacing follows the game speed, and an unpaced game makes no sense to play.

## What changed

- `runtime/hle_launcher.c` / `.h` (new): the launcher policy. After `WM_INITDIALOG` of 101 it logs the loaded state, clicks `MBR_LAUNCHER` IDs (tests), opens 106 when `MBR_GAME_SPEED` or `MBR_LAUNCHER_DETAIL` is set (there: re-ticks problem evasion if stored, clicks `MBR_LAUNCHER_DETAIL` IDs, types the speed), then turns full screen into windowed. `hle_game_rate()` reads `0x476a14` clamped to 1..1000.
- `runtime/hle_user32.c`: `DialogBoxParamA` supports a dialog opened from a dialog (the outer one's state is set aside), calls `hle_launcher_dialog(tmpl)` instead of the fixed 101 block, and exports `hle_dlg_checked/set_checked/set_text/command` for it.
- `runtime/hle_frame.c` (native pace), `runtime/host_web.c` (browser frame wait) and `runtime/hle_thread.c` (virtual clock): 1/rate instead of 1/60. At 60, the arithmetic is the same as before; the browser's no-wait path is only taken above 60.
- `port-work/tools/mbprobe/mbprobe.c`: `MBPROBE_LAUNCHER`, `MBPROBE_DETAIL`, `MBPROBE_DETAIL_SPEED` drive the same dialogs under Wine.
- `web/settings.html`, `web/settings.js` (new page), `web/lib/gamecfg.js` (`app.cfg`, first-start `cfg.cfg`, in-game option fields), `web/lib/settings-store.js` (page settings, the game lock, the settings zip), `web/lib/cfgcfg.js` (codec, shared with the gamepads branch). `web/play.js`: applies the page settings (`pageSettings()`), holds a Web Lock while the game runs; `web/lib/audio.js`: `volume`; links from `play.html` and `index.html`.
- Tests: `web/tests/node/gamecfg.test.mjs`, `web/tools/check-settings-files.mjs`, `web/tests/settings-page.mjs` with `web/tests/browser/settings-page.{html,js}`.

## Verification

**Reference runs** (`port-work/tools/launcher_runs.sh wine|native WORK` repeats all of them). The shared Wine prefix's game folder holds the reference `app.cfg` and `cfg.cfg` that other sessions' native runs fall back to, so the original was run in a private prefix in the scratchpad (`wineboot -u` with Mono and Gecko disabled; `drive_c/Games/MeltyBloodReACT` filled with links to the installed files except the cfg files and logs, `MeltyBlood` linked). Each run starts without config files (or from a named earlier run's), sets `MBPROBE_*`, exits at frame 3 and keeps `app.cfg`, `cfg.cfg` and `frames.log` with `MBPROBE_WATCH=0x476a14:4,0xa47148:4,0xa4714c:4,0xa47170:4`. The cases: `base` (nothing chosen), `win32` (`MBPROBE_LAUNCHER=1002,1004`), `keep32` (from `win32`, nothing clicked), `det32` (`MBPROBE_DETAIL=1041,1044,1052,1046,1048,1050`), `det16` (`1040,1043,1051,1045,1047,1049`), `evasion` (`1053`), `detdefault` (`1042`), `speed90` (`MBPROBE_DETAIL_SPEED=90`), `speed90_next` (from `speed90`), `speed0`, `speed5000`. Results: each option lands where the tables say; game speed is in memory (90, 1, 1000: the dialog clamps) and in `cfg.cfg`'s `0x9e3264`, and is 60 again at the next start.

**Native port, same clicks.** `MBR_LAUNCHER` / `MBR_LAUNCHER_DETAIL` / `MBR_GAME_SPEED` with the same values, from a link-farm game folder without config files (the overlay otherwise falls back to the shared folder's files, so a "fresh overlay" is not a first start): **all 11 `app.cfg` byte-identical** to Wine's, **all 11 `cfg.cfg` plaintexts identical** (the files differ only in their seeds), the same watch values.

**Codec.** `node web/tools/check-settings-files.mjs RUNS`: on the 11 Wine runs, every `cfg.cfg` checksum valid and re-encrypted byte-identical with its seed, every `app.cfg` parsed and rebuilt byte-identical, the page's `app.cfg` for each case's choices byte-identical to the game's, and the page's first-start `cfg.cfg` written with the game's seed byte-identical to the game's (45 checks). Same on the native runs. `node --test web/tests/node/` (47 tests) covers the codec on synthetic data, the page settings' mapping to URL parameters and `MBR_*`, and the zip.

**The page in a browser.** `node web/tests/settings-page.mjs RUNS --leave game` drives `settings.html` in headless Chrome 158 through its radios, check boxes, number field and buttons (Save, Reset with its confirmation, Default), against the real user area of the test profile: the `app.cfg` it writes for every case is byte-identical to the original's; the first save writes the first-start `cfg.cfg`; a later save leaves `cfg.cfg` byte-identical; page settings never touch the game's files; an invalid game speed is refused; export → empty → import restores both files and the page settings byte for byte; Reset keeps `cfg.cfg`. Then, as a player would, it opens `play.html` without a run configuration: the game runs at the stored speed (status 89.3–89.5 fps over three runs, headless), at the stored size (1280 × 960) and smoothing, with sound off (no audio output opened), the game page holds its lock and the settings page shows its "game is running" warning. Full screen chosen on the page: `app.cfg` +0 is 1 and the page keeps the choice; after the game has started, `app.cfg` +0 is 0 (the game saved windowed) and the reopened page still shows full screen. Checked visually in the browser pane too (desktop and 375 px wide; the shared stylesheet hid the texture table's 16-bit column on narrow screens, fixed in the page). Once, a run started right after another Chrome had used the same profile failed to open OPFS (`NotReadableError`); the runner now waits for Chrome to exit, and three runs in a row passed.

**Both builds from the same files.** The files the page left (32-bit colour, all textures 32-bit, problem evasion on, game speed 90), put in a native overlay and kept in the browser's user area (`webrun --no-seed --keep-user`), with `menu_explore.txt` to frame 2,600: `frames.log` identical on 2,600 of 2,600 rows, frame dumps at 600, 1,200, 1,770 and 2,220 pixel-identical, and the watch columns show the game received each value (rate 90, windowed, 32, `0x20000000`, evasion 1: kept through dialog 106).

**First start without files.** Native (link farm) and browser (`webrun --no-seed`) both log "full screen was selected (first start or app.cfg) ... choosing windowed" and hold windowed, 16-bit, rate 60, evasion 0 at frame 3; the native files equal Wine's first start (above).

**The port's first start (32-bit).** With neither `app.cfg` nor `cfg.cfg` in the user area, the game page writes `PORT_START` (`web/lib/gamecfg.js`: the game's first-start `app.cfg` with colour depth 32 and `0x20000000` in all six texture groups; `+0x24`, written once by `FUN_004386a0` and never read, stays `0x10000000`) and a first-start `cfg.cfg` before the game starts, so the game loads both instead of running `FUN_004386a0`. Unattended runs are left alone. The settings page shows these values when there is no `app.cfg`, and Reset writes them. Checked in the built-in browser on a new origin (empty user area): the page wrote the files, the game saved them back with 32-bit and a `cfg.cfg` of its own, and a run on the same files had `0xa4714c` = 32 and `0x20000000` in `0xa47150..0xa47168`; an all-16-bit `app.cfg` saved on the settings page stayed 16-bit through a game start; the seeded unattended captures stayed byte-identical (memory depth 16, the game's own first start). `web/tests/settings-page.mjs` sets the form to the original's first start before each case's clicks (the page now opens at 32-bit), so the comparison with Wine's files is unchanged: all byte-identical, plus checks that an empty user area shows the 32-bit start and that Reset writes it.

**Full screen stored.** An `app.cfg` asking for full screen and 32-bit: both builds log the request, run windowed, and save `app.cfg` with +0 = 0.

**Pacing.** Frames 200–500 in real time: native 30.0, 60.0, 90.0, 120.0 fps at speeds 30, 60, 90, 120; browser (JSPI, visible Chrome) 30.0, 60.0, 90.0, 120.0, 240.0 fps at 30, 60, 90, 120, 240 before the frame wait was moved into `host_web.c`, and 89.6 and 239.8 fps at 90 and 240 after it (the final build); Asyncify at 90: 89.6 fps. Each figure is one 300-frame measurement; the deadline cadence is exactly 1/rate, and nothing in the refactor changed it, so 89.6 against 90.0 is read as run-to-run variation (frames land on display refreshes).

**Existing checks, default settings.** `make title` unchanged (frames 60–900 identical to the reference, 1,200 differs in 2 pixels by 1 level, as before). `tools/web_check.sh chrome jspi --headless`: identical to native in all four runs (title dumps and canvas captures pixel-identical, `frames.log` 1,300 / 7,672 / 8,715 / 8,785 rows identical, VS04 4,634 of 4,634 frames against the reference playback, sound capture and `sound.log` identical). `tools/web_check.sh chrome asyncify --headless`: the same, all identical. `make -C tests`: PASS (319,115 inputs pass, 7,760 known, 0 fail). `node --test web/tests/node/`: 47 pass.

## Not verified

- **Full screen at run level**: on this branch the HLE has no exclusive mode, so a stored full-screen choice was only seen being answered with windowed. The full-screen branch implements exclusive mode; the combination is untested until the merge.
- **Problem evasion against the original**: the port's two paths were compared with each other in Story Mode, not with Windows or Wine frames of the same scenes.
- **Colour depth in full-screen mode** (its only use) for the same reason as full screen.
- **Master volume and audio latency at run level**: the mapping is unit-tested and the gain node is one line, but no run measured the output level (a gesture is needed to start audio; the sound-off path was checked).
- **Firefox and Safari**: the page and the game-speed pacing were run in Chrome only. The page uses nothing beyond what the import page already needs (OPFS, Web Locks with a feature check).
- **Links that only work after the merges**: the page's "controls page" link (`controls.html`, gamepads branch) and its pointer to the full-screen section of `web/README.md` (full-screen branch).
- **Native game speed from a file**: the native build takes the game speed from `MBR_GAME_SPEED` only; the browser's comes from the page. Both feed the same dialog code.

## Corrections to the plan and notes

- §2.7 / Phase 0 notes: "closing the launcher writes `app.cfg` and `cfg.cfg`" — they are written by the save routine `FUN_00438420` right after Direct3D is up, and again from many places later; the dialog itself writes nothing.
- A missing `app.cfg` *or* `cfg.cfg` resets both to the first-start defaults; deleting `app.cfg` to reset settings would wipe progress at the next save. The page never deletes it.
- The Phase 0 probe always clicked 16-bit colour, so every reference `app.cfg` says 16.
- The native build's overlay falls back to the game folder's own cfg files; with the shared Wine folder that is not a first start (its `cfg.cfg` has the reference's history, e.g. `0x9e3270`).
- `recompiler/README.md` ("Launcher default"): the HLE no longer only handles the no-`app.cfg` case; see its "Launcher settings" section.

## Merge notes

Trial merges (`git merge-tree --write-tree HEAD <branch>`, nothing written) after moving this branch's insertions away from the others':

- **Full screen** (`claude/fullscreen-a0dd8d`): conflicts in `recompiler/runtime/hle_user32.c` and at the end of `web/README.md`. In `hle_user32.c` both branches replace the same lines of `u_DialogBoxParamA` (theirs: `launcher_choice()`: fresh copy → windowed, `app.cfg` full screen honoured, `MBR_FULLSCREEN`, `MBR_COLOR_DEPTH`). Resolve by keeping this branch's version of the function and calling `launcher_choice()` right before `hle_launcher_dialog(tmpl)` (for 101 only), then delete the block marked "FULL-SCREEN FALLBACK" in `hle_launcher.c` (it would turn an honoured full screen back into windowed). After that, `app.cfg` keeps full screen, so the page's own copy of the wish (`screenMode` in the page settings) becomes redundant: drop it or keep it display-only, feed `pageSettings().fullscreen` to `setupFullscreen` if useful, and update the page's video-mode help text and `recompiler/README.md` ("Launcher settings").
- **Gamepads** (`claude/gamepads-3af496`): conflict only at the end of `web/README.md` (both add a section 10). `web/lib/cfgcfg.js` is byte-identical on both branches; `hle_frame.c` merges cleanly (their change is not in `pace()`). Their note says the game speed lives in `cfg.cfg`: it is saved there, but the game resets it to 60 at every load.
- Full screen and gamepads also conflict with each other in the READMEs; this branch adds nothing there beyond its own sections.
- `host.h` is unchanged here; `host_web.c` reads the rate itself.

## Next steps

- After the merges: the full-screen recipe above, then check a stored full-screen choice end to end, and colour depth in full-screen mode.
- Compare problem evasion's Story Mode frames with the original under Wine (`MBPROBE_DUMP_AT` with `MBPROBE_DETAIL=1053`).
- Run the page test in Firefox and Safari.
- A native counterpart of the page settings (for example the game speed from a file next to `app.cfg`), if native players want it.
