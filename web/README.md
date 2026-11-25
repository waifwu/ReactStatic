# Browser port: file import, file access and the game page

This folder holds the browser side of [`BROWSER_PORT_PLAN.md`](../BROWSER_PORT_PLAN.md):

- a static page that copies **your own** extracted game files into the browser's Origin Private File System (OPFS) and checks them (Phase 1);
- the file-access module the wasm host reads through (plan §4.3, "Files");
- the game page `play.html`, which loads the game build you compiled locally from your own `mbr.exe` and runs it on the imported files (Phase 5, first milestone; see "9. The game page" below and [`../recompiler/README.md`](../recompiler/README.md)).

It is bring-your-own-files (plan §9). Nothing here contains game data. The page never uploads anything: files go from your disk into this browser's private storage for the page's origin.

Status, measurements and what was not verified: [`PROGRESS.md`](PROGRESS.md).

## Contents

| Path | What |
|---|---|
| `index.html`, `app.js`, `style.css` | The import page |
| `lib/manifest.js` | The 16 required files: sizes, SHA-256, hash policy, and the pure checks |
| `lib/pfile.js` | `.p` archive table decoder and self-check (plan §2.6, Appendix B) |
| `lib/ptrim.js` | Which bytes of each archive the game can read, and the offset map for trimmed copies (see "Trimmed archives") |
| `lib/sha256.js` | Incremental SHA-256 (see "Hashing") |
| `lib/import-worker.js` | The Worker that copies, hashes and checks files with sync access handles |
| `lib/import-client.js` | Main-thread import API: pickers, plan, run, verify, storage, clear |
| `play.html`, `play.js` | The game page: mounts the imported files, loads the local build from `build/`, runs it |
| `lib/jspi.js` | Wraps the build's suspending imports and entry points for JSPI (`WebAssembly.Suspending` / `promising`) |
| `lib/vfs.js` | File-access module for the wasm host |
| `lib/paths.js`, `lib/blockcache.js`, `lib/zip.js`, `lib/opfs.js` | Path resolution, block cache, zip, OPFS helpers |
| `lib/features.js`, `lib/feature-worker.js`, `lib/opfs-write-worker.js` | Feature detection; write helper for browsers without `createWritable` |
| `tools/extract.sh` | Appendix A as a runnable script: your disc images and patch to the files |
| `tools/check-real.mjs` | Check extracted files on disk against the manifest (Node) |
| `tools/plist.mjs` | `.p` table lister (Node, diagnostics; do not commit its output) |
| `tools/check-trim.mjs` | What the import stores of your files on disk, and a check of game file-access traces against it (Node) |
| `tools/serve.mjs` | Dependency-free static server; maps `/build/` to `../recompiler/out/web/` |
| `tests/node/` | Node unit tests |
| `tests/browser/`, `tests/run-browser.mjs`, `tests/summarize-report.mjs` | Browser tests on real OPFS, their runner, and a report-to-tables script; `tests/browser/probe-writable.html` isolates the Safari `createWritable` bug |
| `tests/fixtures/` | Generators for synthetic `.p` archives, a synthetic file set (stored whole) and a small set for trimming; an in-memory OPFS stand-in |
| `tests/dev-import.html` | Developer aid: imports your files without a folder picker when the test harness (`recompiler/tools/webrun.mjs import`) serves them |

No build step and no npm dependencies. Everything is plain ES modules. A bundler would add nothing a static file server can't do, and workers load as module workers (`new Worker(url, { type: 'module' })`, supported by all three browsers).

## 1. Prepare your files

You need your own:

- ReACT disc image (`MELTY_BLOOD_REACT.ISO.7z`);
- the English v2.0 patch (`MELTY BLOOD ReACT English v2.0 [mirror moon].exe`);
- the base MELTY BLOOD disc image (`MELTY_BLOOD.ISO.7z`).

Prerequisites on macOS: `bsdtar` (built in), and `7zz` (`brew install sevenzip`). The script needs about 3.5 GB free while it runs.

```bash
bash web/tools/extract.sh "/path/to/your/collection" "/path/to/empty/output"
```

It writes two folders, `output/react` (mbr.exe, the `.p` archives, `replay/`) and `output/mb` (`data00.p`–`data03.p`, `MBOP.mpg`). Then it checks every size and the `mbr.exe` hash. For the full check (every hash and every archive table), run:

```bash
node web/tools/check-real.mjs "/path/to/empty/output"
```

If your folders are laid out differently, set `REACT_7Z`, `PATCH_EXE` and `MB_7Z`; the script's header explains how. An already-installed game folder works as well: the page finds the files by name.

## 2. Serve the page

Any static file server works. OPFS needs a secure context, so use `http://localhost` (or `127.0.0.1`), or https:

```bash
node web/tools/serve.mjs            # http://localhost:8642/
```

Alternatively, from `web/`, run `python3 -m http.server 8642`. No special headers are needed: no COOP/COEP, because nothing uses `SharedArrayBuffer`.

Open `http://localhost:8642/`, pick the output folder (or `react` and `mb` in turn), then press **Import**.

## 3. OPFS layout

All data lives under one OPFS directory, `mbr/`:

```
mbr/
  import-state.json      completion records: the only proof a file is imported
  game/ReACT/            mbr.exe 00.p 01.p 02.p 03.p 04.p 05.p 06.p 07.p 00ft.p 10.p
  game/MeltyBlood/       data00.p data01.p data02.p data03.p MBOP.mpg
  user/ReACT/            files the game writes: cfg.cfg, app.cfg, _ex.cfg, replay/*.rpd ...
  user/MeltyBlood/       (only if the game ever writes there)
```

- The virtual drive maps `C:\ReACT\` to `game/ReACT` plus `user/ReACT`, and `C:\MeltyBlood\` to `game/MeltyBlood` plus `user/MeltyBlood`.
- The current directory is `C:\ReACT`, so `.\cfg.cfg` resolves to `C:\ReACT\cfg.cfg`.
- The base-game path belongs to the HLE (emulated registry or `_Path.dat`, plan §2.7). The mounts are therefore a parameter.

**Completion records.** A file counts as imported only when `import-state.json` has a record for it, with:

- the stored size;
- SHA-256;
- the verdict;
- the archive-table check result.

The import worker:

1. deletes a file's record before opening that file for writing;
2. writes the record only after the copy has been flushed, closed and verified.

So a file left half-written (tab closed, crash, cancel, killed worker) never counts, and the file-access module hides it. A cancelled or failed copy is also deleted to free its space. An unreadable or corrupt state file counts as empty, so everything is re-imported.

**Resuming.** Picking the same folders again skips every file that has a good record and the right stored size. Only missing or failed files are copied.

### Trimmed archives

The import stores only the parts of the `.p` archives the game can ever read: 1,438,959,206 of the 2,053,257,367 bytes picked (70.1 %). `data03.p` is reduced to its table. Plan §1.2 has the evidence; `lib/ptrim.js` has the model.

- **Which bytes are kept.** The game finds an entry by searching archives in a fixed order (the manifest's `lookup`: the general table's slots, the music table's slots, or `none` for `data03.p`). The first archive holding the name wins, so an entry is dropped when an archive searched before it has the same name. The kept parts are:
  - the header and table;
  - every entry no earlier archive hides;
  - for the music archives, the 64 KB before each kept track, because the game maps music from a 64 KB-aligned offset.
- **How it is stored.** The kept ranges are written back to back, in file order. The completion record then has:
  - `size`: the original size, which the game sees;
  - `storedSize`;
  - `segments`: the kept ranges as `[offset, length]`;
  - `storedSha256`: for the re-hash.

  `sha256` is still the hash of the whole source file, checked against the manifest as before: the import reads and hashes everything and writes only the kept part. It is not faster.
- **Reading.** `lib/vfs.js` shows a trimmed archive at its original size and offsets and maps every read onto the stored copy. Bytes that were not stored read as 0. A read the game asks for that touches them is counted in `fs.info.gapReads` (with the first 20 in `gapReadList`), and the first one per file is logged to the console as an error. The game page's run summary includes the count. It should always be 0.
- **Order matters.** What an archive may drop depends on the archives searched before it. The worker therefore reads every archive's table first: from the picked files, or from copies already stored. An archive that is neither counts as empty, which only keeps more. The developer import (`tests/dev-import.html`), which copies one file at a time, goes in search order for that reason.
- **Mixing copies.** If an archive searched earlier is later replaced by a copy with fewer names, a trimmed archive can lack an entry the game can now read. The status check marks it (`trimmed copy: … import this file again`), and `mountGameFs` refuses to mount until it is imported again.
- **Opting out.** `planImport(candidates, { trim: false })` stores every file whole, and the developer import accepts `?trim=0`. Records without `segments`, from imports made before trimming existed, still mount as whole files. Clearing the game files and importing again reclaims their space.

## 4. The manifest and verification

`lib/manifest.js` lists 16 files: `mbr.exe`, 14 `.p` archives and `MBOP.mpg`, 2,053,257,367 bytes in all. Plan §1.2's total of 2,052,671,639 counts the 15 data files without `mbr.exe`.

Each manifest entry gives:

- the exact size (plan §1.2);
- the SHA-256 (computed from the extracted files);
- for archives, the expected entry count and header flag.

The checks are:

| Check | `mbr.exe` | `.p` archives | `MBOP.mpg` |
|---|---|---|---|
| Exact size | error | error | error |
| SHA-256 | **error** (hash policy `required`) | warning (`advisory`) | warning (`advisory`) |
| Archive table self-check | – | error | – |
| Entry count as in the manifest | – | warning | – |

**Why the hash policy differs.**

- **`mbr.exe` (error).** The recompiled code is generated from exactly this executable, so any other exe is unusable.
- **Archives and movie (warning).** Their hashes come from one copy. The game finds its data through each archive's own table, so the binding checks are:
  - the exact size;
  - the table self-check (the plan's Phase 1 acceptance test).

  A different hash with both of those passing is shown as a warning. The file is kept and usable, but it is not byte-identical to the reference copy.

**Archive self-check** (`lib/pfile.js`). The checker:

1. decodes the table (plan §2.6);
2. rejects a header whose count cannot fit in the file (corrupt headers decode to billions);
3. requires every entry to lie after the table and inside the file;
4. requires the entries to be packed back to back in table order;
5. requires the last entry to end exactly at end of file.

Step 4 is stricter than the plan: all 14 real archives are packed that way, which was checked on 2026-11-22. So a gap or an overlap means damage.

**Reporting.** Every problem is reported as *check, expected, found*, for example `sha256: expected 2dbf…, found 1a2b…` or `size: expected 371,600,936 B, found 5 B`. Two other cases are reported in the notes under the table:

- **Picked files that match a required name but have the wrong size.** For example, the 548,864-byte disc `mbr.exe` is reported as the disc version that the patch replaces.
- **Duplicates.** When several picked files share a name, the one with the manifest size is used and the others are listed.

Stored files that are not in the manifest are listed as extras, with a button to remove them.

**Hashing.** `crypto.subtle.digest` takes a single buffer and cannot hash incrementally, and the archives reach 372 MB. So `lib/sha256.js` is a small streaming SHA-256 in JavaScript. It is fed the same chunks the worker is copying, so hashing needs no extra I/O.

- **Speed.** It runs at about 145–195 MiB/s depending on the browser, and it is the import's bottleneck: OPFS reads and writes take only 5–10 % of the time. The real 2 GB import ran in 13.6 s (144 MiB/s); see `PROGRESS.md`.
- **Correctness.** It was checked against `node:crypto` for many lengths and chunk splits, and against `shasum` on the 372 MB `01.p`, which is past the 2^32-bit length boundary.
- **Re-hash stored files.** This button re-reads every stored file from OPFS and hashes it again, to catch damage after import.

## 5. File-access module (`lib/vfs.js`)

```js
import { mountGameFs, VfsError, NeedsAsync, WIN32_ERRORS } from './lib/vfs.js';

const fs = await mountGameFs({
  mode: 'async',            // 'async' (main thread, JSPI/Asyncify) or 'sync' (dedicated Worker)
  root: 'mbr',              // OPFS folder; or rootHandle: FileSystemDirectoryHandle
  mounts: [{ path: 'C:\\ReACT', dir: 'ReACT' }, { path: 'C:\\MeltyBlood', dir: 'MeltyBlood' }],
  cwd: 'C:\\ReACT',
  blockSize: 1 << 20,       // cache block size (power of two)
  cacheBytes: 64 << 20,     // default 64 MiB in async mode, 0 (no cache) in sync mode
  readAhead: 0,             // bytes fetched after a read that follows on from the last one (async mode)
  requireComplete: true,    // throw ENOENT listing missing files if the import is incomplete
  autoFlushMs: 250,         // write-behind delay for the user area; null = only on flush()
});
```

### Two threading modes

The host threading model is decided in Phase 5 (plan §4.4), so the module supports both models with the same object.

| | `mode: 'async'` | `mode: 'sync'` |
|---|---|---|
| Where | Any thread; meant for the main thread with JSPI or Asyncify | A dedicated Worker only |
| Imported files read through | `File` snapshots (`Blob.slice().arrayBuffer()`) | `FileSystemSyncAccessHandle`, opened once at mount |
| `read()` | async, always works | works (it is synchronous inside) |
| `readSync()` | works on a cache hit; throws `NeedsAsync` on a miss | always works |
| Everything else | synchronous | synchronous |

**The user area lives in memory in both modes.** Configs and replays are small (cfg.cfg is about 400 KB; a replay is a few KB). That keeps open, write, list, delete and rename synchronous everywhere. Each change is written behind to OPFS `user/`, by a timer (`autoFlushMs`) and by `await fs.flush()`.

A host that never returns to the event loop must call `flush()` at its yield points (the frame boundary). An example is a busy sync Worker.

**Locks.** In sync mode the imported files are opened read-only, using the `mode: 'read-only'` option where the browser supports it. Where it is supported, these are shared locks: a second tab, the import page's checks and the re-hash can read while the game runs. Elsewhere the handles are exclusive, and a second sync mount fails with `EBUSY`. The per-browser behaviour is recorded in `PROGRESS.md`.

### Calls

All paths are Windows paths: either slash, any case, relative to `cwd`, `.` and `..` resolved, and trailing dots and spaces stripped. Errors are `VfsError`, with `.code` (`ENOENT`, `ENOTDIR`, `EACCES`, `EEXIST`, `EISDIR`, `EBADF`, `EINVAL`, `EBUSY`) and `.win32`, the matching `GetLastError` value (2, 3, 5, 80, 5, 6, 87, 32).

| Call | Meaning |
|---|---|
| `stat(path)` | `{ name, size, isDir, area: 'user'\|'game' }` or `null` |
| `exists(path)`, `size(path)` | Existence; size in bytes (throws `ENOENT`) |
| `list(dirOrPattern, pattern?)` | FindFirstFile-style listing, e.g. `list('.\\replay\\*.RPD')`. Returns `[{ name, size, isDir, area }]`, sorted case-insensitively. The user area wins when a name exists in both areas. `.` and `..` are not included |
| `open(path, { write, create, exclusive, truncate })` | Returns an fd. The flags map CreateFileA dispositions: `OPEN_EXISTING` = {}, `CREATE_ALWAYS` = {create, truncate}, `OPEN_ALWAYS` = {create}, `CREATE_NEW` = {create, exclusive}, `TRUNCATE_EXISTING` = {truncate} |
| `read(fd, dst, position)` / `readSync(...)` | Fills `dst` from `position` and returns the byte count: short at EOF, 0 at or past it. The host keeps the file pointer |
| `readAt(path, offset, length)` / `readAtSync(...)` | Convenience; returns a `Uint8Array` |
| `prefetch(path, offset, length)` | Async mode: load blocks so later `readSync` calls hit (for example, a whole BGM entry before `MapViewOfFile`) |
| `write(fd, src, position)` / `writeSync(...)` | User area only; a gap past EOF is zero-filled |
| `truncate(fd, size)`, `writeFile(path, bytes)` | SetEndOfFile; whole-file convenience |
| `unlink(path)`, `rename(from, to, { replace })`, `mkdir(path)` | DeleteFileA, MoveFileA, CreateDirectoryA (user area) |
| `fstat(fd)`, `close(fd)` | |
| `flush()` | Writes the user area's changes to OPFS (serialised) |
| `exportUserZip()` | The user area as a zip `Uint8Array`, with paths like `ReACT/replay/vs00_0.rpd` |
| `importUserZip(bytes, { replace })` | Restores a zip. Every entry must sit under `ReACT/` or `MeltyBlood/`; `..`, absolute paths, backslashes, and entries that would shadow an imported file reject the whole zip before anything is written. Stored and deflate entries are accepted (zips from Finder or Explorer work) |
| `unmount()` | Flushes, then releases the handles |
| `info` | `{ handleMode, sharedReaders, userWriteMethod, warnings }` |
| `cache.stats` | `{ hits, misses, bypass, evictions }` |

### Rules

- **Imported files are never modified.** They can be opened with write access, because some code asks for it out of habit, but every write, truncate, delete or rename on them fails with `EACCES`. The user area cannot shadow them: `open(create)` on an imported name opens the imported file, and a zip entry with that name is rejected.
- **`replay\` always exists.** It is created in the user area at mount. The game cannot create it, and recording fails silently without it (plan §2.6).
- **Lookups are case-insensitive.** New user files keep the case the game used (`vs00_0.rpd`), and `*.RPD` finds them.
- **Trimmed archives read like the originals.** See "Trimmed archives" above: sizes and offsets are the original ones, and `info.trimmed`, `info.storedBytes` and `info.gapReads` report the trimming.
- **The cache covers imported files only.** They are immutable while mounted, so the cache never needs invalidating. Reads that cover more than half the cache bypass it, so a large read cannot evict everything else. One example is a BGM window (plan §2.3).

### Block size and cache

Measured in Chrome 157 and Firefox 160 (tables in `PROGRESS.md`):

- **Async mode: 1 MiB blocks, 64 MiB cache.** Every cache miss is a `Blob.slice().arrayBuffer()` promise round trip of about 100–200 µs, whatever the size. So:
  - small blocks make sequential reading slow (64 KiB blocks: about 300–550 MiB/s);
  - large blocks make a cold random 4 KiB read slow (4 MiB blocks: about 1.7–2.3 ms).

  1 MiB gives 760–1,400 MiB/s sequential with about 0.5–0.8 ms per cold random read. A hot 4 KiB read costs 1–5 µs against 75–210 µs uncached. Large reads fetch runs of adjacent missing blocks with one slice, so a whole archive entry costs one round trip whatever the block size.
- **The game page: 256 MiB and 4 MiB of read-ahead** (`play.js`; a run configuration's `vfs` overrides both). In one VS COM match the game read 82 MB, and 64 MiB was evicted 65 times, so loading the same characters and stage again fetched it all again. The game also reads an archive piece by piece, 1 MiB at a time, around the load before a fight; a read that follows on from the last one of the same file and misses up to its end also takes the next uncached blocks (at most a quarter of the cache) in the same fetch, inserted before the read's own blocks so they are evicted first. Measured on the web bundle over HTTP (built-in browser, sound on): 132 → 113 block misses in the first match, no evictions, and a second load of the same Training Mode fight 449 → 308 ms (worst frame 116 → 94 ms). The first load's time varied too much between runs in a hidden pane to measure read-ahead's share; the original game itself spends about 250 ms there natively.
- **Sync mode: no cache by default.** A sync-access-handle read of 4 KiB takes about 1.5 µs (Chrome) to 10 µs (Firefox) even cold, and 64 KiB reads run at 4–12 GiB/s. A cache adds nothing but copying. Pass `cacheBytes` to turn it on anyway.

## 6. Browser differences

Measured on 2026-11-22 with the browser tests (Chrome 157, Firefox 160, Safari 27.0.1, macOS); open **Diagnostics → Browser features** on the page to see your own browser.

| Feature | Chrome / Edge | Firefox | Safari | What the code does |
|---|---|---|---|---|
| Folder picking | `showDirectoryPicker()` | no; `<input webkitdirectory>` | no; `<input webkitdirectory>` | Shows the button that exists. Drag and drop works in all three through `webkitGetAsEntry()`, with `readEntries()` looped (Chrome returns at most 100 entries per call) |
| Worker `createSyncAccessHandle` (the copy) | yes | yes | yes | Required; the page explains if missing |
| Main-thread `createWritable()` (user-area flush) | yes | yes | yes, **but** `write(view)` writes the view's whole `ArrayBuffer` | Always passes an exact-size buffer; falls back to `lib/opfs-write-worker.js` where `createWritable` is missing |
| Shared read-only sync handles (`mode: 'read-only'`) | yes | no (exclusive) | no (exclusive) | Chrome: a running game, the re-hash and a second tab can read together. Firefox/Safari: the second reader gets `EBUSY` / a "locked by another tab" message |
| `storage.persist()` | resolves `false` until the site has engagement | shows a permission prompt (never answered headless) | resolves `false` | The import page asks once when an import starts and offers a button; data is kept either way, only eviction under disk pressure differs |
| Quota seen (this Mac) | about 11 GB | 10 GiB | about 78 GB | The page warns before an import that would not fit |
| `DecompressionStream('deflate-raw')` (zip import) | yes | yes | yes | – |
| `TextDecoder('shift_jis')` (lister names) | yes | yes | yes | Falls back to latin1 |
| JSPI (`WebAssembly.Suspending`) | yes | yes | yes | Not used here; noted for the plan §4.4 decision |

## 7. Tests

**Node unit tests** (Node 20 or newer):

```bash
node --test web/tests/node/
```

They cover:

- SHA-256 against `node:crypto`;
- the `.p` decoder on valid and ten kinds of corrupt synthetic archives;
- the manifest checks;
- Windows path resolution and wildcards;
- block-cache arithmetic;
- zip round trips (including `unzip -t`, and a `zip -fd` archive with data descriptors);
- the whole file-access module in both modes, against an in-memory OPFS stand-in;
- trimming: the search-order model (case, zero-size entries, the music table, missing archives), the offset map, reads of trimmed copies in both modes, and the refusal of copies trimmed against another archive.

**Browser tests** run on real OPFS with synthetic fixtures. They cover:

- the import from `File`s and from directory handles, resume, cancel, a killed worker, corrupt and mismatching files;
- trimmed imports through the real worker: stored sizes, reads, the re-hash, a copy trimmed against another archive, and one-file-at-a-time imports;
- the page driven through its test hook;
- both VFS modes and lock behaviour;
- the re-hash;
- zip export and import;
- clearing;
- measurements.

```bash
node web/tests/run-browser.mjs chrome firefox      # headless, throwaway profiles
node web/tests/run-browser.mjs safari              # opens a tab in your Safari
node web/tests/run-browser.mjs chrome --bench=0    # skip the measurements
```

You can also serve `web/` and open `http://localhost:8642/tests/browser/index.html` in any browser. Each run uses its own OPFS folders (`mbtest-*`) and deletes them at the end, so a real import under `mbr/` is never touched.

**The real files** can be checked in place:

```bash
node web/tools/check-real.mjs ".../drive_c/Games/MeltyBloodReACT" ".../drive_c/Games/MeltyBlood"
```

**Test hook.** Native folder pickers cannot be automated. So the page exposes `window.mbImport`, which takes `File` objects and drives the same code path as the buttons:

- `configure({ manifest, root })`;
- `addCandidates(files)`;
- `runImport()`;
- `refresh()`;
- `rows`.

## 8. Import a real copy (manual steps)

1. Run `tools/extract.sh` as in section 1, or use an installed game folder.
2. Run `node web/tools/serve.mjs` and open `http://localhost:8642/` in Chrome, Firefox or Safari.
3. Click **Choose folder…** and pick the output folder. If the browser can't pick a parent folder, pick `react` first, then `mb`. You can also drop both folders on the drop zone.
4. Check the table: 16 rows "Will copy", and no notes about wrong sizes.
5. Press **Import**. The copy takes a few seconds to a minute depending on the disk, and shows per-file and overall progress. You can cancel; finished files are kept.
6. The page should end with "All files are imported and checked … 1,438,959,206 B … stored", with 16 rows "Imported". **Storage** should show about 1.44 GB used (archives are trimmed: see "Trimmed archives").
7. Optionally press **Re-hash stored files**, and **Keep my data** to request persistent storage.
8. To remove the data again, use **Clear imported game files…** or **Clear everything…**.

## 9. The game page

`play.html` runs the game. It needs two things that are not in this repository:

- **your files, imported** in this browser on this origin (sections 1–8);
- **the game build**, compiled on your machine from your own `mbr.exe`: `make -C recompiler gen` and `make -C recompiler wasm-all` write it to `recompiler/out/web/`, and `tools/serve.mjs` serves that folder as `build/`. With another static server, serve `recompiler/out/web/` at `<page folder>/build/`.

When either is missing the page says which, and what to do. Details of the build, the URL parameters and the unattended test runs are in [`../recompiler/README.md`](../recompiler/README.md) ("WebAssembly build").

How it uses this folder's modules:

- **Files.** The page mounts `lib/vfs.js` in `async` mode on the main thread, with the mounts `C:\Games\MeltyBloodReACT` → `ReACT` and `C:\Games\MeltyBlood` → `MeltyBlood` and the first as current directory (the same paths as the native build, so paths the game keeps in memory are the same in both). The game's `ReadFile` first tries `readSync` (a cache hit); on `NeedsAsync` the wasm stack is suspended on `read()`. Measured over a whole VS COM match from a cold cache: 393 reads served from the cache, 85 awaited, 0.2–0.4 s suspended in all.
- **User area.** Configs and replays the game writes land in `mbr/user/ReACT/`; the page calls `flush()` when a run ends, and the 250 ms write-behind covers the rest. The game's first start writes `_Path.dat`, `app.cfg`, `cfg.cfg` and `Debug.txt` there.
- **Stack switching.** `lib/jspi.js` is used when the browser has JSPI; otherwise the page loads the Asyncify build, which needs nothing from this folder.
- **Sound.** `lib/audio.js` (main thread) and `lib/audio-worklet.js` (AudioWorklet). The game's mixer runs in the wasm on the main thread and posts 44.1 kHz frames by message, at absolute positions: committed frames and a speculative stretch beyond them, which the worklet plays through main-thread stalls (awaited reads, long frames). No `SharedArrayBuffer`, so no cross-origin isolation headers. The context is created on the first click or key press anywhere on the page (or the button in the bar, which says sound is off until then), at 44.1 kHz where the browser allows it; the worklet resamples by a fraction of a percent to follow its clock, and suspends with the tab. Measured in `../recompiler/PROGRESS-audio.md`. URL parameters: `sound=0|1`, `mute=1`, `audioLatency=MS`.

Two things the module could do better for this host, found while connecting it (not changed here):

- `open()` numbers descriptors upwards without reuse. The game opens and closes an archive for every entry it loads, so the host keeps its own small descriptor table.
- Listings carry no modification time (the user area tracks one internally), so `FindFirstFileA` and `GetFileTime` report 1970 for every file.

## 10. Controls and controllers

`controls.html` (`lib/controls-page.js`) sets keyboard keys and controller buttons for both players. Open it on its own, or with the **Controls** button the game page adds to its bar, which shows it over the game and suspends game input while it is open. Background and verification: [`../recompiler/PROGRESS-gamepads.md`](../recompiler/PROGRESS-gamepads.md).

- **Keyboard tab.** Click an action, press the new key (Esc cancels). A key already in use is swapped with the old one; F5, F11, F12 and Meta stay with the browser. Pause is F5 in the game, which the browser keeps, so on the game page **Esc is the Pause key** and never quits the game (the original quits at once on Esc, which in a tab lost the session). The game allows a pause only in some modes: Training Mode opens its Practice Menu, while in the VS COM match tried Esc did nothing. Another key can be added for Pause here, and Start on a controller pauses too. Problems (a key on two actions, an action without a key) are listed under the tables. Per-player and global resets.
- **Controllers tab.** Lists the connected controllers and which player each one is. Per player: which controller (the next free one, none, or a specific one by name); the button for A, B, C, D, Pause, A+D, A+B, A+B+C (click, then press the button on the controller); "do not use" for the three macros; default buttons; a live readout of the direction and functions pressed; and, for a controller whose d-pad does not move the character, the d-pad directions captured from the controller. Stick on/off and dead zone apply to everyone.
- **Where it is kept.** Buttons are the game's own setting, written into `cfg.cfg` in the user area (`lib/cfgcfg.js`, the same bytes the original launcher wrote); the game must have run once so that the file exists. Everything else is in localStorage (`mbr-controls-v1`, `lib/controls-model.js`). Both belong to the origin, port included. While a game tab runs, button changes go through that tab (`lib/controls-host.js`) and reach the game at its next frame; keys reach it through the `storage` event.
- **Browser behaviour.** A browser reveals a controller to the page only after one of its buttons has been pressed while the page is open. Standard-layout pads use the W3C layout; other pads use their raw buttons, and a hat reported as one axis (as Chrome does for many generic pads) is recognised from its resting value. The game page reads `navigator.getGamepads()` once per frame, at the frame boundary.
- **Tests.** `webrun.mjs --pads FILE` injects frame-stamped Gamepad API states, `--controls FILE` passes a controls text and `--padcfg FILE` live button assignments; add `--env MBR_PADS_HOST=1` (unattended runs ignore physical pads otherwise).

**Try a real controller** (not done by the session that built this; no controller was connected):
1. Serve and open the game page as usual (`node web/tools/serve.mjs`, `http://localhost:8642/play.html`), and connect the controller (USB, or Bluetooth paired in System Settings and switched on).
2. Press a button on it: the browser shows it to the page only then. Open **Controls → Controllers**: it should be listed as player 1, and the readout should change with the d-pad, stick and buttons.
3. Close the panel and play: on the title, south (A / Cross) confirms, east (B / Circle) goes back; in a match the d-pad and stick move.
4. A second controller becomes player 2. To check unplugging: disconnect player 1's pad in a match (that player stops), reconnect it (it is player 1 again).
5. If the d-pad does nothing, the controller is not in the browser's standard layout: use "D-pad of a non-standard controller" in the panel. Please note the browser, the controller's name as listed, and what happened.

## 11. Fullscreen

`lib/fullscreen.js` gives the game page fullscreen. It has one hook in `play.js` (`setupFullscreen`, and `host.onDisplayMode`) and a button in `play.html`. Design and measurements are in [`../recompiler/PROGRESS-fullscreen.md`](../recompiler/PROGRESS-fullscreen.md).

- **Entering and leaving.** Use the **Full screen** button in the bar, or **Alt+Enter** (Option+Enter on a Mac keyboard). Browsers reserve F11, and Alt combinations never reach the game's keys. The stage (the canvas and its messages) goes fullscreen through the Fullscreen API, which a browser allows only during a click or key press.
- **The game's own full-screen setting.** This is the launcher's choice, stored in `app.cfg`. When it is on, the game runs its full-screen path: DirectDraw exclusive mode at 640×480, 16 or 32 bits. The page marks its button and enters fullscreen on the first click or key press after that, once; leaving it is respected. `?fullscreen=off` turns that off. Host fullscreen never changes the game's state, and the game's setting does not depend on it.
- **Scaling** (windowed and fullscreen; settings page "Scaling", or `?scaling=`). The picture is 4:3.
  - `sharp` (default): sharp bilinear. The canvas's drawing buffer has its size in device pixels (`ResizeObserver` with `device-pixel-content-box`, else CSS size × `devicePixelRatio`), and the runtime enlarges the frame with nearest to the next whole multiple and then shrinks it bilinear to the buffer (`MBR_SMOOTH=2`, `gfx_present`). Every game pixel is an even block; only the screen pixels where two blocks meet mix them. At a whole multiple this is plain nearest.
  - `pixels`: a 640×480 buffer scaled by CSS with `image-rendering: pixelated`. At a size that is not a whole multiple, some game pixels get one screen pixel more than others, which shows as uneven 1-pixel strokes in text.
  - `smooth` (or `?smooth=1`): the same buffer scaled bilinear by CSS.
  - `upscale` (experimental): the device-pixel buffer of `sharp`, and the runtime draws each screen pixel as the Catmull-Rom interpolation of the 4 × 4 game pixels around it, pushed away from the middle of the local range by a gain that grows with the range (`MBR_SMOOTH=3`, `gfx_present`). Curves and diagonals come out smooth instead of stair-stepped, edges stay crisp, gradients get no ringing. Adapted from `UPSCALE_FS` of the author's Fate/EXTRA reconstruction, which tried xBR level 2 first and found it notched anti-aliased text.
  - `?integer=1` scales by whole multiples of device pixels only. Unattended runs (`?run=`) use `pixels` unless their URL says otherwise, so their canvas captures stay 640×480.
- **Picture size "Fit the window"** (`?scale=fit`, the default) fills the window below the bar, 4:3. The page fits the canvas again whenever the window, the bar or a message above the canvas changes size: the bar grows after the first layout (the full-screen, sound and Controls buttons, the frame counter), which used to leave the canvas too tall and the page scrolling. The game page ignores the browser's "ResizeObserver loop" error event, which comes from layout and used to be taken for a crash of the game.
- **Escape.**
  - In Chrome and Edge the page locks Escape while fullscreen (Keyboard Lock). A short press then reaches the game, where it pauses, and **holding** Escape leaves fullscreen; the browser shows how.
  - In Firefox and Safari, or with `?escape=browser`, Escape leaves fullscreen at once and the game does not see it.
- **Keys and focus.** Every change of fullscreen releases all keys, so none stays held. On a tab switch the game pauses (requestAnimationFrame stops) and the browser leaves fullscreen. The original quits on focus loss in full-screen mode; this port does not.
- **Pointer.** It is hidden after 2 s without movement over the stage.
- **Tests.** `node web/tests/fullscreen-cdp.mjs [--port 8673] [--query integer=1]` runs `tests/browser/fullscreen.html`, a test pattern with no game, in Chrome over the DevTools protocol, and checks each of the above. CDP input counts as a user gesture; the script emulates page focus, without which Chrome refuses fullscreen. What a person should still try by hand is listed in `PROGRESS-fullscreen.md`.

## 12. Settings page

`settings.html` (linked from the game page and the import page) replaces the original's launcher: its *Startup Menu* and *Detailed configuration* choices, plus this port's own settings. The inventory, decisions and checks are in [`../recompiler/PROGRESS-settings.md`](../recompiler/PROGRESS-settings.md).

| Path | What |
|---|---|
| `settings.html`, `settings.js` | The page |
| `lib/gamecfg.js` | `app.cfg` (read and written byte for byte as the game does), the first-start `cfg.cfg`, the in-game option fields |
| `lib/cfgcfg.js` | The `cfg.cfg` codec (encryption and checksums), shared with the controls page |
| `lib/settings-store.js` | Page settings in `localStorage`, what the game page takes from them, the game-running lock, the settings zip |
| `tests/node/gamecfg.test.mjs` | Node tests (synthetic data) |
| `tools/check-settings-files.mjs` | Checks the codec against config files your game wrote (Node) |
| `tests/settings-page.mjs`, `tests/browser/settings-page.*` | Drives the page in headless Chrome and compares the files it writes with the original's |

- **The game's own files.** The page reads `app.cfg` and `cfg.cfg` from the user area (or the imported folder) and writes `app.cfg` there; the game reads it at its next start, as the original read what its launcher saved. It never deletes `app.cfg`: a missing `app.cfg` or `cfg.cfg` makes the game reset both, progress included. Saving the first `app.cfg` also writes the `cfg.cfg` of a first start. The game page does the same on a first start in this browser (neither file there yet): an `app.cfg` with 32-bit colour and 32-bit textures in all six groups (`PORT_START` in `lib/gamecfg.js`), the game's own first start otherwise. The original starts at 16 bits for the video memory of 2004; here 16-bit only costs colour levels. Existing files, saved or imported, are never replaced, and unattended runs keep the game's own first start. A running game writes both files back from memory, so the page warns while a game tab runs (the game page holds the Web Lock `mbr-game-running`).
- **Launcher options.** Video mode, colour depth, the six texture depths and "Problem evasion check" go to `app.cfg`. The game speed and the full-screen wish, which the game does not keep from one start to the next, are page settings. Controller button assignment and keys are on the controls page (`controls.html`, gamepads work); the in-game Options are shown read-only.
- **Page settings** (`localStorage` key `mbr.settings.v1`): picture size, scaling (a stored `smooth: true` from before reads as `smooth`), sound on or off, master volume, audio latency, game speed. The game page applies them when it starts (game speed as `MBR_GAME_SPEED`, sound off as `MBR_SOUND=0`); its own URL parameters win, and unattended runs (`?run=`) ignore them.
- **Reset to defaults** writes the port's first-start `app.cfg` (windowed, 32-bit colour and textures) and the default page settings and keeps `cfg.cfg`. With no `app.cfg` yet, the page shows those values. **Export** gives a zip with `ReACT/app.cfg`, `ReACT/cfg.cfg` and `mbr-settings.json`; **import** checks every file (sizes, the game's checksum) before writing anything.
- Test hook: `window.mbSettings` (load, save, reset, exportZip, importZip, files, state, set).

## 13. Opening movie

The game's attract-mode opening (the base game's `MBOP.mpg`, which the import already copies to `game/MeltyBlood/`) plays in the page with picture and sound. It needs nothing from this folder: the wasm build decodes the file itself (pl_mpeg, in `../recompiler/runtime/movie_plmpeg.c`), reading it through `lib/vfs.js` like the game's other files, and draws it into the game's own canvas. So the movie is scaled and placed exactly like the game's picture, whatever the page does with the canvas, and nothing new is imported or stored. Details in [`../recompiler/README.md`](../recompiler/README.md) ("Opening movie") and `../recompiler/PROGRESS-movie.md`.

- **When**: leave the title screen alone for about two minutes; the logos show again, then the movie. A button press (N, the default confirm key, was tested) skips it to the title; at its end the game shows a demo match.
- **Sound** goes through the page's sound output like the game's own (section 9): it needs the same first click or key press, and `sound=0` makes the movie silent.
- **While the movie plays the game presents no frames of its own**, so the page's frame counter and frame-time log pause for its 86 seconds; the canvas keeps updating (the movie is presented from the game's message loop, which sleeps 10 ms per pass and lets the browser run in between).
- Checked in Chrome 158 (JSPI and Asyncify builds) and Firefox 161: an unattended run through the movie with decoding forced on gives the same `frames.log`, the same mixed sound (byte for byte) and the same movie pictures as the native build. Safari was not run.
