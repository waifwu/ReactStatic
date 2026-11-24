/* Opening-movie player behind the DirectShow HLE (hle_dshow.c). See PROGRESS-movie.md.
 *
 * The HLE owns the movie's timeline: its duration comes from the file's own timestamps
 * (movie_scan_duration), the position from the guest clock, and EC_COMPLETE is raised
 * when the position passes the duration, whether or not a decoder shows anything. So two
 * runs that reach the movie complete it on the same frame in every build, and a decoder
 * only *presents* the picture at a given position and supplies the sound.
 *
 * A back end implements the movie_be_* functions; one is linked per build. */
#pragma once
#include <stdint.h>

/* The movie's length in seconds from its MPEG-1 system stream: the latest end of the
 * audio and video streams minus the earliest timestamp (what the filter graph's stream
 * time runs over). Reads the file through the HLE file layer (hle_file.h). Returns -1 if
 * the file cannot be read or is not an MPEG-1 program stream. */
double movie_scan_duration(const char *guest_path, char *info, int info_n);

/* ---- back end ---- */
const char *movie_be_name(void);
/* Prepare to play this file (the guest path the game opened). 1 if it can show it. */
int movie_be_open(const char *guest_path);
void movie_be_close(void);
/* The picture at stream position t (seconds), RGBA8, top row first, w x h. Returns 1 and
 * sets *rgba when the picture changed since the last call, 0 if it did not, -1 if there
 * is none (nothing decoded yet). The buffer stays valid until the next call. */
int movie_be_frame(double t, const uint8_t **rgba, int *w, int *h);
/* Playback started (running = 1) or stopped/paused (0) at position t: a back end with its
 * own sound output follows this. */
void movie_be_state(int running, double t);
/* Add the sound at stream position pos (seconds) for n stereo output frames at SND_RATE
 * into acc (16-bit scale). Only what movie_be_frame() already decoded: silence otherwise. */
void movie_be_mix(int32_t *acc, double pos, int n);
/* Stream time of the picture movie_be_frame() last returned (-1 if none): for the logs. */
double movie_be_picture_time(void);
