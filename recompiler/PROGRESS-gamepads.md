# Controllers and input remapping (Phase 4 input half, Phase 7 mapping UI)

Session of 2026-11-24, branch `claude/gamepads-3af496`. Controllers work in the native build (SDL2) and in the browser (Gamepad API) for player 1 and player 2, through the game's own DirectInput joystick code, and keys and buttons can be remapped on a new page, `web/controls.html`. **No physical controller was used in any test**: none was connected to this machine (see [Not verified](#not-verified)).

Source: `runtime/hle_input.c` / `.h` (DirectInput joysticks, mapping, keyboard remap, configuration), `runtime/host_pad.c` / `.h` (SDL2 and Gamepad API readers), small hooks in `runtime/hle_misc.c` and `runtime/hle_frame.c`; `web/lib/cfgcfg.js` (cfg.cfg codec), `web/lib/controls-model.js`, `web/lib/controls-host.js` (game page side, one call from `play.js`), `web/controls.html` + `web/lib/controls-page.js` (the page); tools `tools/pad_check.sh`, `tools/pad_training.py`, `tools/pad_script.py`, `tools/pad_timeline.py`, `web/tools/cfgcfg.mjs`; `webrun.mjs` options `--pads`, `--controls`, `--padcfg`.

## 1. How the game handles input (findings)

All addresses are in the English v2.0 `mbr.exe`; read from the Ghidra export and the full disassembly in `port-work/analysis/`, and confirmed by runs where noted.

**Initialisation, once, at start-up.** `FUN_00446040` (the main function) calls `FUN_00418470`, the only caller of `DirectInput8Create` (thunk `0x45dafc`, call at `0x418496`). It creates the keyboard (`FUN_00418860`, data format `c_dfDIKeyboard`, cooperative level 6) and the mouse (`FUN_00418a70`), then `FUN_00418670` calls `EnumDevices(DI8DEVCLASS_GAMECTRL, 0x4184e0, NULL, DIEDFL_ATTACHEDONLY)`. The callback `0x4184e0` (not a Ghidra function) does, for each device:
- `CreateDevice(lpddi->guidInstance, &0x693ba0[n])`; on failure it skips the device;
- `SetDataFormat(c_dfDIJoystick2)` (`0x473784`: 0x110 bytes, absolute axes);
- `SetCooperativeLevel(hwnd, DISCL_EXCLUSIVE | DISCL_BACKGROUND)`;
- `SetProperty(DIPROP_RANGE, BYOFFSET)` for lX, lY and lZ: −65535..65535;
- `Acquire`, `0x693a04[n] = 1`, `n++` (`0x695e00`), and continues while n < 16.

The game never enumerates again: a controller plugged in later does not exist for it. **Joystick n is player n** (players 0..3).

**Every frame.** The main loop calls `FUN_00438800`, which first reads the keyboard (`FUN_00418970`: `GetDeviceState(256)` into `0x695f10`, previous state in `0x693be8`, bit 0x40 marks keys new this frame) and then, for players 0..3, builds a 0x21-byte input record at `0x78e058 + 0x21 p`: byte 0 = direction in numpad notation (1..9, 0 = neutral; | 0x80 when it changed), bytes 1..32 = 32 *slots* (bit 0 held, bit 1 pressed this frame, bit 2 released this frame).
- **Joystick** (players whose `0x693a04[p]` is set): `FUN_004187d0` and `FUN_00418770` each call `FUN_004186e0` = `Poll` + `GetDeviceState(0x110)` (re-acquiring on `DIERR_INPUTLOST`), so **each pad is read twice per frame**. Direction: only **lX and lY**, each mapped to 0..2 by `FUN_004186b0(v, min, max, 3)` (X with min −65355, Y with min −65535; the thresholds are about ±21,800, a third of the range) and looked up in `0x47bc4c` = {7 8 9 / 4 0 6 / 1 2 3}. **The POV hat is never read.** Buttons: `rgbButtons[0..31]` become a mask, and the table at `0x47c29c` (10 entries, 1 << i) sets slot i for **button i, i = 0..9 only**.
- **Keyboard** (players 0 and 1 only): keys from the fixed table at `0x47c27c` (15 bytes per player: down, up, left, right, then seven button keys). A non-neutral key direction overrides the joystick's. **Opposite keys: down beats up, left beats right** (down is tested first, then left). Button key j sets slot `cfg[p][j]`.
- **Functions read slots through the configuration**: function f of player p reads slot `cfg[p][f]` (`0x9e2fd0 + 10p + f`; readers `FUN_0042e120`, `FUN_00438a80`, `FUN_0043d9b0`). Functions: 0 A, 1 B, 2 C, 3 D, 4 A+D, 5 A+B, 6 A+B+C (the three macros only when enabled: bits 0..2 of byte p at `0xa46174` set = "Do not use"), 7 and 8 unused, 9 PAUSE (also F5, read directly). Menus confirm and cancel with the slots at `0x9e2ff8 + 2p` and `+1`.

So **keyboard key j always drives function j**: it writes slot `cfg[j]` and function j reads slot `cfg[j]`. The configuration only changes which **joystick button** drives which function. Confirmed by a run: with A assigned to button 4 in cfg.cfg, key N set slot 3 and the game still treated it as A.

**Keyboard defaults** (the table at `0x47c27c`):

| | Up | Down | Left | Right | A | B | C | D | A+D | A+B | A+B+C | Pause |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Player 1 | ↑ | ↓ | ← | → | N | M | , | . | J | K | L | F5 (both players) |
| Player 2 | T | G | F | H | Z | X | C | V | A | S | D | |

Other keys the game reads directly: F5 (pause), Ctrl (both), Shift (both), Q, P and F12 at a few call sites I did not identify further.

**Where the assignments live.** The controller assignment is in **cfg.cfg**, the game's encrypted settings-and-save file, and was edited **only in the launcher**: dialog 101 ("Startup Menu") has "Controller 1 config", "Controller 2 config" and "Controller defaults"; dialog 105 (procedure `0x444520`) shows rows for A, B, C, D, PAUSE, A+D, A+B, A+B+C (table `0x47c468`), polls the input every timer tick, and assigns the first newly pressed slot to the focused row with `0x444320`, which keeps the 10 entries distinct by moving any other function on that slot to the lowest free one. Its OK button copies A and B into the menu pair (`0x4447ff`). "Do not use" check boxes set the macro bits. `FUN_004443b0` is the reset (identity). The port skips the launcher, so before this work there was no way to change controller buttons at all.

**cfg.cfg** (406,100 bytes): 0x4f50 bytes loaded to `0x9e2fc0`, four int32 sums, an int32 seed, 0x5e2f0 bytes loaded to `0x9e7f10`. The 0x63240-byte plaintext is XORed with the low byte of MSVC `rand()` after `srand(seed)`. Sums: −Σb, Σb, Σeven−Σodd twice. Load `FUN_004381c0`, save `FUN_00438420`. **On a sum mismatch the game resets everything to defaults, saves, and exits**, so the file must never be edited by hand. The codec (`web/lib/cfgcfg.js`) decodes the reference file with all four sums matching, and re-encoding with the same seed gives a byte-identical file. The game loads a file it wrote without resetting, and puts the assignments where written (memory dump at `0x9e2fd0`).

## 2. Design

**Fixed virtual joysticks.** `EnumDevices` offers `MBR_PADS` joysticks (instance GUIDs `{4d42523N-6a6f-7900-…}`), default **2 in interactive runs** and **0 in unattended runs** unless the script drives a controller. Physical pads attach to and detach from those slots while the game runs; a slot without a pad reads neutral. That gives connect and disconnect during play, which the game itself cannot do. With 0 joysticks the enumeration, allocations, call count and state are exactly what they were before.

**Latched once per frame.** `hle_input_frame()` runs at the end of the frame limiter override, the same frame boundary where scripted keys change and where the browser's wait for the display ends. It reads the host's pads (`host_pads_read`), maps them, merges the scripted controllers and latches the result; both of the game's `GetDeviceState` calls in a frame return that snapshot. Pads are never read from an event handler or mid-frame.

**What the game sees.** For each slot: lX and lY at the minimum, centre or maximum of the range the game set (no analog values reach the game's own asymmetric thresholds), POV centred, buttons 0..31. Opposite directions resolve as the game's keyboard code does (down beats up, left beats right), so a pad and the keyboard give the same record for the same presses.

**Physical pad → slot** (`map_pad`, one implementation in C for both builds; the hosts deliver raw snapshots):
- *Standard layout* (W3C; SDL game controllers are mapped onto it): buttons 0..11 and 16 are joystick buttons with the same number; 12..15 (d-pad) are directions; the left stick is a direction.
- *Non-standard*: raw buttons; the d-pad from SDL's hat 0, or from a browser "hat axis" (an axis that rests outside [−1, 1], about 3.29, learned from that resting value: Chrome reports many generic pads' hats that way); the left stick on axes 0/1 unless they are the hat; optional extra direction sources per player (`dir` lines: a button, or an axis side) for pads where none of that works.
- *Stick*: eight 45° sectors around the cardinal and diagonal directions, neutral within a radial dead zone (default 0.4, `deadzone`). The game's own one-third thresholds would make diagonals wider than cardinals; the sectors avoid that.
- *Which pad is which player*: the next free pad in index order by default (`pad N auto`), none, or the first whose id contains a text (`pad N id …`). Assignment is sticky: if player 1's pad disconnects, player 2 keeps theirs, and the next pad to appear goes to player 1.

**Buttons stay in cfg.cfg.** The default assignment is the identity, which with the standard layout gives A = south, B = east, C = west, D = north, A+D = LB, A+B = RB, A+B+C = LT, and **PAUSE = Start** (button 9). Remapping writes cfg.cfg exactly as the launcher did (`assignButton` = `0x444320`, menu pair copied, macro bits), so the game's file stays the source of truth. The limit is the game's: only the first ten buttons can be assigned.

**What the host adds** (the game cannot express it): keyboard keys (any physical key for each of the 22 player keys and Pause, applied as a DIK → DIK table before the game reads the keyboard; scripted keys bypass it), which pad is which player, d-pad and stick handling. Natively that is a text file (`MBR_CONTROLS`, format in `recompiler/README.md`); in the browser, localStorage key `mbr-controls-v1`, turned into the same text for the runtime.

**Pause in the browser**: F5 belongs to the browser, so keyboard pause was unreachable there; it can now be bound to another key on the controls page, and the Start button pauses by default. **Esc is the Pause key** on the game page: the game reads Esc only in its main loop (`0x446206`) and quits at once on it, which in a tab threw the session away (reported as `ExitProcess(1)`). The game page adds `key PAUSE 0x01` to the runtime text unless an action has Esc (`pageRuntimeText`), so Esc reaches the game as F5; Esc is Pause's default key on the controls page and is never handed to another action by a swap. The native text (`toRuntimeText`) is unchanged: natively Esc still quits. Checked in the built-in browser with the bundle page, real `KeyboardEvent`s and the page's text: a raw Esc mid-match ended the run with `ExitProcess(1)` at that frame; with the text, Esc at the title and mid-match in VS COM left the game running, and in Training Mode it opened the Practice Menu (pause flag `0x952238` = 1). In that VS COM match the game itself refuses a pause: in game mode 2 the check at `0x445730` is skipped while `0x78b605` is non-zero (it was 2), so F5 would not pause there either.

**The controls page** (`web/controls.html`): keyboard and controller tabs, both players. Click a key or button, then press the new one; Esc cancels. A key used elsewhere is swapped with the old one rather than duplicated; reserved browser keys and keys without a DirectInput code are refused; the problems list shows keys on two actions and actions without a key. Controller buttons the game cannot see (11 and up) and d-pad buttons are refused with a message; when an assignment moves another function, the page says so. Resets: per player and all keys; default buttons per player. Live readout per player (direction in numpad notation and the functions pressed). It also opens as a panel over the game (a "Controls" button added to the game page's bar), and game input is suspended while it is open.

**Changes while a game runs.** The game page holds the user area in memory and the game rewrites cfg.cfg from its own memory, so the page cannot simply edit the file. The controls page asks over a BroadcastChannel whether a game runs; if so, it sends the assignment to that tab, which queues it for the runtime (written into the game's memory at the next frame boundary, the same bytes the launcher writes) and rewrites cfg.cfg in its own copy of the user area. Otherwise the page writes OPFS directly. Keyboard and other host settings reach the runtime through the `storage` event and are taken at the next frame boundary.

**Scripts.** `PAD1.A` … `PAD4.HOME`, `PADn.B0`..`B31`, `PADn.UP/DOWN/LEFT/RIGHT` are keys in the script's key space (codes ≥ 0x100), so `press`, `down`, `up` and the guard's release-all work unchanged; `N axis PAD1.LX -0.8` moves a stick. Each scripted controller is a standard-layout pad always attached to its player, going through the same mapping as a physical pad.

## 3. Verified

All runs unpaced on the virtual clock with `MBR_EPOCH` pinned; frames.log compared row for row with the oracle's full state set (`tools/frames_equal.py`).

| Check | Result |
|---|---|
| `make title` | frames 60–900 identical to the reference, 1,200 differs in 2 pixels (as before) |
| `tools/web_check.sh chrome jspi --headless --port 8671` (run again on the final commit with fresh native baselines) | title pixel-identical, call count 62,430; rec5 7,672 of 7,672 frames, 1,042,179 calls; VS04 replay 8,715 of 8,715 and 4,634 of 4,634 against the reference playback; snd5 8,785 of 8,785, capture byte-identical |
| Native baselines of `web_check.sh` (title, rec5, play5, snd5) on the final commit vs the same runs built from `main` | all four frames.log identical, HLE call counts identical (62,430; 1,042,179; 1,148,175; 1,216,348), snd5 capture byte-identical |
| `make -C recompiler/tests` | PASS, 0 FAIL |
| No controller, keyboard script (`pad_check.sh` kbd0) vs the baseline from `main` | 7,672 of 7,672 identical, same call count (1,042,179) |
| Same script with two idle joysticks (kbd2) vs kbd0 | 7,672 of 7,672 identical (state set; the call count grows by the joystick polls) |
| **Whole VS COM match on scripted controller 1** (pad2, `tools/pad_script.py`) vs the same inputs by keyboard (kbd2), native | **7,672 of 7,672 identical** |
| Browser, scripted controller (same script) vs native pad2 | 7,672 of 7,672 identical |
| Browser, **injected Gamepad API states**, standard layout (`tools/pad_timeline.py`, `--pads`) vs native pad2 | 7,672 of 7,672 identical in Chrome (JSPI) and in Firefox 160 (JSPI) |
| Browser, injected **non-standard pad with the d-pad as a hat axis** vs native pad2 | 7,672 of 7,672 identical in Chrome, JSPI and Asyncify builds |
| **Training Mode, simultaneous presses and opposite directions** (`tools/pad_training.py`): 14 combinations, both players (↓+↑, ←+→, ↓+←+→, ↑+←+→, diagonals, A+B+C, all seven buttons, all four directions with A+D, P2 → + B + A+B+C) | every record as expected; keyboard and controller records **byte-identical** |
| The same 14 in the browser with injected pads (P1 standard, P2 hat axis) | 14 of 14 records byte-identical to native |
| Unplug and replug during play (browser, injected) | P1's slot goes neutral at once, P2 keeps its pad, the pad comes back as P1; stick inside the dead zone neutral, (0.7, −0.71) = up-right |
| Live button assignment during a run (browser, `--padcfg`) | written into game memory at the next frame boundary; cfg.cfg rewritten, and a new start reads it |
| cfg.cfg written by the codec, native | the game loads it without resetting; assignments in memory as written |
| Controls page (built-in browser, injected `navigator.getGamepads`) | key capture with swap, F5 refused, Pause bound to P; settings survive a reload; controller capture writes cfg.cfg (A → button 4 moved D to button 1, as the launcher would); button 12 refused; live readout; with a stub game tab: the change went to it (queued for the runtime, cfg.cfg rewritten), keyboard change arrived by the storage event; the panel opens over the game page, suspends pad input, closes and restores it. Test storage cleared afterwards |
| Native SDL path, headless with `MBR_PADS_HOST=1` | SDL game-controller subsystem opens, no pad found, frames identical to `MBR_PADS_HOST=0` |

**Allowed differences, measured.** With two joysticks in both runs, the keyboard match (kbd2) and the controller match (pad2) were also hashed over the whole of `.data` (24 chunks of 256 KB, `MBR_HASH=1`): only the chunk `0x676000`–`0x6b6000` differs, on 1,577 of 7,672 frames. It holds the keyboard buffers (`0x695f10`, `0x693be8`) and the game's last joystick axis indices (`0x693a88`, `0x693be0`), which differ by construction; I did not narrow it further. Every other chunk is identical on every frame, and so are the state set and the records at `0x78e058`. Runs with and without joysticks also differ in the joystick globals (`0x693a04`, `0x693ba0`, `0x695e00`, `0x695dfc`), and the HLE objects created after DirectInput sit at other addresses (not measured in `.data`); the state set is identical (kbd2 vs kbd0).

**Pause.** F5 (read directly by `FUN_0043d9b0`) and Start (button 9 → function 9) open the Practice Menu on the same frame in Training Mode: frames 40 and 100 frames later are pixel-identical between the two runs (native).

**The host configuration, end to end.**
- Native, `MBR_CONTROLS` with a scripted stick: x = 0.5 and 0.45 move right with `deadzone 0.30` and stay neutral with `0.60`; (0.45, −0.45) is up-right with both; `stick off` ignores the stick; the log names the file.
- Browser, real `KeyboardEvent`s (`--key`, `MBR_HEADLESS=0`) with `key P1.A 0x2c`, `key P2.A 0x31`, `key PAUSE 0x19` from the run configuration: Z sets P1's A, N (P1's old A) now sets P2's A and nothing for P1, and P opens the pause menu. The records and the frames 40 and 100 frames later are identical to a native run that pressed N, Z and F5 on the same frames.
- Browser, two injected pads with `pad 1 id Pad B`, `dir 1 up b7`, `deadzone 0.6`: the second pad became player 1 and the first player 2; button 7 of the non-standard pad gave up (and button 7); x = 0.5 stayed neutral and x = 0.7 moved right.

## 4. Not verified

- **No physical controller.** SDL listed 0 joysticks; macOS shows an "8BitDo Ultimate 2C Wireless" paired over Bluetooth but not connected. Every controller test used scripted controllers or injected Gamepad API states. Steps to try one are in `recompiler/README.md` ("Controllers") and `web/README.md` ("Controls and controllers").
- Interactive play with a person (keyboard remap or pad) in a visible window, natively or in the browser; the paced path differs from the tested one only in timing.
- Safari (no controller test at all). Firefox and the Asyncify build had one injected-pad match each, not the whole set.
- Real Gamepad API quirks: Chrome's hat-axis encoding was taken from its documented behaviour, not observed; Firefox on macOS may expose the same pads differently; trigger thresholds (0.5) and pads whose stick rests off-centre.
- The SDL native path with a real game controller (`SDL_GameController` mapping, triggers as axes, hot-plug through `SDL_NumJoysticks`), and plain SDL joysticks with hats.
- Players 3 and 4 (the game supports four joysticks; VS uses two). `MBR_PADS` up to 4 is accepted but untested.
- The original launcher's macro "Do not use" check boxes in a match (written and read back, not played).

## 5. Corrections to the plan and notes

- §2.4: `DirectInput8Create` has **one** call site, `FUN_00418470` (from `FUN_00446040`); `FUN_004011e0` is an unrelated table count.
- §2.4: "the button slot each key drives comes from config data at `0x9e2fd1`": the table starts at `0x9e2fd0` (10 bytes per player). It is the **joystick** button assignment; keyboard keys are fixed in the exe (key j always drives function j). It was set in the launcher's dialog 105, which §2.7 lists only as "Detailed Setup".
- §2.4/§4.3: the game reads lX/lY and buttons 0..9 only, never the POV; a d-pad reported as a hat has to be turned into axes by the HLE, as done here. Players 0..3 can have joysticks, two have keyboards.
- §4.3 ("Gamepad API polled at the start of each frame, inside the present yield"): polled at the end of the limiter call, after the wait; the same frame boundary.
- The settings brief ("key and button assignments live in cfg.cfg or app.cfg"): only cfg.cfg, encrypted and checksummed; app.cfg (0x2c plain bytes at `0xa47148`) holds the launcher's video settings.

## 6. Next steps

- Try a real controller natively and in Chrome, Firefox and Safari (steps in the READMEs), and adjust `map_pad` for what they report.
- Physical buttons beyond the first ten (stick clicks, Home, arcade sticks with 12+ buttons): a host alias from a physical button to a free joystick slot, kept consistent with cfg.cfg.
- A "controller layout" picture on the controls page; per-pad saved direction setups (now per player).
- If the settings page (other session) writes cfg.cfg, it should use `web/lib/cfgcfg.js` and route through a running game the same way (`controls-host.js` `padcfg` message); a general "cfg" message would cover game speed and volumes too.
