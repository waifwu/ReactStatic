#!/usr/bin/env python3
"""Checks a sound capture (MBR_SOUND_CAPTURE) and its sound.log (MBR_SOUND_LOG=1).

    .venv/bin/python tools/sound_check.py RUN_DIR [--game DIR] [--base-game DIR] [--bgm]

RUN_DIR is a run folder as tools/webrun.mjs or the runs in PROGRESS-audio.md make them:
capture.wav, hle.log and frames/sound.log (or sound.log next to capture.wav).

1. Requests: every frame's sound-request table (the 'request' lines) against the plays that
   follow in the same frame. An effect whose buffer is loaded must start in the frame that
   requests it, at that frame's first sample; nothing may start unrequested.
2. Levels: peak, samples at the rails (clipped), and how loud the mix is.
3. BGM (--bgm): each BGM buffer's MP3 entry is found from the 'view of' lines in hle.log and
   the archives' tables, extracted and decoded with macOS's afconvert into RUN_DIR/bgm/ (the
   decode is derived from the game: it stays in out/). The capture is then followed sample
   by sample where no effect plays: capture = (game PCM * BGM gain) >> 16, and the game's
   decoder outputs Apple's decode with the opposite sign, 529 samples later (within +-1).
   Every place where the capture stops following the decode is located to the sample and
   explained as a loop jump, or reported as a gap or repeat.

numpy is needed (make venv; pip install numpy). Nothing it writes may be committed."""
import argparse
import os
import re
import struct
import subprocess
import sys
import wave

import numpy as np

SR = 44100
K = 0xE3DF59AC
BGM_WHERE = '00696090'
QUIET = {'00696090', '006962f8', '006960d0'}  # BGM, the silent keep-alive buffer, the primary
SE_TABLE = 0x006962fc                          # buffer pointer of effect slot s at SE_TABLE + 4 * s


def gain_table():
    """hle_dsound.c gain_init(), the same IEEE arithmetic"""
    g, step, t = 1.0, float.fromhex('0x1.ff692f4303d67p-1'), []
    for v in range(10001):
        t.append(int(g * 65536.0 + 0.5))
        g *= step
    t[10000] = 0
    return t


GAIN = gain_table()


def list_p(path):
    with open(path, 'rb') as f:
        hdr = f.read(8)
        count = struct.unpack_from('<I', hdr, 4)[0] ^ K
        tbl = bytearray(f.read(count * 0x44))
    for i in range(count):
        e = tbl[i * 0x44:(i + 1) * 0x44]
        name = bytes(b ^ ((i * j * 3 + 0x3D) & 0xFF) for j, b in enumerate(e[:0x3B])).split(b'\0')[0]
        yield name.decode('cp932', 'replace'), struct.unpack_from('<I', e, 0x3C)[0], struct.unpack_from('<I', e, 0x40)[0] ^ K


def read_log(path):
    ev = []
    for line in open(path):
        if line.startswith('#'):
            continue
        f = line.split()
        ev.append((int(f[0]), int(f[1]), f[2], f[3:]))
    return ev


def check_requests(ev):
    print('== requests and plays')
    created = {}   # where -> loaded
    created_at = {}  # where -> frame of its latest creation
    n_direct = 0
    req = {}       # frame -> set of slots
    req_sample = {}  # frame -> sample of the frame boundary the requests were read at
    plays = {}     # frame -> list of (sample, where)
    for frame, sample, kind, rest in ev:
        if kind == 'create':
            created[rest[1]] = True
            created_at[rest[1]] = frame
        elif kind == 'release':
            created.pop(rest[1], None)
        elif kind == 'request':
            req[frame] = set(int(x) for x in rest)
            req_sample[frame] = sample
        elif kind == 'play' and rest[1] not in QUIET:
            plays.setdefault(frame, []).append((sample, rest[1]))
    frames = sorted(set(req) | set(plays))
    n_req = n_play = bad_unrequested = bad_missing = bad_sample = 0
    first_sample = {}
    for frame, sample, kind, rest in ev:
        first_sample.setdefault(frame, sample)
    for fr in frames:
        slots = req.get(fr, set())
        n_req += len(slots)
        got = {}
        for sample, where in plays.get(fr, []):
            slot = (int(where, 16) - SE_TABLE) // 4
            got[slot] = sample
        n_play += len(got)
        for s in got:
            if s not in slots:
                if created_at.get('%08x' % (SE_TABLE + 4 * s)) == fr:
                    n_direct += 1  # loaded and started at once (FUN_00453b50), not through the table
                    continue
                bad_unrequested += 1
                print('  frame %d: slot %d played without a request' % (fr, s))
        for s in slots:
            where = '%08x' % (SE_TABLE + 4 * s)
            if s not in got and where in created:
                bad_missing += 1
                print('  frame %d: slot %d requested and loaded but not played' % (fr, s))
        samples = set(got.values())
        if len(samples) > 1 or (samples and fr in req_sample and samples != {req_sample[fr]}):
            bad_sample += 1
            print('  frame %d: plays start at samples %s, the frame boundary is at %s' % (fr, sorted(samples), req_sample.get(fr)))
    print('  %d requests in %d frames, %d effect plays (%d loaded and played directly); unrequested %d, missing %d, plays not at the frame boundary %d'
          % (n_req, len(req), n_play, n_direct, bad_unrequested, bad_missing, bad_sample))
    return bad_unrequested + bad_missing + bad_sample == 0


def load_capture(path):
    w = wave.open(path)
    if w.getnchannels() != 2 or w.getsampwidth() != 2 or w.getframerate() != SR:
        raise SystemExit('%s: not 44.1 kHz stereo 16-bit' % path)
    n = w.getnframes()
    w.close()
    return np.memmap(path, dtype='<i2', mode='r', offset=44, shape=(n, 2))


def check_levels(cap):
    print('== levels')
    peak = 0
    rails = 0
    sq = 0.0
    for i in range(0, len(cap), 1 << 22):
        x = np.asarray(cap[i:i + (1 << 22)]).astype(np.int32)
        peak = max(peak, int(np.abs(x).max()))
        rails += int(np.count_nonzero((x == 32767) | (x == -32768)))
        sq += float((x.astype(np.float64) ** 2).sum())
    rms = (sq / max(1, cap.size)) ** 0.5
    print('  %d frames (%.1f s); peak %d; samples at the rails %d (%.5f %%); RMS %.0f (%.1f dBFS)'
          % (len(cap), len(cap) / SR, peak, rails, 100.0 * rails / max(1, cap.size), rms,
             20 * np.log10(max(rms, 1e-9) / 32768.0)))


def bgm_segments(ev, end):
    """BGM buffers in creation order: [(create_index, [(c0, c1, gain)...])], c in capture samples"""
    segs = []
    cur = None
    playing_since = None
    vol = 0
    for frame, sample, kind, rest in ev:
        if len(rest) < 2 or rest[1] != BGM_WHERE:
            continue
        if kind == 'create':
            if cur is not None and playing_since is not None:
                cur[1].append((playing_since, sample, GAIN[-vol]))
            cur = (len(segs), [])
            segs.append(cur)
            playing_since = None
            vol = 0
        elif cur is None:
            continue
        elif kind == 'play':
            if playing_since is None:
                playing_since = sample
        elif kind == 'volume':
            if playing_since is not None and sample > playing_since:
                cur[1].append((playing_since, sample, GAIN[-vol]))
                playing_since = sample
            vol = int(rest[2])
        elif kind in ('stop', 'release', 'end'):
            if playing_since is not None:
                cur[1].append((playing_since, sample, GAIN[-vol]))
            playing_since = None
    if cur is not None and playing_since is not None:
        cur[1].append((playing_since, end, GAIN[-vol]))
    return segs


def se_mask(ev, n):
    """capture samples where an effect (not BGM, not the silent buffers) plays"""
    m = np.zeros(n, dtype=bool)
    start = {}
    for frame, sample, kind, rest in ev:
        if len(rest) < 2 or rest[1] in QUIET or kind not in ('play', 'stop', 'end', 'release'):
            continue
        w = rest[1]
        if kind == 'play':
            start[w] = sample
        elif w in start:
            m[start.pop(w):min(sample + 2, n)] = True
    for w, s in start.items():
        m[s:] = True
    return m


def views(hle_log):
    out = []
    for line in open(hle_log, errors='replace'):
        m = re.search(r'view of (.+): offset ([0-9a-f]+), (\d+) bytes', line)
        if m:
            out.append((m.group(1), int(m.group(2), 16), int(m.group(3))))
    return out


def host_archive(guest, game, base):
    g = guest.replace('\\', '/')
    name = g.split('/')[-1]
    for d in (game, base):
        if d and os.path.exists(os.path.join(d, name)):
            return os.path.join(d, name)
    raise SystemExit('archive %s not found (use --game / --base-game)' % guest)


def decode_entry(rundir, archive, off, size, name):
    d = os.path.join(rundir, 'bgm')
    os.makedirs(d, exist_ok=True)
    stem = os.path.join(d, '%s_%s' % (os.path.basename(archive).replace('.', '_'), name.replace('.', '_')))
    if not os.path.exists(stem + '.wav'):
        with open(archive, 'rb') as f:
            f.seek(off)
            data = f.read(size)
        open(stem + '.mp3', 'wb').write(data)
        subprocess.run(['afconvert', '-f', 'WAVE', '-d', 'LEI16@44100', stem + '.mp3', stem + '.wav'], check=True)
    w = wave.open(stem + '.wav')
    x = np.frombuffer(w.readframes(w.getnframes()), dtype='<i2').reshape(-1, 2).astype(np.int64)
    return x


DELAY = 529     # the game's decode = -(Apple's decode) delayed by this many samples
TOL = 6         # LSB: decoders agree within +-1 (+-8 at worst), then the gain


def locate(cap, src, c, gain, n=4096):
    """source index s such that cap[c:c+n] follows -src[s:s+n] * gain, by FFT correlation"""
    a = np.asarray(cap[c:c + n, 0]).astype(np.float64)
    r = -src[:, 0].astype(np.float64) * gain / 65536.0
    N = 1 << int(np.ceil(np.log2(len(r) + n)))
    cc = np.fft.irfft(np.fft.rfft(r, N) * np.conj(np.fft.rfft(a, N)), N)[:len(r) - n]
    e2 = np.concatenate([[0.0], np.cumsum(r ** 2)])
    e = np.sqrt(e2[n:n + len(cc)] - e2[:len(cc)]) + 1e-9
    nc = cc / e / (np.sqrt((a ** 2).sum()) + 1e-9)
    k = int(np.argmax(nc))
    return k, float(nc[k])


def silent_run(cap, mask, c, c1):
    """length of the silent stretch of the capture from c (effects masked out), 0 if not silent"""
    n = min(c1 - c, 1 << 20)
    x = np.abs(np.asarray(cap[c:c + n]).astype(np.int64)).max(axis=1)
    loud = np.nonzero((x > TOL) & ~mask[c:c + n])[0]
    return int(loud[0]) if len(loud) else n


def follow(cap, src, mask, c0, c1, gain):
    """walk capture [c0, c1) against the decode; returns (pieces, verified, skipped, max_err).
    Pieces: ('jump', c, s_from, s_to, corr), ('silence', c, length, s), ('mismatch', c, s, err)"""
    srcp = np.concatenate([np.zeros((DELAY, 2), dtype=np.int64), src])  # the game's own timing
    pieces = []
    verified = skipped = 0
    max_err = 0
    c = c0
    s = 0  # a freshly loaded track starts at the beginning of the decode
    while c < c1:
        if s >= len(srcp) or (pieces and pieces[-1][0] == 'silence' and pieces[-1][1] + pieces[-1][2] == c):
            if s >= len(srcp):
                q = silent_run(cap, mask, c, c1)
                if q >= min(1024, c1 - c):
                    pieces.append(('silence', c, q, s))
                    c += q
                    continue
            k, v = locate(cap, srcp, c, gain)
            pieces.append(('jump', c, s, k, v))
            s = k
            if v < 0.5:  # nothing in the track matches: give up on this span
                break
            continue
        n = min(c1 - c, len(srcp) - s)
        x = np.asarray(cap[c:c + n]).astype(np.int64)
        pred = (-srcp[s:s + n] * gain) >> 16
        err = np.abs(x - pred).max(axis=1)
        ok = (err <= TOL) | mask[c:c + n]
        quiet = np.abs(srcp[s:s + n]).max(axis=1) < 64
        bad = np.nonzero(~ok & ~quiet)[0]
        upto = n if len(bad) == 0 else int(bad[0])
        good = ~mask[c:c + upto] & ~quiet[:upto]
        verified += int(np.count_nonzero(good))
        skipped += upto - int(np.count_nonzero(good))
        if upto and np.any(good):
            max_err = max(max_err, int(err[:upto][good].max()))
        c += upto
        s += upto
        if len(bad) == 0:
            continue
        q = silent_run(cap, mask, c, c1)
        if q >= 1024:  # the capture goes silent where the decode does not
            pieces.append(('silence', c, q, s))
            c += q
            continue
        k, v = locate(cap, srcp, c, gain)
        if k == s:  # the correlation insists on the same place: a level or polarity problem, not a jump
            pieces.append(('mismatch', c, s, int(err[upto])))
            c += 4096
            s += 4096
            continue
        pieces.append(('jump', c, s, k, v))
        s = k
    return pieces, verified, skipped, max_err


def check_bgm(rundir, cap, ev, game, base):
    print('== BGM')
    hle = os.path.join(rundir, 'hle.log')
    vs = views(hle)
    segs = bgm_segments(ev, len(cap))
    mask = se_mask(ev, len(cap))
    tables = {}
    ok = True
    for (idx, spans), (guest, voff, vlen) in zip(segs, vs):
        arch = host_archive(guest, game, base)
        if arch not in tables:
            tables[arch] = list(list_p(arch))
        end = voff + vlen
        ent = [e for e in tables[arch] if e[1] + e[2] == end and e[1] >= voff]
        if not ent:
            print('  BGM %d: no entry of %s ends at %08x' % (idx, arch, end))
            ok = False
            continue
        name, off, size = ent[0]
        src = decode_entry(rundir, arch, off, size, name)
        tl = len(src) + DELAY
        print('  BGM %d: %s %s (%d bytes, %.2f s decoded + %d samples of decoder delay)' %
              (idx, os.path.basename(arch), name, size, len(src) / SR, DELAY))
        for c0, c1, gain in spans:
            if c1 <= c0:
                continue
            pieces, ver, skip, merr = follow(cap, src, mask, c0, c1, gain)
            print('    capture %.3f..%.3f s (gain %d/65536): verified %d samples, %d not checkable (effects, silence), max error %d LSB'
                  % (c0 / SR, c1 / SR, gain, ver, skip, merr))
            loops = []
            for p in pieces:
                if p[0] == 'jump':
                    _, c, s_from, s_to, v = p
                    if s_from >= tl and c1 - c <= 2 * 735 and any(q[0] == 'silence' and q[1] + q[2] == c for q in pieces):
                        # after a track that does not loop the game writes silence, lets two more
                        # notifications pass without a refill and stops on the third: what plays
                        # between that notification and the Stop is an older half of the buffer
                        print('      stale tail of %d samples (%.1f ms) before the Stop (the game\'s end-of-stream count; see PROGRESS-audio.md)'
                              % (c1 - c, (c1 - c) * 1000.0 / SR))
                        continue
                    if s_from >= tl - 1152 * 2 and s_to < 1152 * 4 + DELAY and v > 0.8:
                        loops.append((c, s_from, s_to))
                        continue
                    ok = False
                    print('      DISCONTINUITY at %.4f s (sample %d): source %d -> %d (correlation %.3f)' % (c / SR, c, s_from, s_to, v))
                elif p[0] == 'silence':
                    _, c, q, s_at = p
                    if s_at >= tl - 1152 * 2:
                        print('      end of track at %.4f s (source %d of %d), then %d samples of silence (%.3f s) until %s'
                              % (c / SR, s_at, tl, q, q / SR, 'the buffer stops' if c + q >= c1 else 'sound resumes'))
                    else:
                        ok = False
                        print('      GAP at %.4f s: %d samples of silence where the track plays (source %d)' % (c / SR, q, s_at))
                else:
                    ok = False
                    print('      mismatch at sample %d (source %d): error %d' % (p[1], p[2], p[3]))
            if loops:
                d = sorted(set(b - a for a, b in zip([x[0] for x in loops], [x[0] for x in loops][1:])))
                print('      %d loops, each from source %s to %s; loop period %s samples'
                      % (len(loops), sorted(set(x[1] for x in loops)), sorted(set(x[2] for x in loops)), d or '-'))
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rundir')
    ap.add_argument('--game', help='folder with the ReACT archives (10.p)')
    ap.add_argument('--base-game', help='folder with the base game archives (data00.p)')
    ap.add_argument('--bgm', action='store_true', help='check the BGM against afconvert decodes of the MP3 entries')
    a = ap.parse_args()
    d = a.rundir
    logp = os.path.join(d, 'frames', 'sound.log')
    if not os.path.exists(logp):
        logp = os.path.join(d, 'sound.log')
    ev = read_log(logp)
    ok = check_requests(ev)
    capp = os.path.join(d, 'capture.wav')
    if os.path.exists(capp):
        cap = load_capture(capp)
        check_levels(cap)
        if a.bgm:
            ok = check_bgm(d, cap, ev, a.game, a.base_game) and ok
    print('RESULT: %s' % ('PASS' if ok else 'FAIL'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
