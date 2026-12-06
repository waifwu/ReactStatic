/* DirectSound 8 HLE and mixer (BROWSER_PORT_PLAN.md §2.3, §4.3; record in PROGRESS-audio.md).
 *
 * What the game uses (inventory in PROGRESS-audio.md): DirectSoundCreate8 (DSOUND ordinal
 * 11); on the device CreateSoundBuffer and SetCooperativeLevel; one primary buffer
 * (SetFormat 44,100 Hz stereo 16-bit, Play looping); secondary buffers with GetStatus, Lock,
 * Play, SetCurrentPosition, SetVolume, Stop, Unlock and QueryInterface for
 * IDirectSoundNotify; on the notify object SetNotificationPositions. No 3D, no duplicates,
 * no pan or frequency changes, no GetCurrentPosition. Every other slot is declared and
 * stops the run with its name when called.
 *
 * Buffers are PCM rings in guest memory (the sound arena, hle_kernel32.c, so turning sound
 * on moves none of the game's own allocations). Lock hands out pointers into them. The
 * mixer runs on the main thread up to the sound clock (hle_sound.h): integer arithmetic
 * only, so an unpaced capture is identical between runs and between the native and the
 * browser build. */
#include "hle.h"
#include "layout.h"
#include "hle_sound.h"
#include "hle_thread.h"
#include "hle_gfx.h"
#include "host.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_BUF 2048
#define MAX_NOTIFY 16
#define CHUNK 1024
#define BLOCK 1024              /* streaming check granularity, bytes */

#define DS_OK 0u
#define DSERR_INVALIDPARAM 0x80070057u
#define DSERR_BADFORMAT 0x88780064u
#define DSERR_OUTOFMEMORY 0x8007000Eu
#define E_NOINTERFACE 0x80004002u
#define DSBCAPS_PRIMARYBUFFER 0x1u
#define DSBPLAY_LOOPING 0x1u
#define DSBLOCK_FROMWRITECURSOR 0x1u
#define DSBLOCK_ENTIREBUFFER 0x2u
#define DSBPN_OFFSETSTOP 0xFFFFFFFFu

typedef struct Buf {
    int used, primary;
    uint32_t obj, notify_obj;   /* guest COM objects (notify_obj 0 if none) */
    int refs;                   /* internal: the buffer object and the notify object each hold one */
    uint32_t caps, where;       /* DSBCAPS; guest address the game stored the pointer at (for the log) */
    uint32_t mem, size, nframes;
    uint32_t rate;
    uint16_t channels, bits, align;
    int playing, looping;
    uint64_t pos, step;         /* 32.32 source frames; source frames per output frame */
    int32_t vol, gain;          /* hundredths of dB; Q16 */
    int nnotify;
    uint32_t noff[MAX_NOTIFY], nev[MAX_NOTIFY];
    uint8_t *fresh;             /* streaming check: per BLOCK, written since last played */
    uint32_t nblocks, cur_block;
    int last_stale;
    uint64_t stale_bytes, stale_passes, plays, unlocks;
    double min_margin;          /* seconds between a refill and the cursor reaching it (streaming) */
    int hold, held, held_loop;  /* snd_hold_buffer: Play waits for the next write (held: Play was called) */
} Buf;

static Buf bufs[MAX_BUF];
static int nbufs;
static int live;                /* a DirectSound object exists */
static uint32_t ds_obj;
static double t0;               /* sound clock at DirectSoundCreate8 */
static int64_t mix_pos;         /* output frames mixed */
static int64_t at_pos;          /* the output frame being mixed (exact sample of notify and end events) */
static int32_t gain_q16[10001]; /* gain_q16[-vol]: 10^(vol/2000) in Q16 */
static int32_t acc[2 * CHUNK];
static int16_t outb[2 * CHUNK];
/* The buffers that are playing, by index, lowest first: what the mixer, the speculation and
 * snd_next_wake go through, instead of every buffer ever created (263 in a match, of which a
 * handful play; each pass over them all touched 60 KB of buffer records). Kept in index order
 * because that is the order the mix has always visited them in, and with it the order of the
 * events and of sound.log. A buffer that stops only raises act_stale; the list is tidied
 * before its next use (never while the mixer is going through it). */
static int act[MAX_BUF], nact, act_stale;

/* counters */
static unsigned long long n_clipped, n_out_frames;
static int32_t peak;
static unsigned long n_play, n_stop, n_lock, n_create, n_events, n_formats;
static struct { uint32_t rate; uint16_t ch, bits; unsigned long n; } formats[16];
static uint32_t arena_peak_bytes, arena_bytes;

/* options */
static int opt_out = -1;        /* MBR_SOUND_OUT: open the host device (paced runs) */
static int host_open;
static int64_t spec_frames;     /* MBR_SOUND_AHEAD: speculative mix beyond the committed one */
static int spec_dirty = 1;
static int64_t spec_end;
static unsigned long n_respec;
static unsigned long long n_spec_frames;
#define SPEC_DIRTY() (spec_dirty = 1)
static FILE *cap;               /* MBR_SOUND_CAPTURE */
static unsigned long long cap_frames;
static FILE *slog;              /* MBR_SOUND_LOG: sound.log next to frames.log */

/* ------------------------------------------------------------------ configuration */
int snd_enabled(void)
{
    static int v = -1;
    if (v < 0) {
        int s = hle_config()->sound;
        v = s >= 0 ? s : !hle_clock_is_virtual(); /* default: on in real-time runs, off in unpaced ones */
    }
    return v;
}

int snd_active(void) { return live; }

static int64_t frame_at(double t) { return (int64_t)floor((t - t0) * SND_RATE + 0.5); }

/* 10^(v/2000) for v = 0, -1, ..., -10000 by repeated IEEE multiplication: no libm, so the
 * table is the same in every build */
static void gain_init(void)
{
    double g = 1.0;
    const double step = 0x1.ff692f4303d67p-1; /* 10^(-1/2000) */
    for (int v = 0; v <= 10000; v++) {
        gain_q16[v] = (int32_t)(g * 65536.0 + 0.5);
        g *= step;
    }
    gain_q16[10000] = 0; /* DSBVOLUME_MIN is silence */
}

/* MBR_SOUND_SPEC_CHECK=1 (below, at the mix): what was speculated, kept to compare */
#define CHK_RING (1 << 16)
static int16_t *chk;
static int64_t chk_from, chk_to;
static unsigned long long chk_frames, chk_bad;

static void open_outputs(void)
{
    const char *v = getenv("MBR_SOUND_CAPTURE");
    if (v && *v) {
        cap = fopen(v, "wb");
        if (!cap) perror(v);
        else {
            uint8_t hdr[44] = { 0 };
            fwrite(hdr, 1, 44, cap); /* written properly when the run ends */
        }
    }
    v = getenv("MBR_SOUND_LOG");
    if (v && *v == '1') {
        const char *o = getenv("MBR_OUT");
        char p[1100];
        snprintf(p, sizeof p, "%s/sound.log", o && *o ? o : "out/run/frames");
        slog = fopen(p, "w");
        if (!slog) perror(p);
        else fprintf(slog, "# frame sample event buffer where details (sample = output frame at %d Hz)\n", SND_RATE);
    }
    v = getenv("MBR_SOUND_OUT");
    opt_out = v && *v ? *v == '1' : !hle_clock_is_virtual();
    if (opt_out) {
        v = getenv("MBR_SOUND_LATENCY");
        const char *latv = v;
        double lat = v && *v ? atof(v) / 1000.0 : 0; /* 0: the host's default (30 ms natively, the page's own in the browser) */
        v = getenv("MBR_SOUND_AHEAD");
        spec_frames = (int64_t)((v && *v ? atof(v) : 300.0) / 1000.0 * SND_RATE);
        host_open = host_audio_open(SND_RATE, lat) == 0;
        v = getenv("MBR_SOUND_SPEC_CHECK");
        if (v && *v == '1' && host_open && spec_frames > 0 && spec_frames <= CHK_RING) chk = calloc(CHK_RING, 4);
        hle_log("  sound output: %s (device behind the mix: %s, speculation %.0f ms ahead)\n",
                host_open ? "host audio device" : "none (device failed)", lat > 0 ? latv : "the host's default",
                spec_frames * 1000.0 / SND_RATE);
    }
}

static void put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void capture_finish(void)
{
    if (!cap) return;
    uint8_t h[44];
    uint32_t data = (uint32_t)(cap_frames * 4u);
    memcpy(h, "RIFF", 4); put_le32(h + 4, 36 + data); memcpy(h + 8, "WAVEfmt ", 8);
    put_le32(h + 16, 16); h[20] = 1; h[21] = 0; h[22] = 2; h[23] = 0; put_le32(h + 24, SND_RATE);
    put_le32(h + 28, SND_RATE * 4); h[32] = 4; h[33] = 0; h[34] = 16; h[35] = 0;
    memcpy(h + 36, "data", 4); put_le32(h + 40, data);
    fseek(cap, 0, SEEK_SET);
    fwrite(h, 1, 44, cap);
    fclose(cap);
    cap = NULL;
}

#define SLOG(...) do { if (slog) fprintf(slog, __VA_ARGS__); } while (0)

/* ------------------------------------------------------------------ buffers */
static Buf *buf_of(uint32_t obj)
{
    uint32_t i = rd32(com_extra(obj));
    if (i >= (uint32_t)nbufs || !bufs[i].used) {
        hle_log("TRAP %08x is not a live DirectSound buffer\n", obj);
        hle_stop("bad DirectSound buffer");
    }
    return &bufs[i];
}

static void buf_set_gain(Buf *b) { b->gain = gain_q16[-b->vol]; }

/* MBR_SOUND_DEBUG_SNAPSHOT=PATH (debugging the BGM decoder against real x86): at the first
 * streaming notification after frame MBR_SOUND_DEBUG_SNAPSHOT_AFTER, save the guest memory
 * the refill reads (image, small-block heap, sound arena) and the half about to be refilled
 * to PATH; the bytes the refill then unlocks go to PATH.result. */
static int snap_state; /* 0 armed or off, 1 waiting for the refill's Unlock, 2 done */
static FILE *snap_result;
static void snap_region(FILE *f, uint32_t lo, uint32_t hi)
{
    uint32_t h[2] = { lo, hi - lo };
    fwrite(h, 4, 2, f);
    fwrite(G2H(lo), 1, hi - lo, f);
}
static void snapshot_maybe(Buf *b, int k)
{
    const char *path = getenv("MBR_SOUND_DEBUG_SNAPSHOT");
    if (!path || !*path || snap_state || !b->fresh) return;
    const char *after = getenv("MBR_SOUND_DEBUG_SNAPSHOT_AFTER");
    if (after && hle_frame_number() < (unsigned)atoi(after)) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite("MBRSNAP1", 1, 8, f);
    snap_region(f, 0x00400000u, 0x00A63000u);
    snap_region(f, 0x01000000u, 0x01800000u);
    snap_region(f, GUEST_ARENA_LO, GUEST_ARENA_LO + 0x00400000u);
    uint32_t t[4] = { 0, 8, (uint32_t)k, b->where };
    fwrite(t, 4, 4, f);
    fclose(f);
    char rp[1100];
    snprintf(rp, sizeof rp, "%s.result", path);
    snap_result = fopen(rp, "wb");
    snap_state = 1;
    hle_log("  debug snapshot at frame %u: notify index %d\n", hle_frame_number(), k);
}

static void fire(Buf *b, uint32_t off_lo, uint32_t off_hi) /* events whose offset is in [lo, hi) bytes */
{
    for (int k = 0; k < b->nnotify; k++)
        if (b->noff[k] != DSBPN_OFFSETSTOP && b->noff[k] >= off_lo && b->noff[k] < off_hi) {
            snapshot_maybe(b, k);
            hle_event_set(b->nev[k]);
            n_events++;
            SLOG("%u %lld notify %ld %08x offset %u\n", hle_frame_number(), (long long)at_pos, (long)(b - bufs), b->where, b->noff[k]);
        }
}

static void fire_stop(Buf *b)
{
    for (int k = 0; k < b->nnotify; k++)
        if (b->noff[k] == DSBPN_OFFSETSTOP) {
            hle_event_set(b->nev[k]);
            n_events++;
        }
}

static void act_sync(void)
{
    if (!act_stale) return;
    int k = 0;
    for (int j = 0; j < nact; j++)
        if (bufs[act[j]].used && bufs[act[j]].playing) act[k++] = act[j];
    nact = k;
    act_stale = 0;
}

static void act_add(int i) /* buffer i, now playing */
{
    act_sync();
    int k = nact;
    while (k > 0 && act[k - 1] > i) k--;
    if (k > 0 && act[k - 1] == i) return; /* it stopped and started again before the list was tidied */
    memmove(&act[k + 1], &act[k], sizeof act[0] * (size_t)(nact - k));
    act[k] = i;
    nact++;
}

static void voice_off(Buf *b)
{
    b->playing = 0;
    act_stale = 1;
}

static void buf_destroy(Buf *b)
{
    voice_off(b);
    SPEC_DIRTY();
    if (b->mem) hle_arena_free(b->mem);
    arena_bytes -= b->size;
    free(b->fresh);
    com_free(b->obj);
    memset(b, 0, sizeof *b);
}

static void buf_unref(Buf *b)
{
    if (--b->refs <= 0) buf_destroy(b);
}

static inline void fetch(const Buf *b, const uint8_t *base, uint32_t idx, int32_t *l, int32_t *r)
{
    const uint8_t *p = base + (size_t)idx * b->align;
    if (b->bits == 16) {
        *l = (int16_t)(p[0] | p[1] << 8);
        *r = b->channels == 2 ? (int16_t)(p[2] | p[3] << 8) : *l;
    } else {
        *l = ((int32_t)p[0] - 128) * 256;
        *r = b->channels == 2 ? ((int32_t)p[1] - 128) * 256 : *l;
    }
}

/* ---- runs
 * Nearly every output frame of a voice is a plain one: its source frame and the next both
 * exist, no notification offset is crossed, a streaming buffer stays in the block it is in.
 * mix_voice and mix_spec find how many such frames come next (run_len) and mix them here in a
 * loop that only mixes, compiled once per sample format with the format's branches gone; the
 * frames at a buffer's end, at a notification and at a block's edge go one at a time through
 * the general code, which is the code every frame used to take. Sample for sample the result
 * is the same arithmetic: a mono voice's right sample was always computed from the same
 * numbers as its left, and an interpolation by a fraction of 0 adds 0.
 *
 * The formats of a match (PROGRESS-audio.md): 22,050 Hz mono 8-bit (232 of 263 buffers: every
 * second output frame is halfway between two source frames) and 44,100 Hz stereo 16-bit (the
 * music: no interpolation at all, `whole`). */
static inline __attribute__((always_inline)) uint64_t run_fmt(int32_t *out, const uint8_t *base, uint64_t pos, uint64_t step,
                                                             int32_t g, int k, const int bits, const int ch, const int whole)
{
    const size_t align = (size_t)(ch * bits / 8);
    for (int i = 0; i < k; i++, pos += step) {
        const uint8_t *p = base + (size_t)(pos >> 32) * align;
        int32_t l, r = 0;
        if (bits == 16) {
            l = (int16_t)(p[0] | p[1] << 8);
            if (ch == 2) r = (int16_t)(p[2] | p[3] << 8);
        } else {
            l = ((int32_t)p[0] - 128) * 256;
            if (ch == 2) r = ((int32_t)p[1] - 128) * 256;
        }
        if (!whole) {
            const uint32_t frac = (uint32_t)(pos >> 16) & 0xFFFFu;
            const uint8_t *q = p + align;
            int32_t l1, r1 = 0;
            if (bits == 16) {
                l1 = (int16_t)(q[0] | q[1] << 8);
                if (ch == 2) r1 = (int16_t)(q[2] | q[3] << 8);
            } else {
                l1 = ((int32_t)q[0] - 128) * 256;
                if (ch == 2) r1 = ((int32_t)q[1] - 128) * 256;
            }
            l += (int32_t)(((int64_t)(l1 - l) * frac) >> 16);
            if (ch == 2) r += (int32_t)(((int64_t)(r1 - r) * frac) >> 16);
        }
        const int32_t gl = (int32_t)(((int64_t)l * g) >> 16);
        out[2 * i] += gl;
        out[2 * i + 1] += ch == 2 ? (int32_t)(((int64_t)r * g) >> 16) : gl;
    }
    return pos;
}

/* k plain frames of voice b from `pos` into out; returns the position after them */
static uint64_t run(int32_t *out, const Buf *b, const uint8_t *base, uint64_t pos, int k)
{
    /* whole: the position is a whole source frame and stays one */
    const int whole = (uint32_t)b->step == 0 && ((uint32_t)(pos >> 16) & 0xFFFFu) == 0;
    const uint64_t st = b->step;
    const int32_t g = b->gain;
    switch ((b->bits == 16) << 2 | (b->channels == 2) << 1 | whole) {
    case 0: return run_fmt(out, base, pos, st, g, k, 8, 1, 0);
    case 1: return run_fmt(out, base, pos, st, g, k, 8, 1, 1);
    case 2: return run_fmt(out, base, pos, st, g, k, 8, 2, 0);
    case 3: return run_fmt(out, base, pos, st, g, k, 8, 2, 1);
    case 4: return run_fmt(out, base, pos, st, g, k, 16, 1, 0);
    case 5: return run_fmt(out, base, pos, st, g, k, 16, 1, 1);
    case 6: return run_fmt(out, base, pos, st, g, k, 16, 2, 0);
    default: return run_fmt(out, base, pos, st, g, k, 16, 2, 1);
    }
}

/* How many output frames from `pos` on are plain, at most `max`: frames whose source frame
 * stays at or below `lim`, as does the one the position has moved to after them. */
static inline int run_len(uint64_t pos, uint64_t step, uint32_t lim, int max)
{
    if ((uint32_t)(pos >> 32) > lim) return 0;
    const uint64_t k = ((((uint64_t)lim + 1) << 32) - 1 - pos) / step;
    return k < (uint64_t)max ? (int)k : max;
}

/* the cursor enters block k of a streaming buffer: was it rewritten since it last played?
 * A block played twice without a refill in between is a repeat (a late refill). */
static void stream_enter(Buf *b, uint32_t k)
{
    if (k == b->cur_block) return;
    b->cur_block = k;
    int stale = !b->fresh[k];
    if (stale) {
        b->stale_bytes += BLOCK;
        if (!b->last_stale) b->stale_passes++;
    }
    b->last_stale = stale;
    b->fresh[k] = 0;
}

static void end_play(Buf *b)
{
    voice_off(b);
    b->pos = 0;
    fire_stop(b);
    SLOG("%u %lld end %ld %08x\n", hle_frame_number(), (long long)at_pos, (long)(b - bufs), b->where);
}

/* mix n output frames of buffer b into acc (from output frame `at` of this chunk) */
static void mix_voice(Buf *b, int n)
{
    const uint8_t *base = (const uint8_t *)G2H(b->mem);
    int32_t g = b->gain;
    for (int i = 0; i < n; i++) {
        uint32_t idx = (uint32_t)(b->pos >> 32);
        if (b->nframes >= 2) { /* the plain frames from here (runs, above) */
            uint32_t lim = b->nframes - 2; /* the source frame after it exists, and no end is reached */
            int plain = 1;
            for (int k = 0; k < b->nnotify; k++) /* no offset in [first frame, frame after the last) */
                if (b->noff[k] != DSBPN_OFFSETSTOP && b->noff[k] >= idx * b->align && b->noff[k] / b->align < lim)
                    lim = b->noff[k] / b->align;
            if (b->fresh) { /* and no other block of a streaming buffer */
                const uint32_t blk = idx * b->align / BLOCK, last = ((blk + 1) * BLOCK - 1) / b->align;
                if (blk != b->cur_block) plain = 0; /* entering one: the general code notes it */
                else if (last < lim) lim = last;
            }
            const int k = plain ? run_len(b->pos, b->step, lim, n - i) : 0;
            if (k > 0) {
                b->pos = run(acc + 2 * i, b, base, b->pos, k);
                i += k - 1;
                continue;
            }
        }
        at_pos = mix_pos + i + 1; /* events below happen once this frame has been mixed */
        uint32_t frac = (uint32_t)(b->pos >> 16) & 0xFFFFu;
        int32_t l, r;
        fetch(b, base, idx, &l, &r);
        if (frac) {
            uint32_t nx = idx + 1 < b->nframes ? idx + 1 : (b->looping ? 0 : idx);
            int32_t l1, r1;
            fetch(b, base, nx, &l1, &r1);
            l += (int32_t)(((int64_t)(l1 - l) * frac) >> 16);
            r += (int32_t)(((int64_t)(r1 - r) * frac) >> 16);
        }
        acc[2 * i] += (int32_t)(((int64_t)l * g) >> 16);
        acc[2 * i + 1] += (int32_t)(((int64_t)r * g) >> 16);
        uint64_t np = b->pos + b->step;
        uint32_t nidx = (uint32_t)(np >> 32);
        if (b->fresh) {
            stream_enter(b, idx * b->align / BLOCK);
        }
        if (nidx >= b->nframes) {
            if (b->nnotify) fire(b, idx * b->align, b->size);
            if (!b->looping) { end_play(b); return; }
            np -= (uint64_t)b->nframes << 32;
            nidx -= b->nframes;
            if (b->nnotify && nidx) fire(b, 0, nidx * b->align);
        } else if (b->nnotify && nidx != idx) {
            fire(b, idx * b->align, nidx * b->align);
        }
        b->pos = np;
    }
}

/* MBR_SOUND_SPEC_CHECK=1, a test of the speculation itself: every speculated frame is kept,
 * and the committed mix is compared with it wherever nothing audible changed in between
 * (the stop summary says how many frames were compared and how many differed: none should). */

static void chk_committed(int n) /* outb holds output frames mix_pos .. mix_pos + n */
{
    if (spec_dirty) return;
    for (int i = 0; i < n; i++) {
        const int64_t p = mix_pos + i;
        if (p < chk_from || p >= chk_to) continue;
        const int16_t *c = &chk[2 * (p & (CHK_RING - 1))];
        chk_frames++;
        if (c[0] != outb[2 * i] || c[1] != outb[2 * i + 1]) chk_bad++;
    }
}

static void chk_speculated(int64_t from, const int16_t *lr, int n)
{
    if (n > CHK_RING) return;
    for (int i = 0; i < n; i++) memcpy(&chk[2 * ((from + i) & (CHK_RING - 1))], lr + 2 * i, 4);
}

static SndExtraSource extra_source; /* hle_sound.h: the movie's sound */
void snd_set_extra_source(SndExtraSource fn) { extra_source = fn; spec_dirty = 1; }

static void render(int n)
{
    memset(acc, 0, sizeof(int32_t) * 2u * (size_t)n);
    act_sync();
    for (int j = 0; j < nact; j++) {
        Buf *b = &bufs[act[j]];
        if (b->used && b->playing && !b->primary && b->nframes) mix_voice(b, n);
    }
    if (extra_source) extra_source(acc, t0 + (double)mix_pos / SND_RATE, n);
    for (int i = 0; i < 2 * n; i++) {
        int32_t v = acc[i];
        int32_t a = v < 0 ? -v : v;
        if (a > peak) peak = a;
        if (v > 32767) { v = 32767; n_clipped++; }
        else if (v < -32768) { v = -32768; n_clipped++; }
        outb[i] = (int16_t)v;
    }
    n_out_frames += (unsigned long long)n;
    if (cap) {
        fwrite(outb, 4, (size_t)n, cap); /* little-endian hosts only (arm64, x86, wasm) */
        cap_frames += (unsigned long long)n;
    }
    if (host_open) host_audio_write(mix_pos, outb, n);
    if (chk) chk_committed(n);
}

/* ---- speculation (paced runs with a host device): the mix continued `spec_frames` beyond
 * the committed position from a copy of the voices, without side effects (no events, no
 * state). While the game changes nothing audible it is exactly what the committed mix will
 * produce, so the device can play it through a main-thread stall. Any audible change
 * (Play, Stop, SetCurrentPosition, SetVolume, a buffer created or destroyed) starts it
 * again from the committed position.
 *
 * It is brought up to date where the main thread is about to wait (snd_pump: the end of a
 * frame, a sleep, an awaited file read) and, in a long stretch with no wait in it, each time
 * half of it has been used up (snd_advance). It used to be at every sound call: a sound
 * effect is SetCurrentPosition, SetVolume and Play, each of which made the next call mix the
 * whole stretch again, and the scheduler's passes did the same, so a paced match mixed 1,892
 * such stretches in the browser (712 s of sound for 144 s played, at 300 ms ahead; a phone
 * runs 700 ms ahead). What that bought is kept: the device always has at least half a stretch
 * beyond the committed mix, whatever the main thread does next.
 *
 * A whole stretch goes to the host in one write (it was one of 1,024 frames at a time: 13 to
 * 31 calls into the page for one stretch). */
static struct { int i; uint64_t pos; } sv[MAX_BUF];
static int nsv;
static int16_t *specb; /* spec_frames frames */

static int mix_spec(int32_t *out, const Buf *b, uint64_t *ppos, int n) /* 0 once a one-shot buffer has ended */
{
    const uint8_t *base = (const uint8_t *)G2H(b->mem);
    uint64_t pos = *ppos;
    for (int i = 0; i < n; i++) {
        uint32_t idx = (uint32_t)(pos >> 32);
        if (b->nframes >= 2) { /* the plain frames from here (runs, above) */
            const int k = run_len(pos, b->step, b->nframes - 2, n - i);
            if (k > 0) {
                pos = run(out + 2 * i, b, base, pos, k);
                i += k - 1;
                continue;
            }
        }
        uint32_t frac = (uint32_t)(pos >> 16) & 0xFFFFu;
        int32_t l, r;
        fetch(b, base, idx, &l, &r);
        if (frac) {
            uint32_t nx = idx + 1 < b->nframes ? idx + 1 : (b->looping ? 0 : idx);
            int32_t l1, r1;
            fetch(b, base, nx, &l1, &r1);
            l += (int32_t)(((int64_t)(l1 - l) * frac) >> 16);
            r += (int32_t)(((int64_t)(r1 - r) * frac) >> 16);
        }
        out[2 * i] += (int32_t)(((int64_t)l * b->gain) >> 16);
        out[2 * i + 1] += (int32_t)(((int64_t)r * b->gain) >> 16);
        pos += b->step;
        if ((uint32_t)(pos >> 32) >= b->nframes) {
            if (!b->looping) { *ppos = pos; return 0; }
            pos -= (uint64_t)b->nframes << 32;
        }
    }
    *ppos = pos;
    return 1;
}

static void speculate(void)
{
    if (!host_open || spec_frames <= 0) return;
    if (spec_dirty || spec_end < mix_pos) {
        nsv = 0;
        act_sync();
        for (int j = 0; j < nact; j++) {
            const int i = act[j];
            if (bufs[i].used && bufs[i].playing && !bufs[i].primary && bufs[i].nframes) {
                sv[nsv].i = i;
                sv[nsv++].pos = bufs[i].pos;
            }
        }
        spec_end = mix_pos;
        spec_dirty = 0;
        n_respec++;
        chk_from = mix_pos;
    }
    const int64_t horizon = mix_pos + spec_frames, from = spec_end;
    if (spec_end >= horizon) return;
    if (!specb) specb = malloc(sizeof(int16_t) * 2u * (size_t)spec_frames);
    int16_t *o = specb;
    while (spec_end < horizon) {
        int n = horizon - spec_end > CHUNK ? CHUNK : (int)(horizon - spec_end);
        memset(acc, 0, sizeof(int32_t) * 2u * (size_t)n);
        for (int k = 0; k < nsv; k++)
            if (sv[k].i >= 0 && !mix_spec(acc, &bufs[sv[k].i], &sv[k].pos, n)) sv[k].i = -1;
        if (extra_source) extra_source(acc, t0 + (double)spec_end / SND_RATE, n);
        for (int i = 0; i < 2 * n; i++) {
            int32_t v = acc[i];
            o[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        o += 2 * n;
        spec_end += n;
        n_spec_frames += (unsigned long long)n;
    }
    host_audio_write(from, specb, (int)(spec_end - from));
    if (chk) {
        chk_speculated(from, specb, (int)(spec_end - from));
        chk_to = spec_end;
    }
}

/* Mix up to the sound clock: what the game can observe (cursors, notifications, the end of a
 * one-shot buffer), and what the device plays. */
void snd_advance(void)
{
    if (!live) return;
    int64_t target = frame_at(hle_sound_clock());
    if (mix_pos >= target) return;
    while (mix_pos < target) {
        int n = target - mix_pos > CHUNK ? CHUNK : (int)(target - mix_pos);
        render(n);
        mix_pos += n;
    }
    if (host_open) {
        host_audio_commit(mix_pos);
        /* A long stretch with no wait in it (start-up, a load that is not sliced) still mixes
         * here, at the game's sound calls and the scheduler's passes: once the committed mix
         * has used up half of what was speculated the stretch is topped up, so the device is
         * never left with less than that. At most one such mix per half stretch of time; a
         * frame that ends within it (the usual case, by far) never comes here. */
        if (spec_frames > 0 && spec_end - mix_pos < spec_frames / 2) speculate();
    }
}

/* The same, and the speculation beyond it: for where the main thread is about to wait. */
void snd_pump(void)
{
    if (!live) return;
    snd_advance();
    speculate();
}

/* output frames to mix until buffer b's cursor covers byte offset `off` (b playing). Output
 * frame i mixes source frames [floor(p + i*step), floor(p + (i+1)*step)), so frame F = off /
 * align is covered once p + k*step >= (F+1) << 32, after k = ceil(((F+1) << 32 - p) / step). */
static int64_t frames_until(const Buf *b, uint32_t off)
{
    uint64_t f = off / b->align;
    if (f < (b->pos >> 32)) {
        if (!b->looping) return -1;
        f += b->nframes;
    }
    uint64_t need = ((f + 1) << 32) - b->pos;
    return (int64_t)((need + b->step - 1) / b->step);
}

double snd_next_wake(void)
{
    if (!live) return -1;
    int64_t best = -1;
    act_sync();
    for (int j = 0; j < nact; j++) {
        const Buf *b = &bufs[act[j]];
        if (!b->used || !b->playing || !b->nnotify) continue;
        for (int k = 0; k < b->nnotify; k++) {
            if (b->noff[k] == DSBPN_OFFSETSTOP) {
                if (!b->looping) { /* one-shot: stops at the end */
                    uint64_t left = ((uint64_t)b->nframes << 32) - b->pos;
                    int64_t f = (int64_t)((left + b->step - 1) / b->step);
                    if (best < 0 || f < best) best = f;
                }
                continue;
            }
            int64_t f = frames_until(b, b->noff[k]);
            if (f >= 0 && (best < 0 || f < best)) best = f;
        }
    }
    if (best < 0) return -1;
    if (best < 1) best = 1;
    return t0 + ((double)(mix_pos + best) + 0.25) / SND_RATE; /* inside the sample: frame_at() rounds back to it */
}

/* ------------------------------------------------------------------ COM: IDirectSoundBuffer8 */
static uint32_t dsb_QueryInterface(HleCtx *c);
static uint32_t dsb_Release(HleCtx *c)
{
    uint32_t self = ARG(0);
    Buf *b = buf_of(self);
    uint32_t n = rd32(self + 4);
    if (n) n--;
    wr32(self + 4, n);
    if (n == 0) {
        snd_advance();
        SLOG("%u %lld release %ld %08x\n", hle_frame_number(), (long long)mix_pos, (long)(b - bufs), b->where);
        buf_unref(b); /* the notify interface shares the object: it lives (and plays) until both are released */
    }
    return n;
}

static uint32_t dsb_GetStatus(HleCtx *c)
{
    Buf *b = buf_of(ARG(0));
    snd_advance();
    uint32_t st = b->playing ? (1u | (b->looping ? 4u : 0u)) : b->held ? (1u | (b->held_loop ? 4u : 0u)) : 0u;
    if (ARG(1)) wr32(ARG(1), st);
    return DS_OK;
}

static uint32_t dsb_Lock(HleCtx *c)
{
    Buf *b = buf_of(ARG(0));
    uint32_t off = ARG(1), bytes = ARG(2), pp1 = ARG(3), pn1 = ARG(4), pp2 = ARG(5), pn2 = ARG(6), flags = ARG(7);
    n_lock++;
    if (b->primary) hle_stop("Lock on the primary buffer is not implemented");
    if (flags & DSBLOCK_FROMWRITECURSOR) hle_stop("Lock with DSBLOCK_FROMWRITECURSOR is not implemented");
    if (flags & DSBLOCK_ENTIREBUFFER) bytes = b->size;
    if (off >= b->size || bytes > b->size || bytes == 0) return DSERR_INVALIDPARAM;
    uint32_t n1 = bytes < b->size - off ? bytes : b->size - off;
    wr32(pp1, b->mem + off);
    wr32(pn1, n1);
    if (pp2) wr32(pp2, bytes > n1 ? b->mem : 0);
    if (pn2) wr32(pn2, bytes > n1 ? bytes - n1 : 0);
    return DS_OK;
}

static void mark_written(Buf *b, uint32_t p, uint32_t n)
{
    if (!p || !n || p < b->mem || p + n > b->mem + b->size) return;
    uint32_t off = p - b->mem;
    for (uint32_t k = off / BLOCK; k <= (off + n - 1) / BLOCK && k < b->nblocks; k++) b->fresh[k] = 1;
    /* margin: how long until the cursor reaches the start of what was just written */
    if (b->playing) {
        uint32_t cur = (uint32_t)(b->pos >> 32) * b->align;
        uint32_t d = off >= cur ? off - cur : off + b->size - cur;
        double m = (double)(d / b->align) / (double)b->rate;
        if (b->min_margin < 0 || m < b->min_margin) b->min_margin = m;
    }
}

static void buf_play(Buf *b, int loop);

static FILE *stream_dump; /* MBR_SOUND_STREAM_DUMP: raw bytes of every streaming-buffer Unlock, in order (debugging) */

static void dump_stream(uint32_t p, uint32_t n)
{
    static int init;
    if (!init) {
        init = 1;
        const char *v = getenv("MBR_SOUND_STREAM_DUMP");
        if (v && *v) stream_dump = fopen(v, "wb");
    }
    if (stream_dump && p && n) fwrite(G2H(p), 1, n, stream_dump);
}

static uint32_t dsb_Unlock(HleCtx *c)
{
    Buf *b = buf_of(ARG(0));
    b->unlocks++;
    if (b->fresh) {
        dump_stream(ARG(1), ARG(2));
        dump_stream(ARG(3), ARG(4));
        if (snap_state == 1 && snap_result) {
            if (ARG(1) && ARG(2)) fwrite(G2H(ARG(1)), 1, ARG(2), snap_result);
            if (ARG(3) && ARG(4)) fwrite(G2H(ARG(3)), 1, ARG(4), snap_result);
            fclose(snap_result);
            snap_result = NULL;
            snap_state = 2;
        }
    }
    if (b->fresh) {
        snd_advance();
        mark_written(b, ARG(1), ARG(2));
        mark_written(b, ARG(3), ARG(4));
        SLOG("%u %lld refill %ld %08x %u+%u cursor %u\n", hle_frame_number(), (long long)mix_pos, (long)(b - bufs), b->where,
             ARG(1) ? ARG(1) - b->mem : 0, ARG(2) + ARG(4), (uint32_t)(b->pos >> 32) * b->align);
    }
    if (b->hold) { /* the write a held Play was waiting for */
        b->hold = 0;
        if (b->held) { b->held = 0; buf_play(b, b->held_loop); }
    }
    return DS_OK;
}

static void buf_play(Buf *b, int loop)
{
    snd_advance();
    if (!b->playing) {
        b->plays++;
        n_play++;
        SLOG("%u %lld play %ld %08x pos %u loop %u vol %d\n", hle_frame_number(), (long long)mix_pos, (long)(b - bufs),
             b->where, (uint32_t)(b->pos >> 32) * b->align, loop, b->vol);
    }
    b->playing = 1;
    b->looping = loop;
    act_add((int)(b - bufs));
    SPEC_DIRTY();
    if (b->fresh) b->cur_block = 0xFFFFFFFFu;
}

static uint32_t dsb_Play(HleCtx *c)
{
    Buf *b = buf_of(ARG(0));
    int loop = (ARG(3) & DSBPLAY_LOOPING) != 0;
    if (b->hold && !b->playing) { /* its first data is on the way (hle_fast.c): start with it */
        b->held = 1;
        b->held_loop = loop;
        return DS_OK;
    }
    buf_play(b, loop);
    return DS_OK;
}

/* A streaming buffer whose first data another thread is about to write: a Play before that
 * write takes effect with the write (dsb_Unlock), so the track starts at its first sample
 * instead of playing the empty buffer meanwhile. To the game the buffer is playing from
 * the call on (GetStatus). Returns 0 if obj is not such a buffer. */
int snd_hold_buffer(uint32_t obj)
{
    for (int i = 0; i < nbufs; i++)
        if (bufs[i].used && bufs[i].obj == obj && !bufs[i].primary && !bufs[i].playing) {
            bufs[i].hold = 1;
            bufs[i].held = 0;
            return 1;
        }
    return 0;
}

static uint32_t dsb_SetCurrentPosition(HleCtx *c)
{
    Buf *b = buf_of(ARG(0));
    uint32_t p = ARG(1);
    if (b->primary || p >= b->size) return DSERR_INVALIDPARAM;
    snd_advance();
    b->pos = (uint64_t)(p / b->align) << 32;
    if (b->fresh) b->cur_block = 0xFFFFFFFFu;
    SPEC_DIRTY();
    return DS_OK;
}

static uint32_t dsb_SetFormat(HleCtx *c)
{
    Buf *b = buf_of(ARG(0));
    uint32_t w = ARG(1);
    if (!b->primary) return 0x88780032u; /* DSERR_INVALIDCALL */
    hle_log("  primary format: tag %u, %u ch, %u Hz, %u bits (the mixer always outputs %u Hz stereo 16-bit)\n", rd16(w),
            rd16(w + 2), rd32(w + 4), rd16(w + 14), SND_RATE);
    return DS_OK;
}

static uint32_t dsb_SetVolume(HleCtx *c)
{
    Buf *b = buf_of(ARG(0));
    int32_t v = (int32_t)ARG(1);
    if (v > 0 || v < -10000) return DSERR_INVALIDPARAM;
    snd_advance();
    if (b->vol != v) SLOG("%u %lld volume %ld %08x %d\n", hle_frame_number(), (long long)mix_pos, (long)(b - bufs), b->where, v);
    b->vol = v;
    buf_set_gain(b);
    SPEC_DIRTY();
    return DS_OK;
}

static uint32_t dsb_Stop(HleCtx *c)
{
    Buf *b = buf_of(ARG(0));
    snd_advance();
    if (b->playing) {
        n_stop++;
        SLOG("%u %lld stop %ld %08x pos %u\n", hle_frame_number(), (long long)mix_pos, (long)(b - bufs), b->where,
             (uint32_t)(b->pos >> 32) * b->align);
    }
    voice_off(b);
    b->hold = b->held = 0;
    hle_fast_buffer_stopped(b->obj);
    SPEC_DIRTY();
    fire_stop(b); /* as Wine: every Stop signals the DSBPN_OFFSETSTOP events */
    return DS_OK;
}

#define QI_AR(I, qi, rel) { "COM", I "::QueryInterface", 12, "xgx", qi }, { "COM", I "::AddRef", 4, "", com_AddRef }, \
    { "COM", I "::Release", 4, "", rel }
#define M(I, name, bytes) { "COM", I "::" name, bytes, "", NULL }
#define MI(I, name, bytes, fn) { "COM", I "::" name, bytes, "", fn }

#define DSB "IDirectSoundBuffer8"
static const HleDef dsb_methods[] = {
    QI_AR(DSB, dsb_QueryInterface, dsb_Release),
    M(DSB, "GetCaps", 8), M(DSB, "GetCurrentPosition", 12), M(DSB, "GetFormat", 16), M(DSB, "GetVolume", 8),
    M(DSB, "GetPan", 8), M(DSB, "GetFrequency", 8), MI(DSB, "GetStatus", 8, dsb_GetStatus), M(DSB, "Initialize", 12),
    MI(DSB, "Lock", 32, dsb_Lock), MI(DSB, "Play", 16, dsb_Play), MI(DSB, "SetCurrentPosition", 8, dsb_SetCurrentPosition),
    MI(DSB, "SetFormat", 8, dsb_SetFormat), MI(DSB, "SetVolume", 8, dsb_SetVolume), M(DSB, "SetPan", 8),
    M(DSB, "SetFrequency", 8), MI(DSB, "Stop", 4, dsb_Stop), MI(DSB, "Unlock", 20, dsb_Unlock), M(DSB, "Restore", 4),
    M(DSB, "SetFX", 16), M(DSB, "AcquireResources", 16), M(DSB, "GetObjectInFX", 20),
};
static ComClass cls_dsb = { DSB, dsb_methods, sizeof dsb_methods / sizeof dsb_methods[0], NULL, 0 };

/* ------------------------------------------------------------------ COM: IDirectSoundNotify */
static uint32_t dsn_Release(HleCtx *c)
{
    uint32_t self = ARG(0);
    uint32_t n = rd32(self + 4);
    if (n) n--;
    wr32(self + 4, n);
    if (n == 0) {
        uint32_t i = rd32(com_extra(self));
        if (i < (uint32_t)nbufs && bufs[i].used && bufs[i].notify_obj == self) {
            bufs[i].notify_obj = 0;
            buf_unref(&bufs[i]);
        }
        com_free(self);
    }
    return n;
}

static uint32_t dsn_SetNotificationPositions(HleCtx *c)
{
    uint32_t self = ARG(0), n = ARG(1), p = ARG(2);
    uint32_t i = rd32(com_extra(self));
    if (i >= (uint32_t)nbufs || !bufs[i].used || bufs[i].notify_obj != self) hle_stop("notify object without a buffer");
    Buf *b = &bufs[i];
    if (b->playing) return 0x88780032u; /* DSERR_INVALIDCALL: real DirectSound refuses this while playing */
    if (n > MAX_NOTIFY) hle_stop("SetNotificationPositions: too many positions");
    b->nnotify = (int)n;
    for (uint32_t k = 0; k < n; k++) {
        b->noff[k] = rd32(p + 8 * k);
        b->nev[k] = rd32(p + 8 * k + 4);
        if (b->noff[k] != DSBPN_OFFSETSTOP && b->noff[k] >= b->size) return DSERR_INVALIDPARAM;
        hle_log("  notify %u: offset %08x event %08x\n", k, b->noff[k], b->nev[k]);
    }
    if (n && !b->fresh) { /* a streaming buffer: track refills against the play cursor */
        b->nblocks = (b->size + BLOCK - 1) / BLOCK;
        b->fresh = calloc(b->nblocks, 1);
        b->min_margin = -1;
    }
    if (b->fresh) {
        /* whatever is in the buffer now counts as written: the game filled it before this call */
        memset(b->fresh, 1, b->nblocks);
        b->cur_block = 0xFFFFFFFFu;
    }
    return DS_OK;
}

#define DSN "IDirectSoundNotify"
static const HleDef dsn_methods[] = {
    { "COM", DSN "::QueryInterface", 12, "xgx", com_QueryInterface }, { "COM", DSN "::AddRef", 4, "", com_AddRef },
    { "COM", DSN "::Release", 4, "", dsn_Release }, MI(DSN, "SetNotificationPositions", 12, dsn_SetNotificationPositions),
};
static ComClass cls_dsn = { DSN, dsn_methods, sizeof dsn_methods / sizeof dsn_methods[0], NULL, 0 };

static uint32_t dsb_QueryInterface(HleCtx *c)
{
    uint32_t self = ARG(0), riid = ARG(1), ppv = ARG(2);
    Buf *b = buf_of(self);
    char g[40];
    guid_str(riid, g);
    if (guid_eq(riid, "{b0210783-89cd-11d0-af08-00a0c925cd16}")) { /* IID_IDirectSoundNotify */
        if (!b->notify_obj) {
            b->notify_obj = com_new(&cls_dsn, 4);
            wr32(com_extra(b->notify_obj), (uint32_t)(b - bufs));
            b->refs++;
        } else {
            wr32(b->notify_obj + 4, rd32(b->notify_obj + 4) + 1);
        }
        wr32(ppv, b->notify_obj);
        hle_log("  IDirectSoundBuffer8::QueryInterface %s -> IDirectSoundNotify %08x\n", g, b->notify_obj);
        return DS_OK;
    }
    if (guid_eq(riid, "{00000000-0000-0000-c000-000000000046}") || guid_eq(riid, "{279afa85-4981-11ce-a521-0020af0be560}") ||
        guid_eq(riid, "{6825a449-7524-4d82-920f-50e36ab3ab1e}")) { /* IUnknown, IDirectSoundBuffer, IDirectSoundBuffer8 */
        wr32(self + 4, rd32(self + 4) + 1);
        wr32(ppv, self);
        return DS_OK;
    }
    hle_log("  IDirectSoundBuffer8::QueryInterface %s -> E_NOINTERFACE\n", g);
    if (ppv) wr32(ppv, 0);
    return E_NOINTERFACE;
}

/* ------------------------------------------------------------------ COM: IDirectSound8 */
static void note_format(uint32_t rate, uint16_t ch, uint16_t bits)
{
    for (unsigned i = 0; i < n_formats; i++)
        if (formats[i].rate == rate && formats[i].ch == ch && formats[i].bits == bits) { formats[i].n++; return; }
    if (n_formats < 16) {
        formats[n_formats].rate = rate;
        formats[n_formats].ch = ch;
        formats[n_formats].bits = bits;
        formats[n_formats++].n = 1;
    }
    hle_log("  new buffer format: %u Hz, %u ch, %u bits\n", rate, ch, bits);
}

static uint32_t ds_CreateSoundBuffer(HleCtx *c)
{
    uint32_t desc = ARG(1), ppb = ARG(2);
    uint32_t dsize = rd32(desc), flags = rd32(desc + 4), bytes = rd32(desc + 8), wfx = rd32(desc + 16);
    if (dsize != 0x14 && dsize != 0x24) return DSERR_INVALIDPARAM;
    snd_advance();
    int i;
    for (i = 0; i < nbufs; i++)
        if (!bufs[i].used) break;
    if (i == MAX_BUF) hle_stop("too many DirectSound buffers");
    if (i == nbufs) nbufs++;
    Buf *b = &bufs[i];
    memset(b, 0, sizeof *b);
    b->used = 1;
    b->refs = 1;
    b->caps = flags;
    b->where = ppb;
    b->min_margin = -1;
    if (flags & DSBCAPS_PRIMARYBUFFER) {
        b->primary = 1;
    } else {
        if (!wfx) return DSERR_INVALIDPARAM;
        uint16_t tag = rd16(wfx), ch = rd16(wfx + 2), align = rd16(wfx + 12), bits = rd16(wfx + 14);
        uint32_t rate = rd32(wfx + 4);
        if (tag != 1 || (ch != 1 && ch != 2) || (bits != 8 && bits != 16) || align != ch * bits / 8 || rate < 100 ||
            rate > 200000) {
            char s[160];
            snprintf(s, sizeof s, "CreateSoundBuffer: format tag %u, %u ch, %u Hz, %u bits, align %u is not supported", tag, ch,
                     rate, bits, align);
            hle_stop(s);
        }
        if (bytes < align || bytes > 0x0FFFFFFFu) { b->used = 0; return DSERR_INVALIDPARAM; }
        b->channels = ch;
        b->bits = bits;
        b->align = align;
        b->rate = rate;
        b->size = bytes - bytes % align;
        b->nframes = b->size / align;
        b->step = ((uint64_t)rate << 32) / SND_RATE;
        b->mem = hle_arena_alloc(b->size);
        if (!b->mem) { b->used = 0; return DSERR_OUTOFMEMORY; }
        if (bits == 8) memset(G2H(b->mem), 0x80, b->size); /* 8-bit silence */
        arena_bytes += b->size;
        if (arena_bytes > arena_peak_bytes) arena_peak_bytes = arena_bytes;
        note_format(rate, ch, bits);
    }
    b->vol = 0;
    buf_set_gain(b);
    b->obj = com_new(&cls_dsb, 4);
    wr32(com_extra(b->obj), (uint32_t)i);
    SPEC_DIRTY();
    wr32(ppb, b->obj);
    n_create++;
    if (hle_log_verbose() || n_create <= 40)
        hle_log("  sound buffer %d -> %08x: flags %08x, %u bytes%s\n", i, b->obj, flags, b->size, b->primary ? " (primary)" : "");
    SLOG("%u %lld create %d %08x flags %08x bytes %u rate %u ch %u bits %u\n", hle_frame_number(), (long long)mix_pos, i, ppb,
         flags, b->size, b->rate, b->channels, b->bits);
    return DS_OK;
}

static uint32_t ds_SetCooperativeLevel(HleCtx *c) { (void)c; return DS_OK; }

static uint32_t ds_Release(HleCtx *c)
{
    uint32_t self = ARG(0);
    uint32_t n = rd32(self + 4);
    if (n) n--;
    wr32(self + 4, n);
    if (n == 0 && self == ds_obj) {
        snd_advance();
        hle_log("  DirectSound released: the mixer stops\n");
        for (int i = 0; i < nbufs; i++) bufs[i].playing = 0;
        nact = 0;
        SPEC_DIRTY();
        live = 0;
        ds_obj = 0;
        com_free(self);
    }
    return n;
}

#define DS8 "IDirectSound8"
static const HleDef ds8_methods[] = {
    { "COM", DS8 "::QueryInterface", 12, "xgx", com_QueryInterface }, { "COM", DS8 "::AddRef", 4, "", com_AddRef },
    { "COM", DS8 "::Release", 4, "", ds_Release }, MI(DS8, "CreateSoundBuffer", 16, ds_CreateSoundBuffer),
    M(DS8, "GetCaps", 8), M(DS8, "DuplicateSoundBuffer", 12), MI(DS8, "SetCooperativeLevel", 12, ds_SetCooperativeLevel),
    M(DS8, "Compact", 4), M(DS8, "GetSpeakerConfig", 8), M(DS8, "SetSpeakerConfig", 8), M(DS8, "Initialize", 8),
    M(DS8, "VerifyCertification", 8),
};
static ComClass cls_ds8 = { DS8, ds8_methods, sizeof ds8_methods / sizeof ds8_methods[0], NULL, 0 };

/* DSOUND ordinal 11 */
uint32_t snd_DirectSoundCreate8(HleCtx *c)
{
    if (ARG(1)) wr32(ARG(1), 0);
    if (!snd_enabled()) {
        hle_log("  sound off (MBR_SOUND=0, or unset in an unpaced run): E_INVALIDARG, as the Wine reference with audio "
                "disabled\n");
        return 0x80070057u;
    }
    if (ds_obj) hle_stop("a second DirectSound object is not implemented");
    gain_init();
    open_outputs();
    t0 = hle_sound_clock();
    mix_pos = 0;
    live = 1;
    ds_obj = com_new(&cls_ds8, 0);
    wr32(ARG(1), ds_obj);
    hle_log("  DirectSound emulated: mixer at %d Hz stereo, sound clock %s\n", SND_RATE,
            hle_clock_is_virtual() ? "virtual (frames and scheduler jumps)" : "real time");
    return DS_OK;
}

/* ------------------------------------------------------------------ per frame, report */
/* The game's sound-request table (oracle state set): one byte per effect id at 0xa4cd64,
 * set by FUN_004540b0 during the frame's game logic and played and cleared by FUN_004540d0
 * right after the frame limiter returns. With MBR_SOUND_LOG=1 each frame's requests go to
 * sound.log, so the plays that follow can be checked against them (slot = id + 100, the
 * buffer pointer at 0x6962fc + 4 * slot). */
#define REQ_TABLE 0x00a4cd64u
#define REQ_COUNT 1500u

void snd_frame(unsigned frame)
{
    if (!live) return;
    snd_advance();
    if (slog) {
        int any = 0;
        for (uint32_t id = 0; id < REQ_COUNT; id++)
            if (rd8(REQ_TABLE + id)) {
                if (!any++) fprintf(slog, "%u %lld request", frame, (long long)mix_pos);
                fprintf(slog, " %u", id + 100);
            }
        if (any) fputc('\n', slog);
    }
}

void snd_report(FILE *f)
{
    if (!snd_enabled()) { fprintf(f, "  sound: off\n"); return; }
    fprintf(f, "  sound: %llu frames mixed (%.1f s), %lu buffers created, %lu plays, %lu stops, %lu locks, %lu events signalled\n",
            n_out_frames, (double)n_out_frames / SND_RATE, n_create, n_play, n_stop, n_lock, n_events);
    fprintf(f, "    output peak %d of 32767, %llu samples clipped; sound arena peak %.1f MiB\n", peak, n_clipped,
            arena_peak_bytes / 1048576.0);
    for (unsigned i = 0; i < n_formats; i++)
        fprintf(f, "    format %u Hz %u ch %u-bit: %lu buffers\n", formats[i].rate, formats[i].ch, formats[i].bits, formats[i].n);
    for (int i = 0; i < nbufs; i++) {
        const Buf *b = &bufs[i];
        if (!b->used || !b->fresh) continue;
        fprintf(f, "    streaming buffer %d (%08x, %u bytes): %lu unlocks, %llu stale blocks in %llu runs, min refill margin %.3f s\n",
                i, b->where, b->size, (unsigned long)b->unlocks, b->stale_bytes / BLOCK, b->stale_passes, b->min_margin);
    }
    if (host_open) {
        HostAudioStats s;
        host_audio_stats(&s);
        fprintf(f, "    host output: %lu callbacks, %lu with an underrun (%llu frames of silence), %llu frames skipped after "
                   "stalls, %llu held while ahead; device behind the mix %.1f..%.1f ms (mean %.1f, target %.0f), least written ahead %.1f ms; "
                   "device buffer %.1f ms; drift ratio %.5f..%.5f; %lu speculations, %.1f s speculated\n",
                s.callbacks, s.underruns, s.frames_silence, s.frames_late, s.frames_held, s.lag_min * 1000, s.lag_max * 1000,
                s.callbacks ? s.lag_sum / (double)s.callbacks * 1000 : 0.0, s.latency * 1000, s.ahead_min * 1000,
                s.device_buffer * 1000, s.ratio_min, s.ratio_max, n_respec, (double)n_spec_frames / SND_RATE);
        if (chk)
            fprintf(f, "    speculation check: %llu committed frames compared with what was speculated for them, %llu different\n",
                    chk_frames, chk_bad);
        if (s.n_underrun_at) {
            fprintf(f, "    first underruns at (s after the device opened):");
            for (int i = 0; i < s.n_underrun_at; i++) fprintf(f, " %.2f", s.underrun_at[i]);
            fprintf(f, "\n");
        }
    }
    if (cap) fprintf(f, "    capture: %llu frames\n", cap_frames);
    hle_arena_report(f);
}

void snd_shutdown(void)
{
    capture_finish();
    if (stream_dump) { fclose(stream_dump); stream_dump = NULL; }
    if (slog) { fclose(slog); slog = NULL; }
    if (host_open) host_audio_close();
}
