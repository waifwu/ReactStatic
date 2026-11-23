"""String instructions: movs/stos/lods/scas/cmps at every size, with no prefix, rep,
repe and repne, with the direction flag clear and set, counts from 0 up, and
overlapping source/destination ranges (including overlaps that are not a multiple of
the element size).

The buffers are the 1 KB at STR (DATA+0x200). Buffer bytes come from a small alphabet
so that scas/cmps find matches and mismatches at varied positions.
"""
import struct

from lib.harness import Snippet, make_input, STR, DATA, DF, ARITH

BUF = 0x400
MEMSZ = 0x600


def str_inputs(rng, n, step, df_mode, rep, overlap=False, alpha=3):
    out = []
    for _ in range(n):
        df = df_mode if df_mode in (0, 1) else rng.random() < 0.5
        inp = make_input(rng, MEMSZ)
        inp.mem[0:4] = struct.pack('<I', (0x202 | (rng.getrandbits(12) & ARITH)) | (DF if df else 0))
        for i in range(0x200, 0x600):
            inp.mem[i] = rng.randrange(alpha) if alpha else rng.getrandbits(8)
        cnt = rng.choice([0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 31, 64, rng.randrange(0, 100)]) if rep else 1
        span = cnt * step
        lo, hi = STR + 8, STR + BUF - 8 - step
        if df:
            s = rng.randrange(lo + span, hi + 1)
            d = rng.randrange(lo + span, hi + 1)
        else:
            s = rng.randrange(lo, hi - span + 1)
            d = rng.randrange(lo, hi - span + 1)
        if overlap:
            k = rng.randrange(-9, 10)
            d = min(max(s + k, lo + (span if df else 0)), hi - (0 if df else span))
        inp.regs[1] = cnt if rep else rng.getrandbits(32)
        inp.regs[6] = s
        inp.regs[7] = d
        a = rng.getrandbits(32)
        inp.regs[0] = (a & ~0xFF) | rng.randrange(alpha if alpha else 256)
        if step >= 2 and alpha:
            inp.regs[0] = (a & 0xFFFF0000) | rng.randrange(alpha) | (rng.randrange(alpha) << 8)
        if step == 4 and alpha:
            inp.regs[0] = sum(rng.randrange(alpha) << (8 * i) for i in range(4))
        inp.meta['show'] = 'DF=%d ecx=%d esi=+%#x edi=+%#x' % (df, inp.regs[1], s - DATA, d - DATA)
        out.append(inp)
    return out


def make(rng):
    S = []
    sizes = [('b', 1), ('w', 2), ('d', 4)]
    for sfx, step in sizes:
        for df in (0, 1):
            dn = 'df%d' % df
            S.append(Snippet('str/movs%s %s' % (sfx, dn), 'str', 'movs%s' % sfx, str_inputs(rng, 30, step, df, False), MEMSZ))
            S.append(Snippet('str/rep movs%s %s' % (sfx, dn), 'str', 'rep movs%s' % sfx,
                             str_inputs(rng, 60, step, df, True, alpha=0), MEMSZ))
            S.append(Snippet('str/rep movs%s %s overlap' % (sfx, dn), 'str', 'rep movs%s' % sfx,
                             str_inputs(rng, 120, step, df, True, overlap=True, alpha=0), MEMSZ))
            S.append(Snippet('str/stos%s %s' % (sfx, dn), 'str', 'stos%s' % sfx, str_inputs(rng, 30, step, df, False), MEMSZ))
            S.append(Snippet('str/rep stos%s %s' % (sfx, dn), 'str', 'rep stos%s' % sfx,
                             str_inputs(rng, 60, step, df, True, alpha=0), MEMSZ))
            S.append(Snippet('str/lods%s %s' % (sfx, dn), 'str', 'lods%s' % sfx, str_inputs(rng, 30, step, df, False), MEMSZ))
            for pre in ('', 'repe ', 'repne '):
                for op in ('scas', 'cmps'):
                    rep = bool(pre)
                    S.append(Snippet('str/%s%s%s %s' % (pre, op, sfx, dn), 'str', '%s%s%s' % (pre, op, sfx),
                                     str_inputs(rng, 80 if rep else 40, step, df, rep), MEMSZ))
                    if rep:
                        S.append(Snippet('str/%s%s%s %s -> jne' % (pre, op, sfx, dn), 'str',
                                         ['push dword ptr ds:[%#x]' % (DATA), 'popfd', '%s%s%s' % (pre, op, sfx),
                                          'jne {L}t', 'mov edx, 1', 'ret', '{L}t:', 'mov edx, 2', 'ret'],
                                         str_inputs(rng, 60, step, df, rep), MEMSZ, wrap=False))
    # MSVC-style strlen / memcpy / memset shapes
    S.append(Snippet('str/strlen idiom', 'str', ['xor eax, eax', 'or ecx, -1', 'repne scasb', 'not ecx', 'dec ecx'],
                     str_inputs(rng, 60, 1, 0, True), MEMSZ))
    S.append(Snippet('str/memcpy idiom', 'str', ['mov edx, ecx', 'shr ecx, 2', 'rep movsd', 'mov ecx, edx', 'and ecx, 3',
                                               'rep movsb'], str_inputs(rng, 80, 1, 0, True, alpha=0), MEMSZ))
    S.append(Snippet('str/memmove backwards idiom', 'str',
                     ['lea esi, [esi+ecx-4]', 'lea edi, [edi+ecx-4]', 'std', 'shr ecx, 2', 'rep movsd', 'cld'],
                     str_inputs(rng, 80, 1, 0, True, overlap=True, alpha=0), MEMSZ))
    S.append(Snippet('str/memset idiom', 'str', ['movzx eax, al', 'imul eax, eax, 0x01010101', 'mov edx, ecx', 'shr ecx, 2',
                                               'rep stosd', 'mov ecx, edx', 'and ecx, 3', 'rep stosb'],
                     str_inputs(rng, 80, 1, 0, True), MEMSZ))
    S.append(Snippet('str/memcmp idiom', 'str', ['xor eax, eax', 'repe cmpsb', 'je {L}z', 'sbb eax, eax', 'or eax, 1', '{L}z:'],
                     str_inputs(rng, 80, 1, 0, True), MEMSZ))
    return S
