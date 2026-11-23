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
  - 36 Node tests;
  - 19 browser tests, with a dependency-free runner for Chrome, Firefox and Safari;
  - synthetic fixture generators (`.p` archives valid and corrupt in 10 ways; a 16-file stand-in set; an in-memory OPFS stand-in).
- **Repo:** the one line `!/web/` added to `.gitignore`.

## Verified, and how

| What | How | Result |
|---|---|---|
| Node unit tests | `node --test web/tests/node/` | 36/36 pass |
| Browser tests, functional | `node web/tests/run-browser.mjs chrome firefox safari --bench=0` (after the last code change) | 15/15 pass in each of Chrome 157 (headless), Firefox 160 (headless) and Safari 27.0.1 |
| Browser tests with measurements | `node web/tests/run-browser.mjs chrome firefox safari` | 19/19 pass in each. The run was before the block-cache fix below, which changes no measured path |
| Real files, in place | `node web/tools/check-real.mjs .../MeltyBloodReACT .../MeltyBlood` | 16/16 ok: every size and SHA-256 matches the manifest; all 14 tables pass, with the entry counts and flags of plan §1.2 |
| `.p` packing | Same run, plus a one-off check of `ordered` and `contiguous` | All 14 real archives are packed back to back in table order. The self-check now requires it |
| SHA-256 past the 2^32-bit boundary | JS hash of the real 372 MB `01.p` against `shasum -a 256` | Identical |
| Extraction script | `bash web/tools/extract.sh <collection> <scratch>`, in the background, from the real images | Exit 0 in 43.6 s; its own size and hash check passed; `check-real.mjs` on its output: 16/16 ok. The output was deleted afterwards |
| **Real 2 GB import** | Playwright's Chromium (a temporary profile, not the user's browser). Both real folders were handed to the page's `webkitdirectory` input with `setInputFiles`, then the page's **Import** button was clicked | 123 files picked, 16 copied, 107 ignored; all 16 ok with matching SHA-256 and table checks; **13.6 s, 144 MiB/s** |
| Resume on real data | Same folders picked again | "0 to copy, 16 already imported"; Import disabled |
| Re-hash of the stored copies | **Re-hash stored files** button | 2 GB re-read from OPFS and hashed in 11.6 s; all match |
| File-access module on real data | Mounted in both modes: the 14 archive tables read through the module, 605 entries read whole (794 MiB), plus 605 random 16-byte peeks; a replay written, listed with `*.RPD` and deleted | Both modes work; numbers below |
| Lister on real data | Lister on `ReACT/04.p` | "11 entries, flags 0, self-check ok". The listing was not kept |
| Clear | **Clear everything…**: Cancel first, then Delete | Cancel kept everything. Delete brought site usage from 2,053,266,141 B to 152 B (an empty `mbr/` folder that the page re-creates when it refreshes) |

The browser suite (`tests/browser/run.js`) checks the following:

- import of the synthetic set, then resume;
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

### Import throughput

Synthetic 256 MiB archive, copied from an in-memory `File` (copy + SHA-256 + table check, 8 MiB chunks):

| | MiB/s | hashing | read + write |
|---|---|---|---|
| Chrome 157 | 155–164 | 1.44 s of 1.65 s | 0.1–0.2 s |
| Firefox 160 | 184–194 | 1.25 s of 1.35 s | < 0.1 s |
| Safari 27 | 143–149 | 1.60 s of 1.75 s | < 0.1 s |

- **Real files from disk** (Chromium): 2,053,257,367 B in **13.6 s = 144 MiB/s**.
- **Hashing is the bottleneck.** OPFS reads and writes take about 5–10 % of the time. The chunk size (1–16 MiB) makes no material difference; 8 MiB is the default.
- **Re-hash of the stored copies:** 11.6 s for 2 GB.
- **Node, same SHA-256 code from disk:** 150–180 MiB/s.

### Read latency through the module

Synthetic 256 MiB archive, 64 MiB cache. Each cell is the mean per read.

**Async mode (main thread, `Blob.slice().arrayBuffer()` on a miss).**

| Block | Chrome: seq 64 KiB | Chrome: cold rand 4 KiB | Firefox: seq | Firefox: rand | Safari: seq | Safari: rand |
|---|---|---|---|---|---|---|
| 64 KiB | 269 MiB/s | 178 µs | 565 MiB/s | 93 µs | 284 MiB/s | 173 µs |
| 256 KiB | 716 | 248 | 1043 | 208 | 814 | 203 |
| **1 MiB** | **1039** | **582** | **762** | **810** | **1412** | **468** |
| 4 MiB | 1784 | 1945 | 923 | 2290 | 1778 | 1778 |
| no cache | 268 | 207 | 608 | 75 | 310 | 195 |

- A hot 4 KiB read costs 1.0–5 µs with any block size, against 75–209 µs uncached.
- Every miss costs a promise round trip of about 100–200 µs.
- **Chosen: 1 MiB blocks with a 64 MiB cache, as the plan suggested.** It is the best sequential-versus-cold-random balance across the three browsers. Large reads are unaffected, because adjacent missing blocks are fetched with one slice.

**Sync mode (Worker, `FileSystemSyncAccessHandle.read`).** Uncached reads are already as fast as cache hits:

| | seq 64 KiB | cold random 4 KiB |
|---|---|---|
| Chrome | 9.2 GiB/s (6.6 µs) | 1.5 µs |
| Firefox | 4.3 GiB/s (14 µs) | 10 µs |
| Safari | 11.7 GiB/s (5.2 µs) | 2.5 µs |

- With a cache, cold random reads only get slower (each miss reads a whole block).
- **Chosen: no cache by default in sync mode.**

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

## Not verified

- **The native pickers and drag and drop, operated by a person.** The real import used Playwright's directory upload into the `webkitdirectory` input. That is the same code path from `FileList` onward, but nobody clicked through a real `showDirectoryPicker()` dialog, the Firefox or Safari folder dialogs, or dropped folders.
  - `candidatesFromDirectoryHandle` and `candidatesFromDrop` (including the 100-entries-per-`readEntries()` loop) are therefore **untested in a browser**.
  - Steps for a person: README §8.
- **The real 2 GB import in Firefox and Safari.** Only Chromium was run with the real files. Firefox and Safari ran the full suite on synthetic files, including a 256 MiB archive.
- **Edge, mobile browsers, Linux and Windows.** Not run.
- **A real quota error.** It was not provoked. The code paths:
  - the worker turns `QuotaExceededError` (and short writes) into a fatal stop with a plain message;
  - the page warns before starting when `estimate()` says the import won't fit.

  Neither was exercised against a full disk or a small quota.
- **The helper-Worker write fallback** (`lib/opfs-write-worker.js`, for browsers without main-thread `createWritable`). All three current browsers have `createWritable`, so this path never ran.
- **`persist()` being granted, and eviction.** Every run saw `false` (Chrome, Safari) or an unanswered prompt (Firefox headless).
- **Safari test runs used the user's own Safari.** Safari has no headless mode or throwaway profile, so `run-browser.mjs safari` opened tabs at `http://localhost:<port>/tests/browser/` in the user's Safari.
  - The suite deletes its `mbtest-*` folders (its last test checks this).
  - A later probe page saw an empty OPFS top level for that origin (usage 4,096 B).
  - Those tabs may still be open.
- **Re-hash while a sync-mode host is mounted** works only in Chrome. In Firefox and Safari it reports "locked by another tab" (see the plan notes below).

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
- **Plan §1.2 open question** (which base-game entries ReACT reads). If the Phase 0 trace shows a small subset, the manifest could mark `data0x.p` as partially needed. The import itself would not change.
- **Manual pass** (README §8) in Firefox and Safari with the native folder dialogs and drag and drop, and one with a nearly full disk, to see the quota message.
- **Opening movie.** `MBOP.mpg` is imported and verified but unused. Transcoding it is Phase 7.
