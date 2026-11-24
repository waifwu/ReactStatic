// A synthetic stand-in for the user's files: the same 16 file names and
// folder split as the real manifest, filled with invented content, plus a
// manifest built from that content. Used by Node and browser tests.

import { MANIFEST } from '../../lib/manifest.js';
import { sha256Hex } from '../../lib/sha256.js';
import { sampleP, fakeBytes } from './gen-p.js';

/**
 * Returns { manifest, files: [{ dir, name, bytes }] }.
 * scale multiplies archive body sizes (scale 1 gives a few KB per archive).
 * The archives' `lookup` roles are left out, so every file is stored whole
 * (lib/ptrim.js); the invented archives all use the same entry names, and with
 * the roles most of them would be dropped. Tests of trimming build their own set.
 */
export function makeTestSet({ scale = 1, bigName = null, bigBytes = 0 } = {}) {
  const files = MANIFEST.map((e, i) => {
    let bytes;
    if (e.kind === 'p') {
      const body = e.name === bigName ? Math.ceil(bigBytes / 8) : 64 * scale + i * 11;
      bytes = sampleP(8, { seed: 100 + i * 9, flags: e.flags || 0, bodySize: (k) => body + k });
    } else bytes = fakeBytes((e.kind === 'exe' ? 3000 : 2000) * scale + i, 500 + i);
    return { dir: e.dir, name: e.name, bytes };
  });
  const manifest = MANIFEST.map(({ lookup, ...e }, i) => Object.freeze({
    ...e,
    size: files[i].bytes.length,
    sha256: sha256Hex(files[i].bytes),
    ...(e.kind === 'p' ? { entries: 8 } : {}),
  }));
  return { manifest, files };
}
