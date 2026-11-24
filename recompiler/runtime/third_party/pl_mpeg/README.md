# pl_mpeg (third-party)

The repository's first third-party source file. It is not derived from the game: it is a
public MPEG-1 decoder, used by `../../movie_plmpeg.c` to play the opening movie
(`MBOP.mpg`) in the native and the browser builds. See `../../../PROGRESS-movie.md`.

| | |
|---|---|
| File | `pl_mpeg.h`, with a three-line local patch (below, and `local.patch`) |
| Upstream | https://github.com/phoboslab/pl_mpeg |
| Commit | `c871f2be022ece7ef4f64230b4fb8e1fb9eb6023` (2025-12-30, "Fix corrupt slice check; close #64") |
| Taken | 2026-11-24, from `https://raw.githubusercontent.com/phoboslab/pl_mpeg/<commit>/pl_mpeg.h` |
| SHA-256 as downloaded | `3a8cb30c83c2a1147719c30fe0c8b93da2987aa43140077c575b39aaa75fc2c9` (141,424 bytes, 4,439 lines) |
| SHA-256 of this copy | `bf0703433114e6802f0278a935d3c02e3dd4ee36eb70d71d6ef54d854be29954` (upstream + `local.patch`) |
| Licence | MIT (`SPDX-License-Identifier: MIT` in the header); text in `LICENSE` |

Check the copy:

```bash
shasum -a 256 pl_mpeg.h
```

How it is built: `movie_plmpeg.c` includes `stdio.h`, `stdlib.h` and `string.h`, then defines
`PL_MPEG_IMPLEMENTATION` and `PLM_NO_STDIO` (no `fopen`: data comes through the HLE's file
layer, which reads OPFS in the browser) and includes this file. The header itself uses only
`stdint.h`, `string.h` and `stdlib.h` (it expects `size_t` to be declared by its includer);
its decoders call nothing but `memset`, `memcpy` and their own functions, and allocate with
`malloc`/`realloc`/`free` (the host heap, outside guest memory).

## Local patch: the MP2 (Layer II) sample scale

Upstream's Layer II decoder is off from ISO 11172-3 in two places, both in the output
level. `local.patch` (the exact diff against the upstream file) corrects them:

1. **Requantization** (`plm_audio_read_samples`): ISO 11172-3, Table 3-B.4 (`C * (s + D)`)
   comes to `(2 * code - (levels - 1)) / levels`. Upstream divides by `levels + 1`, so each
   subband is scaled by `levels / (levels + 1)`: 0.75 for 3-level subbands, 0.9 for 9, near 1
   for fine ones. The error depends on the bit allocation, and so on the signal.
2. **Output scale** (synthesis): the divisor is 65 * 2^24 where unity needs 64 * 2^24.

Measured on the opening movie's MP2 track (86.4 s, 160 kbit/s stereo), against ffmpeg 9.1
and macOS's AudioToolbox (`afconvert`), which agree with each other to 0.25 LSB:

| Decoder | Mean abs. difference from ffmpeg (16-bit samples) | Relative gain |
|---|---|---|
| upstream pl_mpeg | ~560 (about 1,000 in loud passages) | 0.87 to 0.95, varying |
| with fix 1 only | 96 | 0.9847, constant (= 64/65) |
| with both fixes (this copy) | 1.77 (max 50; 99.99 % of samples within 32) | 1.000 |

The video decoder is untouched; its pictures match ffmpeg's frames to within 1 level on
average (PSNR 46 to 50 dB; the difference is YCbCr to RGB rounding).
