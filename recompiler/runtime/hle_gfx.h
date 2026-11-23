/* Glue between the DirectDraw/Direct3D HLE (hle_ddraw.c), the frame loop
 * (hle_frame.c: limiter override, pacing, dumps, scripted input) and USER32. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* hle_frame.c */
int hle_gfx_init(void);              /* host window + GL, once; 0 on success */
void hle_gfx_swap(void);
const uint8_t *hle_input_keys(void); /* DIK-indexed keyboard: host keys OR scripted keys (1 = down) */
unsigned hle_frame_number(void);

/* hle_ddraw.c */
int hle_gfx_present_backbuffer(void);                  /* present the surface at 0x64837c; 0 if none */
int hle_gfx_read_target(uint8_t **rgba, int *w, int *h); /* current device render target, RGBA top-down */
void hle_gfx_stats(char *out, size_t n);

/* hle_user32.c */
int hle_user32_pump(void);           /* dispatch queued messages to the window procedure; 0 after WM_QUIT */
void hle_user32_post_close(void);    /* the host window was closed: WM_CLOSE to the game's window */
