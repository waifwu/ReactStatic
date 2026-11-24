# MELTY BLOOD ReACT (Final Tuned, English v2.0): Browser Port Plan

*Written 2026-11-22 from static analysis of the files in this folder (Ghidra 12.1.4 via REA, plus hand-decoding).*

Claims are tagged **[V]** (verified: address, file offset or command output given) or **[A]** (assumed or inferred, still to be confirmed).

*Audited 2026-11-22: the [V] claims in §1, §2.1, §2.2 (method lists and call counts), §2.5, §2.6 and Appendices A and B were re-derived independently from the files (hand-written PE parser, full-`.text` `llvm-objdump` listing, byte scans), and the corrections are folded in below. Not re-checked: the Ghidra function counts and coverage in §1.1 and §2.8, the decoded render-state values in §2.2 and §7, DirectSound and DirectInput behaviour beyond which methods are called, and the effort estimates.*

*Added after that audit (2026-11-22, Phase 0 work, not independently re-checked):*
- *§2.4's keyboard, joystick and mapping bullets;*
- *the `replay`-folder bullet in §2.6 and all of §2.6a;*
- *the Phase 0 progress notes in §5;*
- *the Phase 6 acceptance wording;*
- *the §8 x87 row update;*
- *the `replay` folder line in Appendix A;*
- *the Phase 2 progress note in §5 (recompiler, first milestone).*

*Added 2026-11-23 from four parallel work sessions (merged into `main`; each has its own detailed record): the "2026-11-23" bullets in §2.2 and §2.5, the texture-conversion and pixel-centre changes in §4.3 and §8, the §8 x87 row's last sentence, and the 2026-11-23 progress notes for Phases 0–3 in §5. The records are `recompiler/PROGRESS-graphics.md`, `recompiler/PROGRESS-lifter-tests.md`, `port-work/PROGRESS-oracle.md` and `web/PROGRESS.md`; where this plan and a record disagree, the record is newer.*

*Added 2026-11-24 (not independently re-checked): the "Which entries the game can read" answer in §1.2, including trimmed storage, and the §8 storage row.*

---

## 0. Summary

**Goal:** run the user's own copy of ReACT in a browser tab at a locked 60 fps with correct inputs, audio and replays, without changing gameplay.

**Recommendation:** **statically recompile** the game's x86 code to WebAssembly and pair it with a **hand-written replacement layer for Win32 and DirectX** (high-level emulation, "HLE": the Windows APIs the game calls are reimplemented on WebGL2, WebAudio, the Gamepad API and browser storage).

Why this fits the binary:
- **Small API surface.** The game imports only 164 Windows functions from 9 DLLs **[V]**.
- **Simple rendering.** Almost every draw is one batched, pre-transformed Direct3D 7 call with two-stage texture modulation **[V]**.
- **One place to yield.** The frame limiter is a single busy-wait function with exactly one caller **[V]**, which gives the browser one clean point to take control back each frame.
- **Fits in browser memory.** The game never maps a whole archive **[V]**. It reads its 2 GB of archives with seek-and-read, except BGM, where it maps a window covering one MP3 entry at a time (§2.3). So it fits in 32-bit wasm memory.
- **Exact gameplay.** Running the original code keeps frame data, RNG and replay compatibility intact, with no need to reverse-engineer the game's logic.

**Fallback:** keep the same Win32/DirectX layer but run the code through an **x86 interpreter** compiled to wasm (the retrowin32 approach) instead of recompiled code. The replacement layer, roughly half the work, carries over unchanged.

**Phase 0 gate:** spend 2 days trying stock Boxedwine (Wine compiled to wasm). If it already runs ReACT correctly at 60 fps, stop and ship that. Public sources suggest it will not (see §3).

**Not recommended:** rewriting the engine from scratch. It means decoding every data format and reimplementing about 1,100 functions by hand, and it drifts from a port of the user's copy into a re-creation of the game.

**Distribution constraint:** bring your own files. Nothing copyrighted is hosted, the patch included (§9).

---

## 1. What is being ported

### 1.1 Target executable
| | Disc `mbr.exe` (2004) | **English v2.0 `mbr.exe` (port target)** |
|---|---|---|
| Source | `MELTY_BLOOD_REACT.ISO` → LHA SFX → `mbr.exe` | NSIS installer `MELTY BLOOD ReACT English v2.0 [mirror moon].exe` |
| Size | 548,864 B | **585,728 B** |
| SHA-256 (prefix) | `119b36d50be6bfca…` | **`2dbfbf2fc32042cc…`** |
| PE timestamp | 2004-05-20 00:20 UTC (file date 2004-05-19) | **2005-07-28** (Final Tuned build, re-hacked by mirror moon) |
| Sections | `.text .rdata .data .rsrc` | `.text`(0x71FAC) `.rdata` `.data`(VSize 0x5E841C) `.rsrc` **`.new00` @0xA61000** (8 KB, data only: translated strings such as "Failed to create thread") **[V]** |
| Image range | 0x400000–0xA5C000 | **0x400000–0xA63000**, fixed base, no `.reloc` **[V]** |
| Functions (Ghidra) | 1,207 | **1,295 (1,133 with bodies + 162 import thunks)** **[V]** |
| Imports | 160 | **164** (adds `SetThreadPriority` and 7 dialog/focus helpers; drops `EnumWindows`, `GetClassNameA`, `GetWindowTextA`, `PostThreadMessageA`) **[V]** |

The port targets the English v2.0 exe. All addresses below refer to it unless marked "disc".

All 164 import slots are referenced from `.text` **[V]**. Ghidra's figure of 162 import thunks was not reconciled with that **[A]**.

### 1.2 Asset inventory (≈ 2.05 GB total) **[V]**
| Group | File | Bytes | Contents (decoded archive table) |
|---|---|---|---|
| **Base Melty Blood** (folder `1 MELTY BLOOD`, ISO `MeltyBlood/`) | `data00.p` | 142,109,890 | 34 files: 30 `.mp3` (BGM) + `.00–.03` |
| | `data01.p` | 221,368,791 | 1,432 files: 1,029 `.wav`, 346 `.ex3`, 54 `.txt`, `.fnt`, `.ct` |
| | `data02.p` | 59,938,295 | 238 files: 154 `.ex3`, 59 `.txt`, 25 `.wav` |
| | `data03.p` | 138,797,062 | 76 files: `.cpf .ct .dat .wmt .ct2` (character data) |
| | `MBOP.mpg` | 42,405,892 | Opening movie |
| **ReACT disc** (LHA SFX inside the ISO) | `00.p` | 112,813,273 | 843 × `.ex3` (graphics) |
| | `01.p` | 371,600,936 | 98 files: `.cpf .wmt .dat .ct .txt` (character data) |
| | `02.p` | 287,670,272 | 44 × `.dat` (backgrounds **[A]**) |
| | `03.p` | 11,107,326 | 91 × `.EX3` (face graphics) |
| | `04.p` | 3,927,204 | 11 files: `CHARASELECT.CT`, 3 × `.FNT` (including `FONT.FNT` and `FONTL.FNT`), 7 × `.TXT` |
| | `05.p` | 711,140 | 179 × `.EX3` (the patch ships an identical copy) |
| | `06.p` | 217,595,162 | 2,881 × `.wav` (voices and effects) |
| | `10.p` | 78,988,531 | 35 × `.mp3` (BGM) + `.00` |
| **English v2.0 patch** | `00ft.p` | 99,030,468 | 475 files: 299 `.ex3`, 143 `.wav`, 22 `.wmt`, … (Final Tuned data) |
| | `07.p` | 264,607,397 | 98 files: `.ct .cpf .dat .pal .ex3 .dof` (English assets) |

All 14 archives were extracted with the Appendix A recipe and listed with the Appendix B decoder (same key for all). Each table's last entry ends exactly at end-of-file **[V]**. The 15 files total 2,052,671,639 bytes **[V]**.

Loose paths the exe also opens **[V]** (strings): `.\cfg.cfg`, `.\app.cfg`, `.\_ex.cfg`, `_Path.dat`, `.\replay\*.RPD` / `vs%02d_%01d.rpd`, `.\data\%s.dat|.cpf|.wmt|_c.txt|_win.txt`, `.\bg\bg%02d.dat`, `.\grp\…\*.bmp`, `.\effect\*.wav`, `.\story\…`. Many of these probably resolve inside the `.p` archives **[A]**. An access trace in Phase 0 settles it.

**Which entries the game can read (answered 2026-11-24).** The question was which base-game `data0x.p` entries ReACT reads. It is answered from the code and checked with traced runs; `port-work/tools/archive_reads.py` holds the model and does the mapping.
- **The lookup [V].** `FUN_0043db20` registers the archives in two tables.
  - **General table (15 slots):** slot 1 `00ft.p`, 2 `07.p`, 3–9 `00.p`–`06.p`, 11 `data02.p`, 12 `data01.p`.
  - **BGM table (5 slots):** slot 2 `10.p`, slot 4 `data00.p`. Only `FUN_00453c20` searches it, for `.\bgm\%02d.mp3`.
  - **Search rule:** every general lookup (`FUN_00407800` through the per-archive read `FUN_0042db20`, `FUN_00438ca0`, `FUN_00438cd0`) searches from slot 0 up and takes the first archive holding the name. A zero-size hit counts as not found, but no archive has a zero-size entry. Names are compared by their last path component, case-insensitively (`CharUpperA` + `_strcmpi`).
  - **So:** an entry can never be read if an archive searched earlier has the same name. The base archives are searched last.
- **data03.p [V].** It is never opened. `FUN_00445e20` only checks with `GetFileAttributesA` that `data00`–`03.p` and `MBOP.mpg` exist, and shows "not installed" if one is missing.
- **MBOP.mpg.** The opening movie's back end (`recompiler/runtime/movie_plmpeg.c`) plays it, so it is needed whole. The traces below do not show this, because unattended runs never open the movie decoder.
- **Never readable [V]:** 614,405,484 bytes of archive entries (30 % of the import set).
  - Base game: 291,567,833 B, of which `data03.p` is 138,791,886, `data01.p` 103,251,661, `data00.p` 32,834,470 and `data02.p` 16,689,816.
  - ReACT's own archives: 322,837,651 B, mostly `01.p` (274,987,136 B of character data that the English patch's `07.p`/`00ft.p` replace).
  - With only readable entries, archive tables, `MBOP.mpg` and `mbr.exe`, the import would be 1,438,851,883 B instead of 2,053,257,367. As built it is 1,438,959,206 B, because it also keeps 107,323 B of music lead-ins (below).
- **Read in practice [V].** 43 traced runs of the recompiled build, with sound emulated so sounds and BGM load:
  - **Runs:** every input script in `port-work/scripts/` (VS COM and VS HUMAN matches, replay playback, menus, and `trace_arcade.txt` / `trace_story.txt` for one Arcade and one Story run) plus 40,000 idle frames, all made with `port-work/tools/trace_reads.sh`.
  - **Check:** no read fell outside the readable set.
  - **Base game:** 11 BGM tracks from `data00.p` (50 MB), 13 sounds and voices from `data01.p` (1.2 MB), and 18 story backgrounds, faces and text-window images from `data02.p` (3.5 MB, Story and Arcade mode).
  - **The rest is not exercised, not proven unused.** These are the remaining readable base entries: character portraits and win voices, old stage files, endings and story text.
    - Some fit name formats in the exe and are probably read by other characters, stages or story routes: the win voices (`.\effect\win_voice\%s_win%02d.wav`), effect voices (`.\effect\%s%02d.wav`) and story backgrounds (`.\story\bg\bg%02d.bmp`).
    - The base portraits (`SEL_ARC`, `CUT_ARC_1`, `WIN_ARC01` and the like) do not fit the exe's `sel_%s_0_s`, `cut_%s%02d_%0d` and `win_%s%02d_%0d` formats. Whether any name the game builds, including names from its data files, reaches them was not determined.
- **What the import saves (built 2026-11-24).** No archive can be left out as a file: `data00`–`02.p` and every ReACT archive are opened at start-up, and `data03.p` must exist. So the import stores each archive with the never-readable entries removed (`data03.p` keeps only its table), and `web/lib/vfs.js` maps reads onto the shorter copy. The music archives also keep the 64 KB before each kept track, because `FUN_0041a1a0` maps music from a 64 KB-aligned offset. Stored: 1,438,959,206 of 2,053,257,367 B (70.1 %). How it works, and what was checked, is in `web/README.md` ("Trimmed archives") and `web/PROGRESS.md`.

---

## 2. What the binary needs from Windows (findings)

### 2.1 Main loop and timing
- **[V]** `FUN_0040f8a0(mode)` is the present + frame limiter. It busy-waits on `QueryPerformanceCounter` (or `timeGetTime`) for 1/60 s while pumping `PeekMessage/GetMessage/DispatchMessage`. It then presents with `Flip` (fullscreen, primary surface vtable +0x2C) or `Blt` (windowed, +0x14).
- **[V]** Its **only caller** is the main loop `FUN_00446040`, with 3 call instructions: `0x44680c` passes 0 (skip the wait), `0x446823` passes 0xff (one mode, which also calls `WaitForVerticalBlank`), `0x44682e` passes 1 (the normal case). This was cross-checked with a linear disassembly of all of `.text`, which also covers code Ghidra didn't make into functions, and with a byte scan of the whole image: no relative call or jump from anywhere else, and no stored pointer to `0x40f8a0`.
- **[V]** The function spans `0x40f8a0–0x40fd55` and writes five globals. Four have no other direct reference in `.text`: a call counter (`0x644074`) and timing state (`0x64ceac`, `0x6448d0`, `0x6448d4`). The fifth, `0x647dd4`, is the last-HRESULT slot that 35 other sites also write.
- **Port consequence:** replace `FUN_0040f8a0` wholesale with HLE code: present the frame, then yield to the browser until the next frame. The replacement should leave `0x647dd4` at 0 (success) after presenting. Nothing else in the main loop needs to change.

### 2.2 Graphics: DirectDraw 7 + Direct3D 7 (not D3D8/9)
- **[V]** Interface globals:
  - `DAT_00647dcc` = IDirectDraw7: QueryInterface (for IDirect3D7, `0x408b01`), CreateClipper ×2, CreatePalette ×2, CreateSurface ×5, **EnumDisplayModes** (`0x412b36`, callback `0x412a40`), GetDisplayMode, SetCooperativeLevel, SetDisplayMode, **WaitForVerticalBlank** ×3 (`0x40d4fd`, `0x40d51d`, `0x40f924`), GetAvailableVidMem ×4, GetDeviceIdentifier.
  - `DAT_00648378` = primary surface: Blt ×3, Flip, GetAttachedSurface, SetClipper, SetPalette. It is the first slot of a surface-pointer table (indexed as `[4*i + 0x648378]`); `0x64837c` is the next slot.
  - Surface methods called through that table or on other surfaces: Lock (`0x4116bc`), Unlock (`0x411730`), GetSurfaceDesc (`0x4117c6`), **SetColorKey** with `DDCKEY_SRCBLT` (`0x410e94`), ReleaseDC (`0x411120`), SetPalette (`0x4097d3`, `0x411043`).
  - `DAT_0055e97c` = **IDirect3D7** (IID `f5049e77-4861-11d2-a407-00a0c90629a8` at `0x473548`): EnumDevices (`0x408b6c`, callback `0x40a300`), CreateDevice ×2, EnumZBufferFormats (`0x408c47`, callback `0x40a290`), EvictManagedTextures.
  - `DAT_00642fb0` = **IDirect3DDevice7**.
- **[V]** Device methods used: GetCaps, EnumTextureFormats (`0x408ea2`, callback `0x40a460`), BeginScene, EndScene, Clear, SetTransform ×3, SetViewport, **SetRenderState ×26**, **SetTexture ×3**, **SetTextureStageState ×24**, and **DrawIndexedPrimitive** (vtable +0x68). It has 5 call sites: `0x40be53`, `0x40bf2b`, `0x40bfe4` in `FUN_0040bdb0`, plus `0x40cfe2` and `0x40d0dc` in a later function, with the same FVF and vertex array.
- **Port consequence of the enumerations:** what the HLE reports from EnumDisplayModes, EnumDevices, EnumZBufferFormats and EnumTextureFormats decides which display, depth and texture paths the game takes, so those four answers are a design choice **[A]**. Their callbacks are guest code and must be in the recompiler's seed list (§4.1).
- **[V]** Draws are batched from one vertex array at `0x55F070`:
  - FVF `0x2C4` = `XYZRHW | DIFFUSE | SPECULAR | TEX2` (screen-space 2D, two UV sets).
  - Primitive types: `TRIANGLELIST` (4) and `LINELIST` (2).
- **[V]** Render states used (decoded):
  - Blend: `SRCBLEND ∈ {SRCALPHA, ZERO, INVDESTCOLOR, BOTHSRCALPHA}`, `DESTBLEND ∈ {ONE, ZERO, variable}`, `ALPHABLENDENABLE`.
  - Alpha test: `ALPHATESTENABLE`, `ALPHAFUNC=GREATER`, `ALPHAREF=0`.
  - Depth: `ZENABLE`, `ZWRITEENABLE`, `ZFUNC=LESSEQUAL`.
  - Other: `CULLMODE=NONE`, `SHADEMODE=GOURAUD`, `FILLMODE=SOLID`, `DITHERENABLE`, `SPECULARENABLE`.
- **[V]** Texture stages:
  - Stage 0: `COLOROP/ALPHAOP = MODULATE(TEXTURE, DIFFUSE)`.
  - Stage 1: `DISABLE` or `MODULATE(TEXTURE, CURRENT)` with `TEXCOORDINDEX=1`.
  - Clamp addressing; point or linear filtering.
- **[V]** 16-bit mode handling (`RGB565`/`RGB555` strings); texture-format enumeration.
- **[V] 2026-11-23, what actually runs** (windowed, in the Wine trace and in the native build):
  - The display, primary and back buffer are **X8R8G8B8**. The "RGB555 16-bit", "16-bit Z" and "ARGB1555" lines in `Debug.txt` are only the enumeration picks the game prints.
  - **No Z-buffer surface is created** and `ZENABLE` stays 0.
  - Textures are created with explicit formats: A4R4G4B4 (most), A8R8G8B8 and, from character select on, A1R5G5B5.
  - The draws are pre-transformed but not flat: fighters and their shadows are drawn at z ≈ 484–533 with rhw = 1/500. The renderer must **clamp depth to [0,1], not clip it**, or every fighter disappears.
  - `SetPalette`, surface `GetDC`, `Flip`, `Clear` and `DrawPrimitive` are never called in the runs so far. With a 32-bit display `SetPalette` is skipped too, so its condition below is more likely "an 8-bit display" **[A]**.
  - The DirectX version probe in the launcher also uses DirectDraw 1 and 2 and surfaces 3 and 4, which the HLE answers.
- **[V]** Textures are DDraw surfaces filled through `Lock(NULL, &desc, DDLOCK_WAIT)` at `0x4116bc`.
- **[V]** Full-`.text` disassembly finds only three `call [reg+0x64]` sites: that texture `Lock`, and two joystick `Poll` calls (`0x41871c`, `0x418750`). No `mov reg, [reg+0x64]` is followed by a call through that register. The other draw slots (+0x74 to +0x80) have 6 call sites: 5 on surfaces and one (`0x4190fe`) on the object at `0x696064` in the movie code. None is on the device. So there is **no `DrawPrimitive`** or strided/vertex-buffer variant, and `DrawIndexedPrimitive` (+0x68) is the only draw call.
- **[A]** Texture pixel formats are color-keyed or ARGB1555/4444 (`SetColorKey` is called, see above). `GetDC` + GDI `TextOutA` is used for debug text only.
- **[V]** Palettes: `CreatePalette(DDPCAPS_8BIT|ALLOW256)` runs only when the selected texture-format table entry is paletted. `SetPalette` on the primary/back surfaces runs only when the display depth is not 16-bit. **[A]** If the HLE never offers 8-bit display modes or PAL8 texture formats, no paletted path runs. The 17 `.pal` files in `07.p` are probably character color palettes applied on the CPU at load time (Phase 3 checks this).
- **Port consequence:** a **single WebGL2 shader** with uniforms covers the whole draw path: two-texture modulate, specular add, alpha-test discard, and a blend-state lookup table. The DirectDraw part is surface bookkeeping plus a final blit to a canvas.

### 2.3 Audio: DirectSound 8
- **[V]** `DSOUND` ordinal 11 (`DirectSoundCreate8`).
  - Buffer methods seen on the BGM buffer `DAT_00696090`: Lock, Unlock, Play, Stop, SetCurrentPosition, SetVolume. Others are likely on sound-effect buffers **[A]**.
  - `IDirectSoundNotify` (`DAT_00696094`) `SetNotificationPositions(3, …)` in both streamers: half-buffer refill points plus a stop point **[A: meaning]**.
- **[V]** Two **BGM streaming threads**:
  - `FUN_004194c0` starts thread `0x419900`.
  - `FUN_0041ac20` starts thread `0x41b3c0` and raises it with `SetThreadPriority`.
  - Each waits on its notify event and refills half of the buffer.
- **[V]** `FUN_0041a1a0(hFile, offset, size)` calls `CreateFileMappingA(hFile, PAGE_READONLY)` then `MapViewOfFile(h, READ, 0, offset, size)`, mapping a **window** of a file for streaming.
  - Its one caller (`0x453cb2`) builds `.\bgm\%02d.mp3`, looks that name up in each of the 5 archive contexts at `0x7bf138`, and passes the **archive's own file handle** with the entry's offset and size. So the mapped file is a `.p` archive (`10.p` is one of those contexts), and the window is one MP3 entry.
  - HLE: allocate the window and read that byte range. This is a blocking read of a few MB, so it is a yield point (§4.4).
  - The opener's own mapping branch (`0x42d894`) is the only other `CreateFileMappingA` site and never runs (§2.6).
- **[V]** Sound effects and voices are `.wav` (about 4,000 across `06.p`, `data01.p`, `00ft.p`).
- **[V]** BGM is **MP3** (`10.p`, `data00.p`, path `.\bgm\%02d.mp3`).
- **[V]** The exe has its **own built-in MP3 decoder**: strings `RMP3` and `Xing`, and no ACM or codec imports. The recompiled code therefore decodes BGM itself, and the browser layer only plays PCM through the DSound emulation. MP3 decoding runs on the streaming threads, which is CPU work inside the fibers (§4.4).

### 2.4 Input
- **[V]** `DirectInput8Create` (`FUN_00418470`, `FUN_004011e0`) plus `USER32!GetKeyboardState`. The `DirectInputCreateA` string belongs to the DirectX-version probe.
- **[V]** IDirectInput8 = `DAT_006939fc`. It calls `CreateDevice` and `EnumDevices(DI8DEVCLASS_GAMECTRL, callback 0x4184e0, ATTACHEDONLY)`, i.e. gamepad enumeration through a callback that is another entry point Ghidra missed.
- **[V]** Keyboard: `FUN_00418970` reads the `GUID_SysKeyboard` device (`DAT_00696010`) once per frame with `GetDeviceState(256)` into `0x695f10`, after copying the previous state to `0x693be8`. Keys newly pressed this frame get bit `0x40` as well as `0x80`. Without DirectInput it falls back to `GetKeyboardState`, translating through the DIK→VK table at `0x47bb4c`.
- **[V]** Joysticks: `FUN_004186e0` calls `Poll` and then `GetDeviceState(0x110)` (`DIJOYSTATE2`) on each device in `0x693ba0[]`, re-acquiring on `DIERR_INPUTLOST`.
- **[V]** Mapping: `FUN_00438800` runs once per frame and builds each of 4 players' input from 4 direction keys and 7 button keys, using `FUN_00418a30` as the key test.
  - Directions become numpad notation (1–9).
  - The button slot each key drives comes from config data at `0x9e2fd1` (loaded from `cfg.cfg`).
  - Default keys are in the table at `0x47c27c`, 15 bytes per player:
    - P1: arrows; buttons N, M, comma, period, J, K, L.
    - P2: T/G/F/H; buttons Z, X, C, V, A, S, D.
- **[V]** Menus (driven by the Phase 0 probe): P1's first button (N) is "confirm" at the title and in menus. The path to the replay player is title → N → Down ×2 (VS Mode) → N → Down ×2 (REPLAY) → N.

### 2.5 Threads (5 `CreateThread` sites) **[V]**
| Creator | Thread entry | Role |
|---|---|---|
| `FUN_00406910` | `0x4039e0` | Battle-scene asset loader. Loops `Sleep` + sprintf + file load; stopped through flag `DAT_0049ff68=0xff` + `WaitForSingleObject` (`FUN_00403980`) |
| `FUN_004151d0` | `0x414cf0` | Character-select asset loader (`FUN_00439830` loads images) |
| `FUN_00453f20` | `0x453e60` | Loader (polls `DAT_00a4d670`, `Sleep`, `ExitThread`) |
| `FUN_004194c0` | `0x419900` | BGM streamer (DirectSound notify) |
| `FUN_0041ac20` | `0x41b3c0` | BGM / voice streamer (DirectSound notify, raised priority) |

- **[V] 2026-11-23:** the observed order contradicts the role labels in the table. `0x4039e0` starts on entering character select, and `0x414cf0` starts at the battle load. The labels look swapped, or both loaders serve both scenes. These are the only two threads that run in a VS COM match without sound.
- **[V]** Ghidra did **not** recognise the thread entries as functions. The recompiler must seed function discovery from `CreateThread` arguments, window and dialog procedures, and COM enumeration callbacks.
- **[V]** A scan for instructions that push or store a `.text` address as an immediate finds 30 such code pointers. Besides the 5 thread entries they include:
  - the COM callbacks `0x40a290`, `0x40a300`, `0x40a460`, `0x412a40` (§2.2) and `0x4184e0` (§2.4);
  - the window procedure `0x45d380` (stored at `0x45d264`);
  - function pointers set up in the main loop (`0x43da70`, `0x43da80`, `0x43daa0`, `0x43dda0`, `0x4449c0`) and elsewhere (`0x4440a0`, `0x444520`, `0x453970`, `0x4603a0`, `0x460a10`, `0x4620e0`);
  - 8 at `0x46985e` and above, in what looks like CRT code **[A]**.
  The dialog procedure reaches `DialogBoxParamA` through a register, so it is not in this list and must be traced from the callers of `FUN_0045d0f0` **[A]**.
- **[A]** The loaders create textures from their own thread. WebGL contexts are single-threaded, so this argues for **cooperative threads** (§4.4).

### 2.6 File I/O and archives
- **[V]** The archive opener `FUN_0042d820(path, ctx, map)` has **11 call sites** (00–06.p and 10.p individually; the others through name-built paths for ft/07 and base data0x.p). Every one passes **`map=0`**; the count was cross-checked by disassembly. The opener's `CreateFileMapping/MapViewOfFile` branch never runs, so archives are read with `SetFilePointer`/`ReadFile`. The one exception is BGM, which maps a single entry of an archive through `FUN_0041a1a0` (§2.3).
- **[V]** `.p` format (decoded and checked against all 14 archives; header + table + entry sizes sum exactly to file length):
  ```
  u32 flags               ; 0 in 12 archives, 1 in data00.p and 10.p (the two MP3 archives); meaning not decoded
  u32 count ^ 0xE3DF59AC
  count × 0x44-byte entries:
      char name[0x3B]   ; byte j of entry i XOR (i*j*3 + 0x3D)
      ...               ; pad to 0x3C
      u32 offset        ; plain
      u32 size ^ 0xE3DF59AC
  ```
  Entry bodies are further obfuscated (the first bytes of `.TXT` aren't plaintext) **[V]**. The reader isn't decompiled yet **[A]**. The recompiled game decodes its own data, so the port never needs this. It only matters for tooling.
- **[V]** Other kernel file APIs: `CreateFileA`, `OpenFile/_lread/_llseek/_lclose`, `FindFirstFileA/FindNextFileA` (replay browser), `GetFileAttributes`, `DeleteFileA`, `WriteFile` (configs and replays), `GetDriveTypeA` (CD check **[A]**).
- **[V]** The `replay` folder must already exist. The exe imports no `CreateDirectory*`; the original installer creates the folder (`INSTALL.DAT`: `replay … フォルダの作成`, "create folder"). Without it, recording silently fails. The browser port's virtual filesystem must pre-create `replay/`. Lookups must be case-insensitive: the game writes `vs00_0.rpd` but the browser searches `*.RPD`.

### 2.6a Replays
- **[V]** Replay mode is the byte at `0x78b605`: 0 off, 1 playback, 2 recording. Choosing VS HUMAN or VS COM sets 2; choosing REPLAY sets 1 (`FUN_00455730`, the VS submenu).
- **[V]** While recording, each finished round is written to `.\replay\_N.rpd` (`FUN_00454400`; the per-frame recorder is set up by `FUN_004542d0`). Old temporaries are deleted when a new match starts.
- **[V]** Saving: the win screen (main-loop scene byte `0x7cae0c` = 5, `FUN_00413610`) offers RETURN CHARACTER SELECT / ONCE AGAIN / SAVE REPLAY. SAVE REPLAY opens "SELECT SAVE SLOT" (VS00–VS99 over 10 pages). `FUN_004130d0` then copies the temporaries to `vsNN_R.rpd` and deletes them. The win screen times out back to character select if nobody chooses (seen within about 8,500 frames).
- **[V]** File layout: a 0xA0-byte header copied from `0x88bab0`, 200 bytes of settings from `0x9e2ef0`, then a run-length-encoded stream of per-frame input bytes.
- **[V]** Across the 5 round files recorded so far, only two header dwords vary:
  - `+0x00` (`0x381c`, `0x181d`, `0x4a27`, `0x624c`, `0x5b92`) changes every round: the RNG-seed candidate **[A]**.
  - `+0x0C` (2,753–3,796) is plausibly the round length in frames **[A]**: VS00's two rounds sum to 6,205, against about 6,450 frames of playback states including intros.
  - `+0x08` is always `0x84` and `+0x10` always `0x0d`.
  - The `0xa4614c` value that `FUN_004542d0` copies to offset `+0x2c` is wiped by the buffer clear right after it, and is 0 in every file.
- **[V]** Size: a 2-round VS COM match recorded about 2.6 KB plus 0.4 KB; an idle round compresses to almost nothing.
- **[A]** Playback therefore re-simulates the match from inputs, so it is only faithful if the game logic is deterministic. That is exactly what the replay oracle (Phase 0, Phase 6) tests.

### 2.7 Registry, launcher, movie
- **[V]** `RegOpenKeyExA/RegQueryValueExA` in `FUN_00445ba0` reads `App Paths\MeltyBlood` to find the base game. `_Path.dat` is an alternative **[A]**.
- **[V]** `DialogBoxParamA` in `FUN_0045d0f0` with dialog resources 101/105/106. This is the pre-launch setup screen ("Detailed Setup"). **Port:** skip the dialog and drive settings from an HTML page that writes the cfg files.
- **[V]** `FUN_00418c30` calls `CoCreateInstance(CLSID_FilterGraph {e436ebb3-…}, IID_IGraphBuilder {56a868a9-…})`, i.e. **DirectShow** movie playback (IMediaControl and IMediaEvent globals likely near `0x696058–0x6960a0` **[A]**). The readme says the subtitled opening needs an MPEG-4 (XviD) DirectShow filter. Where the subtitled movie file lives is unknown **[A]** (possibly a `.dof` entry or a separate download).
- **[V]** The disc exe's `FUN_004171a0` (DDraw / DirectMusic / D3D8 `CoCreateInstance` and `LoadLibrary`) is only a **DirectX-version probe**: it returns 0x100–0x800 and uses none of those APIs for real. The same probe strings (`D3D8.DLL`, `CLSID_DirectMusic`) are in the English exe. The probe needs `LoadLibraryA/GetProcAddress` stubs that report "DirectX 8+".

### 2.8 Analysis coverage
- **[V]** Ghidra functions cover 420,764 of 466,860 `.text` bytes (**90.1 %**).
- The remaining ~10 % includes the thread entries, the DInput enumeration callback, CRT pieces and padding. Negative claims ("only", "never") were therefore re-checked against a linear `llvm-objdump` disassembly of the whole `.text` section.

### 2.9 Things that make recompilation easy **[V]**
- No `VirtualProtect` import, so no runtime code patching. `.new00` is data.
- No `ws2_32`, so no networking.
- No delay-loaded imports and no .NET.
- Statically linked MSVC CRT (strings `- unexpected multithread lock error`, `RtlUnwind`, `UnhandledExceptionFilter`). SEH is used only by the CRT **[A]**.

---

## 3. Approaches considered

| # | Approach | Pros | Cons | Verdict |
|---|---|---|---|---|
| A | **Full PC emulation** (v86 + Windows 9x/XP guest) | Runs anything in principle | Needs a Windows license and image; no 3D acceleration; far too slow for D3D7 at 60 fps; 2 GB of data inside a disk image | ✗ |
| B | **Boxedwine** (Wine + x86 emulator compiled to wasm) | Zero porting work; open source (GPL) | Its README lists a JIT for the web build as still to do and calls that build slow, with stuttering sound when multi-threaded; it says games after 2010 have limited success. The README does list Direct3D as supported, without saying whether that covers the web build **[A]**. A 2021 XDA article calls the browser build not practical for most situations ([GitHub](https://github.com/danoon2/Boxedwine), [XDA](https://www.xda-developers.com/boxedwine-emulate-windows-applications-web-browsers/); both read 2026-11-22) | **2-day Phase 0 spike only** |
| C | **Interpreter + HLE** (retrowin32 style: x86 interpreter in wasm + custom Win32/DX) | Handles any code, including unusual patterns; good debugging oracle | Interpreted x86 in wasm may miss 60 fps with headroom; retrowin32 itself describes itself as still early and unable to run most programs, shows no Direct3D support, and its README now says the author has abandoned it for a successor project ([repo](https://github.com/evmar/retrowin32), [comparison](https://raw.githubusercontent.com/evmar/retrowin32/main/doc/comparison.md); read 2026-11-22), so it is a design reference, not a base | **Fallback** |
| **D** | **Static recompilation (x86 → C → wasm) + HLE** | Near-native speed; original logic preserved (replays, frame data); fixed base and no `.reloc` map straight onto wasm32 linear memory; the same C also builds **natively on macOS** for debugging | A custom lifter is needed (no mature off-the-shelf x86-PE recompiler); indirect branches need a dispatch table; x87 precision must be emulated (§8) | **✓ Recommended** |
| E | **Engine rewrite** from decompilation | Cleanest code | Months to years: every format and ~1,100 functions reimplemented; high fidelity risk; drifts into re-creating the game rather than porting the user's copy | ✗ |

Approaches C and D share the HLE layer (§4.3), so starting with D carries little sunk-cost risk.

---

## 4. Recommended architecture

```
 user's files ──► Import page ──► OPFS (Origin Private File System)
 (ISO, 7z, installers                    │  C:\MeltyBlood\data0x.p, C:\ReACT\*.p, cfg, replays
  or installed folders)                  ▼
┌──────────────────────────────── browser tab ───────────────────────────────┐
│  mbr.wasm  =  recompiled x86 functions (C, emcc -O2)                       │
│               + guest memory image (0x400000–0xA63000, heap above)         │
│               + dispatch table (guest addr → host fn) for indirect calls   │
│  ───────────────────────────── HLE layer (C++) ──────────────────────────  │
│  kernel32 · user32 · gdi32 · advapi32(reg) · winmm · ole32 · CRT shortcuts │
│  DirectDraw7 / Direct3DDevice7 → GLES3/WebGL2  (1 shader, state LUT)       │
│  DirectSound8 → WebAudio (AudioWorklet ring buffer, notify positions)      │
│  DirectInput8 → KeyboardEvent.code→DIK, Gamepad API→DIJOYSTATE             │
│  DirectShow   → <video> overlay (transcoded opening) or skip               │
│  Threads      → cooperative fibers;  FUN_0040f8a0 → present + yield (rAF)  │
│  Files        → virtual C:\ over OPFS with a block cache                   │
└────────────────────────────────────────────────────────────────────────────┘
```

### 4.1 Recompiler (offline, runs locally on the user's exe)
1. **PE loader:** map sections at their virtual addresses and resolve imports to HLE stubs by DLL and name/ordinal.
2. **Code discovery:**
   - Seed from: Ghidra function export, `CreateThread` entries, `RegisterClassA` window procs, `DialogBoxParamA` dialog procs, DInput/DDraw/D3D enumeration callbacks, every other `.text` address used as an immediate (the 30 listed in §2.5), vtables in `.rdata`, switch tables (Ghidra resolves these).
   - Then run a recursive-descent pass with an x86 decoder (iced-x86 or Zydis).
3. **Lifting:** one C function per guest function.
   - Guest registers live in a context struct; flags are computed lazily with liveness analysis; memory accesses are `MEM32(addr)` into linear memory.
   - `call` to a known target becomes a direct C call.
   - `call`/`jmp` through a register goes through the dispatch table. An unknown target traps and logs (and later can fall back to the Approach C interpreter).
4. **CRT shortcuts:** identify statically linked CRT routines (sprintf at `0x4687bb`, malloc, mem\*, str\*) by signature and map them to native implementations for speed and simpler debugging.
5. **Overrides:** a table of guest functions to replace with hand-written HLE:
   - `FUN_0040f8a0` (present/limiter).
   - Optionally the archive reader, for diagnostics.
   - Later, any function where speed or browser behaviour requires it.
6. **Targets:**
   - **native macOS** (SDL2 + OpenGL ES via ANGLE, or desktop GL 3.3) for fast iteration and lldb;
   - **wasm** (Emscripten + SDL2/WebGL2).
   Same C, same HLE.

### 4.2 Memory layout (wasm32)
- Guest address = linear-memory offset; reserve below 0x400000 for HLE use.
- Load the image at 0x400000–0xA63000 (≈ 6.4 MB, mostly zeroed `.data`/BSS).
- Guest heap (`HeapAlloc/GlobalAlloc/VirtualAlloc/malloc`) from 0x01000000 upward.
- Budget about 256–512 MB **[A]**. Archives are streamed, never loaded whole.

### 4.3 HLE layer
- **Graphics.** Model DDraw surfaces as CPU buffers plus a GL texture with a dirty flag.
  - Format conversion:
    - As built (2026-11-23): every texture is converted to RGBA8 on the CPU when it is uploaded. That is exact for 4444; 1555 and 565 use round(v·255/31). One upload path serves all formats.
    - Color key → alpha.
  - The back buffer is a 640×480 framebuffer object (render target size observed in the Phase 0 reference run **[V]**).
  - Present = scaled blit to the canvas (integer or aspect-fit, nearest or linear option).
  - Implement only the vtable slots listed in §2.2. Every other slot traps with its name, so gaps show up loudly.
  - The four enumerations (display modes, devices, Z-buffer formats, texture formats) call back into guest code with whatever the HLE chooses to offer. Start from what the Phase 0 reference trace shows the game selecting.
- **Audio.** DSound buffers become ring buffers mixed in an AudioWorklet (volume, pan, frequency).
  - Notification positions fire when the worklet's play cursor passes them. That signals the HLE event and wakes the streaming fiber.
  - The `AudioContext` needs a user click before it can start (title screen "Click to start").
- **Input.**
  - Keyboard: `KeyboardEvent.code` → DIK scancode table. Prevent browser defaults for game keys.
  - Gamepad API: polled at the start of each frame (inside the present yield), mapped to `DIJOYSTATE`, with a remapping UI.
- **Files.** Virtual Windows paths (`.\` = ReACT directory; the base-game path from emulated registry/`_Path.dat`), case-insensitive lookup.
  - `ReadFile` goes through a 1 MB block cache over OPFS.
  - Writes (cfg, `.rpd` replays, saves) go to `OPFS/user/`, with export/import as zip.
- **Registry.** A small in-memory hive with `App Paths\MeltyBlood` → base-game path, `(Default)` → `mb.exe`.
- **Window / messages.** One fake HWND; message queue fed by focus/blur; `MessageBoxA` → in-page modal.
- **Launcher.** `DialogBoxParamA` returns `IDOK` immediately with values taken from the HTML settings page.
- **Movie.** IGraphBuilder/IMediaControl/IMediaEventEx stubs.
  - Phase 7 option: transcode `MBOP.mpg` at import (ffmpeg.wasm or the local prep script) and play it in a `<video>` overlay, signalling `EC_COMPLETE` at the end.
  - v1: report "complete" at once (skip the movie).

### 4.4 Browser host model (decision with a gate, in Phase 5)
**Default: main thread + stack switching.**
- The recompiled game runs on the page's main thread.
- At the few points where Windows would block, the HLE suspends the wasm stack and resumes it later:
  - the frame limiter: resume on the next `requestAnimationFrame` or a precise timer;
  - `Sleep` / `WaitForSingleObject`: switch to another cooperative thread;
  - `ReadFile` on a cache miss: await an OPFS read;
  - `MapViewOfFile` for a BGM entry (§2.3): await an OPFS read of the whole window.
- Stack switching uses **JSPI** where supported and **Binaryen Asyncify** elsewhere. caniuse (read 2026-11-22) lists JSPI from Chrome/Edge 137, Firefox 153 and Safari 27 (macOS and iOS), so Asyncify is only needed for older Safari. The page does not say whether any of these need a flag **[A]** ([caniuse](https://caniuse.com/wf-wasm-jspi), [V8 blog](https://v8.dev/blog/jspi)).
- All five threads become cooperative fibers on the one GL/audio thread. This is deterministic, avoids multithreaded WebGL, and needs no `SharedArrayBuffer`, so no COOP/COEP headers.

**Fallback (if Asyncify cost or the frame pacing is unacceptable):** run the game in a dedicated Worker.
- Use `PROXY_TO_PTHREAD` with OPFS synchronous access handles, so file reads stay blocking.
- Render to an OffscreenCanvas and hand frames to the page with `transferToImageBitmap()`.
- Input and audio go through `SharedArrayBuffer` ring buffers. This requires cross-origin isolation headers.

**Gate:** whichever model gives stable 60 fps with ≤ 1 frame of added input-to-photon latency (measured with a 240 fps camera or the browser's frame timing) on Chrome, Firefox and Safari.

---

## 5. Phases, deliverables and acceptance tests

Effort figures are rough, for one experienced engineer **[A]**.

### Phase 0: Reference, oracle and spike (1–2 weeks)
- **Reference install:**
  - Install base MB + ReACT + English v2.0 under Wine or CrossOver on this Mac, or on a Windows PC.
  - Run with `WINEDEBUG=+file,+ddraw,+d3d,+dsound,+dinput,+reg` to capture the **actual** file, API and state usage.
  - This also answers which `data0x.p` entries are read and what the back-buffer format is.
- **Is the reference usable?** Partly. It runs silently under the Game Porting Toolkit 1.1 Wine (wine-7.7) already installed at `/opt/homebrew/bin/wine64`, with the limits below **[V]**. A full reference with audio and Windows-accurate FPU behaviour still needs CrossOver, another Wine build such as Gcenx's, or a Windows PC.
- **Progress, 2026-11-22: the reference runs [V].** Everything lives in `port-work/` next to this plan:
  - **Install.**
    - A dedicated Wine prefix, `port-work/prefix`; the user's existing `~/.wine` is untouched.
    - Game files from the Appendix A recipe: base game in `C:\Games\MeltyBlood`, ReACT in `C:\Games\MeltyBloodReACT`.
    - `HKLM\…\App Paths\MeltyBlood` `Path` = `C:\Games\MeltyBlood`, set for both 32- and 64-bit views. The game itself then wrote `_Path.dat` = `C:\Games\MeltyBlood\`.
  - **GPTK crash and workaround.**
    - **[V]** Game Porting Toolkit 1.1 asserts in its 32-bit-on-64-bit memory manager (`alloc_pages_vprot`, `virtual.c:1032`) during startup, with every Direct3D renderer setting including `gdi`.
    - **[V]** The failing request is a 30 KB allocation from a thread with no Wine thread ID, made right after the CoreAudio driver started. By then about 1.8 GB of the low address space was taken by memory Wine doesn't own; Wine's own views total 69 MB.
    - **[A]** The cause is therefore probably a native CoreAudio thread.
    - **[V]** Disabling the driver (`WINEDLLOVERRIDES=winecoreaudio.drv=d`) avoids the crash. The game then shows "Sound card not found." and runs silently.
  - **The reference currently has no audio.** That rules out Phase 4 audio comparisons, and also the DirectSound and BGM-mapping traces (`FUN_0041a1a0`, the streaming threads). Both need another Wine build (CrossOver or Gcenx's) or a Windows PC.
  - **Probe DLL** `port-work/tools/mbprobe` (stand-in `dinput8.dll`, built with mingw-w64):
    - auto-confirms the launcher (windowed, 16-bit) and the sound warning;
    - hooks the 3 `FUN_0040f8a0` call sites;
    - logs frame number, time, limiter mode and FPU control word each frame, with optional `.data` hashing. Hashing was tested over 300 frames: it works, but hashing all 6 MB every frame slows the game to about 55 fps with 31 stalls over 20 ms, so the oracle needs targeted ranges;
    - dumps the render target to BMP;
    - exits at a chosen frame.
    `port-work/run_reference.sh` launches it.
  - **Result.**
    - The sound warning comes about 0.4 s after start, then the launcher; frame 1 arrives about 2.6–2.8 s after start.
    - Pacing over frames 300–1,300 averages **59.8 fps** (16,724 ms for 1,000 frames). Most frames are 16–17 ms apart, with isolated stalls (26 ms at frame 663, 75 ms at frame 964 in one run; a run with frame dumps also had one of about 260 ms between frames 900 and 1,200). The stalls probably come at screen transitions or loads **[A]**. They matter for the browser host model (§4.4).
    - Frame 300 is the mirror moon warning screen; frame 1,200 is the title screen ("Final Tuned", Ver. 2.501b). Captures are in `port-work/shots/`.
    - Closing the launcher wrote `app.cfg` (44 bytes) and `cfg.cfg` (406,100 bytes).
  - **Choices the game made from the enumerations (§2.2)**, from the `Debug.txt` of a run that reached "Start Main Loop":
    - device "Wine D3D7 T&L HAL";
    - 16-bit Z-buffer;
    - texture format 16-bit ARGB1555;
    - display RGB555 16-bit;
    - cooperative level `DDSCL_NORMAL` (`0x8`) on its window.
    Under Wine's windowed mode the render target is **640×480, 32-bit XRGB8888**, even with 16-bit color chosen.
  - **FPU.**
    - **[V]** Over 1,300 frames of the warning and title screens (no battle yet), the main thread's control word at every frame boundary was `0x027F` (53-bit precision, round-to-nearest).
    - **[V]** This is a Wine artifact. GPTK's `i386-windows/ddraw.dll` does not apply Direct3D 7's lasting switch to single precision. It wraps each device call instead: it saves the caller's word, uses `0x37F` for the call, and restores the word (seen at `0x697d69a2`). It also has `d3d_device7_fpu_setup_vtbl` / `fpu_preserve_vtbl` and logs "Unhandled flag DDSCL_FPUSETUP, harmless".
    - **[A]** Real Windows therefore most likely runs gameplay at 24-bit. For a Windows-faithful oracle, the probe should force 24-bit precision right after `CreateDevice`.
  - **Scripted input [V].** The probe wraps the game's DirectInput keyboard: `IDirectInput8::CreateDevice` and then the keyboard's `GetDeviceState`, through private vtable copies. It merges keys from a frame-indexed script (`MBPROBE_INPUT`; actions `press`/`down`/`up`/`dump`/`exit`, absolute or `+N` frames) on top of the real keyboard. Scripts in `port-work/scripts/` drove the game unattended through:
    - title → main menu → VS Mode → the replay browser ("SELECT LOAD SLOT", page 0/0: no replays exist yet);
    - back out → VS COM → character select;
    - a live match (Arcueid vs Ciel; the game's own counter showed 60 FPS).
    Screenshots are in `port-work/shots/title_probe/` and `menu_explore/`. With the Wine window in the background, the real keyboard read never failed in these runs. If it does, the probe still delivers the scripted keys.
  - **Replays recorded and saved by script [V].**
    - The probe's script language gained `waitfor ADDR VALUE [max]`, which pauses until a byte in game memory matches.
    - `tools/gen_match_script.py --save` builds a VS COM match: Arcueid vs the CPU's pick on Church, seeded pseudo-random P1 inputs. It then waits for the win screen (scene byte `0x7cae0c` = 5) and chooses SAVE REPLAY → slot VS00.
    - Result: `vs00_0.rpd` + `vs00_1.rpd` (a 2–0 CPU win, Arcueid vs Sion). Archived with the recording logs in `port-work/replays/vs00_seed1/`.
    - The `replay` folder had to be created by hand (§2.6).
  - **Determinism pre-check on that replay [V].** `tools/play_twice.sh` plays slot VS00 twice through the replay browser with per-frame hashing during playback (`MBPROBE_HASH=2`), then compares with `tools/compare_hashes.py`.
    - **Whole-`.data` hashes never match between runs.** 7 of 24 256 KB chunks differ on every frame. This is probably volatile state **[A]**: the on-screen FPS counter reads 61 vs 49 in two screenshots of the same replay moment, which otherwise differ only by one frame of camera scroll and animation. But those chunks also hold things that matter, e.g. #12 contains the per-player input buffer `0x78e058` and #23 contains `0xa4614c`, so "volatile" is not proven.
    - **Frame numbers don't line up either.** Playback reached the match 1 frame apart in one pair of runs and 35 frames apart in another, and the gap changes again at later loading pauses (one run ended 24 frames later).
    - **What does match:** hashing the player structures (`0x7bfeec` + i×`0x29c0`, 4 slots, layout inferred from the code **[A]**) and comparing the **sequences of distinct states**. Repeated frames from pauses collapse away, and **the two playbacks give identical sequences: 6,017 distinct P1+P2 states, bit-exact, in order**. P1 alone (6,016 states) and P2 alone (5,958) also match. Slots 3–4 never differ between the runs and add no states in this 1v1 match.
    - Screenshots agree at the same replay moment: same score, health and Magic Circuit (227.2% / 215.8%), replay timer 0'47"58 vs 0'47"56 (one frame apart).
    - Against the recorded match, only the outcome was compared. Playback ends with Sion K.O.ing Arcueid in round 2, and the recording's win screen names Sion the winner.
    - **Limits:**
      - Two playbacks were compared with each other, not with the recording, which wasn't hashed. A desync that happens identically in both playbacks would pass. *(Addressed for replays #2 and #3 below.)*
      - Collapsing repeated frames can't detect a state held for a different number of ticks (hitstop, freezes). Keying on the game's own replay tick counter would close that gap.
      - The check has not yet been seen to fail: comparing two *different* replays should diverge immediately. *(Done below: it does.)*
      - One replay, two rounds, one matchup and stage.
      - Wine's 53-bit FPU (§8).
      - Only the player structures are proven. Other gameplay state (projectiles, effects, RNG) is not yet isolated: in chunk #13, 4 KB pages `0x7be000`, `0x7ca000`–`0x7cd000` and others differ on some frames, and whether that is volatile or real is unknown.
  - **Replays #2 and #3, recording vs playback [V].**
    - **Probe additions:**
      - a `scene` column (byte `0x7cae0c`) in `frames.log`;
      - hash mode 3 (hash while recording or playing back);
      - a `dumpmem ADDR LEN` script action.
    - **Tool additions:** `compare_hashes.py --scenes 1` (battle frames only) and `--per-piece`; `diff_mem.py`.
    - **Scene numbers seen:** 3 title, 2 menus, 0 character select, 8 match loading, **1 battle**, 5 win screen.
    - **Menu fix.** Character select needs a third confirmation after the P1 and CPU picks, before stage select. Without it, the stage-select presses land on that screen and the match only starts when a later button press confirms. **Replays #1 and #2 started that way, so their real stage is not the "Church" their scripts' comments name.** The generator is fixed. Replay #3 starts the battle 89–90 frames after the start press.
    - **Replay #2** (slot VS01, Mech-Hisui vs Akiha Tohno, hashed while recording):
      - The two playbacks are identical: **5,228 distinct battle states** of P1+P2.
      - The recording differs from both from the first battle frame, and its battle is 130 frames shorter.
    - **Control:** comparing replay #1's playback with replay #2's recording diverges at the 2nd distinct state, so the check can fail.
    - **Replay #3** (slot VS02, same picks as #2, input seed 3; hashed in 256-byte pieces; P1+P2 memory dumped at battle frames 0, 1 and 120 in both runs):
      - **Byte level:** only **12–40 of 21,376 bytes** differ, all in one field per player (`+0x2b6`–`+0x2df`).
      - **Piece level** (battle frames): **74 of 84 pieces have identical state sequences.**
        - The two pieces holding that field (#2, #44) never match.
        - Seven pieces diverge together at the round-1 end (recording frame 4,380 = playback 4,080, the same 300-frame offset as the battle start). After that, **100 % of the recording's states still occur in the playback, almost all in order** (e.g. 1,892 of 1,892): playback inserts about 95 extra frames around the round transition, then lines up again.
        - Pieces #1 (P1 `+0x100`) and #43 (P2 `+0x140`) match 99 % and 96 % of their states (explained by replay #4 below).
    - **Replay #4** (slot VS03, input seed 4; P1+P2 dumped every 10 battle frames to frame 2,400 in both the recording and its playback, 242 dump pairs; tools: `gen_match_script.py --dump-every/--emit-playback`, `analyze_dumps.py`):
      - **The differing field is not pointers** (my first reading of replay #3 was wrong). It is a list of 16-bit `(ID, value)` pairs. The value halves are identical in both runs; every differing ID is shifted by **one constant per player and group**: P1 `0x63b` and `0x1cc`, P2 `0x1cc`. That looks like small runtime-allocated IDs (resource or cache slots) handed out in a different order. The recording loads the match through character select, the playback through the replay browser **[A: meaning]**.
      - **Pieces #1/#43 explained:** P1 `+0x1b2` sometimes holds **the opponent's ID** (`0x0992→0x0b5e`, P2's ID with P2's `0x1cc` shift), and P2 `+0x1b2` is the mirror case. Piece #1 first differs at battle frame 432 and piece #43 at 361, which is exactly when such a reference appears.
      - **Everything else is identical.** Over round 1 (224 aligned dump pairs, about 2,230 battle frames), only **23 16-bit fields ever differ, all with a single constant shift**: P1/P2 `+0x2b6`–`+0x2de` and P1 `+0x1b2`. The rest of the 21,376 bytes match at every sampled frame. Piece #0 matches **frame for frame** at a fixed 270-frame offset up to battle frame 2,227, the round-1 end.
      - From dump #224 on, many fields differ with varying deltas. That is the round-transition shift: same-index dumps no longer show the same moment.
      - **Conclusion:** within round 1, playback reproduces the recorded match's P1/P2 state byte for byte, apart from allocated IDs. Across the round transition the playback inserts frames, then (per replay #3) repeats every recorded state in order.
      - **ID mask:** `MBPROBE_HASH_MASK=0x7c009e:2,0x7c01a2:0x2a,0x7c2a5e:2,0x7c2b62:0x2a` (P1/P2 `+0x1b2` and `+0x2b6`–`+0x2df`), zeroed in a copy before hashing.
    - **Frame-for-frame verification, whole matches [V].** New comparator: `compare_hashes.py --segments`. It finds stretches where two runs match frame for frame at some offset, re-syncing after inserted or dropped frames, and lists the unmatched frames.
      - **Replay #5** (slot VS04; whole P1/P2 structures hashed per frame with the ID mask): **4,533 of 4,534 battle frames (99.98 %) match the recording frame for frame**, in 4 segments. One unmatched frame, at the round change. Playback inserts frames at fixed points: 2 after round 1's first 44 frames, 97 at the round change, 1 after round 2's first 44 frames.
      - **Replay #3** (80 of 84 256-byte pieces, leaving out the 4 that hold IDs): **4,471 of 4,472 frames (99.98 %)** in 2 segments, offset 300 then 205 (95 frames inserted at the round change). One unmatched frame, at the round change.
      - **Control:** replay #2 against replay #5 matches 0 frames.
    - **Earlier verdicts corrected by this:**
      - The distinct-state comparison (`--states`) reported "no recovery after the round change" on replay #5 only because one recorded transition state is missing from the playback, and its strict in-step walk stalls on that.
      - Collapsing repeats also can't see hold durations. `--segments` checks every frame, so that blind spot is gone.
    - **Conclusion [V, under GPTK Wine, 2 matches of the same matchup]:** a replay's playback reproduces the recorded match **frame for frame** in the player structures, apart from allocated-ID fields and a few frames the playback inserts at round intros and round changes.
    - **Consequences for the oracle (Phase 6):**
      - hash the player structures with the ID mask, or translate the IDs, instead of hashing them raw;
      - compare with `--segments`: inserted frames at intros and round changes are expected, unmatched frames elsewhere are failures;
      - other structures may hold the same kind of IDs; check each new state range the same way (paired dumps, constant-shift test).
  - **Progress, 2026-11-23: oracle brought to the acceptance bar [V].** Full record, tables and evidence: `port-work/PROGRESS-oracle.md` and `port-work/tools/stateset/README.md`.
    - **Replays:** 13 archived. 11 (#3–#13) reproduce their recording frame for frame in the verified state, three of them over 3 rounds, with VS HUMAN matches, 12 characters and 9 stages. #1 cannot be checked (its recording was not hashed) and #2 fails (hashed before the ID masks existed).
    - **State set v6:** 19 regions, about 1.33 MB: all 4 actor slots, 1,000 EFFECT and 5,000 EFFECT2 objects, the RNG, a per-actor history, the sound-request table and ten blocks of battle globals, with masks for allocated IDs, volatile fields and mode-dependent fields. The probe reads it through `MBPROBE_STATESET`.
    - **Corrections to the notes above:** the actor slots start at `0x7bfee8`, not `0x7bfeec`. The RNG is the CRT `rand()` state at `0x487714`, reseeded from the replay header at each round start. The pages that differed between runs around `0x699000`–`0x6ac000` are draw lists (render output), and `0x7be000` and `0x7ca000`–`0x7cd000` are real state.
    - **FPU precision changes gameplay** (§8): 53-bit replays desync at 24-bit after 286–1,040 battle frames, and the two replays recorded at 24-bit play back at 24-bit and desync at 53-bit. A probe option now forces 24-bit on the main thread. Windows' real mode has still not been measured.
    - **Inserted frames explained:** the round-intro fade advances by wall-clock time, which gives the 1–2 frames, and the post-KO countdown is skipped by any live key press, which happens while recording but not during playback and gives the ~95–180 frames. Two playbacks of one replay differ only at intro fades.
    - **Limiter caveat for §2.1:** when `FUN_004438e0` returns 0 the main loop skips both the limiter and the render, so per-frame hashing at the limiter misses ticks if the game-speed setting is non-zero.
    - **Audio:** nothing was installed. Options are a newer Wine build with the new WoW64 mode, CrossOver, a newer Game Porting Toolkit, a stand-in `dsound.dll` in the probe that captures PCM, or a Windows PC.
    - **Limits:** v6 itself has not been run end to end, and the archived logs use the hash version of their time. The state set covers `.data`, not the heap. The 24-bit set is two replays.
  - **Still to do in Phase 0:**
    - decide the target FPU precision; one run on a Windows PC would settle what the original does;
    - re-run the playbacks of #8–#13 with the current state set (v7 since the Phase 3 replay fix) for a uniform reference set;
    - audio in the reference (needs the user's go-ahead for any download);
    - joystick injection, if any replay or test needs a pad;
    - the Boxedwine spike.
- **Replay oracle:**
  - Collect `.rpd` replays (record some covering every character and stage, plus any shipped ones).
  - Build a Frida or debugger hook at `FUN_0040f8a0` entry that logs a per-frame hash of game-state memory: character structs in `.data`. The exact ranges are identified with Ghidra during this phase. *(Done with the probe DLL instead of Frida; the player structures are the first verified state set, see Progress above.)*
  - **Determinism pre-check:** play each replay **twice** on the reference and require identical hash streams. Exclude volatile fields (timers, pointers) until they match. Only then use the hashes as the Phase 6 gate. *(Progress: "identical" has to mean identical sequences of distinct states, because loading pauses shift frame numbers between runs.)*
- **Boxedwine spike (time-boxed 2 days).** Gate: if it reaches correct rendering at a stable 60 fps on Chrome on an M-series Mac, reconsider shipping that. Otherwise proceed.
- **Accept:**
  - a reference trace;
  - ≥ 10 replays with per-frame hash logs;
  - spike result written up.

### Phase 1: Asset import and virtual filesystem (1 week)
- **Prep script (local):** ISO/7z → files, done with `bsdtar`/`7zz` (recipe in Appendix A).
- **Import page:** a folder picker (`showDirectoryPicker` or `<input webkitdirectory>`) copies files into OPFS, verifies them against the size/hash manifest in §1.2, and shows storage use.
- Include a `.p` table lister (Appendix B) for diagnostics.
- **Accept:** all files present in OPFS; an archive self-check (table sum = file size) passes for every `.p`.
- **Progress, 2026-11-23: built and tested [V].** Everything is in `web/`; usage and the module interface are in `web/README.md`, measurements and limits in `web/PROGRESS.md`.
  - **What exists:** the import page (folder picker, `webkitdirectory` and drag-and-drop paths, a Worker copying with synchronous access handles, resume, cancel, quota errors), a manifest of all 16 files with sizes and SHA-256, the `.p` self-check, the file-access module for the wasm host (case-insensitive Windows paths, block cache, a writable user area with zip export and import), and `web/tools/extract.sh` (Appendix A with checks).
  - **Verified:** 39 Node tests and 20 browser tests pass in Chrome 157, Firefox 160 and Safari 27. The real 2 GB import ran in automated Chromium in 13.6 s (144 MiB/s) with every hash and table check passing.
  - **Not verified:** folder pickers and drag-and-drop operated by a person; the real 2 GB import in Firefox and Safari; persistence being granted.
  - **Corrections:** the import set is 16 files and 2,053,257,367 bytes (§1.2's total leaves out `mbr.exe`). All 14 archives are packed back to back in table order, which the self-check now requires. The 1 MB block cache (§4.3) only helps the main-thread host; with synchronous access handles raw reads take 1.5–14 µs. Creating an OPFS file is always asynchronous, so the user area is kept in memory and written behind, and a host that never yields must flush at frame boundaries. Firefox and Safari give only exclusive synchronous handles, so a second tab cannot open the archives while a Worker-hosted game runs (§4.4). `navigator.storage.persist()` answered `false` or prompted, so plan for the data being evictable (§8).

### Phase 2: Recompiler (4–8 weeks, the main effort)
- PE loader, discovery, lifter, dispatch table, x87/FPU model, CRT shortcuts, override table.
- Build the **native macOS** target first, with HLE stubs that log and return success.
- **Accept:**
  - 100 % of reachable code lifted;
  - zero unknown-target traps in a scripted run: boot → title → menus → versus → a round → replay browser;
  - the boot log matches the Wine trace up to the first DirectDraw call.
- **Progress, 2026-11-22: first milestone, native start-up to `DirectDrawCreateEx`.** Source in `recompiler/`, with a README covering design, usage and numbers. Generated C and run output stay in the ignored `recompiler/out/`.
  - **Tooling:**
    - Python generator using iced-x86;
    - C runtime and HLE layer, built with clang at -O1 for generated code;
    - `tools/compare_trace.py` for the Wine comparison.
    - The generator output is byte-identical across runs **[V]**.
  - **Discovery [V]** (numbers in `out/gen/report.txt`):
    - 1,213 functions; instruction bytes cover **94.11 % of `.text`**, against Ghidra's 90.1 %. Ghidra's function starts are an optional extra seed: without them discovery finds 1,194 functions and 93.93 %.
    - Of the uncovered 27.5 KB: 7.3 KB alignment padding, 8.8 KB in-code jump-table dwords and index bytes, 11.4 KB other.
    - The largest "other" runs are a ~6 KB block at `0x45db10`–`0x45f5xx` that decodes as garbage and is referenced only from data, so it is data **[A]**, and ~3 KB of CRT x87 helpers around `0x470627` that nothing references.
    - Seeds:
      - the 30 immediate code pointers of §2.5 reconcile: 29 are pushed or stored in code reached from the entry point and Ghidra's starts, and the 30th (`0x453970`, pushed at `0x453960`) is in a function found only through the `.data` pointer at `0x476004`;
      - 42 functions come from code pointers in `.rdata`/`.data` (tables only, or 16-byte-aligned singletons with a clean decode). They include a table of 16 at `0x473e20` into `0x462680`–`0x463770`, a region Ghidra had not made into functions.
    - 178 jump tables. 26 have no `cmp`/`and` bound and are sized by scanning the code-pointer run: 24 in MSVC's `memcpy`/`memmove` (offset and negative indices), plus `0x4143bf` and `0x457035`. Indirect jumps switch on the target address read at run time, so a wrong bound shows up as a trap, never as a wrong jump.
  - **Lifting [V]:**
    - All 1,213 functions are lifted. One instruction is refused: `out 0x12, eax` at `0x463500`, in `0x4634d0` (reached only through the `0x473e20` table).
    - Its bytes `E7 12 A6 00 00` follow three `push`es where a `call` (`E8`) would fit. It is probably a corrupted call in code that never runs **[A]**; it traps if reached.
    - No SSE/MMX/cmov in the lifted code; the 5.9 % of `.text` that is not decoded is not covered by this. The instruction mix is integer, x87 (including `fsin/fcos/fptan/fpatan/fyl2x/f2xm1/fscale/fnsave/frstor`), string ops, `cpuid`, `rdtsc`.
  - **Model decisions (plan §4.1 refined):**
    - Registers live in C locals within a function and are synced to a global context around calls.
    - Flags are C locals, computed only where a liveness pass finds them live. A `jcc`/`setcc` right after its setter becomes a direct comparison.
    - `call` pushes the real return address, and every return is checked against it.
    - Indirect targets dispatch through a sorted function table plus HLE thunk addresses.
    - New finding **[V]**: flags must sometimes cross a call. The CRT function `0x46bc95` returns its result in ZF, and `0x4692dc` branches on it right after the call. The lifter detects this and hands the flags back through the context.
  - **x87 [A]:**
    - Doubles with precision-control rounding (24-bit rounds to `float`) and rounding control in `fist`/`frndint`.
    - 64-bit precision mode is approximated by doubles: neither arm64 nor wasm has an 80-bit `long double`.
    - Built with `-ffp-contract=off`, because arm64 clang would otherwise fuse multiply-adds, which x87 never does.
    - Start-up control word `0x027F`, as the Wine reference showed.
    - No floating-point result has been compared with the reference yet.
  - **Run [V]:** `make run` executes 120 distinct guest functions and 254 HLE calls (235 API calls, 19 COM method calls) from the PE entry point to the first `DirectDrawCreateEx`. There are no unknown-target traps, no unimplemented imports, and every return-address check passes. `Debug.txt` is byte-identical to the reference's up to that point, apart from the timestamp.
  - **Plan corrections [V]:**
    - The first `DirectDrawCreateEx` is not an import call. It is called through `GetProcAddress("DirectDrawCreateEx")` at `0x41837b`, by the DirectX version probe the launcher dialog runs during `WM_INITDIALOG`. So the launcher (§2.7) is already up when DirectDraw is first touched.
    - That probe also calls `DirectDrawCreate` (v1), QIs `IDirectDraw2` and `IDirectDrawSurface3/4`, creates a primary surface, and creates DirectMusic through `CoCreateInstance`. The HLE must therefore answer these older interfaces too, not only the DirectDraw 7 set in §2.2.
    - The three import-table `DirectDrawCreateEx` sites (`FUN_00411810`, `FUN_00412ab0`, `FUN_00412cd0`) were not reached in this span.
    - With `_Path.dat` present, no registry call happens before this point (§2.7).
  - **Comparison with Wine [V]** (`+relay` trace of the reference start-up, calls whose return address is in the exe, up to the first `DirectDrawCreateEx`):
    - Wine has 389 such calls and messages to `0x45d380`. The recompiled run has 254: 235 API calls and 19 window/dialog-procedure calls.
    - **249 align by name, with `HeapAlloc` also matched by size, and all 231 aligned API calls come from the same call sites.** Every value difference in the aligned calls falls into one of the classes below. The comparator prints any it cannot class, and there are none.
    - Present in Wine only:
      - 113 `HeapAlloc`s copying the real environment into the CRT's `environ`; the HLE environment has 3 variables. The environment block's own allocation differs in size (`0x1330` vs `0x50`); every other allocation size matches in order;
      - two `CompareStringW` and four `MultiByteToWideChar` in the CRT's time-zone set-up; the HLE reports UTC with empty zone names;
      - Wine's IME messages and its macOS-driver resize messages during the first `PeekMessageA`.
    - Present in the recompiled run only: `DirectInput8Create`, `MessageBoxA` and `DialogBoxParamA`, which go to the probe DLL under Wine and so have no exe `ret=` in the trace; and the dialog-procedure call itself.
    - Value differences in aligned calls:
      - heap addresses and the heap handle;
      - file handles (Wine had other handles open);
      - `GetProcAddress` results (Wine's DLL addresses vs HLE thunks);
      - the environment block;
      - stack pointers passed from inside window and dialog callbacks: Wine's `CreateWindowExA` and modal dialog use 0.6–3.7 KB more stack than the HLE does.
    - Stack buffers before any callback are at the same addresses, because the HLE starts ESP at `0x0012FF00`.
  - **Memory layout differs from §4.2 [V]:**
    - The guest stack sits at `0x30000`–`0x130000` so stack pointers compare with Wine.
    - Guest-visible HLE data and thunks take `0x140000`–`0x400000`.
    - So the region below `0x400000` is guest-visible, not free for host data. The wasm build will need Emscripten's static data and stack moved elsewhere **[A]**.
  - **Not done yet:**
    - anything after `DirectDrawCreateEx` (Phase 3 HLE);
    - threads: `CreateThread` is logged and not run, and none is created in this span;
    - instruction-level differential tests;
    - the wasm build;
    - the scripted-run and 100 %-reachable acceptance criteria above.
- **Progress, 2026-11-23: lifter differential tests [V].** Suite in `recompiler/tests/` (`make -C recompiler/tests`); full record in `recompiler/PROGRESS-lifter-tests.md`.
  - **Oracle:** a 32-bit test program run under the installed Wine, so the snippets execute as real x86 through Rosetta 2, including 80-bit x87. It was validated against hand-derived answers before use.
  - **Result:** 11,621 snippets and 326,855 inputs, 0 failures. 338 of the 341 operand forms in the lifted code are tested; `cpuid`, `rdtsc` and `out` are not. The integer side is exact, including all 273 fused-condition kinds the game uses. 7,762 inputs fall in documented x87 deviation classes.
  - **Two lifter bugs fixed, both x87:** precision control was wrongly applied to transcendental results (it applies to add, subtract, multiply, divide and square root only), and `f2xm1` lost accuracy for small arguments.
  - **Corrections to the note above:** the CRT sets 53-bit precision at start-up, and 64-bit precision is selected only on the FDIV-bug path, so the 64-bit approximation does not affect this game. What does matter is that values wider than a double (transcendental results, `fldpi`, 80-bit CRT constants) never exist in the lifted registers. `fptan` also occurs (1 site, `0x40d300`).
  - **Measured exposure:** no m32 difference in 262,144 samples per transcendental instruction, and 0 differences in 1,310,720 evaluations of the game's 9 `fsin`→`_ftol` sites with its own constants. 24-bit precision is reproduced by double rounding, which can differ by about 2⁻²⁹ per operation when an operand has more than 24 significant bits; exact 24-bit arithmetic needs a lifter change and is only worth it if 24-bit becomes the target.
- **Progress, 2026-11-23: merged build [V].** With the graphics and lifter branches merged, `make gen build` succeeds on `main`, `make title` gives the same pixel results as before the merge, and the native record → native playback test still diverged after 147 battle frames. So the two x87 fixes did not explain the replay divergence, which was then found and fixed (Phase 3 note below).
  - **A third lifter bug, found by that work and fixed:** a function that pulls in code below its entry (for example `0x453950: mov ecx, 0xa4cb90; jmp 0x41a890`) was emitted in address order and started at the lowest block, skipping the entry's own instructions. Six functions were affected: the constructor and destructor wrappers of the global object at `0xa4cb90`, and four CRT functions. The object was never constructed. The lifter now jumps to the entry first, with a regression test in `recompiler/tests/`.

### Phase 3: Graphics HLE (2–4 weeks)
- DDraw surfaces, texture formats, `Lock/Unlock`, the D3D7 subset from §2.2, present, GDI `TextOutA` on surfaces.
- **Accept:** screenshot diff against the reference at the title, character select, VS screen, an in-battle frame and story text. Mean per-pixel ΔE below a threshold, with no missing sprites or wrong blends.
- **Progress, 2026-11-23: the native build runs the game [V].** Source in `recompiler/runtime/`; full record in `recompiler/PROGRESS-graphics.md`, usage in `recompiler/README.md`.
  - **What exists:** DirectDraw 1/2/7 and Direct3D 7 on an OpenGL renderer kept to GLES 3.0 / WebGL2 features (one shader), an SDL2 window, the `FUN_0040f8a0` override (frame counter, scripts, dumps, hashing, pacing, present), guest threads as cooperative fibers, and a virtual guest clock for unpaced runs. `MBR_EPOCH` pins the wall clock, because the game seeds its RNG from the date.
  - **Verified:** the run reaches the title with 62,427 HLE calls and no traps or unimplemented slots. Frames 60, 180, 300, 600 and 900 are pixel-identical to the reference, and frame 1,200 differs in 2 of 307,200 pixels by one level. The reference's own input scripts run unchanged through menus, the replay browser, character select, a full VS COM match, the win screen and SAVE REPLAY (697 of 1,213 functions entered). Paced it holds 60.00 fps; unpaced about 680 fps. Two runs with the same `MBR_EPOCH` and a fresh overlay give identical `frames.log` files.
  - **The first fidelity bug, found and fixed (2026-11-23) [V].** Before the fix, a reference-recorded replay played back frame for frame for 166 battle frames and then diverged, and a match recorded and played back natively diverged after 147.
    - **Cause:** no gameplay value differed. Each actor holds 11 heap pointers into its character data at `+0x2b8..+0x2e3` (these are the fields the Phase 0 notes took for 16-bit "(ID, value)" pairs). Windows and Wine give every heap block of about 0x7F000 bytes or more its own 64 KB-aligned region and return base + 0x20, so the low half of such a pointer is the same in every run. The HLE heap packed large blocks at 8-byte granularity, so the low halves depended on allocation history, which differs between a recording and a playback. The HLE now places large blocks the Windows way; the 0x7F000 threshold is recalled, not measured **[A]**.
    - **Result, repeated independently on the merged build:** native recording against native playback matches 4,444 of 4,445 battle frames in the player structures (the unmatched frame is at the round change), and native playback of the reference-recorded replay VS04 matches the reference playback on 4,634 of 4,634.
    - **Also reported by that session, not repeated:** replay #8 (VS HUMAN, 3 rounds) played natively matches the reference playback on 11,420 of 11,421 battle frames on every piece but four, and a second seed matches 4,301 of 4,381, its unmatched block being the KO countdown that the script's own inputs skip.
    - **State set v7** adds masks for the archive-context handles and table pointers and the CPU-clock text, which differ between the reference's own runs. Archived reference logs are v3–v6 and have not been regenerated.
    - **Still untested natively:** replays other than VS04 and #8, and the two 24-bit replays, because the native build has no option to switch the FPU to 24-bit yet.
  - **Not verified:** no battle frame has been compared pixel for pixel, because no reference battle screenshot shares a seed with a native run. Native character select runs 24 frames behind the reference at one point and the loading screen is 24 frames shorter; the cause is not established.
  - **Not done:** DirectSound (the BGM threads never start), fullscreen, GDI text on surfaces, the Emscripten build, and live keyboard input (wired, not exercised).

### Phase 4: Audio and input HLE (2 weeks)
- DSound mixing and streaming with notifications; WAV playback; volume and pan.
- DInput8 keyboard and joystick; remapping.
- **Accept:**
  - BGM loops without gaps for 30 minutes;
  - every sound-effect channel plays;
  - inputs read correctly in Training mode, including simultaneous presses.
- **Progress, 2026-11-24: sound works in the native and browser builds [V]; nobody had listened to it when this was written.** Source in `recompiler/runtime/hle_dsound.c` and `web/lib/audio*.js`; record in `recompiler/PROGRESS-audio.md`, usage in `recompiler/README.md` ("Sound").
  - **What exists:** a DirectSound replacement with a mixer that runs on the guest clock, the BGM streamer and fade threads as fibers, file views for the MP3 stream, SDL output natively, an AudioWorklet in the browser that only plays what the wasm mixed, and capture and checking tools (`tools/sound_check.py`, `tests/audio/`).
  - **Verified by that session:** the game's own MP3 decoder, lifted, is byte-identical to the same code on real x86 and matches an independent decoder within 2 LSB; every effect starts on the frame that requests it; 30 minutes of looping BGM on the virtual clock has no gap, and a real-time 30-minute run had one 0.14 s dropout caused by a parallel rebuild; the capture of a sound-on match is byte-identical between native, Chrome and Firefox.
  - **Repeated independently on merged `main`, headless Chrome, JSPI build:** with sound off, the title frames, the scripted match (7,672 of 7,672 frames) and the VS04 replay (4,634 of 4,634 against the reference playback) are unchanged; with sound on, the scripted match is identical to native on 8,785 of 8,785 frames and the audio capture is byte-identical (25,915,852 bytes).
  - **Fidelity finding:** sound changes the game's state through timing, not through its own code. The VS screen lasts 27 frames without sound and 403 with it, because it waits for its jingle, and that screen calls `rand()` every frame, so a live match draws a different seed. No sound code calls `rand()`. Replays are unaffected in both directions, because playback reseeds from the file. Live sound-on runs therefore cannot be compared frame for frame with the silent reference; those comparisons stay at sound off.
  - **Corrections to §2.3 and §2.5:** the effects use no methods beyond the BGM buffer's plus `GetStatus`; no pan, frequency or 3D is used. The WAV-mode streamer `0x419900` never runs. `0x453e60` is the BGM fade-out thread, not a loader, and `0x41b3c0` streams BGM only. The BGM is raw MPEG-1 Layer III.
  - **Not done:** Safari was not run. Scripts that wait for voices (opcode 0x21) and the ending sequence that waits for its music were not reached. The input half of this phase (gamepads, remapping, the Training-mode check) has not been started.

### Phase 5: Browser host (2–3 weeks)
- Emscripten build, JSPI/Asyncify yield points, fibers, OPFS block cache, AudioWorklet, canvas scaling and fullscreen, focus handling.
- Decide the host model with the gate in §4.4.
- **Accept:** 60.0 fps ± 0.1 over 10 minutes of battle on Chrome, Firefox and Safari; no audio underruns; cold start ≤ 5 s after import.
- **Progress, 2026-11-24: the game runs in the browser [V]; the acceptance measurements are not done.** Source in `recompiler/runtime/` and `web/`; record in `recompiler/PROGRESS-wasm.md`, usage in `recompiler/README.md` ("WebAssembly build").
  - **What exists:** an Emscripten build of the same generated C and runtime in two modes (JSPI, and Asyncify for browsers without JSPI), a browser host on Emscripten's own HTML5/WebGL API (no SDL), a file backend on `web/lib/vfs.js`, and the game page `web/play.html`. Emscripten 7.0.1 is installed through Homebrew.
  - **Decisions taken:** guest addresses map straight onto wasm memory, with Emscripten's data moved above the guest space (`-sGLOBAL_BASE`) and the TEB/PEB moved down to `0x13E000` in both builds. The game runs on the main thread with stack switching and asynchronous reads (the §4.4 default); a match awaits 77–85 reads for a fraction of a second in total, so the Worker fallback was not needed. The page wraps the JSPI imports itself, independent of the Emscripten version.
  - **Verified, repeated independently in headless Chrome with the JSPI build:** start-up to the title with no traps and the native call count; six title frames pixel-identical to native; a scripted VS COM match identical to native on 7,672 of 7,672 frames with the full state set; the reference-recorded replay VS04 matching the reference playback on 4,634 of 4,634 battle frames.
  - **Reported by that session, not repeated:** the same results in Firefox 160 and Safari 27, and for the Asyncify build.
  - **Not done:** paced frame rate and frame-time stability, cold start after import, input latency, a 10-minute run, displays other than 60 Hz, browsers without JSPI, and a match played by a person. No sound or gamepad.
  - **Findings:** a copy that has never run starts in full-screen mode, which is not implemented, so the HLE now picks windowed when there is no `app.cfg`. The game divides by a clock difference at start-up, which the browser's coarse timer can make zero, so the browser clock never repeats a value. Memory touched in a match is about 140 MiB (§4.2 guessed 256–512 MB) inside 832 MiB of address space.

### Phase 6: Fidelity verification (2–4 weeks, overlaps Phase 5)
- Play every oracle `.rpd` in the port and diff the per-frame state hashes against the reference.
- **Accept:**
  - **100 % of replays bit-identical**: the port's game state matches the reference's **frame for frame within each segment**, as `compare_hashes.py --segments` reports it. State means the player structures with allocated-ID fields masked, plus whatever else Phase 0 proves to be gameplay state. Unmatched frames are allowed only at the pauses where even two reference runs differ (round intros, round changes, loading);
  - every character selectable;
  - arcade and story modes completable.
  Any mismatch is a bug, most likely in x87 or flags.

### Phase 7: Product polish (2+ weeks)
- HTML settings replacing the launcher dialogs.
- Gamepad mapping UI.
- Save, replay and config export/import.
- Optional opening movie (transcoded) and English readme pages.
- Integer scaling and filters; PWA offline install; a "clear data" control.

### Later / optional
- **Netplay.** ReACT has none. It could be added with WebRTC + delay-based or rollback netcode, using replay determinism.
- **Act Cadenza Ver.B.** Same engine family, folder `3`. The recompiler and HLE should carry over with a new override table **[A]**.

**Total ≈ 16–26 weeks** for a solid single-engineer port. A first playable build (Phases 0–5 with rough edges) is realistic in about 10–14 weeks **[A]**.

---

## 6. Key addresses (English v2.0 exe)
| Address | What | Evidence |
|---|---|---|
| `FUN_00446040` | Main loop; calls the limiter | xref, pseudocode **[V]** |
| `FUN_0040f8a0` (to `0x40fd55`) | Present + 60 Hz limiter (QPC/timeGetTime + message pump, Flip/Blt) | **[V]** |
| `FUN_0040bdb0`; also `0x40cfe2`, `0x40d0dc` | Batched `DrawIndexedPrimitive` (5 sites), FVF 0x2C4, VB `0x55F070` | **[V]** |
| `DAT_00642fb0` / `DAT_00647dcc` / `DAT_00648378` | IDirect3DDevice7 / IDirectDraw7 / primary surface (first slot of the surface table) | vtable-slot usage **[V]** |
| `DAT_0055e97c` | IDirect3D7 (from `QueryInterface` at `0x408b01`) | IID bytes at `0x473548` **[V]** |
| `0x412a40`, `0x40a300`, `0x40a290`, `0x40a460` | Callbacks: EnumDisplayModes, EnumDevices, EnumZBufferFormats, EnumTextureFormats | pushed at the call sites **[V]** |
| `0x45d380` | Window procedure | stored at `0x45d264` before `RegisterClassA` **[V]** |
| `FUN_0042d820` | `.p` archive open (table decode, `map` flag) | pseudocode **[V]** |
| `FUN_0041a1a0` | `MapViewOfFile` window over one BGM entry of a `.p` archive; caller `0x453cb2` | **[V]** |
| `FUN_004194c0`→`0x419900`, `FUN_0041ac20`→`0x41b3c0` | BGM streaming threads | **[V]** |
| `FUN_00406910`→`0x4039e0`, `FUN_004151d0`→`0x414cf0`, `FUN_00453f20`→`0x453e60` | Asset-loader threads | **[V]** |
| `FUN_00418470`, `FUN_004011e0` | DirectInput8 setup | **[V]** |
| `DAT_006939fc`, `0x4184e0` | IDirectInput8; gamepad `EnumDevices` callback | **[V]** |
| `FUN_00418c30` | DirectShow FilterGraph (movie) | CLSID/IID bytes at `0x475028`/`0x474fb8` **[V]** |
| `FUN_00445ba0` | Registry lookup of the base-game path | **[V]** |
| `FUN_0045d0f0` | Launcher `DialogBoxParamA` | **[V]** |
| `0x4687bb` | CRT `sprintf` (used by loaders) | call pattern **[A]** |

---

## 7. Decoded Direct3D 7 state usage
| State | Values seen | WebGL2 mapping |
|---|---|---|
| SRCBLEND (0x13) | SRCALPHA, ZERO, INVDESTCOLOR, BOTHSRCALPHA | `blendFunc` (BOTHSRCALPHA = SRC_ALPHA / ONE_MINUS_SRC_ALPHA) |
| DESTBLEND (0x14) | ONE, ZERO, variable | `blendFunc` |
| ALPHABLENDENABLE (0x1B) | 1 | `enable(BLEND)` |
| ALPHATESTENABLE / ALPHAFUNC / ALPHAREF | 1 / GREATER / 0 | shader `discard` if a ≤ ref |
| ZENABLE / ZWRITEENABLE / ZFUNC | 0/1 / 1 / LESSEQUAL | depth test toggles |
| CULLMODE / SHADEMODE / FILLMODE | NONE / GOURAUD / SOLID | defaults |
| SPECULARENABLE (0x1D) | 1 | shader adds the specular color |
| Stage 0 COLOROP/ALPHAOP | MODULATE(TEXTURE, DIFFUSE) | `tex0 * vColor` |
| Stage 1 COLOROP/ALPHAOP | DISABLE or MODULATE(TEXTURE, CURRENT) | optional `* tex1` using UV set 1 |
| ADDRESS / MAG / MIN filter | CLAMP / POINT or LINEAR | sampler state |

---

## 8. Risks and unknowns
| Risk | Impact | Mitigation |
|---|---|---|
| **x87 precision.** The game's window uses `DDSCL_NORMAL` (`0x8`) only, with no `DDSCL_FPUPRESERVE` **[V: Wine trace]**. On Windows, Direct3D 7 normally switches the creating thread to single (24-bit) precision in that case. Under GPTK Wine the main thread runs at `0x027F` (53-bit) at every frame of the warning and title screens **[V: probe]**. That is because Wine's `ddraw.dll` only switches precision around its own calls and restores the app's word afterwards **[V: disassembly]**. All 31 `fldcw` writes in the exe are in the CRT (`0x468826`–`0x4721e1`; `_ftol` and math helpers save and restore the word), so the game itself doesn't reset it. Real Windows therefore most likely runs gameplay at 24-bit while the Wine reference runs at 53-bit **[A]** | Replay desync if float math feeds gameplay, and the Wine reference could disagree with replays recorded on Windows | Model the full x87 control word in the lifter (precision, plus the rounding changes `_ftol` makes). Settle 24- versus 53-bit by playing original Windows-recorded replays under both settings in Phase 6, or with one run on a Windows PC. **Measured 2026-11-23: precision changes gameplay.** The damage formula `FUN_0044fa50` truncates float products with `_ftol`, and a hit can do one point more damage at 24-bit than at 53-bit. Every 53-bit replay tested desyncs when played at 24-bit and the reverse, so the port must pick one mode, and the target is still undecided |
| Indirect-branch coverage (vtables, callbacks, thread entries Ghidra missed) | Traps at runtime | Seeded discovery; trap-and-log; interpreter fallback for leftover blocks |
| Loader threads may rely on true parallelism (e.g. the main thread spins on a flag without yielding) | Deadlock under cooperative fibers | Treat `Sleep`, `WaitFor*`, `PeekMessage` and the limiter as yield points; if needed, run a loader to completion inside `CreateThread`; Worker fallback |
| Asyncify overhead or size | Frame drops on browsers without JSPI (Safari before 27) | Restrict instrumentation to the call graph that reaches yield points; JSPI where available; Worker fallback |
| HLE enumeration answers (display modes, devices, Z-buffer and texture formats) differ from a real driver | The game picks a path the HLE doesn't implement, or a different pixel format from the reference | Offer what the Phase 0 trace shows being selected; unimplemented slots trap with their name |
| ~1.44 GB of OPFS storage (2.05 GB picked) | Quota prompts or eviction on some browsers | What the game can never read is not stored (§1.2); request `navigator.storage.persist()`; show usage |
| Encoded entry bodies (`.EX3`, `.TXT`) | None for the port (the game decodes them); only matters for tools | Decompile the reader if tools are ever needed |
| Opening movie codec (MPEG-4 via DirectShow); subtitled file location unknown | Missing intro | Skip in v1; transcode to H.264/WebM at import later |
| GPU differences (point sampling, half-texel offsets of D3D7 pixel centers) | Blurry or misaligned sprites | Add +0.5 to the D3D position before converting to GL coordinates (D3D samples pixel *i* at *i*, GL at *i* + 0.5; the opposite sign shifts everything by a pixel). Done 2026-11-23: start-up frames are pixel-identical to the reference |
| Browser input latency | Fighting-game feel | Poll the gamepad at the frame boundary; low-latency canvas (`desynchronized: true`); measure in Phase 5 |

---

## 9. Legal and distribution constraints
- ReACT and its data are commercial (TYPE-MOON / Watanabe Productions). The mirror moon patch readme forbids redistributing or modifying the patch without permission.
- The recompiled wasm is derived from the copyrighted `mbr.exe`.
- **So:**
  - the port is **bring-your-own-files**: the user imports their own ISO/installers or installed folders;
  - recompilation runs locally from the user's own exe;
  - the result is for **personal/private use**;
  - nothing copyrighted is hosted publicly or committed to a public repository;
  - only original runtime/tooling code (recompiler, HLE layer, import page) is shareable.
- This keeps the project a port of the user's own copy, not a re-creation of the game.

---

## Appendix A: Extraction recipe (macOS; `bsdtar` is built in, `7zz` from `brew install sevenzip`)
Set `SRC` to the collection folder and `OUT` to an empty working folder. The script needs about 3.5 GB free. Use `bsdtar` for the ISOs: `7zz` reports a "Headers Error" on `MELTY_BLOOD.ISO`, although it still lists the files. The script was re-run as written on 2026-11-22 and exited 0, producing the sizes in §1.2 **[V]**. Step 2 overwrites the disc `mbr.exe`, so copy it aside first if you want both.
```bash
set -euo pipefail
: "${SRC:?collection folder}" "${OUT:?empty output folder}"
mkdir -p "$OUT/tmp" "$OUT/react" "$OUT/mb"

# 1. ReACT disc: 7z -> ISO -> LHA self-extractor -> files
7zz x "$SRC/2 MELTY BLOOD ReACT Final Tuned/MELTY_BLOOD_REACT.ISO.7z" -o"$OUT/tmp" -y >/dev/null
bsdtar -xf "$OUT/tmp/MELTY_BLOOD_REACT.ISO" -C "$OUT/tmp" "MeltyBlood ReACT SetUP.EXE"
# The LHA archive starts at offset 0x9A00 = 77 * 512 (first "-lh5-" header at 0x9A02)
dd if="$OUT/tmp/MeltyBlood ReACT SetUP.EXE" of="$OUT/tmp/react.lzh" bs=512 skip=77 2>/dev/null
# Filenames are Shift-JIS: convert them, or macOS rejects one manual page and the script aborts
bsdtar --options hdrcharset=CP932 -xf "$OUT/tmp/react.lzh" -C "$OUT/react"   # mbr.exe, 00–06.p, 10.p, manual
# The installer also creates an empty replay folder; the game can't create it (§2.6)
mkdir -p "$OUT/react/replay"

# 2. English v2.0 patch (NSIS): overwrites mbr.exe; adds 00ft.p and 07.p
7zz x "$SRC/2 MELTY BLOOD ReACT Final Tuned/MELTY BLOOD ReACT English v2.0 [mirror moon].exe" \
    -o"$OUT/react" mbr.exe 00ft.p 07.p 05.p Readme.txt -y >/dev/null

# 3. Base Melty Blood (ReACT needs it)
7zz x "$SRC/1 MELTY BLOOD/MELTY_BLOOD.ISO.7z" -o"$OUT/tmp" -y >/dev/null
bsdtar -xf "$OUT/tmp/MELTY_BLOOD.ISO" -C "$OUT/mb" --strip-components 1 \
    MeltyBlood/data00.p MeltyBlood/data01.p MeltyBlood/data02.p MeltyBlood/data03.p MeltyBlood/MBOP.mpg
rm -rf "$OUT/tmp"
ls -l "$OUT/react"/*.p "$OUT/react/mbr.exe" "$OUT/mb"
```

## Appendix B: `.p` table lister (diagnostics only)
```python
import struct, sys
K = 0xE3DF59AC
def list_p(path):
    with open(path, 'rb') as f:
        hdr = f.read(8)
        count = struct.unpack_from('<I', hdr, 4)[0] ^ K
        tbl = bytearray(f.read(count * 0x44))
    for i in range(count):
        e = tbl[i*0x44:(i+1)*0x44]
        name = bytes(b ^ ((i*j*3 + 0x3D) & 0xFF) for j, b in enumerate(e[:0x3B])).split(b'\0')[0]
        off = struct.unpack_from('<I', e, 0x3C)[0]
        size = struct.unpack_from('<I', e, 0x40)[0] ^ K
        yield name.decode('cp932', 'replace'), off, size
if __name__ == '__main__':
    for n, o, s in list_p(sys.argv[1]): print(f'{o:#010x} {s:>10} {n}')
```

## Appendix C: Regenerating the analysis
- Ghidra (via REA `open_binary` + `decompile_all`) on the English v2.0 `mbr.exe` exports pseudocode for all 1,133 functions.
- Interface globals were identified by tallying `(*DAT_xxxx + offset)` vtable-slot calls. Render states come from `SetRenderState`/`SetTextureStageState` argument tuples.
- The analysis outputs are saved in `port-work/analysis/`: `all_ft.c` (concatenated pseudocode), `ft.asm` (full `llvm-objdump` listing), `mbr_ft_decomp/` (per-function export) and `tools/` (the `.p` lister and the Appendix A script). The installed game files from Appendix A are in `port-work/prefix/drive_c/Games/`.
