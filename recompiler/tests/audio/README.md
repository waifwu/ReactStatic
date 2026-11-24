# Sound: checks against real x86

`mp3_oracle.c` runs the game's own BGM code (the MP3 decoder at `0x45f5d0`–`0x468199`, the
set-up `FUN_0041a1a0` and the refill `FUN_0041ada0`) on real x86: a 32-bit Windows program
built with mingw-w64 and run under Wine, which executes x86 through Rosetta 2, like the lifter
tests' oracle (`../README.md`). It is linked at image base `0x400000` with a section that
covers `0x401000`–`0xA63000`, because Wine maps its own files into that range before `main`
runs; the game's sections are copied in there.

```bash
tests/audio/check_mp3.sh
```

compares, byte for byte, the PCM the lifted game writes into its BGM buffer (a native run with
`MBR_SOUND_STREAM_DUMP`) with what the same code writes on x86 from a pristine image. On
2026-11-24 it printed `compared 10616832 bytes (36 halves, 60.2 s of audio): IDENTICAL` (about
25 s). The same comparison made by hand over a longer run was identical over 70 refills
(20.6 MB, 117 s). Modes of the oracle:

| | |
|---|---|
| `init EXE OUT` | the decoder's table set-up `FUN_0045f5d0` on a pristine image; writes `.data`+`.bss` |
| `stream EXE ARCHIVE OFFSET SIZE N OUT` | the BGM set-up and `2 + N` refills, as the streamer thread makes them |
| `refill SNAPSHOT OUT` | one refill from a runtime snapshot (`MBR_SOUND_DEBUG_SNAPSHOT`, `hle_dsound.c`) |

The executable, the snapshots and every output are derived from the user's `mbr.exe` and stay
in `out/`.
