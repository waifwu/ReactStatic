// Synthetic `.p` archive generator for tests. Builds valid archives from
// made-up content and deliberately corrupt variants. Nothing here comes from
// the game: names and bodies are invented. Runs in Node and in browsers.

import { P_KEY, P_HEADER_SIZE, P_ENTRY_SIZE } from '../../lib/pfile.js';

/** Deterministic pseudo-random bytes (xorshift32). */
export function fakeBytes(n, seed = 1) {
  const out = new Uint8Array(n);
  let x = seed >>> 0 || 0x9e3779b9;
  for (let i = 0; i < n; i++) {
    x ^= x << 13; x >>>= 0; x ^= x >>> 17; x ^= x << 5; x >>>= 0;
    out[i] = x & 0xff;
  }
  return out;
}

/**
 * Build an archive. entries: [{ name: 'ASCII name', data: Uint8Array }].
 * Bodies are packed after the table in order (as in the real archives).
 * Returns Uint8Array.
 */
export function buildP(entries, { flags = 0 } = {}) {
  const count = entries.length;
  const tableEnd = P_HEADER_SIZE + count * P_ENTRY_SIZE;
  const total = tableEnd + entries.reduce((s, e) => s + e.data.length, 0);
  const out = new Uint8Array(total);
  const dv = new DataView(out.buffer);
  dv.setUint32(0, flags, true);
  dv.setUint32(4, (count ^ P_KEY) >>> 0, true);
  let off = tableEnd;
  entries.forEach((e, i) => {
    const base = P_HEADER_SIZE + i * P_ENTRY_SIZE;
    const name = new TextEncoder().encode(e.name);
    if (name.length >= 0x3b) throw new Error('name too long');
    for (let j = 0; j < 0x3b; j++) {
      const b = j < name.length ? name[j] : 0;
      out[base + j] = b ^ ((i * j * 3 + 0x3d) & 0xff);
    }
    dv.setUint32(base + 0x3c, off, true);
    dv.setUint32(base + 0x40, (e.data.length ^ P_KEY) >>> 0, true);
    out.set(e.data, off);
    off += e.data.length;
  });
  return out;
}

/** A small valid archive of `count` entries with invented names. */
export function sampleP(count = 5, { seed = 7, flags = 0, bodySize = (i) => 100 + i * 37 } = {}) {
  const entries = [];
  for (let i = 0; i < count; i++) entries.push({ name: `fake\\item${String(i).padStart(3, '0')}.bin`, data: fakeBytes(bodySize(i), seed + i) });
  return buildP(entries, { flags });
}

function setEntry(bytes, i, { offset, size }) {
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const base = P_HEADER_SIZE + i * P_ENTRY_SIZE;
  if (offset !== undefined) dv.setUint32(base + 0x3c, offset, true);
  if (size !== undefined) dv.setUint32(base + 0x40, (size ^ P_KEY) >>> 0, true);
}
function getEntry(bytes, i) {
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const base = P_HEADER_SIZE + i * P_ENTRY_SIZE;
  return { offset: dv.getUint32(base + 0x3c, true), size: (dv.getUint32(base + 0x40, true) ^ P_KEY) >>> 0 };
}

/** Corrupt variants of a valid archive. Each returns a new Uint8Array. */
export const corrupt = {
  /** Cut off the last n bytes: last entry ends past EOF. */
  truncated: (p, n = 10) => p.slice(0, p.length - n),
  /** Extra bytes after the last entry. */
  trailing: (p, n = 10) => { const o = new Uint8Array(p.length + n); o.set(p); return o; },
  /** Header count XOR key broken: decodes to a huge count. */
  badCount: (p) => { const o = p.slice(); new DataView(o.buffer).setUint32(4, 0x12345678, true); return o; },
  /** Count one higher than the table: the table runs into the bodies. */
  countPlusOne: (p) => { const o = p.slice(); const dv = new DataView(o.buffer); const c = (dv.getUint32(4, true) ^ P_KEY) >>> 0; dv.setUint32(4, ((c + 1) ^ P_KEY) >>> 0, true); return o; },
  /** Entry 1 starts 4 bytes early: overlaps entry 0. */
  overlap: (p) => { const o = p.slice(); const e = getEntry(o, 1); setEntry(o, 1, { offset: e.offset - 4, size: e.size + 4 }); return o; },
  /** Entry 0 shrinks by 4: a gap before entry 1, sum no longer matches. */
  gap: (p) => { const o = p.slice(); const e = getEntry(o, 0); setEntry(o, 0, { size: e.size - 4 }); return o; },
  /** Entry offset pointing into the table. */
  intoTable: (p) => { const o = p.slice(); setEntry(o, 0, { offset: 4 }); return o; },
  /** Only the 8-byte header. */
  headerOnly: (p) => p.slice(0, 8),
  /** Shorter than the header. */
  tiny: () => new Uint8Array(5),
  /** Empty table (count 0) plus junk. */
  empty: () => { const o = new Uint8Array(16); new DataView(o.buffer).setUint32(4, P_KEY, true); return o; },
};
