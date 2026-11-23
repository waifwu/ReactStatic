/* Minimal PNG writer and reader (8-bit RGB/RGBA, non-interlaced) on zlib, for frame
 * dumps and for comparing them with the reference screenshots (`mbr_native --imgdiff`). */
#include "png.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n)
{
    uint8_t h[8];
    put32(h, n);
    memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    uLong crc = crc32(0, (const Bytef *)type, 4);
    if (n) crc = crc32(crc, data, n);
    uint8_t c[4];
    put32(c, (uint32_t)crc);
    fwrite(c, 1, 4, f);
}

int png_write(const char *path, int w, int h, int channels, const uint8_t *px)
{
    size_t row = (size_t)w * (size_t)channels;
    size_t rawn = (row + 1) * (size_t)h;
    uint8_t *raw = malloc(rawn);
    if (!raw) return -1;
    for (int y = 0; y < h; y++) {
        raw[(row + 1) * (size_t)y] = 0;
        memcpy(raw + (row + 1) * (size_t)y + 1, px + row * (size_t)y, row);
    }
    uLongf zn = compressBound((uLong)rawn);
    uint8_t *z = malloc(zn);
    if (!z || compress2(z, &zn, raw, (uLong)rawn, 6) != Z_OK) { free(raw); free(z); return -1; }
    FILE *f = fopen(path, "wb");
    if (!f) { free(raw); free(z); return -1; }
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    fwrite(sig, 1, 8, f);
    uint8_t ihdr[13];
    put32(ihdr, (uint32_t)w);
    put32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;
    ihdr[9] = channels == 4 ? 6 : 2;
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, (uint32_t)zn);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    free(z);
    return 0;
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : pb <= pc ? b : c;
}

/* Returns RGB (3 channels) in *out regardless of the file's channel count. */
int png_read_rgb(const char *path, int *w, int *h, uint8_t **out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); return -1; }
    fclose(f);
    if (n < 8 || memcmp(buf, "\x89PNG", 4) != 0) { free(buf); return -1; }
    uint8_t *idat = NULL;
    size_t idatn = 0;
    int W = 0, H = 0, ch = 0;
    for (long p = 8; p + 12 <= n;) {
        uint32_t len = get32(buf + p);
        const uint8_t *type = buf + p + 4, *data = buf + p + 8;
        if (p + 12 + (long)len > n) break;
        if (!memcmp(type, "IHDR", 4)) {
            W = (int)get32(data);
            H = (int)get32(data + 4);
            if (data[8] != 8 || data[12] != 0 || (data[9] != 2 && data[9] != 6)) { free(buf); return -2; }
            ch = data[9] == 6 ? 4 : 3;
        } else if (!memcmp(type, "IDAT", 4)) {
            idat = realloc(idat, idatn + len);
            memcpy(idat + idatn, data, len);
            idatn += len;
        }
        p += 12 + (long)len;
    }
    free(buf);
    if (!W || !H || !idat) { free(idat); return -1; }
    size_t row = (size_t)W * (size_t)ch;
    uLongf rawn = (uLongf)((row + 1) * (size_t)H);
    uint8_t *raw = malloc(rawn);
    if (uncompress(raw, &rawn, idat, (uLong)idatn) != Z_OK) { free(raw); free(idat); return -1; }
    free(idat);
    uint8_t *img = malloc(row * (size_t)H), *rgb = malloc((size_t)W * (size_t)H * 3);
    for (int y = 0; y < H; y++) {
        uint8_t ft = raw[(row + 1) * (size_t)y];
        const uint8_t *src = raw + (row + 1) * (size_t)y + 1;
        uint8_t *dst = img + row * (size_t)y, *prev = y ? img + row * (size_t)(y - 1) : NULL;
        for (size_t x = 0; x < row; x++) {
            int a = x >= (size_t)ch ? dst[x - (size_t)ch] : 0, b = prev ? prev[x] : 0;
            int c = (prev && x >= (size_t)ch) ? prev[x - (size_t)ch] : 0;
            int v = src[x];
            switch (ft) {
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: v += paeth(a, b, c); break;
            default: break;
            }
            dst[x] = (uint8_t)v;
        }
    }
    free(raw);
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) memcpy(rgb + 3 * i, img + (size_t)ch * i, 3);
    free(img);
    *w = W;
    *h = H;
    *out = rgb;
    return 0;
}

/* mbr_native --imgdiff REF.png TEST.png [DIFF.png]: per-pixel comparison. */
int imgdiff_main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s --imgdiff REF.png TEST.png [DIFF.png]\n", argv[0]);
        return 2;
    }
    int w1, h1, w2, h2;
    uint8_t *a, *b;
    if (png_read_rgb(argv[2], &w1, &h1, &a) || png_read_rgb(argv[3], &w2, &h2, &b)) {
        fprintf(stderr, "cannot read %s or %s (8-bit RGB/RGBA PNG only)\n", argv[2], argv[3]);
        return 2;
    }
    if (w1 != w2 || h1 != h2) {
        fprintf(stderr, "size differs: %dx%d vs %dx%d\n", w1, h1, w2, h2);
        return 1;
    }
    size_t n = (size_t)w1 * (size_t)h1;
    double sum = 0, sq = 0;
    size_t diff_any = 0, diff_gt8 = 0, diff_gt32 = 0;
    int maxd = 0;
    uint8_t *vis = malloc(n * 3);
    for (size_t i = 0; i < n; i++) {
        int m = 0;
        for (int c = 0; c < 3; c++) {
            int d = abs((int)a[3 * i + c] - (int)b[3 * i + c]);
            sum += d;
            sq += (double)d * d;
            if (d > m) m = d;
        }
        if (m > maxd) maxd = m;
        if (m) diff_any++;
        if (m > 8) diff_gt8++;
        if (m > 32) diff_gt32++;
        /* visualisation: reference in grey, differing pixels in red scaled by the difference */
        uint8_t g = (uint8_t)((a[3 * i] + a[3 * i + 1] + a[3 * i + 2]) / 9);
        vis[3 * i] = m ? (uint8_t)(m < 64 ? 64 + 3 * m : 255) : g;
        vis[3 * i + 1] = m ? 0 : g;
        vis[3 * i + 2] = m ? 0 : g;
    }
    double mse = sq / (double)(n * 3);
    printf("size %dx%d\n", w1, h1);
    printf("mean abs diff per channel: %.3f (0-255)\n", sum / (double)(n * 3));
    printf("pixels differing: %zu (%.2f%%), >8: %zu (%.2f%%), >32: %zu (%.2f%%), max channel diff %d\n", diff_any,
           100.0 * (double)diff_any / (double)n, diff_gt8, 100.0 * (double)diff_gt8 / (double)n, diff_gt32,
           100.0 * (double)diff_gt32 / (double)n, maxd);
    if (mse > 0) printf("PSNR %.2f dB\n", 10.0 * log10(255.0 * 255.0 / mse));
    else printf("PSNR inf (identical)\n");
    if (argc > 4 && png_write(argv[4], w1, h1, 3, vis) == 0) printf("diff image: %s\n", argv[4]);
    free(a);
    free(b);
    free(vis);
    return 0;
}
