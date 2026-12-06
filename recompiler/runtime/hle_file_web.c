/* File backend on web/lib/vfs.js (hle_file.h): the browser build.
 *
 * The page mounts the virtual drive (imported files in OPFS, read-only, plus the writable
 * user area) and hands it over as Module.mbr.fs. Guest paths go to it unchanged: it
 * resolves Windows paths against its own mounts and current directory, without regard
 * to case.
 *
 * Reads. On the main thread the imported files are read through a block cache, and a miss
 * needs an asynchronous OPFS read, while the game's ReadFile is synchronous. So a read
 * first tries the synchronous path (vfs readSync: a cache hit, or any read when the page
 * mounted the drive in a Worker with synchronous access handles), and only a miss suspends
 * the wasm stack until the blocks have arrived. Nothing else runs meanwhile: no other
 * guest thread is resumed, so to the game the read simply blocked, as on Windows, and the
 * order of execution is the same as in the native build.
 *
 * Except for a background thread in a real-time run (hle_thread.h thr_in_background: the
 * battle loader). Its miss starts the read and then sleeps the thread until the data is
 * there, so the main thread goes on drawing the loading screen while a download is under
 * way, as it does on Windows while the loader waits for the disk.
 *
 * Everything but reads of imported files is synchronous in vfs.js (the user area lives in
 * memory and is written behind to OPFS), and the file pointer is kept here. */
#include "hle.h"
#include "hle_file.h"
#include "hle_thread.h"
#include "hle_sound.h"

#include <emscripten.h>
#include "host_async.h"
#include <stdlib.h>
#include <string.h>

/* vfs.js numbers its descriptors upwards without reuse, and the game opens and closes an
 * archive for every entry it loads; so descriptors here are slots of this table. */
#define MAX_FD 256
static struct { int used; int vfd; double pos; } fds[MAX_FD];

EM_JS(int, js_fs_open, (const char *path, int write, int create, int exclusive, int truncate, uint32_t *err), {
    try {
        return Module.mbr.fs.open(UTF8ToString(path), { write: !!write, create: !!create, exclusive: !!exclusive, truncate: !!truncate });
    } catch (e) {
        HEAPU32[err >> 2] = e && e.win32 ? e.win32 : 31;
        return -1;
    }
});

/* bytes read, or -2 when the data is not in the cache and the read must be awaited */
EM_JS(double, js_fs_read_sync, (int fd, uint32_t ptr, uint32_t n, double pos), {
    const host = Module.mbr;
    try {
        const r = host.fs.readSync(fd, HEAPU8.subarray(ptr, ptr + n), pos);
        host.stats.readsSync++;
        host.stats.bytesRead += r;
        return r;
    } catch (e) {
        if (e && e.name === 'NeedsAsync') return -2;
        host.stats.readErrors++;
        console.error('vfs read failed', e);
        return -1;
    }
});

/* only: nothing but these bytes is fetched (vfs.js read's { readAhead: false }) */
MBR_ASYNC_JS(double, js_fs_read_async, (int fd, uint32_t ptr, uint32_t n, double pos, int only), {
    const host = Module.mbr;
    const t0 = performance.now();
    try {
        const r = await host.fs.read(fd, HEAPU8.subarray(ptr, ptr + n), pos, only ? { readAhead: false } : undefined);
        host.stats.readsAsync++;
        host.stats.bytesRead += r;
        host.stats.readWaitMs += performance.now() - t0;
        return r;
    } catch (e) {
        host.stats.readErrors++;
        console.error('vfs read failed', e);
        return -1;
    }
});

/* The same read without waiting for it: returns a ticket for js_fs_read_poll. */
EM_JS(int, js_fs_read_begin, (int fd, uint32_t ptr, uint32_t n, double pos, int only), {
    const host = Module.mbr;
    const io = host.io || (host.io = { next: 1, done: new Map() });
    const id = io.next++;
    const t0 = performance.now();
    host.fs.read(fd, HEAPU8.subarray(ptr, ptr + n), pos, only ? { readAhead: false } : undefined).then((r) => {
        host.stats.readsAsync++;
        host.stats.readsBackground = (host.stats.readsBackground || 0) + 1;
        host.stats.bytesRead += r;
        host.stats.readWaitMs += performance.now() - t0;
        io.done.set(id, r);
    }, (e) => {
        host.stats.readErrors++;
        console.error('vfs read failed', e);
        io.done.set(id, -1);
    });
    return id;
});

/* bytes read, -1 on an error, or -3 while the read is still under way */
EM_JS(double, js_fs_read_poll, (int id), {
    const io = Module.mbr.io;
    if (!io.done.has(id)) return -3;
    const r = io.done.get(id);
    io.done.delete(id);
    return r;
});

EM_JS(int, js_fs_write, (int fd, uint32_t ptr, uint32_t n, double pos), {
    try {
        Module.mbr.fs.writeSync(fd, HEAPU8.subarray(ptr, ptr + n), pos);
        return n;
    } catch (e) {
        return -1;
    }
});

EM_JS(double, js_fs_size, (int fd), {
    try { return Module.mbr.fs.fstat(fd).size; } catch (e) { return -1; }
});

EM_JS(void, js_fs_close, (int fd), {
    try { Module.mbr.fs.close(fd); } catch (e) {}
});

/* -1 absent, 0 file, 1 directory */
EM_JS(int, js_fs_stat, (const char *path), {
    try {
        const st = Module.mbr.fs.stat(UTF8ToString(path));
        return st ? (st.isDir ? 1 : 0) : -1;
    } catch (e) {
        return -1;
    }
});

EM_JS(int, js_fs_unlink, (const char *path, uint32_t *err), {
    try {
        Module.mbr.fs.unlink(UTF8ToString(path));
        return 0;
    } catch (e) {
        HEAPU32[err >> 2] = e && e.win32 ? e.win32 : 31;
        return -1;
    }
});

/* runs the listing and keeps it for js_fs_list_get; returns the count */
EM_JS(int, js_fs_list, (const char *pattern), {
    const host = Module.mbr;
    try { host.listing = host.fs.list(UTF8ToString(pattern)); } catch (e) { host.listing = []; }
    return host.listing.length;
});

EM_JS(double, js_fs_list_get, (int i, char *name, int name_n, int *is_dir), {
    const e = Module.mbr.listing[i];
    stringToUTF8(e.name, name, name_n);
    HEAP32[is_dir >> 2] = e.isDir ? 1 : 0;
    return e.size;
});

int hf_open(const char *gp, uint32_t access, uint32_t disp, uint32_t *err, char *where, size_t where_n)
{
    /* the same reading of the arguments as the native backend: a write handle, or a
     * disposition that creates or truncates, opens for writing */
    int writing = (access & 0x40000000u) || disp == 1 || disp == 2 || disp == 5;
    int create = disp == 1 || disp == 2 || disp == 4;
    int fd = 0;
    while (fd < MAX_FD && fds[fd].used) fd++;
    if (fd == MAX_FD) {
        *err = 4; /* ERROR_TOO_MANY_OPEN_FILES */
        return -1;
    }
    int vfd = js_fs_open(gp, writing, create, disp == 1, disp == 2 || disp == 5, err);
    if (vfd < 0) return -1;
    fds[fd].used = 1;
    fds[fd].vfd = vfd;
    fds[fd].pos = 0;
    snprintf(where, where_n, "vfs:%s", gp);
    return fd;
}

/* one read at the descriptor's position; a miss waits as the comment at the top says */
static double read_at(int fd, uint32_t buf, uint32_t n, int only)
{
    double r = js_fs_read_sync(fds[fd].vfd, buf, n, fds[fd].pos);
    if (r == -2) {
        if (thr_in_background()) {
            int id = js_fs_read_begin(fds[fd].vfd, buf, n, fds[fd].pos, only);
            while ((r = js_fs_read_poll(id)) == -3) thr_pause(1); /* the other threads run meanwhile */
        } else {
            snd_pump(); /* the main thread waits for the network: the sound ahead of the mix covers it */
            r = js_fs_read_async(fds[fd].vfd, buf, n, fds[fd].pos, only);
        }
    }
    if (r > 0) fds[fd].pos += r;
    return r;
}

/* A background thread's large read goes in pieces with the end of its time slice looked at
 * between them: the battle loader reads a character's voices in one call of up to 27 MB,
 * and copying that out of the cache in one go (or taking it from the network in one
 * response) held a frame for 30 ms. */
#define BG_READ_PIECE (8u << 20)

uint32_t hf_read(int fd, uint32_t buf, uint32_t n)
{
    if (fd < 0 || fd >= MAX_FD || !fds[fd].used || !n) return 0;
    if (n <= BG_READ_PIECE || !thr_in_background()) {
        double r = read_at(fd, buf, n, 0);
        return r < 0 ? 0 : (uint32_t)r;
    }
    uint32_t done = 0;
    while (done < n) {
        uint32_t k = n - done < BG_READ_PIECE ? n - done : BG_READ_PIECE;
        double r = read_at(fd, buf + done, k, 0);
        if (r <= 0) break;
        done += (uint32_t)r;
        if ((uint32_t)r < k) break;
        thr_slice_check();
    }
    return done;
}

uint32_t hf_read_only(int fd, uint32_t buf, uint32_t n)
{
    if (fd < 0 || fd >= MAX_FD || !fds[fd].used || !n) return 0;
    double r = read_at(fd, buf, n, 1);
    return r < 0 ? 0 : (uint32_t)r;
}

int hf_write(int fd, uint32_t buf, uint32_t n, uint32_t *written)
{
    *written = 0;
    if (fd < 0 || fd >= MAX_FD || !fds[fd].used) return -1;
    if (js_fs_write(fds[fd].vfd, buf, n, fds[fd].pos) < 0) return -1;
    fds[fd].pos += n;
    *written = n;
    return 0;
}

int hf_size(int fd, uint64_t *size)
{
    if (fd < 0 || fd >= MAX_FD || !fds[fd].used) return -1;
    double s = js_fs_size(fds[fd].vfd);
    if (s < 0) return -1;
    *size = (uint64_t)s;
    return 0;
}

int hf_seek(int fd, int64_t dist, int whence, uint64_t *pos)
{
    if (fd < 0 || fd >= MAX_FD || !fds[fd].used) return -1;
    double base = 0;
    if (whence == 1) base = fds[fd].pos;
    else if (whence == 2) {
        base = js_fs_size(fds[fd].vfd);
        if (base < 0) return -1;
    }
    double p = base + (double)dist;
    if (p < 0) return -1;
    fds[fd].pos = p;
    *pos = (uint64_t)p;
    return 0;
}

/* vfs.js keeps no modification times */
int hf_mtime(int fd, int64_t *t)
{
    if (fd < 0 || fd >= MAX_FD || !fds[fd].used) return -1;
    *t = 0;
    return 0;
}

void hf_close(int fd)
{
    if (fd < 0 || fd >= MAX_FD || !fds[fd].used) return;
    fds[fd].used = 0;
    js_fs_close(fds[fd].vfd);
}

int hf_attributes(const char *gp, uint32_t *attr)
{
    int r = js_fs_stat(gp);
    if (r < 0) return -1;
    *attr = r ? 0x10u : 0x20u;
    return 0;
}

int hf_delete(const char *gp, uint32_t *err) { return js_fs_unlink(gp, err); }

int hf_find(const char *pattern, HfEnt **ents)
{
    int n = js_fs_list(pattern);
    *ents = NULL;
    if (n <= 0) return 0;
    *ents = calloc((size_t)n, sizeof(HfEnt));
    if (!*ents) return 0;
    for (int i = 0; i < n; i++) {
        int is_dir = 0;
        (*ents)[i].size = (uint64_t)js_fs_list_get(i, (*ents)[i].name, (int)sizeof (*ents)[i].name, &is_dir);
        (*ents)[i].attr = is_dir ? 0x10u : 0x20u;
        (*ents)[i].mtime = 0;
    }
    return n;
}

/* ------------------------------------------------------------------ background fills (hle_file.h)
 * In pieces of 1 MiB, in file order, each through a buffer of its own so that a fill that
 * was ended writes nothing more into guest memory. */
EM_JS(int, js_fs_fill_begin, (int fd, uint32_t ptr, uint32_t n, double pos), {
    const host = Module.mbr;
    const fills = host.fills || (host.fills = { next: 1, map: new Map() });
    const id = fills.next++;
    const st = { got: 0, n, done: false, ended: false, waiters: [] };
    fills.map.set(id, st);
    const wake = () => { const w = st.waiters; st.waiters = []; for (const f of w) f(); };
    (async () => {
        try {
            while (st.got < n && !st.ended) {
                const k = Math.min(1 << 20, n - st.got);
                const piece = new Uint8Array(k);
                const r = await host.fs.read(fd, piece, pos + st.got);
                if (st.ended) break;
                HEAPU8.set(r === k ? piece : piece.subarray(0, r), ptr + st.got);
                st.got += r;
                host.stats.bytesRead += r;
                host.stats.bytesFilled = (host.stats.bytesFilled || 0) + r;
                wake();
                if (r < k) break;
            }
        } catch (e) {
            if (!st.ended) { host.stats.readErrors++; console.error('vfs background read failed', e); }
        }
        st.done = true;
        wake();
    })();
    return id;
});

EM_JS(double, js_fs_fill_got, (int id, int *done), {
    const st = Module.mbr.fills.map.get(id);
    HEAP32[done >> 2] = !st || st.done ? 1 : 0;
    return st ? st.got : 0;
});

MBR_ASYNC_JS(void, js_fs_fill_wait, (int id, double bytes), {
    const st = Module.mbr.fills.map.get(id);
    while (st && !st.done && st.got < bytes) await new Promise((resolve) => st.waiters.push(resolve));
});

EM_JS(void, js_fs_fill_end, (int id), {
    const fills = Module.mbr.fills;
    const st = fills.map.get(id);
    if (!st) return;
    st.ended = true;
    fills.map.delete(id);
});

int hf_fill_begin(int fd, uint32_t buf, uint32_t n)
{
    if (fd < 0 || fd >= MAX_FD || !fds[fd].used || !n) return 0;
    int id = js_fs_fill_begin(fds[fd].vfd, buf, n, fds[fd].pos);
    fds[fd].pos += n;
    return id;
}

uint32_t hf_fill_got(int ticket, int *done) { return (uint32_t)js_fs_fill_got(ticket, done); }
void hf_fill_wait(int ticket, uint32_t bytes)
{
    snd_pump(); /* as before any wait of the main thread (read_at) */
    js_fs_fill_wait(ticket, bytes);
}
void hf_fill_end(int ticket) { js_fs_fill_end(ticket); }
