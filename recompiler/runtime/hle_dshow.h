/* DirectShow HLE (hle_dshow.c): the hooks the rest of the runtime calls. */
#pragma once
#include <stdint.h>

/* OLE32 CoCreateInstance for CLSID_FilterGraph: writes the IGraphBuilder (or whatever
 * interface riid names) to *ppv; returns the HRESULT. */
uint32_t hle_dshow_create(uint32_t riid, uint32_t ppv);
/* Called where the game looks at its message queue (PeekMessageA, and the HLE's own pump
 * in the frame limiter): raises EC_COMPLETE when the playing movie's position passes its
 * end, which posts the game's notify message, as DirectShow's own thread would have. While
 * the video window is shown it also presents the movie picture and polls host input: the
 * game does not present frames while its movie plays (PROGRESS-movie.md). */
void hle_dshow_poll(void);
/* MBR_MOVIE_KEY test hook: extra keys held down (DIK-indexed), or NULL */
const uint8_t *hle_dshow_keys(void);
/* Present hook (hle_ddraw.c): while the video window is shown over the game's window,
 * present the movie picture instead of the game's surface. 1 if it presented. */
int hle_dshow_present(void);
void hle_dshow_report(void *file);

/* hle_user32.c: post a message to the game's queue (DirectShow's notify window message) */
void hle_user32_post(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
