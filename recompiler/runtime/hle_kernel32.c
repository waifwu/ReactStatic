/* KERNEL32 HLE. Return values follow what the Wine reference returned where the
 * relay trace shows them (GetVersion, GetACP, standard handles, GetFileType, ...). */
#define _DARWIN_C_SOURCE
#include "hle.h"
#include "hle_modules.h"
#include "hle_thread.h"
#include "hle_gfx.h"
#include "hle_file.h"
#include "hle_sound.h"
#include "host.h"
#include "layout.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

uint32_t g_last_error;
#define SETERR(e) (g_last_error = (e))

/* ------------------------------------------------------------------ handles */
enum { H_FREE, H_FILE, H_MUTEX, H_EVENT, H_THREAD, H_MAPPING, H_FIND };
typedef struct {
    int kind; int fd; int thread; uint32_t thread_gen;
    int signaled, manual;   /* H_EVENT */
    char path[1024];        /* H_FILE: where the backend found it (for the log) */
    char gpath[260];        /* H_FILE, H_MAPPING: the guest path, to open the file again */
} Handle;
#define H_BASE 0xACu
#define H_MAX 256
static Handle handles[H_MAX];

static uint32_t handle_new(int kind)
{
    for (int i = 0; i < H_MAX; i++)
        if (handles[i].kind == H_FREE) {
            handles[i].kind = kind;
            handles[i].fd = -1;
            handles[i].signaled = handles[i].manual = 0;
            handles[i].path[0] = 0;
            handles[i].gpath[0] = 0;
            return H_BASE + 4u * (uint32_t)i;
        }
    return 0;
}

static Handle *handle_get(uint32_t h)
{
    if (h < H_BASE || (h - H_BASE) % 4 || (h - H_BASE) / 4 >= H_MAX) return NULL;
    Handle *p = &handles[(h - H_BASE) / 4];
    return p->kind == H_FREE ? NULL : p;
}

/* ------------------------------------------------------------------ files (backend: hle_file.h) */
/* MBR_FILE_TRACE=path: one tab-separated line per file access, complete for the whole run
 * (the call log stops logging repeated calls after the start-up frames). Fields:
 *   FRAME open  GUEST_PATH ACCESS ok|err=N      FRAME attr GUEST_PATH ok|missing
 *   FRAME read  GUEST_PATH OFFSET BYTES_READ    FRAME view GUEST_PATH OFFSET SIZE
 *   FRAME find  PATTERN    MATCHES
 * ../port-work/tools/archive_reads.py maps the reads to .p archive entries. */
static FILE *file_trace(void)
{
    static int init;
    static FILE *f;
    if (!init) {
        init = 1;
        const char *p = getenv("MBR_FILE_TRACE");
        if (p && *p && !(f = fopen(p, "w"))) hle_log("MBR_FILE_TRACE: cannot write %s\n", p);
    }
    return f;
}
#define FTRACE(...) do { FILE *ft_ = file_trace(); if (ft_) { fprintf(ft_, "%u\t", hle_frame_number()); fprintf(ft_, __VA_ARGS__); } } while (0)

static uint32_t k_CreateFileA(HleCtx *c)
{
    char where[1100];
    uint32_t err = 0;
    int fd = hf_open(gstr(ARG(0)), ARG(1), ARG(4), &err, where, sizeof where);
    FTRACE("open\t%s\t%08x\t%s%.0u\n", gstr(ARG(0)), ARG(1), fd < 0 ? "err=" : "ok", fd < 0 ? err : 0);
    if (fd < 0) { SETERR(err); return 0xFFFFFFFFu; }
    uint32_t h = handle_new(H_FILE);
    Handle *p = handle_get(h);
    p->fd = fd;
    snprintf(p->path, sizeof p->path, "%s", where);
    snprintf(p->gpath, sizeof p->gpath, "%s", gstr(ARG(0)));
    hle_log("  -> %s\n", where);
    SETERR(0);
    return h;
}

static uint32_t k_ReadFile(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    uint32_t buf = ARG(1), n = ARG(2), pread_ = ARG(3);
    if (!p || p->fd < 0) { SETERR(6); return 0; }
    uint64_t at = 0;
    if (file_trace()) hf_seek(p->fd, 0, 1, &at);
    uint32_t done = hf_read(p->fd, buf, n);
    FTRACE("read\t%s\t%llu\t%u\n", p->gpath, (unsigned long long)at, done);
    if (pread_) wr32(pread_, done);
    static int log_reads = -1; /* MBR_LOG_READS=1: one line per read with a checksum of the data, to compare file backends */
    if (log_reads < 0) log_reads = getenv("MBR_LOG_READS") != NULL;
    if (log_reads) {
        uint32_t sum = 2166136261u;
        for (uint32_t i = 0; i < done; i++) sum = (sum ^ rd8(buf + i)) * 16777619u;
        hle_log("  read %s: %u of %u bytes, fnv %08x (thread %d)\n", p->path, done, n, sum, thr_current());
    }
    return 1;
}

static uint32_t k_WriteFile(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    uint32_t buf = ARG(1), n = ARG(2), pw = ARG(3);
    if (!p || p->fd < 0) {
        /* standard handles: echo to the log */
        if (ARG(0) == 0x0c || ARG(0) == 0x10) {
            hle_log("  [std] %.*s\n", (int)n, (const char *)G2H(buf));
            if (pw) wr32(pw, n);
            return 1;
        }
        SETERR(6);
        return 0;
    }
    uint32_t w = 0;
    int r = hf_write(p->fd, buf, n, &w);
    if (pw) wr32(pw, w);
    return r == 0;
}

static uint32_t k_GetFileSize(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    uint64_t size;
    if (!p || hf_size(p->fd, &size) != 0) { SETERR(6); return 0xFFFFFFFFu; }
    if (ARG(1)) wr32(ARG(1), (uint32_t)(size >> 32));
    return (uint32_t)size;
}

static uint32_t k_SetFilePointer(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    if (!p) { SETERR(6); return 0xFFFFFFFFu; }
    int64_t dist = (int32_t)ARG(1);
    if (ARG(2)) dist = (int64_t)(((uint64_t)rd32(ARG(2)) << 32) | ARG(1));
    uint64_t r;
    if (hf_seek(p->fd, dist, ARG(3) == 0 ? 0 : ARG(3) == 1 ? 1 : 2, &r) != 0) { SETERR(131); return 0xFFFFFFFFu; }
    if (ARG(2)) wr32(ARG(2), (uint32_t)(r >> 32));
    return (uint32_t)r;
}

static uint32_t k_CloseHandle(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    if (!p) { SETERR(6); return 0; }
    if (p->fd >= 0) hf_close(p->fd);
    p->kind = H_FREE;
    return 1;
}

static uint32_t k_GetFileAttributesA(HleCtx *c)
{
    uint32_t attr;
    int missing = hf_attributes(gstr(ARG(0)), &attr) != 0;
    FTRACE("attr\t%s\t%s\n", gstr(ARG(0)), missing ? "missing" : "ok");
    if (missing) {
        SETERR(2);
        return 0xFFFFFFFFu;
    }
    return attr;
}

static uint32_t k_DeleteFileA(HleCtx *c)
{
    uint32_t err = 0;
    if (hf_delete(gstr(ARG(0)), &err) != 0) { SETERR(err); return 0; }
    return 1;
}

static uint32_t k_SetFileAttributesA(HleCtx *c)
{
    /* attributes are not modelled (the game folder is never written); succeed for files that exist */
    uint32_t attr;
    if (hf_attributes(gstr(ARG(0)), &attr) != 0) {
        SETERR(2);
        return 0;
    }
    return 1;
}

/* ---- FindFirstFileA / FindNextFileA (the replay browser lists .\\replay\\*.RPD) ---- */
static struct { HfEnt *e; int n, pos; } finds[H_MAX];

static uint64_t unix_to_filetime(int64_t t) { return (uint64_t)(t + 11644473600ll) * 10000000ull; }

static void put_find_data(uint32_t p, const HfEnt *e)
{
    guest_memset(p, 0, 320);
    wr32(p, e->attr);
    uint64_t ft = unix_to_filetime(e->mtime);
    for (int k = 0; k < 3; k++) wr64(p + 4 + 8u * (uint32_t)k, ft);
    wr32(p + 28, (uint32_t)(e->size >> 32));
    wr32(p + 32, (uint32_t)e->size);
    gput_str(p + 44, e->name, 260);
}

static uint32_t k_FindFirstFileA(HleCtx *c)
{
    uint32_t h = handle_new(H_FIND);
    if (!h) { SETERR(4); return 0xFFFFFFFFu; }
    int slot = (int)((h - H_BASE) / 4);
    finds[slot].e = NULL;
    finds[slot].pos = 0;
    finds[slot].n = hf_find(gstr(ARG(0)), &finds[slot].e);
    hle_log("  FindFirstFileA: %d match(es)\n", finds[slot].n);
    FTRACE("find\t%s\t%d\n", gstr(ARG(0)), finds[slot].n);
    if (finds[slot].n <= 0) {
        free(finds[slot].e);
        finds[slot].e = NULL;
        finds[slot].n = 0;
        handles[slot].kind = H_FREE;
        SETERR(2);
        return 0xFFFFFFFFu;
    }
    put_find_data(ARG(1), &finds[slot].e[finds[slot].pos++]);
    return h;
}

static uint32_t k_FindNextFileA(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    if (!p || p->kind != H_FIND) { SETERR(6); return 0; }
    int slot = (int)(p - handles);
    if (finds[slot].pos >= finds[slot].n) { SETERR(18); return 0; } /* ERROR_NO_MORE_FILES */
    put_find_data(ARG(1), &finds[slot].e[finds[slot].pos++]);
    return 1;
}

static uint32_t k_FindClose(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    if (!p || p->kind != H_FIND) { SETERR(6); return 0; }
    int slot = (int)(p - handles);
    free(finds[slot].e);
    finds[slot].e = NULL;
    finds[slot].n = 0;
    p->kind = H_FREE;
    return 1;
}

static uint32_t k_GetFileTime(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    int64_t mt;
    if (!p || p->fd < 0 || hf_mtime(p->fd, &mt) != 0) { SETERR(6); return 0; }
    uint64_t ft = unix_to_filetime(mt);
    for (int k = 1; k <= 3; k++)
        if (ARG(k)) wr64(ARG(k), ft);
    return 1;
}

/* the HLE runs on UTC (GetTimeZoneInformation reports bias 0) */
static uint32_t k_FileTimeToLocalFileTime(HleCtx *c) { wr64(ARG(1), rd64(ARG(0))); return 1; }

static uint32_t k_FileTimeToSystemTime(HleCtx *c)
{
    uint64_t ft = rd64(ARG(0));
    time_t t = (time_t)(ft / 10000000ull) - (time_t)11644473600ll;
    struct tm tm;
    gmtime_r(&t, &tm);
    uint32_t p = ARG(1);
    wr16(p, (uint32_t)tm.tm_year + 1900);
    wr16(p + 2, (uint32_t)tm.tm_mon + 1);
    wr16(p + 4, (uint32_t)tm.tm_wday);
    wr16(p + 6, (uint32_t)tm.tm_mday);
    wr16(p + 8, (uint32_t)tm.tm_hour);
    wr16(p + 10, (uint32_t)tm.tm_min);
    wr16(p + 12, (uint32_t)tm.tm_sec);
    wr16(p + 14, (uint32_t)((ft / 10000ull) % 1000ull));
    return 1;
}

static uint32_t k_FileTimeToDosDateTime(HleCtx *c)
{
    uint64_t ft = rd64(ARG(0));
    time_t t = (time_t)(ft / 10000000ull) - (time_t)11644473600ll;
    struct tm tm;
    gmtime_r(&t, &tm);
    if (ARG(1)) wr16(ARG(1), (uint32_t)((tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday));
    if (ARG(2)) wr16(ARG(2), (uint32_t)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2));
    return 1;
}

static uint32_t k_FlushFileBuffers(HleCtx *c) { (void)c; return 1; }

/* ---- the 16-bit-style file calls: only the sound code uses them (FUN_00419db0 loads a
 * character voice from a loose .wav when the archives lack it; most lookups fail) ---- */
#define HFILE_ERROR 0xFFFFFFFFu
static uint32_t k_OpenFile(HleCtx *c)
{
    const char *name = gstr(ARG(0));
    uint32_t of = ARG(1), style = ARG(2);
    if (style & 0xFFFFu) {
        char s[120];
        snprintf(s, sizeof s, "OpenFile with style %04x is not implemented (only OF_READ)", style);
        hle_stop(s);
    }
    char where[1100];
    uint32_t err = 0;
    int fd = hf_open(name, 0x80000000u, 3, &err, where, sizeof where); /* GENERIC_READ, OPEN_EXISTING */
    if (of) {
        guest_memset(of, 0, 136);
        wr8(of, 136);
        wr8(of + 1, 1);
        wr16(of + 2, fd < 0 ? err : 0);
        gput_str(of + 8, name, 128);
    }
    if (fd < 0) { SETERR(err); return HFILE_ERROR; }
    uint32_t h = handle_new(H_FILE);
    Handle *p = handle_get(h);
    p->fd = fd;
    snprintf(p->path, sizeof p->path, "%s", where);
    snprintf(p->gpath, sizeof p->gpath, "%s", name);
    hle_log("  -> %s\n", where);
    return h;
}

static uint32_t k__llseek(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    uint64_t r;
    if (!p || p->fd < 0 || hf_seek(p->fd, (int32_t)ARG(1), ARG(2) == 0 ? 0 : ARG(2) == 1 ? 1 : 2, &r) != 0) return HFILE_ERROR;
    return (uint32_t)r;
}

static uint32_t k__lread(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    if (!p || p->fd < 0) return HFILE_ERROR;
    return hf_read(p->fd, ARG(1), ARG(2));
}

static uint32_t k__lclose(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    if (!p) return HFILE_ERROR;
    if (p->fd >= 0) hf_close(p->fd);
    p->kind = H_FREE;
    return 0;
}

/* ---- file mapping: only the BGM streamer maps a window of an archive (FUN_0041a1a0, one
 * MP3 entry of 10.p or data00.p). A view is a copy read into the arena when it is mapped,
 * through a descriptor of its own, so the archive handle's file pointer does not move and
 * that handle may be closed while the view lives. Read-only, so a copy is exact. ---- */
static uint32_t k_CreateFileMappingA(HleCtx *c)
{
    Handle *f = handle_get(ARG(0));
    uint32_t protect = ARG(2);
    if (!f || f->kind != H_FILE || !f->gpath[0]) { SETERR(6); return 0; }
    if ((protect & 0xFF) != 2) hle_stop("CreateFileMappingA: only PAGE_READONLY is implemented");
    if (ARG(5)) hle_stop("CreateFileMappingA: named mappings are not implemented");
    uint32_t h = handle_new(H_MAPPING);
    Handle *p = handle_get(h);
    snprintf(p->gpath, sizeof p->gpath, "%s", f->gpath);
    snprintf(p->path, sizeof p->path, "%s", f->path);
    return h;
}

/* Views that fill behind the game. The streamer maps a whole track at once (up to 4.9 MB,
 * the battle music of the base game) when the music starts, on the main thread, and then
 * reads it front to back at the pace of the music. In the browser the copy had to arrive
 * first: with the data coming from a server the picture stood still for it, two seconds at
 * 40 Mbit/s as every battle began. So in real-time runs only the head of a large view is
 * read before MapViewOfFile returns, and the rest arrives in the background, in file order.
 *
 * The game must never read a byte that is not there yet. An MP3 stream is at most 320 kbit/s
 * (40,000 bytes a second) and the streamer decodes at most VIEW_AHEAD seconds beyond what
 * has played (both halves of its buffer, 3.34 s, when a track starts or loops; a looping
 * track starts again at the front). A view starts at the 64 KiB boundary before its track
 * (VIEW_LEAD). So `view_need` bytes are what the game can have touched t seconds after
 * mapping. Every frame checks that the fill is past that line, and waits for it if not
 * (hle_views_frame): then the picture stands still as it used to, and the sound is right
 * either way. (The 65 tracks of 10.p and data00.p are 96 or 128 kbit/s throughout, with no
 * tag and at most 542 bytes that are not a frame, so the game stays far behind the line.)
 *
 * MBR_VIEW_LATE=1 tests that line on any build and clock: a view is read whole, and its
 * tail is then hidden (zeroed) and given back only as the line moves, the latest a fill may
 * ever be. A sound capture that equals the one without it shows that the game reads nothing
 * beyond the line. */
#define VIEW_HEAD (256u << 10)      /* read before MapViewOfFile returns */
#define VIEW_MIN (512u << 10)       /* smaller views are read whole, as before */
#define VIEW_RATE 40000.0           /* bytes a second */
#define VIEW_AHEAD 4.4              /* seconds: 3.34 s of buffer and a second to spare */
#define VIEW_LEAD 65536.0           /* bytes of the view before its track; VIEW_LEAD + VIEW_RATE * VIEW_AHEAD <= VIEW_HEAD */
#define MAX_VIEWS 8
static struct {
    uint32_t mem, size, have, off;  /* have: bytes of the view that are in place; off: its place in the file */
    int fd, ticket;                 /* the fill (browser); ticket 0: the MBR_VIEW_LATE test */
    uint8_t *late;                  /* MBR_VIEW_LATE: the whole view, to give back from */
    double t0;
} views[MAX_VIEWS];
static int views_n, view_late = -1, view_check = -1;
static unsigned long view_frames;
static unsigned long views_filled, views_waited, views_checked, views_wrong;

/* MBR_VIEW_CHECK=1: when a fill has ended, read the view's range once more in one piece and
 * compare (the fill's descriptor is still open) */
static void view_verify(int i)
{
    if (view_check < 0) { const char *v = getenv("MBR_VIEW_CHECK"); view_check = v && atoi(v); }
    if (!view_check) return;
    uint64_t pos;
    uint32_t tmp = hle_arena_alloc(views[i].size), got = 0;
    if (hf_seek(views[i].fd, views[i].off, 0, &pos) == 0) got = hf_read(views[i].fd, tmp, views[i].size);
    int same = got == views[i].size && memcmp(G2H(tmp), G2H(views[i].mem), views[i].size) == 0;
    hle_arena_free(tmp);
    views_checked++;
    if (!same) views_wrong++;
    fprintf(stderr, "view check: %u bytes at file offset %08x: %s\n", views[i].size, views[i].off, same ? "equal to the file" : "DIFFERENT");
}

static double view_now(void) { return hle_clock_is_virtual() ? (double)view_frames / 60.0 : host_now(); }

static uint32_t view_need(int i, double now)
{
    double need = VIEW_LEAD + VIEW_RATE * (VIEW_AHEAD + (now - views[i].t0));
    return need >= (double)views[i].size ? views[i].size : (uint32_t)need;
}

static void view_drop(int i)
{
    if (views[i].ticket) { hf_fill_end(views[i].ticket); hf_close(views[i].fd); }
    free(views[i].late);
    views[i] = views[--views_n];
}

/* once a frame (the frame limiter): keep every filling view ahead of the game */
void hle_views_frame(void)
{
    view_frames++;
    double now = view_now();
    for (int i = views_n - 1; i >= 0; i--) {
        uint32_t need = view_need(i, now);
        if (views[i].late) { /* the test: exactly as late as allowed */
            if (need > views[i].have) {
                memcpy(G2H(views[i].mem + views[i].have), views[i].late + views[i].have, need - views[i].have);
                views[i].have = need;
            }
            if (views[i].have == views[i].size) view_drop(i);
            continue;
        }
        int done = 0;
        uint32_t tail = hf_fill_got(views[i].ticket, &done);
        if (!done && VIEW_HEAD + tail < need) {
            views_waited++;
            hf_fill_wait(views[i].ticket, need - VIEW_HEAD);
            tail = hf_fill_got(views[i].ticket, &done);
        }
        views[i].have = VIEW_HEAD + tail;
        if (done) {
            if (views[i].have != views[i].size)
                hle_log("  view at %08x: only %u of %u bytes arrived\n", views[i].mem, views[i].have, views[i].size);
            view_verify(i);
            view_drop(i);
        }
    }
}

void hle_views_report(FILE *f)
{
    if (views_filled) fprintf(f, "  file views filled in the background: %lu, waited for %lu times\n", views_filled, views_waited);
    if (views_checked) fprintf(f, "    checked against the file: %lu, different: %lu\n", views_checked, views_wrong);
}

static uint32_t k_MapViewOfFile(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    uint32_t access = ARG(1), off_hi = ARG(2), off = ARG(3), size = ARG(4);
    if (!p || p->kind != H_MAPPING) { SETERR(6); return 0; }
    if (access & ~4u) hle_stop("MapViewOfFile: only FILE_MAP_READ is implemented");
    if (off_hi || (off & 0xFFFFu)) { SETERR(87); return 0; } /* offsets must be multiples of the allocation granularity */
    char where[1100];
    uint32_t err = 0;
    int fd = hf_open(p->gpath, 0x80000000u, 3, &err, where, sizeof where);
    if (fd < 0) { SETERR(err); return 0; }
    uint64_t fsize = 0, pos;
    hf_size(fd, &fsize);
    if (off >= fsize) { hf_close(fd); SETERR(87); return 0; }
    if (size == 0 || off + (uint64_t)size > fsize) {
        if (size) { hf_close(fd); SETERR(8); return 0; } /* a view past the end of a read-only file */
        size = (uint32_t)(fsize - off);
    }
    uint32_t mem = hle_arena_alloc(size);
    uint32_t got = 0;
    if (view_late < 0) { const char *v = getenv("MBR_VIEW_LATE"); view_late = v && atoi(v); }
    int behind = size >= VIEW_MIN && views_n < MAX_VIEWS && !view_late && thr_slicing();
    if (hf_seek(fd, off, 0, &pos) == 0) {
        if (behind) {
            got = hf_read_only(fd, mem, VIEW_HEAD);
            int ticket = got == VIEW_HEAD ? hf_fill_begin(fd, mem + VIEW_HEAD, size - VIEW_HEAD) : 0;
            if (ticket) {
                views[views_n].mem = mem; views[views_n].size = size; views[views_n].have = VIEW_HEAD;
                views[views_n].off = off;
                views[views_n].fd = fd; views[views_n].ticket = ticket; views[views_n].late = NULL;
                views[views_n].t0 = view_now();
                views_n++;
                views_filled++;
                hle_log("  view of %s: offset %08x, %u bytes at %08x (%u read, the rest in the background)\n", p->gpath, off, size,
                        mem, got);
                FTRACE("view\t%s\t%u\t%u\n", p->gpath, off, size);
                return mem; /* the descriptor stays open until the fill ends (view_drop) */
            }
            if (got == VIEW_HEAD) got += hf_read(fd, mem + VIEW_HEAD, size - VIEW_HEAD); /* no fills here: the rest at once */
        } else {
            got = hf_read_only(fd, mem, size);
        }
    }
    hf_close(fd);
    hle_log("  view of %s: offset %08x, %u bytes at %08x (%u read)\n", p->gpath, off, size, mem, got);
    FTRACE("view\t%s\t%u\t%u\n", p->gpath, off, got);
    if (got != size) { hle_arena_free(mem); SETERR(30); return 0; }
    if (view_late && size >= VIEW_MIN && views_n < MAX_VIEWS) {
        uint8_t *copy = malloc(size);
        if (copy) {
            memcpy(copy, G2H(mem), size);
            memset(G2H(mem + VIEW_HEAD), 0, size - VIEW_HEAD);
            views[views_n].mem = mem; views[views_n].size = size; views[views_n].have = VIEW_HEAD;
            views[views_n].fd = -1; views[views_n].ticket = 0; views[views_n].late = copy;
            views[views_n].t0 = view_now();
            views_n++;
            views_filled++;
        }
    }
    return mem;
}

static uint32_t k_UnmapViewOfFile(HleCtx *c)
{
    for (int i = 0; i < views_n; i++)
        if (views[i].mem == ARG(0)) { view_drop(i); break; }
    hle_arena_free(ARG(0));
    return 1;
}

/* ------------------------------------------------------------------ heap */
/* One allocator for every heap handle: 8-byte header [size][capacity] before each
 * block, 8-byte aligned blocks, segregated free lists. */
#define VA_LO GUEST_VA_LO
/* Large blocks. Windows' heap (and Wine's, which copies it) does not carve large blocks
 * out of the heap: each becomes its own 64 KB-aligned virtual allocation, fresh (zeroed)
 * pages, and HeapAlloc returns base + 0x20 (the 32-bit HEAP_VIRTUAL_ALLOC_ENTRY header).
 * The alignment and the +0x20 are seen in the reference's pointers (0x089b0020); the
 * 0x7F000 threshold is recalled from Windows/Wine, not measured: every block involved
 * here is 0xb3530 bytes or more. The game stores pointers into such blocks in its
 * actor structures (the per-character data loaded with malloc, +0x2b8..+0x2e3), so their
 * low 16 bits are fixed by this placement on Windows and Wine; a heap that packs them at
 * 8-byte granularity makes them depend on allocation history, and a recording and its
 * playback then differ there. HLE-internal memory (surface pixels, fiber stacks) uses the
 * same region allocator, so it never shifts the game's own heap blocks. */
#define LARGE_BLOCK_MIN 0x7F000u
#define LARGE_HDR 0x20u
#define REGION_LO GUEST_REGION_LO
#define REGION_HI GUEST_REGION_HI
#define HEAP_HI REGION_LO
static uint32_t heap_brk = GUEST_HEAP_LO;
static uint32_t va_brk = VA_LO;
#define NCLASS 513
static uint32_t freelist[NCLASS]; /* class i holds blocks of capacity 8*i; class 0 = large, first fit */

/* ---- 64 KB-granular regions in [REGION_LO, REGION_HI): lowest address that fits ---- */
typedef struct { uint32_t base, size; } Region;
#define MAX_REGIONS 4096
static Region rfree[MAX_REGIONS];   /* free regions, sorted by base, coalesced */
static int rfree_n = -1;
static Region rused[MAX_REGIONS];   /* allocated regions: base, size */
static int rused_n;
static uint32_t region_peak;

static uint32_t region_alloc(uint32_t bytes)
{
    if (rfree_n < 0) { rfree[0].base = REGION_LO; rfree[0].size = REGION_HI - REGION_LO; rfree_n = 1; }
    uint32_t need = (bytes + 0xFFFFu) & ~0xFFFFu;
    for (int i = 0; i < rfree_n; i++) {
        if (rfree[i].size < need) continue;
        uint32_t base = rfree[i].base;
        rfree[i].base += need;
        rfree[i].size -= need;
        if (!rfree[i].size) { memmove(&rfree[i], &rfree[i + 1], sizeof(Region) * (size_t)(rfree_n - i - 1)); rfree_n--; }
        if (rused_n == MAX_REGIONS) hle_stop("out of heap regions");
        rused[rused_n].base = base;
        rused[rused_n].size = need;
        rused_n++;
        if (base + need > region_peak) region_peak = base + need;
        memset(G2H(base), 0, need); /* fresh pages are zero on Windows */
        return base;
    }
    /* Windows would not fail here. The game does not check, and in the wasm build a write
     * through the null pointer it would get lands in mapped memory unnoticed. */
    hle_stop("out of guest memory: the heap regions are full");
    return 0;
}

static int region_of(uint32_t p) /* index in rused of the region holding p, or -1 */
{
    if (p < REGION_LO || p >= REGION_HI) return -1;
    for (int i = 0; i < rused_n; i++)
        if (p >= rused[i].base && p < rused[i].base + rused[i].size) return i;
    return -1;
}

static void region_free(int u)
{
    Region r = rused[u];
    rused[u] = rused[--rused_n];
    int i = 0;
    while (i < rfree_n && rfree[i].base < r.base) i++;
    if (rfree_n == MAX_REGIONS) hle_stop("out of heap regions");
    memmove(&rfree[i + 1], &rfree[i], sizeof(Region) * (size_t)(rfree_n - i));
    rfree[i] = r;
    rfree_n++;
    if (i + 1 < rfree_n && rfree[i].base + rfree[i].size == rfree[i + 1].base) { /* merge with the next */
        rfree[i].size += rfree[i + 1].size;
        memmove(&rfree[i + 1], &rfree[i + 2], sizeof(Region) * (size_t)(rfree_n - i - 2));
        rfree_n--;
    }
    if (i > 0 && rfree[i - 1].base + rfree[i - 1].size == rfree[i].base) { /* and the previous */
        rfree[i - 1].size += rfree[i].size;
        memmove(&rfree[i], &rfree[i + 1], sizeof(Region) * (size_t)(rfree_n - i - 1));
        rfree_n--;
    }
}

static uint32_t large_alloc(uint32_t size)
{
    uint32_t base = region_alloc(size + LARGE_HDR);
    if (!base) return 0;
    uint32_t p = base + LARGE_HDR;
    wr32(p - 8, size);
    wr32(p - 4, rused[rused_n - 1].size - LARGE_HDR); /* capacity, for HeapReAlloc in place */
    return p;
}

static uint32_t heap_alloc(uint32_t size, int zero)
{
    if (size >= LARGE_BLOCK_MIN) return large_alloc(size); /* always zeroed */
    uint32_t cap = (size + 7u) & ~7u;
    if (cap == 0) cap = 8;
    uint32_t cls = cap / 8 < NCLASS ? cap / 8 : 0;
    uint32_t p = 0;
    if (cls && freelist[cls]) {
        p = freelist[cls];
        freelist[cls] = rd32(p);
    } else if (!cls) {
        uint32_t prev = 0;
        for (uint32_t q = freelist[0]; q; prev = q, q = rd32(q))
            if (rd32(q - 4) >= cap) {
                if (prev) wr32(prev, rd32(q)); else freelist[0] = rd32(q);
                p = q;
                cap = rd32(q - 4);
                break;
            }
    }
    if (!p) {
        if (heap_brk + 8 + cap > HEAP_HI) hle_stop("out of guest memory: the small-block heap is full");
        p = heap_brk + 8;
        heap_brk += 8 + cap;
        wr32(p - 4, cap);
    }
    wr32(p - 8, size);
    if (zero) memset(G2H(p), 0, rd32(p - 4));
    return p;
}

static void heap_free(uint32_t p)
{
    if (!p) return;
    int u = region_of(p);
    if (u >= 0) {
        region_free(u);
        return;
    }
    uint32_t cap = rd32(p - 4);
    uint32_t cls = cap / 8 < NCLASS ? cap / 8 : 0;
    wr32(p, freelist[cls]);
    freelist[cls] = p;
}

/* ---- the arena: DirectSound buffers and file views (MapViewOfFile), in [ARENA_LO, ARENA_HI),
 * apart from both the game's heap and the regions, so turning sound on moves none of the
 * game's own allocations. 64-byte granular, first fit. ---- */
#define ARENA_LO GUEST_ARENA_LO
#define ARENA_HI GUEST_HEAP_HI
static Region afree[MAX_REGIONS], aused[MAX_REGIONS];
static int afree_n = -1, aused_n;
static uint32_t arena_top;

uint32_t hle_arena_alloc(uint32_t bytes)
{
    if (afree_n < 0) { afree[0].base = ARENA_LO; afree[0].size = ARENA_HI - ARENA_LO; afree_n = 1; }
    uint32_t need = (bytes + 63u) & ~63u;
    if (!need) need = 64;
    for (int i = 0; i < afree_n; i++) {
        if (afree[i].size < need) continue;
        uint32_t base = afree[i].base;
        afree[i].base += need;
        afree[i].size -= need;
        if (!afree[i].size) { memmove(&afree[i], &afree[i + 1], sizeof(Region) * (size_t)(afree_n - i - 1)); afree_n--; }
        if (aused_n == MAX_REGIONS) hle_stop("sound arena: too many blocks");
        aused[aused_n].base = base;
        aused[aused_n].size = need;
        aused_n++;
        if (base + need > arena_top) arena_top = base + need;
        memset(G2H(base), 0, need);
        return base;
    }
    hle_stop("out of guest memory: the sound arena is full");
}

void hle_arena_free(uint32_t p)
{
    int u;
    for (u = 0; u < aused_n; u++)
        if (aused[u].base == p) break;
    if (u == aused_n) return;
    Region r = aused[u];
    aused[u] = aused[--aused_n];
    int i = 0;
    while (i < afree_n && afree[i].base < r.base) i++;
    memmove(&afree[i + 1], &afree[i], sizeof(Region) * (size_t)(afree_n - i));
    afree[i] = r;
    afree_n++;
    if (i + 1 < afree_n && afree[i].base + afree[i].size == afree[i + 1].base) {
        afree[i].size += afree[i + 1].size;
        memmove(&afree[i + 1], &afree[i + 2], sizeof(Region) * (size_t)(afree_n - i - 2));
        afree_n--;
    }
    if (i > 0 && afree[i - 1].base + afree[i - 1].size == afree[i].base) {
        afree[i - 1].size += afree[i].size;
        memmove(&afree[i], &afree[i + 1], sizeof(Region) * (size_t)(afree_n - i - 1));
        afree_n--;
    }
}

void hle_arena_report(FILE *f)
{
    uint32_t used = 0;
    for (int i = 0; i < aused_n; i++) used += aused[i].size;
    fprintf(f, "    sound arena: %d blocks live (%.1f MiB), highest address %08x (limit %08x); VirtualAlloc up to %08x\n", aused_n,
            used / 1048576.0, arena_top, ARENA_HI, va_brk);
}

/* HLE-internal guest memory: separate regions, so the game's own heap layout does not
 * depend on what the HLE allocates (regions are always zeroed) */
uint32_t hle_heap_alloc(uint32_t size, int zero)
{
    (void)zero;
    return region_alloc(size ? size : 1);
}
void hle_heap_free(uint32_t p)
{
    int u = region_of(p);
    if (u >= 0) region_free(u);
}

void hle_heap_report(FILE *f)
{
    fprintf(f, "  guest heap: small blocks up to %08x (limit %08x); regions %d live, peak %08x (limit %08x)\n", heap_brk,
            HEAP_HI, rused_n, region_peak, REGION_HI);
}

static uint32_t k_HeapCreate(HleCtx *c) { (void)c; static uint32_t next = 0x00E00000u; next += 0x10000; return next; }
static uint32_t k_HeapDestroy(HleCtx *c) { (void)c; return 1; }
static uint32_t k_HeapAlloc(HleCtx *c)
{
    uint32_t p = heap_alloc(ARG(2), ARG(1) & 8);
    if (ARG(2) >= 0x10000u && getenv("MBR_LOG_BIGALLOC")) /* debugging: where large blocks land */
        fprintf(stderr, "bigalloc frame %u size %08x -> %08x-%08x (ret %08x)\n", hle_frame_number(), ARG(2), p, p + ARG(2), c->ret);
    return p;
}
static uint32_t k_HeapFree(HleCtx *c) { heap_free(ARG(2)); return 1; }
static uint32_t k_HeapSize(HleCtx *c) { return ARG(2) ? rd32(ARG(2) - 8) : 0xFFFFFFFFu; }

static uint32_t k_HeapReAlloc(HleCtx *c)
{
    uint32_t flags = ARG(1), p = ARG(2), size = ARG(3);
    if (!p) return heap_alloc(size, flags & 8);
    uint32_t old = rd32(p - 8), cap = rd32(p - 4);
    if (region_of(p) < 0 && size >= LARGE_BLOCK_MIN && size > cap) cap = 0; /* growing into a large block: move */
    if (size <= cap) {
        if ((flags & 8) && size > old) memset(G2H(p + old), 0, size - old);
        wr32(p - 8, size);
        return p;
    }
    if (flags & 0x10) return 0; /* HEAP_REALLOC_IN_PLACE_ONLY */
    uint32_t q = heap_alloc(size, flags & 8);
    if (!q) return 0;
    guest_memmove(q, p, old);
    heap_free(p);
    return q;
}

static uint32_t k_GlobalAlloc(HleCtx *c) { return heap_alloc(ARG(1), ARG(0) & 0x40); }
static uint32_t k_GlobalFree(HleCtx *c) { heap_free(ARG(0)); return 0; }

static uint32_t k_VirtualAlloc(HleCtx *c)
{
    uint32_t addr = ARG(0), size = ARG(1);
    if (addr) return addr; /* commit inside an earlier reservation */
    uint32_t a = (va_brk + 0xFFFFu) & ~0xFFFFu;
    uint32_t sz = (size + 0xFFFu) & ~0xFFFu;
    if (a + sz > ARENA_LO) { SETERR(8); return 0; } /* the sound arena starts there */
    va_brk = a + sz;
    memset(G2H(a), 0, sz);
    return a;
}

static uint32_t k_VirtualFree(HleCtx *c) { (void)c; return 1; }

/* ------------------------------------------------------------------ process / version */
static uint32_t k_GetVersion(HleCtx *c) { (void)c; return 0x23F00206u; } /* 6.2 build 9200, as Wine reported */

static uint32_t k_GetVersionExA(HleCtx *c)
{
    uint32_t p = ARG(0);
    uint32_t sz = rd32(p);
    if (sz < 148) { SETERR(122); return 0; }
    memset(G2H(p + 4), 0, sz - 4);
    wr32(p + 4, 6);
    wr32(p + 8, 2);
    wr32(p + 12, 9200);
    wr32(p + 16, 2); /* VER_PLATFORM_WIN32_NT */
    return 1;
}

static uint32_t cmdline_ptr, env_w_ptr, env_a_ptr;

static uint32_t k_GetCommandLineA(HleCtx *c)
{
    (void)c;
    if (!cmdline_ptr) {
        char s[400];
        snprintf(s, sizeof s, "%s\\mbr.exe", hle_config()->guest_dir);
        cmdline_ptr = hle_strdup(s);
    }
    return cmdline_ptr;
}

static const char *const ENV[] = { "PATH=C:\\windows\\system32;C:\\windows", "SystemRoot=C:\\windows",
                                   "WINDIR=C:\\windows", NULL };

static uint32_t k_GetEnvironmentStringsW(HleCtx *c)
{
    (void)c;
    if (!env_w_ptr) {
        uint32_t n = 1;
        for (int i = 0; ENV[i]; i++) n += (uint32_t)strlen(ENV[i]) + 1;
        env_w_ptr = hle_alloc(2 * n);
        uint32_t a = env_w_ptr;
        for (int i = 0; ENV[i]; i++) {
            for (const char *s = ENV[i]; *s; s++, a += 2) wr16(a, (uint8_t)*s);
            a += 2;
        }
    }
    return env_w_ptr;
}

static uint32_t k_GetEnvironmentStrings(HleCtx *c)
{
    (void)c;
    if (!env_a_ptr) {
        uint32_t n = 1;
        for (int i = 0; ENV[i]; i++) n += (uint32_t)strlen(ENV[i]) + 1;
        env_a_ptr = hle_alloc(n);
        uint32_t a = env_a_ptr;
        for (int i = 0; ENV[i]; i++) { gput_str(a, ENV[i], 1000); a += (uint32_t)strlen(ENV[i]) + 1; }
    }
    return env_a_ptr;
}

static uint32_t k_FreeEnvironmentStrings(HleCtx *c) { (void)c; return 1; }

static uint32_t k_GetEnvironmentVariableA(HleCtx *c)
{
    const char *name = gstr(ARG(0));
    for (int i = 0; ENV[i]; i++) {
        size_t l = strlen(name);
        if (strncasecmp(ENV[i], name, l) == 0 && ENV[i][l] == '=') {
            const char *v = ENV[i] + l + 1;
            uint32_t vl = (uint32_t)strlen(v);
            if (ARG(2) <= vl) return vl + 1;
            gput_str(ARG(1), v, ARG(2));
            return vl;
        }
    }
    SETERR(203);
    return 0;
}

static uint32_t k_GetStartupInfoA(HleCtx *c)
{
    uint32_t p = ARG(0);
    memset(G2H(p), 0, 68);
    wr32(p, 68);
    return 0;
}

static uint32_t k_GetStdHandle(HleCtx *c)
{
    switch (ARG(0)) {
    case 0xFFFFFFF6u: return 0x08;
    case 0xFFFFFFF5u: return 0x0c;
    case 0xFFFFFFF4u: return 0x10;
    default: SETERR(6); return 0xFFFFFFFFu;
    }
}

static uint32_t k_GetFileType(HleCtx *c)
{
    uint32_t h = ARG(0);
    if (h == 0x08 || h == 0x0c || h == 0x10) return 1; /* the reference ran with output redirected to a file */
    return handle_get(h) ? 1 : 0;
}

static uint32_t k_SetHandleCount(HleCtx *c) { return ARG(0); }
static uint32_t k_GetLastError(HleCtx *c) { (void)c; return g_last_error; }
static uint32_t k_GetCurrentProcess(HleCtx *c) { (void)c; return 0xFFFFFFFFu; }

static uint32_t k_ExitProcess(HleCtx *c)
{
    char s[64];
    snprintf(s, sizeof s, "ExitProcess(%u)", ARG(0));
    hle_stop(s);
}

static uint32_t k_TerminateProcess(HleCtx *c)
{
    char s[64];
    snprintf(s, sizeof s, "TerminateProcess(%u)", ARG(1));
    hle_stop(s);
}

static uint32_t k_GetModuleFileNameA(HleCtx *c)
{
    char s[400];
    snprintf(s, sizeof s, "%s\\mbr.exe", hle_config()->guest_dir);
    uint32_t n = ARG(2);
    gput_str(ARG(1), s, n);
    uint32_t l = (uint32_t)strlen(s);
    return l < n ? l : n;
}

static uint32_t k_GetModuleHandleA(HleCtx *c)
{
    if (!ARG(0)) return IMAGE_LO;
    uint32_t h = hle_module_handle(gstr(ARG(0)));
    if (!h) SETERR(126);
    return h;
}

static uint32_t k_LoadLibraryA(HleCtx *c)
{
    uint32_t h = hle_module_handle(gstr(ARG(0)));
    if (!h) SETERR(126);
    return h;
}

static uint32_t k_FreeLibrary(HleCtx *c) { (void)c; return 1; }

static uint32_t k_GetProcAddress(HleCtx *c)
{
    const char *dll = hle_module_name(ARG(0));
    if (!dll || ARG(1) < 0x10000) { SETERR(127); return 0; }
    uint32_t t = hle_proc_address(dll, gstr(ARG(1)));
    if (!t) SETERR(127);
    return t;
}

static uint32_t k_IsProcessorFeaturePresent(HleCtx *c) { (void)c; return 0; } /* as the reference */

static uint32_t k_OutputDebugStringA(HleCtx *c) { (void)c; return 0; }

static uint32_t k_CreateMutexA(HleCtx *c) { (void)c; SETERR(0); return handle_new(H_MUTEX); }
static uint32_t k_ReleaseMutex(HleCtx *c) { (void)c; return 1; }
static uint32_t k_CreateEventA(HleCtx *c)
{
    uint32_t h = handle_new(H_EVENT);
    Handle *p = handle_get(h);
    if (p) {
        p->manual = ARG(1) != 0;
        p->signaled = ARG(2) != 0;
    }
    return h;
}

/* SetEvent is not imported: only DirectSound's notifications signal events (hle_dsound.c) */
void hle_event_set(uint32_t h)
{
    Handle *p = handle_get(h);
    if (p && p->kind == H_EVENT) p->signaled = 1;
}

void hle_event_reset(uint32_t h)
{
    Handle *p = handle_get(h);
    if (p && p->kind == H_EVENT) p->signaled = 0;
}

/* signalled state of a waitable handle; with `consume` a satisfied wait also resets an
 * auto-reset event (thr_wait_objects calls it that way exactly once per handle it takes) */
static int wait_test(uint32_t h, int consume)
{
    Handle *p = handle_get(h);
    if (!p) return 1; /* stale handle: treated as signalled rather than hanging */
    switch (p->kind) {
    case H_THREAD: return thr_gen(p->thread) != p->thread_gen || thr_done(p->thread);
    case H_EVENT:
        if (!p->signaled) return 0;
        if (consume && !p->manual) p->signaled = 0;
        return 1;
    default: return 1; /* mutexes: one fiber runs at a time, so the caller owns it at once */
    }
}

static uint32_t wait_one(uint32_t h, uint32_t timeout)
{
    Handle *p = handle_get(h);
    if (!p) { SETERR(6); return 0xFFFFFFFFu; }       /* WAIT_FAILED */
    if (p->kind == H_THREAD) {
        if (thr_gen(p->thread) != p->thread_gen) return 0; /* that thread finished and its fiber slot was reused */
        return thr_wait(p->thread, timeout);
    }
    if (p->kind == H_EVENT) return thr_wait_objects(1, &h, 0, timeout, wait_test);
    return 0; /* mutexes: one fiber runs at a time, so the caller owns it at once */
}

static uint32_t k_WaitForSingleObject(HleCtx *c) { return wait_one(ARG(0), ARG(1)); }

static uint32_t k_WaitForMultipleObjects(HleCtx *c)
{
    uint32_t n = ARG(0), hs = ARG(1), all = ARG(2), timeout = ARG(3);
    if (n == 0 || n > 64) { SETERR(87); return 0xFFFFFFFFu; }
    uint32_t h[64];
    int events = 0;
    for (uint32_t i = 0; i < n; i++) {
        h[i] = rd32(hs + 4 * i);
        Handle *p = handle_get(h[i]);
        if (!p) { SETERR(6); return 0xFFFFFFFFu; }
        if (p->kind == H_EVENT) events = 1;
    }
    if ((n == 1 || all) && !events) { /* threads only: the path every sound-off run takes */
        for (uint32_t i = 0; i < n; i++) {
            uint32_t r = wait_one(h[i], timeout);
            if (r) return r;
        }
        return 0;
    }
    return thr_wait_objects((int)n, h, all != 0, timeout, wait_test);
}

static uint32_t k_SetThreadPriority(HleCtx *c)
{
    Handle *p = handle_get(ARG(0));
    if (!p || p->kind != H_THREAD) { SETERR(6); return 0; }
    if (thr_gen(p->thread) == p->thread_gen) thr_set_priority(p->thread, (int32_t)ARG(1));
    return 1;
}

static uint32_t k_CreateThread(HleCtx *c)
{
    uint32_t stack = ARG(1), entry = ARG(2), param = ARG(3), flags = ARG(4), tid = ARG(5);
    if (flags & 4) hle_stop("CreateThread with CREATE_SUSPENDED (ResumeThread is not imported)");
    uint32_t h = handle_new(H_THREAD);
    if (!h) { SETERR(8); return 0; }
    Handle *p = handle_get(h);
    p->thread = thr_create(entry, param, stack);
    p->thread_gen = thr_gen(p->thread);
    if (tid) wr32(tid, 0x100u + (uint32_t)p->thread * 4u);
    return h;
}

static uint32_t k_ExitThread(HleCtx *c)
{
    thr_exit(ARG(0));
    return 0;
}

static uint32_t k_Sleep(HleCtx *c)
{
    if (ARG(0) == 0) thr_yield();
    else thr_sleep(ARG(0));
    return 0;
}

static uint32_t k_GetSystemInfo(HleCtx *c)
{
    uint32_t p = ARG(0);
    memset(G2H(p), 0, 36);
    wr16(p, 0);                 /* PROCESSOR_ARCHITECTURE_INTEL */
    wr32(p + 4, 0x1000);        /* page size */
    wr32(p + 8, 0x10000);
    wr32(p + 12, 0x7FFEFFFF);
    wr32(p + 16, 1);            /* active processor mask */
    wr32(p + 20, 1);            /* number of processors */
    wr32(p + 24, 586);
    wr32(p + 28, 0x10000);      /* allocation granularity */
    wr16(p + 32, 6);
    wr16(p + 34, 0x0C00);
    return 0;
}

static uint32_t k_GlobalMemoryStatus(HleCtx *c)
{
    uint32_t p = ARG(0);
    wr32(p, 32);
    wr32(p + 4, 0);
    wr32(p + 8, 0x7FFFFFFFu);   /* total physical, capped at 2 GB - 1 for a non-large-address-aware exe:
                                 * the game's system page then shows "2048.0 MB" like the reference */
    wr32(p + 12, 0x7FF00000u);
    wr32(p + 16, 0x7FFF0000u);
    wr32(p + 20, 0x7FF00000u);
    wr32(p + 24, 0x7FFE0000u);
    wr32(p + 28, 0x7F000000u);
    return 0;
}

static uint32_t k_GetDriveTypeA(HleCtx *c)
{
    const char *p = gstr(ARG(0));
    return (p[0] == 'C' || p[0] == 'c') ? 3u : 1u;
}

static uint32_t k_VerLanguageNameA(HleCtx *c)
{
    /* Wine answers with the locale's LOCALE_SENGLANGUAGE: "English" for 0x409 (reference Debug.txt) */
    uint32_t lang = ARG(0), buf = ARG(1), n = ARG(2);
    const char *name = (lang & 0x3FF) == 0x09 ? "English" : (lang & 0x3FF) == 0x11 ? "Japanese" : "Language Neutral";
    if (buf && n) gput_str(buf, name, n);
    return (uint32_t)strlen(name);
}

static uint32_t k_GetSystemDefaultLangID(HleCtx *c) { (void)c; return 0x409; }

/* ------------------------------------------------------------------ time */
static uint64_t now_ns(void) { return (uint64_t)(hle_clock() * 1e9); }

static uint32_t k_GetTickCount(HleCtx *c) { (void)c; return 1000000u + (uint32_t)(now_ns() / 1000000u); }

static uint32_t k_QueryPerformanceFrequency(HleCtx *c) { wr64(ARG(0), 10000000ull); return 1; }
/* 10 MHz on the guest clock, and every reading at least one tick after the previous one.
 * The game divides the frequency by the difference of two readings (its refresh-rate
 * measurement at start-up, 0x40d4f0), so equal readings stop it with a divide error.
 * hle_clock's 100 ns step between queries does not prevent them on its own: the
 * conversion truncates twice (to whole ns, then to ticks), a step of 1e-7 s can come out
 * as 99 ns, and in a browser, whose performance.now() moves in 5-100 us steps, the first
 * reading often sits exactly on a tick boundary, so both land in the same tick. On the
 * virtual clock (1 us per query) readings are always 9 or more ticks apart and this never
 * applies, so unattended runs are unchanged. */
static uint32_t k_QueryPerformanceCounter(HleCtx *c)
{
    static uint64_t last;
    uint64_t q = now_ns() / 100u + 10000000ull;
    if (q <= last) q = last + 1;
    last = q;
    wr64(ARG(0), q);
    return 1;
}

static void put_systemtime(uint32_t p, struct tm *tm, long ms)
{
    wr16(p, (uint32_t)tm->tm_year + 1900);
    wr16(p + 2, (uint32_t)tm->tm_mon + 1);
    wr16(p + 4, (uint32_t)tm->tm_wday);
    wr16(p + 6, (uint32_t)tm->tm_mday);
    wr16(p + 8, (uint32_t)tm->tm_hour);
    wr16(p + 10, (uint32_t)tm->tm_min);
    wr16(p + 12, (uint32_t)tm->tm_sec);
    wr16(p + 14, (uint32_t)ms);
}

/* Wall clock. MBR_EPOCH=<unix seconds> pins it to that date plus the guest clock, so
 * unattended runs repeat exactly (the game seeds its random numbers from the date);
 * otherwise it is the host's real time. */
static int wall_pinned;
static int wall_now(struct timespec *ts)
{
    static int init;
    static long long epoch = -1;
    if (!init) {
        const char *e = getenv("MBR_EPOCH");
        if (e && *e) epoch = atoll(e);
        wall_pinned = epoch >= 0;
        init = 1;
    }
    if (epoch < 0) return clock_gettime(CLOCK_REALTIME, ts);
    double t = hle_clock();
    ts->tv_sec = (time_t)(epoch + (long long)t);
    ts->tv_nsec = (long)((t - (double)(long long)t) * 1e9);
    return 0;
}

static uint32_t k_GetLocalTime(HleCtx *c)
{
    struct timespec ts;
    wall_now(&ts);
    struct tm tm;
    if (wall_pinned) gmtime_r(&ts.tv_sec, &tm); /* pinned: UTC, independent of the host */
    else localtime_r(&ts.tv_sec, &tm);
    put_systemtime(ARG(0), &tm, ts.tv_nsec / 1000000);
    return 0;
}

static uint32_t k_GetSystemTime(HleCtx *c)
{
    struct timespec ts;
    wall_now(&ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    put_systemtime(ARG(0), &tm, ts.tv_nsec / 1000000);
    return 0;
}

static uint32_t k_GetTimeZoneInformation(HleCtx *c)
{
    memset(G2H(ARG(0)), 0, 172);
    return 0; /* TIME_ZONE_ID_UNKNOWN, as the reference returned; bias 0 */
}

/* ------------------------------------------------------------------ code page 1252 */
static const uint16_t cp1252_hi[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

static uint16_t a2w(uint8_t b) { return (b >= 0x80 && b < 0xA0) ? cp1252_hi[b - 0x80] : b; }

static int w2a(uint16_t w)
{
    if (w < 0x80 || (w >= 0xA0 && w < 0x100)) return w;
    for (int i = 0; i < 32; i++)
        if (cp1252_hi[i] == w) return 0x80 + i;
    return -1;
}

static uint32_t k_GetACP(HleCtx *c) { (void)c; return 1252; }
static uint32_t k_GetOEMCP(HleCtx *c) { (void)c; return 437; }

static uint32_t k_GetCPInfo(HleCtx *c)
{
    uint32_t p = ARG(1);
    memset(G2H(p), 0, 20);
    wr32(p, 1);
    wr8(p + 4, '?');
    return 1;
}

static uint32_t k_MultiByteToWideChar(HleCtx *c)
{
    uint32_t src = ARG(2), dst = ARG(4), dstlen = ARG(5);
    int32_t len = (int32_t)ARG(3);
    uint32_t n = len < 0 ? (uint32_t)strlen(gstr(src)) + 1 : (uint32_t)len;
    if (!dstlen) return n;
    if (n > dstlen) { SETERR(122); return 0; }
    for (uint32_t i = 0; i < n; i++) wr16(dst + 2 * i, a2w(rd8(src + i)));
    return n;
}

static uint32_t k_WideCharToMultiByte(HleCtx *c)
{
    uint32_t src = ARG(2), dst = ARG(4), dstlen = ARG(5), useddef = ARG(7);
    int32_t len = (int32_t)ARG(3);
    uint32_t n = 0;
    if (len < 0) { while (rd16(src + 2 * n)) n++; n++; }
    else n = (uint32_t)len;
    if (useddef) wr32(useddef, 0);
    if (!dstlen) return n;
    if (n > dstlen) { SETERR(122); return 0; }
    for (uint32_t i = 0; i < n; i++) {
        int b = w2a(rd16(src + 2 * i));
        if (b < 0) { b = '?'; if (useddef) wr32(useddef, 1); }
        wr8(dst + i, (uint32_t)b);
    }
    return n;
}

static int w_upper(int w) { return (w >= 0x61 && w <= 0x7A) || (w >= 0xE0 && w <= 0xFE && w != 0xF7); }
static int w_isupper(int w) { return (w >= 0x41 && w <= 0x5A) || (w >= 0xC0 && w <= 0xDE && w != 0xD7) || w == 0x160 || w == 0x152 || w == 0x17D || w == 0x178; }
static int w_islower(int w) { return w_upper(w) || w == 0xDF || w == 0xFF || w == 0x161 || w == 0x153 || w == 0x17E || w == 0x192 || w == 0xAA || w == 0xBA || w == 0xB5; }

static uint16_t ctype1(uint16_t w)
{
    uint16_t t = 0x200; /* C1_DEFINED */
    if (w < 0x20 || (w >= 0x7F && w < 0xA0)) t |= 0x20;
    if ((w >= 9 && w <= 13) || w == 0x20 || w == 0xA0 || w == 0x85) t |= 0x08;
    if (w == 9 || w == 0x20 || w == 0xA0) t |= 0x40;
    if (w >= '0' && w <= '9') t |= 0x04 | 0x80;
    if ((w >= 'A' && w <= 'F') || (w >= 'a' && w <= 'f')) t |= 0x80;
    if (w_isupper(w)) t |= 0x01 | 0x100;
    else if (w_islower(w)) t |= 0x02 | 0x100;
    if (!(t & (0x20 | 0x08 | 0x04 | 0x100)) && w > 0x20) t |= 0x10;
    return t;
}

static uint32_t k_GetStringTypeW(HleCtx *c)
{
    uint32_t type = ARG(0), src = ARG(1), out = ARG(3);
    int32_t len = (int32_t)ARG(2);
    if (type != 1) { SETERR(87); return 0; }
    uint32_t n = 0;
    if (len < 0) { while (rd16(src + 2 * n)) n++; n++; }
    else n = (uint32_t)len;
    for (uint32_t i = 0; i < n; i++) wr16(out + 2 * i, ctype1(rd16(src + 2 * i)));
    return 1;
}

static uint32_t k_GetStringTypeA(HleCtx *c)
{
    uint32_t type = ARG(1), src = ARG(2), out = ARG(4);
    int32_t len = (int32_t)ARG(3);
    if (type != 1) { SETERR(87); return 0; }
    uint32_t n = len < 0 ? (uint32_t)strlen(gstr(src)) + 1 : (uint32_t)len;
    for (uint32_t i = 0; i < n; i++) wr16(out + 2 * i, ctype1(a2w(rd8(src + i))));
    return 1;
}

static uint16_t w_toupper(uint16_t w)
{
    if (w_upper(w)) return (uint16_t)(w - 0x20);
    switch (w) { case 0xFF: return 0x178; case 0x161: return 0x160; case 0x153: return 0x152; case 0x17E: return 0x17D; }
    return w;
}

static uint16_t w_tolower(uint16_t w)
{
    if ((w >= 0x41 && w <= 0x5A) || (w >= 0xC0 && w <= 0xDE && w != 0xD7)) return (uint16_t)(w + 0x20);
    switch (w) { case 0x178: return 0xFF; case 0x160: return 0x161; case 0x152: return 0x153; case 0x17D: return 0x17E; }
    return w;
}

static uint16_t lcmap(uint16_t w, uint32_t flags)
{
    if (flags & 0x200) return w_toupper(w);
    if (flags & 0x100) return w_tolower(w);
    return w;
}

static uint32_t k_LCMapStringW(HleCtx *c)
{
    uint32_t flags = ARG(1), src = ARG(2), dst = ARG(4), dstlen = ARG(5);
    int32_t len = (int32_t)ARG(3);
    uint32_t n = 0;
    if (len < 0) { while (rd16(src + 2 * n)) n++; n++; }
    else n = (uint32_t)len;
    if (!dstlen) return n;
    if (n > dstlen) { SETERR(122); return 0; }
    for (uint32_t i = 0; i < n; i++) wr16(dst + 2 * i, lcmap(rd16(src + 2 * i), flags));
    return n;
}

static uint32_t k_LCMapStringA(HleCtx *c)
{
    uint32_t flags = ARG(1), src = ARG(2), dst = ARG(4), dstlen = ARG(5);
    int32_t len = (int32_t)ARG(3);
    uint32_t n = len < 0 ? (uint32_t)strlen(gstr(src)) + 1 : (uint32_t)len;
    if (!dstlen) return n;
    if (n > dstlen) { SETERR(122); return 0; }
    for (uint32_t i = 0; i < n; i++) {
        int b = w2a(lcmap(a2w(rd8(src + i)), flags));
        wr8(dst + i, b < 0 ? '?' : (uint32_t)b);
    }
    return n;
}

static uint32_t cmp_result(int d) { return d < 0 ? 1u : d > 0 ? 3u : 2u; }

static uint32_t k_CompareStringW(HleCtx *c)
{
    uint32_t flags = ARG(1), s1 = ARG(2), s2 = ARG(4);
    int32_t n1 = (int32_t)ARG(3), n2 = (int32_t)ARG(5);
    if (n1 < 0) { n1 = 0; while (rd16(s1 + 2 * (uint32_t)n1)) n1++; }
    if (n2 < 0) { n2 = 0; while (rd16(s2 + 2 * (uint32_t)n2)) n2++; }
    for (int32_t i = 0; i < n1 && i < n2; i++) {
        uint16_t a = rd16(s1 + 2 * (uint32_t)i), b = rd16(s2 + 2 * (uint32_t)i);
        if (flags & 1) { a = w_toupper(a); b = w_toupper(b); }
        if (a != b) return cmp_result((int)a - (int)b);
    }
    return cmp_result(n1 - n2);
}

static uint32_t k_CompareStringA(HleCtx *c)
{
    uint32_t flags = ARG(1), s1 = ARG(2), s2 = ARG(4);
    int32_t n1 = (int32_t)ARG(3), n2 = (int32_t)ARG(5);
    if (n1 < 0) n1 = (int32_t)strlen(gstr(s1));
    if (n2 < 0) n2 = (int32_t)strlen(gstr(s2));
    for (int32_t i = 0; i < n1 && i < n2; i++) {
        uint16_t a = a2w(rd8(s1 + (uint32_t)i)), b = a2w(rd8(s2 + (uint32_t)i));
        if (flags & 1) { a = w_toupper(a); b = w_toupper(b); }
        if (a != b) return cmp_result((int)a - (int)b);
    }
    return cmp_result(n1 - n2);
}

/* ------------------------------------------------------------------ table */
#define K(name, fmt) { "KERNEL32.DLL", #name, -1, fmt, k_##name }
const HleDef hle_kernel32[] = {
    K(CreateFileA, "sxxxxxx"), K(ReadFile, ""), K(WriteFile, ""), K(GetFileSize, ""), K(SetFilePointer, ""),
    K(CloseHandle, ""), K(GetFileAttributesA, "s"), K(SetFileAttributesA, "sx"), K(DeleteFileA, "s"), K(FindFirstFileA, "sx"),
    K(FindNextFileA, ""), K(FindClose, ""), K(GetFileTime, ""), K(FileTimeToLocalFileTime, ""),
    K(FileTimeToSystemTime, ""), K(FileTimeToDosDateTime, ""), K(FlushFileBuffers, ""),
    K(OpenFile, "sxx"), K(_llseek, ""), K(_lread, ""), K(_lclose, ""),
    K(CreateFileMappingA, "xxxxxs"), K(MapViewOfFile, ""), K(UnmapViewOfFile, ""),
    K(HeapCreate, ""), K(HeapDestroy, ""), K(HeapAlloc, ""), K(HeapFree, ""), K(HeapSize, ""), K(HeapReAlloc, ""),
    K(GlobalAlloc, ""), K(GlobalFree, ""), K(VirtualAlloc, ""), K(VirtualFree, ""),
    K(GetVersion, ""), K(GetVersionExA, ""), K(GetCommandLineA, ""),
    K(GetStartupInfoA, ""), K(GetStdHandle, ""), K(GetFileType, ""), K(SetHandleCount, ""), K(GetLastError, ""),
    K(GetCurrentProcess, ""), K(ExitProcess, ""), K(TerminateProcess, ""), K(GetModuleFileNameA, ""),
    K(GetModuleHandleA, "s"), K(LoadLibraryA, "s"), K(FreeLibrary, ""), K(GetProcAddress, "xs"),
    K(OutputDebugStringA, "s"), K(CreateMutexA, "xxs"), K(ReleaseMutex, ""), K(CreateEventA, "xxxs"),
    K(WaitForSingleObject, ""), K(WaitForMultipleObjects, ""), K(SetThreadPriority, ""), K(CreateThread, ""),
    K(ExitThread, ""), K(Sleep, ""),
    K(GetSystemInfo, ""), K(GlobalMemoryStatus, ""), K(GetDriveTypeA, "s"), K(GetSystemDefaultLangID, ""), K(VerLanguageNameA, "xxx"),
    K(GetTickCount, ""), K(QueryPerformanceFrequency, ""), K(QueryPerformanceCounter, ""),
    K(GetLocalTime, ""), K(GetSystemTime, ""), K(GetTimeZoneInformation, ""),
    K(GetACP, ""), K(GetOEMCP, ""), K(GetCPInfo, ""), K(MultiByteToWideChar, "xxsxxx"),
    K(WideCharToMultiByte, "xxwxxxxx"), K(GetStringTypeW, "xwxx"), K(GetStringTypeA, "xxsxx"),
    K(LCMapStringW, "xxwxxx"), K(LCMapStringA, "xxsxxx"), K(CompareStringW, "xxwxwx"), K(CompareStringA, "xxsxsx"),
    K(GetEnvironmentVariableA, "sxx"),
    { "KERNEL32.DLL", "GetEnvironmentStringsW", -1, "", k_GetEnvironmentStringsW },
    { "KERNEL32.DLL", "GetEnvironmentStrings", -1, "", k_GetEnvironmentStrings },
    { "KERNEL32.DLL", "FreeEnvironmentStringsW", -1, "", k_FreeEnvironmentStrings },
    { "KERNEL32.DLL", "FreeEnvironmentStringsA", -1, "", k_FreeEnvironmentStrings },
    /* not imported; reached through GetProcAddress */
    { "KERNEL32.DLL", "IsProcessorFeaturePresent", 4, "", k_IsProcessorFeaturePresent },
};
const size_t hle_kernel32_count = sizeof hle_kernel32 / sizeof hle_kernel32[0];
