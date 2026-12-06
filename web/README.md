# web — Browser Frontend, OPFS Importer & VFS

Bring-your-own-files static web frontend for the MELTY BLOOD Re·ACT WebAssembly build. Plain ES modules with no build step, no npm dependencies, and no COOP/COEP headers required (no `SharedArrayBuffer`). All game files stay in the browser's Origin Private File System (OPFS).

## Layout

| Path | Purpose |
|---|---|
| `index.html`, `app.js`, `style.css` | Asset import page: folder picker / drag-and-drop, streaming SHA-256 & `.p` verification, OPFS storage management, save-zip export/import. |
| `play.html`, `play.js` | Game page: mounts OPFS via `lib/vfs.js`, loads JSPI or Asyncify wasm from `build/`, runs WebGL2 + AudioWorklet + Gamepad API. |
| `settings.html`, `settings.js` | Browser replacement for the Windows launcher (`app.cfg`, `cfg.cfg`, page settings, settings zip export/import). |
| `controls.html`, `lib/controls-*.js` | Keyboard remapping (localStorage `mbr-controls-v1`) and gamepad button binding (`cfg.cfg`). |
| `lib/manifest.js`, `lib/pfile.js`, `lib/ptrim.js`, `lib/sha256.js` | 16-file manifest, `.p` table parser/self-check, unreachable-entry trimmer, streaming SHA-256. |
| `lib/vfs.js`, `lib/paths.js`, `lib/blockcache.js`, `lib/opfs.js`, `lib/zip.js` | Win32-style virtual filesystem over OPFS (`async` and `sync` modes), LRU block cache with read-ahead, zip codec. |
| `lib/import-worker.js`, `lib/import-client.js`, `lib/opfs-write-worker.js` | Worker-side sync OPFS writer and main-thread import controller. |
| `lib/jspi.js` | `WebAssembly.Suspending` / `WebAssembly.promising` wrapper for JSPI builds. |
| `lib/audio.js`, `lib/audio-worklet.js` | Web Audio output and playhead-servo AudioWorklet (25 ms default latency). |
| `lib/fullscreen.js` | Aspect-fit sizing, scaling modes (`sharp`, `pixels`, `smooth`, `upscale`), Fullscreen API, Keyboard Lock. |
| `lib/gamecfg.js`, `lib/cfgcfg.js`, `lib/settings-store.js` | `app.cfg` / `cfg.cfg` codecs (encryption + checksums) and page settings (`mbr.settings.v1`). |
| `tools/serve.mjs` | Local static server (`http://localhost:8642/`); maps `/build/` → `../recompiler/out/web/`. |
| `tools/extract.sh`, `tools/check-real.mjs`, `tools/check-trim.mjs`, `tools/cfgcfg.mjs` | CLI helpers for extracting disc archives, checking files on disk, and editing `cfg.cfg`. |
| `tests/node/`, `tests/browser/`, `tests/run-browser.mjs` | Node unit tests and headless real-OPFS browser test suite (synthetic fixtures). |

## Prepare files & serve locally

```bash
# Optional: extract from disc images + English v2.0 patch (requires 7zz and bsdtar)
bash web/tools/extract.sh "/path/to/collection" "/path/to/output"
node web/tools/check-real.mjs "/path/to/output"

# Build wasm (see recompiler/README.md), then serve
make -C recompiler gen && make -C recompiler wasm-all -j8
node web/tools/serve.mjs
```

1. Open `http://localhost:8642/`, select your extracted or installed game folder(s), and click **Import**.
2. Open `http://localhost:8642/play.html` (same origin/port, since OPFS is origin-scoped).

## OPFS layout & trimmed archives

All files live under OPFS directory `mbr/`:

```text
mbr/
  import-state.json      completion records (required for a file to be visible)
  game/ReACT/            mbr.exe, 00.p–07.p, 00ft.p, 10.p
  game/MeltyBlood/       data00.p–data03.p, MBOP.mpg
  user/ReACT/            writable overlay: app.cfg, cfg.cfg, _Path.dat, replay/*.rpd
  user/MeltyBlood/
```

- **Manifest policy (`lib/manifest.js`):** `mbr.exe` requires an exact size and SHA-256 match (generated C is tied to this exact exe). Archives and `MBOP.mpg` require exact size and a clean `.p` table self-check; their SHA-256 is advisory.
- **Trimming (`lib/ptrim.js`):** The importer hashes full source archives but stores only the table and entries reachable under the game's archive search order (plus 64 KiB alignment lead-ins for BGM tracks), reducing storage from 2.05 GB to ~1.44 GB. `lib/vfs.js` exposes virtual offsets transparently; any unexpected read into a trimmed gap increments `fs.info.gapReads`. Pass `{ trim: false }` to store whole files.
- **User area:** Held in memory and flushed behind to OPFS (`autoFlushMs: 250` and explicit `fs.flush()`). Imported files are read-only and cannot be shadowed. `replay\` is always created at mount.

## VFS API (`lib/vfs.js`)

```js
import { mountGameFs } from './lib/vfs.js';

const fs = await mountGameFs({
  mode: 'async',        // 'async' (main thread: Blob.slice + cache) or 'sync' (Worker: SyncAccessHandle)
  root: 'mbr',
  mounts: [{ path: 'C:\\Games\\MeltyBloodReACT', dir: 'ReACT' }, { path: 'C:\\Games\\MeltyBlood', dir: 'MeltyBlood' }],
  cwd: 'C:\\Games\\MeltyBloodReACT',
  blockSize: 1 << 20,   // 1 MiB blocks; play.js uses cacheBytes: 256 MiB, readAhead: 4 MiB
  cacheBytes: 64 << 20,
});
```

Supports case-insensitive Win32 paths and wildcards (`stat`, `list`, `open`, `read`/`readSync`, `write`/`writeSync`, `truncate`, `unlink`, `rename`, `mkdir`, `prefetch`, `flush`, `exportUserZip`, `importUserZip`, `unmount`). In `async` mode, `readSync()` serves cache hits synchronously and throws `NeedsAsync` on misses so the JSPI/Asyncify host only suspends when needed.

## Game page URL parameters (`play.html`)

URL parameters override `settings.html` values:

- `mode=jspi|asyncify` — force WebAssembly stack-switching mode (auto-detected by default).
- `scaling=sharp|pixels|smooth|upscale`, `scale=fit|1|2|…`, `integer=1`, `lowlatency=1` — display scaling and canvas hints.
- `sound=0|1`, `mute=1`, `audioLatency=MS` (default `25`) — audio options (audio starts on first user gesture).
- `fullscreen=off`, `escape=browser` — fullscreen behavior (`Alt+Enter` toggles fullscreen; `Esc` maps to Pause in-browser rather than quitting).

On first start without `app.cfg`/`cfg.cfg`, the game page seeds 32-bit colour and 32-bit textures (`PORT_START` in `lib/gamecfg.js`). `settings.html` warns when a game tab holds the `mbr-game-running` Web Lock.

## Browser compatibility notes

- **Safari `createWritable()`:** `write(view)` writes the view's entire underlying `ArrayBuffer`; always pass an exact-size buffer (handled in `lib/opfs.js`, with Worker fallback `lib/opfs-write-worker.js`).
- **Sync handles:** Firefox and Safari open `FileSystemSyncAccessHandle` exclusively (`EBUSY` across tabs); Chrome supports shared `mode: 'read-only'`.
- **Fullscreen Escape:** Chrome/Edge lock `Esc` via Keyboard Lock (short press pauses, hold exits fullscreen); Firefox/Safari exit fullscreen immediately.

## Tests

```bash
node --test web/tests/node/                  # unit tests (SHA-256, .p, trimming, VFS, zip, cfg codecs)
node web/tests/run-browser.mjs chrome firefox # real-OPFS headless browser tests (synthetic fixtures)
node web/tests/fullscreen-cdp.mjs            # Chrome CDP fullscreen/scaling checks
```

Detailed test measurements and benchmarks are recorded in [`PROGRESS.md`](PROGRESS.md).
