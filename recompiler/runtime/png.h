#pragma once
#include <stdint.h>

int png_write(const char *path, int w, int h, int channels, const uint8_t *px); /* channels 3 or 4 */
int png_read_rgb(const char *path, int *w, int *h, uint8_t **out);             /* malloc'd RGB */
int imgdiff_main(int argc, char **argv);
