# Phase 1 progress: asset import and file access

*2026-11-22, branch `claude/asset-import-6c3818`. Everything here runs on macOS with Node 26.13, Chrome 157, Firefox 160 and Safari 27.0.1.*

## Done

- **Import page** (`index.html`, `app.js`):
  - folder picking through `showDirectoryPicker`, `<input webkitdirectory>` and drag and drop;
  - files matched by name, case-insensitively, in any subfolder;
  - copied by a module Worker with synchronous access handles, in chunks, hashed and table-checked on the way;
  - per-file and overall progress with throughput;
  - resumable through completion records; cancel; quota and lock errors reported in plain words;
  - extras listed and removable;
  - storage usage, quota and persistence; a "clear" control with a confirmation dialog; user-area zip export and import;
  - an archive table lister; a browser-feature panel;
  - a `window.mbImport` test hook.
- **Manifest and checks** (`lib/manifest.js`, `lib/pfile.js`, `lib/sha256.js`): all 16 files with exact sizes, SHA-256, hash policy and expected archive entry counts. The checks report every problem as *check, expected, found*.
- **File-access module** (`lib/vfs.js`, interface in README §5):
  - Windows paths onto mounts, case-insensitive;
  - random-access reads through a block cache;
  - stat, size, existence; FindFirstFile-style listing;
  - a writable user area that cannot reach the imported files;
  - zip export and import of the user area;
  - one object, usable from async code (main thread) and from a Worker with sync access handles.
- **Extraction script** (`tools/extract.sh`): Appendix A with prerequisites, input checks, comments, and a size and `mbr.exe` hash check at the end.
- **Tools:**
  - `tools/check-real.mjs`: the same checks in Node, on files on disk;
  - `tools/plist.mjs`: the Appendix B lister;
  - `tools/serve.mjs`: a static server.
- **Tests:**
  - 39 Node tests;
  - 20 browser tests, with a dependency-free runner for Chrome, Firefox and Safari;
  - synthetic fixture generators (`.p` archives valid and corrupt in 10 ways; a 16-file stand-in set; an in-memory OPFS stand-in).
- **Repo:** the one line `!/web/` added to `.gitignore`.

## Verified, and how

| What | How | Result |
|---|---|---|
| Node unit tests | `node --test web/tests/node/` | 39/39 pass |
| Browser tests with measurements, final code | `node web/tests/run-browser.mjs chrome firefox safari` | 20/20 pass in each of Chrome 157 (headless), Firefox 160 (headless) and Safari 27.0.1 (run 2 below) |
| Real files, in place | `node web/tools/check-real.mjs .../MeltyBloodReACT .../MeltyBlood` | 16/16 ok: every size and SHA-256 matches the manifest; all 14 tables pass, with the entry counts and flags of plan §1.2 |
| `.p` packing | Same run, plus a one-off check of `ordered` and `contiguous` | All 14 real archives are packed back to back in table order. The self-check now requires it |
| SHA-256 past the 2^32-bit boundary | JS hash of the real 372 MB `01.p` against `shasum -a 256` | Identical |
| Extraction script | `bash web/tools/extract.sh <collection> <scratch>`, in the background, from the real images | Exit 0 in 43.6 s; its own size and hash check passed; `check-real.mjs` on its output: 16/16 ok. The output was deleted afterwards |
| **Real 2 GB import** | Playwright's Chromium (a temporary profile, not the user's browser). Both real folders were handed to the page's `webkitdirectory` input with `setInputFiles`, then the page's **Import** button was clicked | 123 files picked, 16 copied, 107 ignored; all 16 ok with matching SHA-256 and table checks; **13.6 s, 144 MiB/s** |
| Resume on real data | Same folders picked again | "0 to copy, 16 already imported"; Import disabled |
| Re-hash of the stored copies | **Re-hash stored files** button | 2 GB re-read from OPFS and hashed in 11.6 s; all match |
| File-access module on real data | Mounted in both modes: the 14 archive tables read through the module, 605 entries read whole (794 MiB), plus 605 random 16-byte peeks; a replay written, listed with `*.RPD` and deleted | Both modes work; numbers below |
| Lister on real data | Lister on `ReACT/04.p` | "11 entries, flags 0, self-check ok". The listing was not kept |
| Quota error | Playwright's Chromium, quota lowered through the DevTools protocol (`Storage.overrideQuotaForOrigin`) to 30 MiB above current usage, then a 48 MiB synthetic archive imported through the page | A real `QuotaExceededError` stopped the import with "The browser ran out of storage quota for this site…". The two files already finished kept their records. The partial copy was removed. The remaining files stayed "Will copy" |
| Clear | **Clear everything…**: Cancel first, then Delete | Cancel kept everything. Delete brought site usage from 2,053,266,141 B to 152 B (an empty `mbr/` folder that the page re-creates when it refreshes) |

The browser suite (`tests/browser/run.js`) checks the following:

- import of the synthetic set, then resume;
- import from real `FileSystemDirectoryHandle`s (the `showDirectoryPicker` path from the handle onward), both through the library and through the page hook;
- the async-mode module on real OPFS: reads, user-area writes, remount, zip round trip;
- the sync-mode module in a Worker;
- lock behaviour while a sync-mode host holds the files;
- re-hash, and detection of a byte changed in storage;
- extras;
- the real page driven through `window.mbImport`, with a decoy disc `mbr.exe` of the wrong size;
- corrupt and mismatched files:
  - a broken table is an error and its copy is removed;
  - a different exe of the same size is an error, with the expected hash shown;
  - a different valid archive of the same size is a warning and is kept;
  - a missing file and a wrong-size candidate are reported;
- cancel mid-file: the partial copy is removed, then the file is re-imported;
- **worker terminated mid-copy**: the partial file is reported as "incomplete copy (N bytes, no completion record)", the module hides it, and a re-import fixes it;
- Safari's view-write regression;
- storage calls;
- cleanup of every test folder.

## Measurements

All are means over many operations. Without cross-origin isolation, browsers coarsen `performance.now()` to 0.1–1 ms, so single-read percentiles are not reliable.

Two full runs of `node web/tests/run-browser.mjs chrome firefox safari` were made: run 1 before the last two fixes, run 2 on the final code. The tables show **run 2**; where run 1 differed by more than about 30 %, its value follows in brackets. Safari's run-2 reads were 2–10× slower than run 1 across the board, probably because the tab was not in front or the machine was busy (Safari can't run headless). Treat the Safari numbers as a range. Run 1 is the better guide to Safari's real speed.

### Import throughput

Synthetic 256 MiB archive, copied from an in-memory `File`, with SHA-256 and the table check, in MiB/s:

| Chunk | Chrome 157 | Firefox 160 | Safari 27 |
|---|---|---|---|
| 1 MiB | 102 (164) | 163 | 145 |
| 4 MiB | 143 | 187 | 149 |
| 8 MiB (default) | 117 (155) | 188 | 151 |
| 16 MiB | 138 | 192 | 145 |

- **Hashing is the bottleneck.** In every run, hashing took 1.25–2.1 s of the time per 256 MiB; OPFS reads and writes took 0.05–0.3 s.
- **Chunk size** makes no consistent difference beyond run-to-run noise.
- **Real files from disk** (Chromium): 2,053,257,367 B in **13.6 s = 144 MiB/s**.
- **Re-hash of the stored copies:** 11.6 s for 2 GB.
- **Node, same SHA-256 code from disk:** 150–180 MiB/s.

### Read latency through the module

Synthetic 256 MiB archive, 64 MiB cache. Each cell is the mean per read: sequential 64 KiB reads in MiB/s, cold random 4 KiB reads in µs.

**Async mode** (main thread; a miss is `Blob.slice().arrayBuffer()`):

| Block | Chrome seq | Chrome rand | Firefox seq | Firefox rand | Safari seq | Safari rand |
|---|---|---|---|---|---|---|
| 64 KiB | 294 | 168 | 545 | 88 | 227 | 255 (173) |
| 256 KiB | 680 | 361 (248) | 1021 | 180 | 187 (814) | 1720 (203) |
| **1 MiB** | **839 (1039)** | **813 (582)** | **923** | **1175 (810)** | **353 (1412)** | **3393 (468)** |
| 4 MiB | 1543 | 1805 | 1116 | 2473 | 516 (1778) | 11143 (1778) |
| no cache | 269 | 184 | 593 | 75 | 58 (310) | 1228 (195) |

- **Hot reads.** A hot 4 KiB read (warm cache) costs 1–14 µs with any block size, against 72–931 µs with no cache.
- **Misses.** Every miss costs a promise round trip of about 100–200 µs in Chrome and Firefox. In Safari it cost 200 µs in run 1 and about 1 ms in run 2.
- **Chosen: 1 MiB blocks and a 64 MiB cache**, as the plan suggested. In both runs it gives sequential reading close to the best while keeping a cold small read under about 1 ms in Chrome and Firefox. Large reads are unaffected, because adjacent missing blocks are fetched with one slice.
- **For Phase 5.** 256 KiB was as good or better in Firefox and in Safari's run 1. The block size is a mount option, so retune it against the real access trace.

**Sync mode** (Worker, `FileSystemSyncAccessHandle.read`):

| | No cache: seq 64 KiB, GiB/s | No cache: cold rand 4 KiB, µs | Best cached block size: cold rand 4 KiB, µs |
|---|---|---|---|
| Chrome | 10.2 | 1.8 | 23 |
| Firefox | 2.0 (4.3) | 15 | 23 |
| Safari | 2.1 (11.7) | 83 (2.5) | 188 (12.5) |

Uncached sync reads are as fast as or faster than cached ones for cold access in every run, and hot reads are 1–4 µs either way. **Chosen: no cache by default in sync mode.**

### Game-like workload on the real archives (Chromium)

All 14 tables read through the module, 605 entries read whole (794 MiB), and 605 random 16-byte peeks:

| | async mode | sync mode |
|---|---|---|
| Mount | 156 ms | 9 ms |
| Whole workload (wall clock) | 1.73 s | 0.33 s |
| Entry reads | 665 MiB/s (mean 2.0 ms per entry) | 2.8 GiB/s (0.47 ms) |
| Table read (8 B header + table) | 3.3 ms mean | 0.30 ms |
| 16-byte peek at a random entry | 0.80 ms | 54 µs |

At 60 fps a frame is 16.7 ms. Async-mode cold reads therefore cost a noticeable slice of a frame during loading, while hot and sync-mode reads are negligible. That is an input to the plan §4.4 host decision.

## Bugs found and fixed while testing

1. **Safari 27: `FileSystemWritableFileStream.write(view)` ignores the view.** It writes the view's whole underlying `ArrayBuffer`. A 3-byte `subarray` of a 4 KiB buffer was stored as 4,096 bytes, and a view at offset 5 stored the wrong bytes.
   - Reproduced in isolation with `tests/browser/probe-writable.html`.
   - Chrome and Firefox honour the view.
   - Fix: `writeWholeFile` always passes an exact-size buffer.
   - Regression test added. The HLE must do the same for any write path that uses `createWritable`.
2. **Block cache: a partly cached read could evict its own blocks.** When a read's span was partly cached and the cache was full, inserting the missing blocks evicted the span's older cached blocks before the copy ("block 8:177 not cached").
   - Found with the real-data workload; none of the synthetic tests had hit it.
   - Fix: `missing()` now moves the span's cached blocks to the recently-used end first. A span is at most half the cache, so the new blocks can't evict blocks the read still needs.
   - Added: a unit regression test, and a 5,000-read randomized byte-for-byte test in both modes.

3. **The user area's write-behind lost changes after one failed flush.**
   - `flush()` chained onto a promise that stayed rejected after a failure, so every later flush and `unmount()` failed too.
   - `_flushNow()` also cleared its pending lists before writing, so a lock held by another tab could silently drop configs and replays.
   - Fixes:
     - each change is now cleared only after it reaches OPFS, and only if it wasn't changed again meanwhile;
     - a failed flush no longer blocks later ones;
     - automatic flushes retry after max(2 s, 8 × `autoFlushMs`);
     - `unmount()` releases the handles even when its flush fails.
   - Three Node tests added (found in review, not in the field).

## Trimmed storage (2026-11-24)

The import now stores only what the game can read of each archive (README "Trimmed archives", plan §1.2): **1,438,959,206 of 2,053,257,367 bytes (70.1 %)**.

**Built:**
- `lib/ptrim.js`: the search-order model and the offset map;
- each archive's lookup role in `lib/manifest.js`;
- the worker writes only the kept ranges, while still hashing the whole source;
- `vfs.js` maps reads onto the stored copy and counts reads of dropped bytes;
- the status check, the mount and the re-hash understand trimmed records;
- the page shows the bytes it will store;
- `tests/dev-import.html` imports in search order;
- `tools/check-trim.mjs`.

**Verified:**

| What | How | Result |
|---|---|---|
| Model against the Python version (`port-work/tools/archive_reads.py`) | `tools/check-trim.mjs` on the real files | Same readable entries and bytes for all 14 archives |
| Model against real reads | 45 file-access traces of the recompiled game (`MBR_FILE_TRACE`: every input script, idle, Arcade, Story), replayed by `check-trim.mjs` | All 21,077 archive reads and music views lie in the kept ranges |
| Node tests | `node --test web/tests/node/` | 57 pass (10 new: model rules, offset map, reads of trimmed copies in both modes, refused mounts) |
| Browser tests | `node web/tests/run-browser.mjs chrome firefox --bench=0` | 19 pass in each (3 new: a trimmed import through the real worker, with re-hash and a copy trimmed against another archive; 997-byte chunks, stored bytes compared exactly; one file at a time) |
| Real import, Chrome 158 headless | `recompiler/tools/webrun.mjs import` into a cleared profile | 16 files in 20.6 s; 1,438,959,206 bytes stored, as planned |
| The game on the trimmed import, Chrome | `recompiler/tools/web_check.sh chrome jspi --headless` | Title 1,300/1,300 frames, scripted match 7,672/7,672, replay 8,715/8,715 (and 4,634/4,634 against the reference playback), match with sound 8,785/8,785 with the audio capture byte-identical; 10 archives trimmed and 0 reads of dropped bytes in every run |
| Real import and the game, Firefox 161 headless | the same two commands with `--browser firefox` / `firefox` | 16 files in 20.4 s, 1,438,959,206 bytes stored; the same four runs identical to native (audio capture byte-identical), 0 reads of dropped bytes |

**Not verified:**
- Safari: neither the browser tests nor a real import with trimming were run there.
- A real import through the page's folder picker, as opposed to the developer import.
- The re-hash on the real trimmed import (only on the synthetic set).
- Trimmed reads in sync mode (a Worker host) on real OPFS: only against the Node stand-in. The game page uses async mode.
- The opening movie in a paced run on the trimmed import. `MBOP.mpg` is stored whole, so nothing about it changed.

## Not verified

- **The native pickers and drag and drop, operated by a person.** The real import used Playwright's directory upload into the `webkitdirectory` input, which is the same code as a person picking a folder from `FileList` onward. Nobody clicked through a real `showDirectoryPicker()` dialog or the Firefox or Safari folder dialogs, or dropped folders.
  - The handle path *from the handle onward* is tested in all three browsers with OPFS directory handles.
  - **`candidatesFromDrop`** (with its loop over `readEntries()`, which Chrome caps at 100 entries per call) is **untested in a browser**.
  - Steps for a person: README §8.
- **The real 2 GB import in Firefox and Safari.** Only Chromium was run with the real files. Firefox and Safari ran the full suite on synthetic files, including a 256 MiB archive.
- **Edge, mobile browsers, Linux and Windows.** Not run.
- **Quota errors outside Chromium, and the pre-import warning.**
  - The worker's handling of a real `QuotaExceededError` was verified in Chromium only, with a DevTools quota override.
  - `estimate()` did not reflect that override. So the page's warning before an import that won't fit (based on `estimate()`) was not triggered.
  - A genuinely full disk was not tried.
- **The helper-Worker write fallback** (`lib/opfs-write-worker.js`, for browsers without main-thread `createWritable`). All three current browsers have `createWritable`, so this path never ran.
- **`persist()` being granted, and eviction.** Every run saw `false` (Chrome, Safari) or an unanswered prompt (Firefox headless).
- **Safari test runs used the user's own Safari.** Safari has no headless mode or throwaway profile, so `run-browser.mjs safari` opened tabs at `http://localhost:<port>/tests/browser/` in the user's Safari.
  - The suite deletes its `mbtest-*` folders (its last test checks this).
  - A later probe page saw an empty OPFS top level for that origin (usage 4,096 B).
  - Those tabs may still be open.
- **Re-hash while a sync-mode host is mounted** works only in Chrome. In Firefox and Safari it reports "locked by another tab" (see the plan notes below).

- **Chromium's usage figure after clearing.** "Clear everything" brought `estimate().usage` to 152 B at once. After the automation browser restarted, Chromium reported 2,121,709,951 B of file-system usage for the origin with no files in OPFS. The profile's `File System` folder held 80 KB and the whole profile was 25 MB on disk, so the space *was* freed; only the accounting was stale. Stale usage counts against the quota (it made a 30 MiB quota test fail at once). If it accumulates over several import/clear cycles, users could hit quota errors with an empty store. This was not investigated further.

## Plan notes (things found to be wrong, incomplete or worth changing)

- **§1.2 file count.** "The 15 files total 2,052,671,639 bytes" counts the 14 archives and `MBOP.mpg`, without `mbr.exe`. The import set is 16 files and 2,053,257,367 bytes.
- **§1.2 / §5 Phase 1, "size/hash manifest in §1.2".** §1.2 has sizes only. The hashes are now in `web/lib/manifest.js`:
  - `mbr.exe`: `2dbfbf2f…a9aa`, as in the plan;
  - the other 15: computed 2026-11-22.
- **§2.6 `.p` format.** This can be stated more strongly. In all 14 archives the entries are packed back to back, in table order, starting right after the table. That is stricter than "sizes sum to the file length", and the self-check now requires it.
- **§4.3 "ReadFile goes through a 1 MB block cache".** True only for the async (main-thread) host model, where 1 MiB measured best. With sync access handles (the §4.4 Worker fallback), a cache is pointless: raw reads take 1.5–14 µs.
- **§4.3 "Writes go to OPFS/user/".** Creating an OPFS file is always asynchronous, even in a Worker (`getFileHandle`). So a synchronous `CreateFileA` cannot create one directly. The module keeps the user area in memory and writes it behind. A host that never yields to the event loop must call `flush()` at frame boundaries.
- **§4.4 Worker fallback.** Firefox 160 and Safari 27 give only exclusive sync access handles; the `mode: 'read-only'` sharing is Chrome-only. With a sync-mode game running, a second tab or the import page's re-hash cannot open the archives in those browsers. The async-mode reads (and the page's quick check) still work.
- **§4.4 JSPI.** `WebAssembly.Suspending` exists without flags in all three tested browsers: Chrome 157, Firefox 160, Safari 27.0.1.
- **§8 storage row, "request `navigator.storage.persist()`".** Firefox answers it with a permission prompt, and Chrome and Safari answered `false` on a fresh origin. Plan for the data being evictable.
- **Appendix A.** It runs as written. `tools/extract.sh` reproduces it with input checks and a final verification (43.6 s here).

## Next steps

- **Faster import** (optional). The import is bound by single-threaded SHA-256. Two or three workers copying different files at once should scale close to linearly, to roughly 2–3× (about 5–7 s for 2 GB). Hashing could also be skipped for archives whose table check passes, but that would weaken the corruption check.
- **The Phase 5 host** picks a mode:
  - async + JSPI: use `read()`, plus `prefetch()` before a BGM `MapViewOfFile`;
  - sync Worker: use `readSync()`, and call `flush()` at frame boundaries.

  Either way, map `VfsError.win32` onto `SetLastError`, and turn the `open()` flags into CreateFileA dispositions.
- **Plan §1.2 question, answered and acted on** (which base-game entries ReACT reads). The import now stores only what the game can read; see "Trimmed storage" above.
- **Manual pass** (README §8) in Firefox and Safari with the native folder dialogs and drag and drop, and one with a nearly full disk, to see the quota message.
- **Opening movie.** `MBOP.mpg` is imported and verified but unused. Transcoding it is Phase 7.
