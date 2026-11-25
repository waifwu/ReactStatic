# Fullscreen: the game's full-screen mode, and host fullscreen

*2026-11-24, branch `claude/fullscreen-a0dd8d`. Plan §2.1–§2.2 and Phase 7. Addresses are in the English v2.0 `mbr.exe`.*

Two layers:

1. **The game's own full-screen mode.** The launcher's "full screen" makes the game take DirectDraw exclusive mode, set a 640×480 display mode at 16 or 32 bits, and render into the back buffer of a primary flip chain. The HLE used to stop on all of this. It now implements that path in `runtime/hle_ddraw.c`.
2. **Host fullscreen.** The window (SDL2) or the page (Fullscreen API) shows the game on the whole screen, aspect-correct, sharp or smooth, optionally in whole multiples. This is in `runtime/host_display.c` and `web/lib/fullscreen.js`.

The guest's state never depends on what the host does with its window.

## What the game does (from the disassembly)

**The setting.**
- `app.cfg` is 44 bytes, read into `0xa47148` (`0x4381c0`) and written back after start-up (`0x438420`):
  - **+0** is the full-screen flag (dword, 1 = full screen), from launcher radio 1001 (1002 = windowed).
  - **+4** is the colour depth, 16 or 32, from radios 1003/1004.
- With no `app.cfg` the defaults (`0x4386a0`) are full screen and 16-bit.
- The installed copy's `app.cfg` says windowed and 16-bit.
- The OK handler (`0x444ac7`) stores `IsDlgButtonChecked(1001) != 0`, and stores the depth only if one of the two depth radios is checked.

**Start-up.**
- The main init calls `FUN_00408aa0(hwnd, fullscreen != 0, 0, 640, 480, depth)` at `0x446137`.
- The mode is always 640×480; only the depth comes from the setting.
- The launcher's own probe at `0x444d4a` passes `0x10000000`. That path is windowed, with a normal cooperative level and no display mode, in both settings.

**`FUN_0040d360`.**
- The cooperative level is `DDSCL_EXCLUSIVE|DDSCL_FULLSCREEN` (`0x11`) when the flag is set, otherwise `DDSCL_NORMAL`.
- `FUN_0040e4b0` then:
  - sets the window style to `WS_POPUP|WS_VISIBLE`;
  - moves the window to `0,0,SM_CXSCREEN,SM_CYSCREEN` (the desktop size: this happens before the mode change);
  - calls `SetDisplayMode(640, 480, depth, 0, 0)`;
  - sets `0x64a5f4 = 1` (the game's "is full screen" flag).
- If the mode change fails, there is a fallback only for a 320×240 request: retry at 640×480 with `0x64a608` set, a doubling Blt in the limiter. The game never asks for 320×240, so this is unreachable.
- Both modes then time two `WaitForVerticalBlank(DDWAITVB_BLOCKBEGIN)` calls with `QueryPerformanceCounter` (`0x40d4fd`, `0x40d51d`). The result `0x64a5f8` is only printed ("Monitor Frequency" in `Debug.txt`, and the launcher text). On the real-time clock (paced runs, the browser game) the HLE's vertical blank now waits for the next 1/60 s, so this reads 60 Hz natively and 46–78 Hz in a browser, whose timers wake a few ms late; on the virtual clock (unattended runs) it still returns at once and reads 1000000 Hz (PROGRESS-wasm.md, finding 3).

**Surfaces.**
- `FUN_0040e9f0(2|4)` creates the primary with:
  - `DDSD_CAPS|DDSD_BACKBUFFERCOUNT`, `dwBackBufferCount = 1`;
  - caps `PRIMARYSURFACE|FLIP|COMPLEX|3DDEVICE` (plus `SYSTEMMEMORY` if `0x64a5ec` and `0x64a5e8` are both 0; they are not).
- Then:
  - a colour key on the primary;
  - `GetSurfaceDesc` into `0x64d460` (`0x64d4b4` = the display depth from here on);
  - `GetAttachedSurface({BACKBUFFER})` into `0x64837c`;
  - a colour key and a colour-fill clear on the back buffer.
- Direct3D's device is created on the back buffer, as it is on the windowed offscreen buffer.
- There is no clipper in full-screen mode (`FUN_0040eb20` needs bit 0 of the second argument, which is never set).

**16-bit paths.**
- When the primary is 16-bit, `FUN_00412020` reads its masks:
  - `0x64c688` = 0 for 5-5-5, 1 for 5-6-5;
  - `0x64a604` = 1.
- These feed the colour-key conversion in `FUN_00410e10` and the per-depth pixel code that tests `0x64a600`/`0x64d4b4` (`0x411385`, `0x4114db`, `0x43b323`, `0x411a8e`, `0x4120aa`).
- `Debug.txt` then prints "16BitColorMode RGB 565". Windowed 32-bit runs leave `0x64c688` at 0, hence the "RGB 555" line the plan noted.
- Two 640×480 system-memory surfaces (caps `0x840`) that the game creates without a pixel format take the display format: R5G6B5 in a 16-bit mode, X8R8G8B8 windowed.

**8-bit.**
- No launcher radio gives 8 bits. Only a hand-edited `app.cfg` with depth 8 reaches `SetDisplayMode(640, 480, 8)`: neither depth radio is checked, so OK keeps the value.
- Device selection (`FUN_0040a680`) then finds no Direct3D device that renders to 8 bits. The HAL devices offer 16/24/32 in `dwDeviceRenderBitDepth`, as real HAL drivers do. Init fails, and the game exits with code 1 without a message.
- The palette path (`FUN_00410ee0`: `CreatePalette` from the system palette, then `SetPalette`, when `0x64d4b4 == 8`) comes after device creation and is never reached.
- So 8 bits is not a mode the game can run in, on Windows or here.

**Present.**
- In the limiter (`FUN_0040f8a0`) full-screen mode changes one thing: with mode `0xff` it calls `Flip(NULL, DDFLIP_WAIT)` and skips the 60 Hz timer, so it runs at the display's refresh rate.
- Every other mode Blts the back buffer to the primary exactly as windowed.
- Mode `0xff` is passed only when byte `0x9e3260` is set. That byte is at offset `0x2a0` of the decoded `cfg.cfg` block at `0x9e2fc0`. Its only writers are the defaults (0) and the `cfg.cfg` load, no menu writes it, and the installed `cfg.cfg` decodes to 0 (`MBR_WATCH=0x9e3260:1`).
- So `Flip` is not reached in practice. The HLE replaces the limiter anyway: it paces at 60 Hz and presents the back buffer in every mode.

**Focus.**
- The `WM_ACTIVATEAPP` handler `0x43daa0` calls `exit(1)` when the game is deactivated and the full-screen flag is set: alt-tab quits the original in full-screen mode.
- The HLE does not forward host focus changes to the game, so a tab switch or focus loss does not quit it. This is a deliberate difference.

**Surface loss.**
- The `Lock` wrapper `0x411690` reports `DDERR_SURFACELOST` but nothing ever calls `Restore`/`RestoreAllSurfaces`. On Windows a lost exclusive surface would leave the game broken.
- HLE surfaces are never lost.

## Design

**DirectDraw (`hle_ddraw.c`).**
- **Display mode.** A display-mode record starts as the windowed desktop of the Wine reference (1470×956 X8R8G8B8).
  - `SetCooperativeLevel(0x11)` takes exclusive mode. Exclusive without full screen, or with `DDSCL_NORMAL`, gives `DDERR_INVALIDPARAMS`.
  - `SetDisplayMode` changes the record; it needs exclusive mode and accepts 8, 16 or 32 bits up to 2560×1600.
  - `GetDisplayMode`, new primaries and offscreen surfaces without a pixel format follow the record.
  - `RestoreDisplayMode`, `DDSCL_NORMAL` or releasing the owning DirectDraw object restore it.
- **Enumerations.** They are unchanged on purpose. `EnumDisplayModes` still offers the reference machine's list, which has no 640×480; the game does not check the list before `SetDisplayMode`, and the callback's table at `0x64a61c` is in guest memory, which windowed runs must keep as before.
- **16-bit format.** 16-bit modes are R5G6B5, what Windows drivers and Wine report. `MBR_DISPLAY16=555` reports X1R5G5B5 instead, to exercise the game's RGB 555 path.
- **Flip chain.** A flipping primary creates its back buffer: the chain's caps without `PRIMARYSURFACE|FRONTBUFFER|VISIBLE`, plus `BACKBUFFER`.
  - `GetAttachedSurface` returns it AddRef'd.
  - The chain keeps its own reference, so the back buffer dies with the front buffer whatever the game still holds (its teardown at `0x40d1d0` never releases `0x64837c` in full-screen mode).
  - `Flip` exchanges the two buffers' memory and GPU targets and presents, as DirectDraw does. It is not reached; see above.
- **16-bit rendering.**
  - A 16-bit back buffer renders into a 16-bit GL target (`GL_RGB565`, or `GL_RGB5_A1` for 555; `gfx_target_new_fmt`). Draws, blends and readbacks then have 16-bit precision.
  - A `Lock`/`Unlock` round trip is lossless: the CPU copy and the target hold the same 5/6-bit values.
  - With `D3DRENDERSTATE_DITHERENABLE` (the game sets it to 1) the shader adds a 4×4 ordered dither before the target rounds, and GL's own implementation-defined dithering is off for these targets. The output then depends on GL's specified rounding only, not on a driver's dithering: native, Chrome and Firefox give identical pixels on this M2.
  - Hardware dithers after blending, while this dithers before it, so on blended draws the dither is scaled by the blend factor.
  - `MBR_DITHER=0` turns it off.
  - 32-bit targets go through exactly the code they did before: the shader's dither branch is off, and GL state is untouched.
- **Surface memory.** Surfaces in the display's format reserve 4 bytes per pixel in the HLE's region allocator whatever the depth, so the display mode cannot move the game's own large heap blocks. See "State against windowed" below.
- **Direct3D on an 8-bit surface.** `CreateDevice` returns `DDERR_INVALIDPIXELFORMAT`, though the game never gets that far.

**Launcher (`hle_user32.c`).**
- An `app.cfg` that asks for full screen is now honoured.
- With no `app.cfg` the default full screen still becomes windowed, as before. A fresh browser import therefore starts as it always has, and every run seeded with the installed `app.cfg` is unchanged.
- `MBR_FULLSCREEN=0|1` and `MBR_COLOR_DEPTH=16|32` override the radios, for tests and until the settings page is merged.

**CRT exit.**
- With the game now able to fail its own init (8-bit) and exit through the CRT, `exit()` ran into an undiscovered terminator: `0x46ebe6`, the only entry of a table at file offset `0x76024`.
- It is now a seed (`seeds.txt`).
- Any `exit()` path needs it, including the original's full-screen focus-loss exit and init failures.

**Error codes.** `DDERR_NOTLOCKED` was `0x887601CC` and is now `0x88760248`. The game's `Unlock` wrapper (`0x411736`) fails on `0x88760248` and retries forever on anything else. `GetColorKey` without a key returned `DDERR_SURFACELOST` and now returns `DDERR_NOCOLORKEY`. Neither was reached; checked against mingw-w64's `ddraw.h`.

**The two layers.**
- **The game's setting only selects its internal path.** That is exclusive mode, the 640×480 mode, the flip chain, and 16 or 32 bits.
- **The game's setting also tells the host** (`host_display_game_mode`), which follows it where it can:
  - **Natively** the window goes to desktop fullscreen when the game takes exclusive mode and back when it leaves it. This is a resize, not a display-mode change. `MBR_HOST_FULLSCREEN=0` stops that; `2` starts fullscreen whatever the setting.
  - **In the browser** a page may only go fullscreen during a user gesture. The game's mode goes to the page (`Module.mbr.onDisplayMode`), which marks its fullscreen button. It enters fullscreen on the first click or key press after that, once, unless `?fullscreen=off`. If the player leaves fullscreen, the page does not re-enter by itself.
- **Host fullscreen is otherwise a host control,** in either game mode: Alt+Enter, and the page's button.
- **Unattended runs** (`MBR_HEADLESS=1`, the page with `?run=`) never go fullscreen by themselves.

**Host (`host_display.c`, `web/lib/fullscreen.js`).**
- **Scaling.**
  - Natively, `gfx_present` takes its rectangle from `host_present_rect`: aspect-fit by default, `MBR_INTEGER_SCALE=1` for whole multiples, `MBR_SMOOTH=1` for bilinear, `MBR_SMOOTH=2` for sharp bilinear.
  - In the browser the default is sharp bilinear (`?scaling=sharp`, `MBR_SMOOTH=2`): the page gives the canvas a drawing buffer of its device-pixel size and `gfx_present` scales into it (nearest to the next whole multiple into a renderbuffer, then bilinear). With `?scaling=pixels` or `?smooth=1` the canvas keeps a 640×480 buffer that CSS scales (`image-rendering: pixelated`, or bilinear). `?integer=1` gives whole multiples of device pixels, in the windowed fit layout and in fullscreen.
  - `?scaling=upscale` (`MBR_SMOOTH=3`, experimental): the same device-pixel buffer, filled in one pass by a sharpened Catmull-Rom shader (`gfx_present`, `UP_FS`), adapted from `UPSCALE_FS` of the author's Fate/EXTRA reconstruction (per texture there; here on the finished frame at any scale, gain 0.5; that project rejected xBR level 2, which notched anti-aliased glyphs). Compiled on first use; if it fails, the frame is presented with sharp bilinear. Prototyped in the built-in browser on 640×480 captures of a seeded run (warning text, main menu, stage select, a VS COM match) beside sharp bilinear: the staircase on round letters, digits and the italic HUD lettering becomes smooth curves with crisp edges; gain 0.8 was barely crisper. The runtime's captures at 1962×1472 (×3.07) equal the prototype's output pixel for pixel on all five frames (JSPI); the Asyncify build compiles and runs it; the default runs stay byte-identical to the build before in both builds, and sharp bilinear still matches its model within 1 level. Frame rate matched sharp bilinear in a paired load (both capped at 30 fps by the hidden pane). Not tried: its cost at 60 fps, the opening movie through it, Firefox, Safari, native.
  - Sharp bilinear was checked in the built-in browser (Chrome 156, Apple M2, devicePixelRatio 2): at a 981×736 canvas (×3.07) the five captures of a seeded run (title, menus, a VS COM match) match a nearest ×4 then bilinear model of the 640×480 frames within 1 level per channel, and so do the Asyncify build's at 1100×826 (×1.72: a ×2 prescale shrunk); the buffer followed a resize to 1420×1066 exactly; `integer=1` gave a 1280×960 buffer (the plain nearest path). Unattended captures with the default (`pixels`) were byte-identical to the build before, in both builds. Frame rate was the same in both modes in every paired load (the hidden pane caps it at 30 fps, and sometimes throttles both to ~3). Not tried: fullscreen, Firefox, Safari (no `device-pixel-content-box`: the CSS-size fallback), and `MBR_SMOOTH=2` natively.
- **The key is Alt+Enter** (Option+Enter on a Mac keyboard).
  - Browsers reserve F11. Esc leaves fullscreen.
  - Alt combinations already never reach the game's key table in the page.
  - It is the toggle the original's Windows users know.
  - Natively, Enter with Alt held does not reach the game.
- **Escape.**
  - In Chromium the page takes Keyboard Lock on Escape while fullscreen. A short press then reaches the game, and holding it leaves fullscreen; the browser shows how.
  - On the game page Escape is the Pause key (`web/lib/controls-model.js`, `PAGE_PAUSE`). The game itself reads Esc only in its main loop (`0x446206`) and quits on it at once, mid-fight included (WinMain then returns 1: `ExitProcess(1)`); in a browser tab that lost the session, and the game's own Pause key, F5, belongs to the browser.
  - With `?escape=browser`, or in Firefox and Safari, Escape leaves fullscreen at once.
  - Natively Escape always goes to the game, and quits it, as in the original.
- **Keys.** Every fullscreen change releases all keys, by dispatching `blur`, which `host_web.c` already handles. Natively, focus loss clears them.
- **Focus loss and tab switch.** The game keeps running on focus loss. It pauses while the tab is hidden, as before, because requestAnimationFrame stops. It does not quit; see Focus above.
- **Cursor.**
  - Natively it is hidden in fullscreen.
  - In the page it is hidden after 2 s without movement over the stage, windowed or fullscreen.

## What was verified, and how

All runs are unpaced on the virtual clock with `MBR_EPOCH=1795000000`. "Windowed" is the unchanged default (installed `app.cfg`: windowed, 16).

**Windowed is unchanged.** This compares the branch against the binary built from `main` before any change:
- frame dumps 60–1200 are byte-identical;
- the call log is identical apart from the run's own paths and one new line from the launcher ("launcher: windowed, colour 16-bit");
- the scripted VS COM match (`vs_com_record5.txt`, the oracle's full state set every frame) is 6,202 of 6,202 rows identical.

This was repeated after the seed change and after the allocation change (below). The existing checks pass unchanged on the branch, with the final build:

| Check | Result |
|---|---|
| `tools/web_check.sh chrome jspi --headless --port 8673` | title dumps 0 pixels differing and canvas captures identical; rec5 6,202 of 6,202 state rows; play5 7,225 of 7,225, and 4,634 of 4,634 against the reference; snd5 7,315 of 7,315, with the capture and `sound.log` byte-identical |
| `tools/web_check.sh chrome asyncify` | the same |
| `make title` | frames 60–900 identical to the reference screenshots; 1200 differs in 2 pixels by 1 level, as before |
| `make -C tests` | 319,115 pass, 7,760 known, 0 fail |

**Selecting the mode through `app.cfg`, with no variable set.**

| Run | Result |
|---|---|
| native, overlay `app.cfg` +0 = 1, +4 = 16 | exclusive mode, 640×480 R5G6B5 |
| Chrome, user area seeded with that `app.cfg` | the same; the page's run summary shows the runtime's report, `display: {exclusive: true, w: 640, h: 480, bpp: 16}` |
| Chrome, empty user area (a fresh import) | "no app.cfg, so the default full screen becomes windowed"; `DDSCL_NORMAL`; no report to the page |

**Teardown in full-screen mode.**
- A paced run was ended by SIGTERM (SDL turns it into a quit).
- The game's `WM_DESTROY` released the primary, and with it the chain, and the DirectDraw object.
- 0 traps, `exit: WM_QUIT`; 99 of 103 surfaces freed by then.

**Full-screen modes run with no stop.** Each of these reaches the end of its script with 0 traps and 0 unimplemented calls, natively and in Chrome (JSPI): 32-bit, 16-bit R5G6B5, and 16-bit X1R5G5B5 (`MBR_DISPLAY16=555`). The scripts are the title run to frame 1300, the VS COM match (7,672 frames) and replay VS04 (8,715 frames). 8-bit exits cleanly with code 1, as analysed above.

**State against windowed** (frames_equal.py on the oracle's full state set, and `0xa47130:0x260` dumped at frames 2000 and 5000 in each mode):

| Run | State rows | The only differing bytes |
|---|---|---|
| VS COM match (6,202 rows) and replay VS04 (7,225 rows), 32-bit | every piece identical except `0xa47130` | `0xa47148` = 1 (the full-screen flag) and `0xa4714c` = 32 (the depth): `app.cfg`'s own image |
| the same, 16-bit 565 and 16-bit 555 | the same | `0xa47148` = 1 only |

- Every player and actor piece is identical in every mode.
- Renderer globals outside the state set necessarily differ, because the game records the mode: `0x64a5f4`, `0x64a600`, `0x64d4b4`, `0x64c688`, `0x64a604`.
- **A layout bug found and fixed.** A first 16-bit run also differed in `0xa47330`, a pointer to a game buffer `0x90000` lower than windowed. `MBR_LOG_BIGALLOC` showed the shift from frame 0, at a `0x10f1be0`-byte block, before the game creates any display-format surface of its own.
  - The cause was the HLE's CPU copy of the back buffer: 0xA0000 bytes of region at 16 bits instead of 0x130000. It comes from the same region allocator as the game's large blocks.
  - On Windows the back buffer is in video memory, so the shift was an HLE artifact, not the original's.
  - Surfaces in the display's format (the primary, the back buffer, surfaces created without a pixel format) now reserve 4 bytes per pixel whatever the depth, after which the pointer is identical.
  - Windowed sizes are unchanged: those surfaces are 32-bit there.

**Against the Wine reference.**
- Replay VS04 matches the reference playback (`replays/vs04_seed5/playback_A`, player ranges and masks as in `web_check.sh`) on **4,634 of 4,634** battle frames in every mode: windowed, 32-bit, 16-bit 565 and 16-bit 555. In the browser this was measured for 32-bit.
- A full-screen reference run under Wine was not made. The reference probe auto-picks windowed, and real exclusive mode under Wine on this Mac would change the user's display; it would only be safe in a Wine virtual desktop. That remains open.

**Browser against native in full-screen mode** (Chrome 158, JSPI build):

| Check | Result |
|---|---|
| 16-bit frame dumps at 60–1200 | 0 differing pixels against native, dither included |
| Canvas captures at 300 and 1200 against their frame dumps | 0 differing pixels |
| 16-bit VS COM match | 6,202 of 6,202 rows |
| 32-bit replay VS04 | 7,225 of 7,225 rows, and 4,634 of 4,634 against the reference |

**Frame dumps between modes** (VS COM match, every 600th frame plus the scripted dumps: 19 frames, menus, character select, battle and win screen):

| Mode vs windowed | Mean abs diff per channel | Pixels differing | Max channel diff | PSNR |
|---|---|---|---|---|
| 32-bit | 0 | 0 | 0 | identical |
| 16-bit 565, dithered | 1.73–2.31 | 76–97 % | 8 (12–25 on a few hundred pixels of some battle frames) | 38.7–40.0 dB |
| 16-bit 555, dithered | 2.44–2.71 | 88–98 % | 8 (up to 15) | 37.6–38.2 dB |
| 16-bit 565, `MBR_DITHER=0` (title, frames 300 and 1200) | 1.64–1.66 | 96–97 % | 4–5 | 41.9–42.0 dB |

What differs is colour precision and dithering, nothing else: the geometry and every sprite are the same.
- **Precision.** The title frame has 14,345 distinct colours windowed, 1,385 at 565 without dither, and 1,742 with it. Gradients band at 16 bits.
- **Dithering.** The game's `DITHERENABLE` adds the 4×4 cross-hatch visible on flat areas.
- **Larger differences.** The rare differences above 8 levels are blended effects. At 16 bits each blend reads back a rounded destination, so stacked translucent layers drift further from the 32-bit result.

**Native host fullscreen.**
Two short windowed runs took this Mac's screen for about 5 s each.
- **Into fullscreen.** With `MBR_FULLSCREEN=1 MBR_INTEGER_SCALE=1 MBR_SMOOTH=1`, the window went to desktop fullscreen when the game took exclusive mode: "host: fullscreen on (drawable 2940x1846, a 640x480 frame at 510,203 1920x1440, bilinear)" on an M2 MacBook Air.
- **Back out.** When the game left exclusive mode at its teardown, the window went back: "fullscreen off (drawable 1280x960 …)". The default aspect-fit gave 2461×1846.
- **Never run:** Alt+Enter natively (it needs a real key press) and `MBR_HOST_FULLSCREEN=2`.

**Browser host fullscreen.** `web/tests/fullscreen-cdp.mjs` drives `web/tests/browser/fullscreen.html` in Chrome over the DevTools protocol. That page is `lib/fullscreen.js` on a test-pattern canvas, with no game. CDP input carries user activation, so the Fullscreen API really grants fullscreen. The page needs focus, which the script emulates; without it Chrome answers "not granted". It checks:
- the windowed layout, integer or fit;
- the button enters fullscreen;
- the scaling in fullscreen, aspect and integer: ×1.485 fit, ×1 integer in a 1200×713 headless window;
- Alt+Enter leaves, and its Enter never reaches the game;
- a held key is released on the change;
- with the game in exclusive mode, the first key press enters fullscreen and still reaches the game;
- the pointer hides after 2 s;
- Escape under Keyboard Lock reaches the game and fullscreen stays (then the game's quit key; on the game page it is now Pause);
- when the game leaves exclusive mode, the fullscreen it caused ends.

All pass with `integer=1`, with the default, and with `smooth=1`.

- **The headed run.** One run of the script with `--headed` opened a visible Chrome window. It did not go fullscreen: the page lacked focus, which is what led to the focus emulation.
- **Escape over CDP proves little.** The script's synthetic key events never reach the browser's own Escape handling. That `escape=browser` (or Firefox, or Safari) leaves fullscreen at once was not observed.
- **Tab switches** leaving fullscreen were not observed either.

**Other browsers and scripts.**
- In Firefox 160 (JSPI) the title dumps at 60–1200 and the canvas are pixel-identical to native, both windowed and 16-bit. So the shader change and the 16-bit targets give the same pixels in Chrome, Firefox and native GL on this M2. All three are Metal-backed here; other GPUs were not tried.
- `menu_explore.txt` (2,850 frames: menus, replay browser, character select) runs in 16- and 32-bit full-screen mode with `frames.log` identical to windowed.

**What was not automated, and what to try by hand.** A browser will not enter fullscreen without a real gesture. The Claude app's browser pane never grants it, and headless Chrome needs emulated focus, so these need a person:
1. In Chrome, open `play.html`, click "Full screen (Alt+Enter)" or press Alt+Enter, and check the picture fills the screen at 4:3 with even, crisp pixels (sharp bilinear). Repeat with `?scaling=pixels`, `?smooth=1` and `?integer=1`.
2. In fullscreen, in Training Mode, press Escape briefly: the Practice Menu should open (Esc is the page's Pause key), and fullscreen should stay. Then hold Escape: fullscreen should end.
3. In Firefox and Safari, Escape leaves fullscreen at once. Check that no key stays stuck afterwards.
4. Switch tabs while fullscreen and come back: the game should have paused, not quit.
5. With full screen chosen in the settings (or `app.cfg` +0 = 1), load the page and press a key: the page should go fullscreen once.
6. Natively, run `make run` with `MBR_FULLSCREEN=1`: the window fills the screen. Alt+Enter should toggle it, and Escape should go to the game (and quit it).

## Corrections to the plan and notes

- **§2.1.** "Presents with `Flip` (fullscreen) or `Blt` (windowed)" is not quite right. Full-screen mode Blts too; only limiter mode `0xff` Flips, and that needs an option byte nothing sets.
- **§2.1.** `WaitForVerticalBlank` is called in mode `0xff` only for the 320×240 doubling path (`0x64a608`), which is unreachable. The two calls at start-up measure the refresh rate, in both modes.
- **§2.2.** "SetPalette on the primary/back surfaces runs only when the display depth is not 16-bit" should read: only when it is 8-bit, after Direct3D init. 8-bit is unreachable, because no device renders to 8 bits.
- **§2.2.** The primary in full-screen mode has no clipper. It is created with `DDSD_BACKBUFFERCOUNT = 1`, not as a separate surface.
- **§4.3 / the Phase 5 note.** "A copy that has never run starts in full-screen mode, which is not implemented, so the HLE picks windowed" now only holds for the no-`app.cfg` default. Full-screen mode is implemented and honoured when `app.cfg` asks for it.

## Next steps

- **A full-screen reference run under Wine** (in a Wine virtual desktop, `wine explorer /desktop=...`), to compare a 16-bit run's frame dumps with the reference.
- **The settings page** writes `app.cfg` +0/+4, or sets `MBR_FULLSCREEN`/`MBR_COLOR_DEPTH` for the run (hand-over note in the shared notes folder).
- **Optionally run at the display's refresh rate** in mode `0xff`, as the original's Flip path would, if that option is ever exposed.
