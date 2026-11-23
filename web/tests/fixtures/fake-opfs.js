// In-memory stand-in for the OPFS handle API, for Node tests of lib/vfs.js.
// Covers what the module uses: getDirectoryHandle, getFileHandle, entries,
// removeEntry, getFile, createWritable and createSyncAccessHandle (with the
// exclusive lock, and the 'read-only' shared mode when `sharedReadOnly`).
// Browser behaviour is tested for real in tests/browser.

function domError(name, message) { const e = new Error(message); e.name = name; return e; }

export class FakeFile {
  constructor(name) { this.kind = 'file'; this.name = name; this.data = new Uint8Array(0); this.locks = 0; this.exclusive = false; }
}

export class FakeFileHandle {
  constructor(node, opts) { this.kind = 'file'; this.name = node.name; this.node = node; this.opts = opts; }
  async getFile() { return new File([this.node.data.slice()], this.name); }
  async createWritable() {
    const node = this.node;
    if (node.exclusive) throw domError('NoModificationAllowedError', 'locked');
    const chunks = [];
    return {
      async write(b) { chunks.push(b instanceof Uint8Array ? b.slice() : new Uint8Array(b)); },
      async close() { const t = chunks.reduce((s, c) => s + c.length, 0); const d = new Uint8Array(t); let p = 0; for (const c of chunks) { d.set(c, p); p += c.length; } node.data = d; },
      async abort() {},
    };
  }
  async createSyncAccessHandle(options = {}) {
    const node = this.node;
    const shared = this.opts.sharedReadOnly && options.mode === 'read-only';
    if (node.exclusive || (!shared && node.locks > 0)) throw domError('NoModificationAllowedError', 'file is locked');
    node.locks++;
    if (!shared) node.exclusive = true;
    let open = true;
    const check = () => { if (!open) throw domError('InvalidStateError', 'closed'); };
    return {
      read(buf, { at = 0 } = {}) { check(); const n = Math.max(0, Math.min(buf.length, node.data.length - at)); buf.set(node.data.subarray(at, at + n)); return n; },
      write(buf, { at = 0 } = {}) {
        check(); if (shared) throw domError('NoModificationAllowedError', 'read-only');
        const end = at + buf.length; if (end > node.data.length) { const d = new Uint8Array(end); d.set(node.data); node.data = d; }
        node.data.set(buf, at); return buf.length;
      },
      truncate(n) { check(); const d = new Uint8Array(n); d.set(node.data.subarray(0, n)); node.data = d; },
      getSize() { check(); return node.data.length; },
      flush() { check(); },
      close() { if (open) { open = false; node.locks--; if (!shared) node.exclusive = false; } },
    };
  }
}

export class FakeDirHandle {
  constructor(name = '', opts = {}) { this.kind = 'directory'; this.name = name; this.children = new Map(); this.opts = opts; }
  async getDirectoryHandle(name, { create = false } = {}) {
    let c = this.children.get(name);
    if (!c) { if (!create) throw domError('NotFoundError', name); c = new FakeDirHandle(name, this.opts); this.children.set(name, c); }
    if (c.kind !== 'directory') throw domError('TypeMismatchError', name);
    return c;
  }
  async getFileHandle(name, { create = false } = {}) {
    let c = this.children.get(name);
    if (!c) { if (!create) throw domError('NotFoundError', name); c = new FakeFile(name); this.children.set(name, c); }
    if (c.kind !== 'file') throw domError('TypeMismatchError', name);
    return new FakeFileHandle(c, this.opts);
  }
  async removeEntry(name, { recursive = false } = {}) {
    const c = this.children.get(name);
    if (!c) throw domError('NotFoundError', name);
    if (c.kind === 'directory' && c.children.size && !recursive) throw domError('InvalidModificationError', 'not empty');
    if (c.kind === 'file' && c.locks) throw domError('NoModificationAllowedError', 'locked');
    this.children.delete(name);
  }
  async *entries() {
    for (const [name, c] of [...this.children]) yield [name, c.kind === 'directory' ? c : new FakeFileHandle(c, this.opts)];
  }
}

/** Put a file at parts (['game','ReACT','00.p']) with bytes. */
export async function putFile(root, parts, bytes) {
  let d = root;
  for (const p of parts.slice(0, -1)) d = await d.getDirectoryHandle(p, { create: true });
  const fh = await d.getFileHandle(parts[parts.length - 1], { create: true });
  fh.node.data = bytes.slice();
}

export async function readFakeFile(root, parts) {
  let d = root;
  for (const p of parts.slice(0, -1)) d = await d.getDirectoryHandle(p);
  return (await d.getFileHandle(parts[parts.length - 1])).node.data;
}
