#!/bin/bash
# The lifted BGM path against the game's own code on real x86 (PROGRESS-audio.md, "MP3 decoder").
#
#   tests/audio/check_mp3.sh            (from recompiler/, after make build)
#
# 1. A native run to character select with sound on and MBR_SOUND_STREAM_DUMP: every byte the
#    game unlocks in its BGM buffer once the stream has started (track 99.MP3 of 10.p).
# 2. tests/audio/mp3_oracle.c, built with mingw-w64 and run under Wine (Rosetta 2): a pristine
#    image of mbr.exe, the game's own BGM set-up FUN_0041a1a0 and refills FUN_0041ada0 for the
#    same entry, with real Win32 calls and stand-in DirectSound objects.
# 3. The two byte streams compared. The oracle's stream begins with the clear and the first
#    two halves, which the dump (it starts at SetNotificationPositions) does not hold.
#
# Needs i686-w64-mingw32-gcc and wine64 like the lifter tests (tests/README.md), and the same
# throwaway Wine prefix. Everything it writes is derived from the game and stays in out/.
set -eu
cd "$(dirname "$0")/../.."
GAME=${GAME_DIR:-$(ls -d ../port-work/prefix/drive_c/Games/MeltyBloodReACT ../../../../port-work/prefix/drive_c/Games/MeltyBloodReACT 2>/dev/null | head -1)}
[ -f "$GAME/mbr.exe" ] || { echo "game folder not found: set GAME_DIR"; exit 2; }
G=$(cd "$GAME" && pwd)
D=out/mp3check
rm -rf $D; mkdir -p $D
HALF=294912
ENTRY_OFF=0x04a55352 ENTRY_SIZE=1044897   # 10.p 99.MP3 (the .p table, plan Appendix B)

{ head -8 ../port-work/scripts/vs_com_record5.txt; echo '+0 waitfor 0x7cae0c 0 600'; echo '+3600 exit'; } > $D/script.txt
env MBR_GAME_DIR="$G" MBR_DRIVE_C="$G/../.." MBR_OVERLAY=$D/overlay MBR_LOG=$D/hle.log MBR_OUT=$D/frames MBR_HEADLESS=1 \
    MBR_EPOCH=1795000000 MBR_SOUND=1 MBR_SOUND_STREAM_DUMP=$D/lifted.raw MBR_INPUT=$D/script.txt out/mbr_native > $D/stderr.txt 2>&1
grep -q "view of .\\\\10.p: offset 04a50000, 1066227 bytes" $D/hle.log || { echo "the run did not map 99.MP3 first"; exit 1; }
N=$(( $(wc -c < $D/lifted.raw) / HALF ))
echo "lifted: $N refills"

i686-w64-mingw32-gcc -O2 -std=gnu11 -Wall -o out/mp3_oracle.exe tests/audio/mp3_oracle.c -static -Wl,--image-base=0x400000 \
    -Wl,--section-start=.gm=0x401000 -Wl,--section-start=.text=0xA70000 -Wl,--section-start=.gh=0x01000000 \
    -Wl,--section-start=.ga=0x28000000 -Wl,--disable-dynamicbase -Wl,--disable-reloc-section -s
z() { echo "Z:$1" | tr '/' '\\'; }
W=${MBR_TEST_WINEPREFIX:-$(python3 -c "import tempfile,os;print(os.path.join(tempfile.gettempdir(),'mbr-lifter-tests-wineprefix'))")}
WINEPREFIX="$W" WINEDEBUG=-all ${WINE:-wine64} out/mp3_oracle.exe stream "$(z "$G/mbr.exe")" "$(z "$G/10.p")" $ENTRY_OFF $ENTRY_SIZE $N \
    "$(z "$(pwd)/$D/oracle.raw")" 2>&1 | sed 's/^/oracle: /'
python3 - "$D" $HALF <<'PY'
import sys
d, half = sys.argv[1], int(sys.argv[2])
a = open(d + '/lifted.raw', 'rb').read()
b = open(d + '/oracle.raw', 'rb').read()[4 * half:]
n = min(len(a), len(b))
diff = sum(1 for i in range(0, n, 4096) if a[i:i + 4096] != b[i:i + 4096])
print('compared %d bytes (%d halves, %.1f s of audio): %s' % (n, n // half, n / 4 / 44100, 'IDENTICAL' if diff == 0 and n > 0 else '%d of %d 4 KiB blocks differ' % (diff, (n + 4095) // 4096)))
sys.exit(0 if diff == 0 and n > 0 else 1)
PY
