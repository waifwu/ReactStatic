/* Movie back end (movie.h): pl_mpeg (third_party/pl_mpeg, MIT) decodes the MPEG-1 system
 * stream itself, in the native and the browser build alike. See PROGRESS-movie.md.
 *
 *   - Data comes through the HLE file layer (hle_file.h), so the browser reads the
 *     imported MBOP.mpg from OPFS exactly as the game's own reads do; a read may suspend
 *     the wasm stack. That is why all decoding happens in movie_be_frame(), which the
 *     DirectShow HLE calls from its poll/present path (a guest call is in progress there),
 *     and never from the mixer.
 *   - Nothing is decoded until a picture is asked for, which only happens in paced runs
 *     (hle_dshow.c). Unpaced runs (checks, scripted runs) never open the decoder, so they
 *     behave the same with or without this file.
 *   - Picture: the latest frame whose time is <= the position, converted to RGBA on the CPU.
 *   - Sound: decoded ahead into a ring of 16-bit stereo samples indexed by stream sample
 *     number; movie_be_mix() adds them into the HLE mixer (hle_dsound.c) for the output
 *     frames it is rendering, by position. Picture and sound both follow the sound clock,
 *     so they stay in sync with each other and with the game's timeline.
 *   - Memory: pl_mpeg allocates with the host's malloc (outside guest memory); the file
 *     reads go through one 64 KB block of the sound arena, held while the decoder is open.
 */
#include "hle.h"
#include "hle_file.h"
#include "hle_sound.h"
#include "movie.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PL_MPEG_IMPLEMENTATION
#define PLM_NO_STDIO
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wshorten-64-to-32"
#pragma clang diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "third_party/pl_mpeg/pl_mpeg.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#define READ_CHUNK (64u * 1024u)
#define RING_FRAMES (4 * SND_RATE)          /* 4 s of decoded sound */
#define AUDIO_AHEAD 0.6                     /* decode sound this far beyond the position */

static struct {
    char path[260];
    int ok;                   /* movie_be_open found a readable file */
    int fd;                   /* -1 until the decoder is opened */
    uint64_t size, filepos;
    uint32_t chunk;           /* guest scratch for hf_read */
    plm_t *plm;
    int failed;               /* the decoder could not start: no picture this time */
    int w, h;
    uint8_t *rgba;
    int have_frame, new_frame;
    double frame_time;        /* time of the picture in rgba */
    plm_frame_t *pending;     /* decoded but not yet due */
    int video_done, audio_on, audio_done;
    int16_t *ring;            /* RING_FRAMES stereo frames, by sample index modulo RING_FRAMES */
    int64_t ring_lo, ring_hi; /* sample indexes [lo, hi) are in the ring */
    unsigned long n_frames, n_audio_frames;
    unsigned long long n_mix_missing;  /* samples the mixer asked for that were not decoded */
    double lag_max;                    /* largest position - picture time when a picture is shown */
} m = { .fd = -1 };

/* ------------------------------------------------------------------ data source */
static void load_cb(plm_buffer_t *b, void *user)
{
    (void)user;
    if (m.fd < 0) { plm_buffer_signal_end(b); return; }
    uint32_t got = hf_read(m.fd, m.chunk, READ_CHUNK);
    if (!got) { plm_buffer_signal_end(b); return; }
    m.filepos += got;
    plm_buffer_write(b, (uint8_t *)G2H(m.chunk), got);
}
static void seek_cb(plm_buffer_t *b, size_t off, void *user)
{
    (void)b; (void)user;
    uint64_t pos;
    if (m.fd >= 0 && hf_seek(m.fd, (int64_t)off, 0, &pos) == 0) m.filepos = pos;
}
static size_t tell_cb(plm_buffer_t *b, void *user) { (void)b; (void)user; return (size_t)m.filepos; }

static void dec_close(void)
{
    if (m.plm) plm_destroy(m.plm); /* destroys the buffer too */
    m.plm = NULL;
    if (m.fd >= 0) hf_close(m.fd);
    m.fd = -1;
    if (m.chunk) hle_arena_free(m.chunk);
    m.chunk = 0;
    m.pending = NULL;
    m.video_done = m.audio_done = 0;
    m.ring_lo = m.ring_hi = 0;
}

static int dec_open(void)
{
    uint32_t err;
    char where[300];
    m.fd = hf_open(m.path, 0x80000000u, 3, &err, where, sizeof where);
    if (m.fd < 0) return 0;
    hf_size(m.fd, &m.size);
    m.filepos = 0;
    m.chunk = hle_arena_alloc(READ_CHUNK);
    plm_buffer_t *b = plm_buffer_create_with_callbacks(load_cb, seek_cb, tell_cb, (size_t)m.size, NULL);
    m.plm = plm_create_with_buffer(b, 1);
    if (!plm_has_headers(m.plm) || plm_get_width(m.plm) <= 0) {
        hle_log("  movie (pl_mpeg): \"%s\" has no MPEG-1 headers pl_mpeg can read\n", m.path);
        dec_close();
        return 0;
    }
    m.audio_on = snd_active() && plm_get_num_audio_streams(m.plm) > 0 && plm_get_samplerate(m.plm) == SND_RATE;
    plm_set_audio_enabled(m.plm, m.audio_on);
    if (m.audio_on && !m.ring) m.ring = calloc((size_t)RING_FRAMES * 2, sizeof(int16_t));
    int w = plm_get_width(m.plm), h = plm_get_height(m.plm);
    if (w != m.w || h != m.h) {
        free(m.rgba);
        m.rgba = calloc((size_t)w * (size_t)h, 4);
        m.w = w;
        m.h = h;
    }
    hle_log("  movie (pl_mpeg): opened \"%s\": %dx%d, %.3f fps, %d audio stream(s) at %d Hz; sound %s\n", m.path, w, h,
            plm_get_framerate(m.plm), plm_get_num_audio_streams(m.plm), plm_get_samplerate(m.plm),
            m.audio_on ? "into the mixer" : snd_active() ? "not decoded (not 44.1 kHz)" : "off (no DirectSound)");
    return 1;
}

/* ------------------------------------------------------------------ decoding */
static void decode_audio_until(double t)
{
    if (!m.audio_on || m.audio_done) return;
    int64_t want = (int64_t)ceil(t * SND_RATE);
    while (m.ring_hi < want) {
        plm_samples_t *s = plm_decode_audio(m.plm);
        if (!s) { m.audio_done = 1; break; }
        int64_t at = (int64_t)floor(s->time * SND_RATE + 0.5);
        if (at < m.ring_hi) at = m.ring_hi;      /* keep the ring contiguous */
        for (unsigned i = 0; i < s->count; i++) {
            int64_t k = at + (int64_t)i;
            int16_t *d = m.ring + 2 * (size_t)(k % RING_FRAMES);
            for (int c = 0; c < 2; c++) {
                float v = s->interleaved[2 * i + (unsigned)c] * 32767.0f;
                d[c] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : lrintf(v));
            }
        }
        m.ring_hi = at + s->count;
        if (m.ring_hi - m.ring_lo > RING_FRAMES) m.ring_lo = m.ring_hi - RING_FRAMES;
        m.n_audio_frames++;
    }
}

static void decode_video_until(double t)
{
    for (;;) {
        if (!m.pending) {
            if (m.video_done) return;
            m.pending = plm_decode_video(m.plm);
            if (!m.pending) { m.video_done = 1; return; }
        }
        if (m.pending->time > t && m.have_frame) return; /* not due yet (the first frame shows at once) */
        if (t - m.pending->time > m.lag_max && m.pending->time + 0.5 > t) m.lag_max = t - m.pending->time;
        plm_frame_to_rgba(m.pending, m.rgba, m.w * 4);
        for (size_t i = 3; i < (size_t)m.w * (size_t)m.h * 4; i += 4) m.rgba[i] = 0xFF;
        m.frame_time = m.pending->time;
        m.have_frame = m.new_frame = 1;
        m.pending = NULL;
        m.n_frames++;
    }
}

/* ------------------------------------------------------------------ movie.h */
const char *movie_be_name(void) { return "pl_mpeg"; }

int movie_be_open(const char *guest_path)
{
    dec_close();
    snprintf(m.path, sizeof m.path, "%s", guest_path);
    m.failed = 0;
    m.have_frame = m.new_frame = 0;
    uint32_t attr;
    m.ok = hf_attributes(guest_path, &attr) == 0 && !(attr & 0x10);
    return m.ok;
}

void movie_be_close(void)
{
    if (m.n_frames || m.n_audio_frames)
        hle_log("  movie (pl_mpeg): closed after %lu pictures and %lu sound frames; largest picture lag %.1f ms; "
                "%llu sound samples wanted before they were decoded\n",
                m.n_frames, m.n_audio_frames, m.lag_max * 1e3, m.n_mix_missing);
    dec_close();
    m.ok = 0;
    m.n_frames = m.n_audio_frames = 0;
    m.n_mix_missing = 0;
    m.lag_max = 0;
}

int movie_be_frame(double t, const uint8_t **rgba, int *w, int *h)
{
    if (!m.ok || m.failed) return -1;
    if (!m.plm) {
        if (!dec_open()) { m.failed = 1; return -1; }
    }
    if (m.have_frame && t + 0.25 < m.frame_time) {
        /* the position went back (a rewind): start the file again */
        dec_close();
        m.have_frame = 0;
        if (!dec_open()) { m.failed = 1; return -1; }
    }
    decode_video_until(t);
    decode_audio_until(t + AUDIO_AHEAD);
    if (!m.have_frame) return -1;
    *rgba = m.rgba;
    *w = m.w;
    *h = m.h;
    int changed = m.new_frame;
    m.new_frame = 0;
    return changed;
}

void movie_be_state(int running, double t) { (void)running; (void)t; }

double movie_be_picture_time(void) { return m.have_frame ? m.frame_time : -1; }

void movie_be_mix(int32_t *acc, double pos, int n)
{
    if (!m.ring || !m.audio_on) return;
    int64_t k0 = (int64_t)floor(pos * SND_RATE + 0.5);
    for (int i = 0; i < n; i++) {
        int64_t k = k0 + i;
        if (k < m.ring_lo || k >= m.ring_hi) { /* not decoded (yet), or already gone: silence */
            if (k >= 0 && !m.audio_done) m.n_mix_missing++;
            continue;
        }
        const int16_t *s = m.ring + 2 * (size_t)(k % RING_FRAMES);
        acc[2 * i] += s[0];
        acc[2 * i + 1] += s[1];
    }
}
