"""The lifter's flag optimisations: fused conditions, the liveness pass, flags across
labels, branches and calls.

For every flag setter form found in mbr.exe (and a few more) and all 16 condition
codes:
  fused-live  setter; jcc   with all flags live afterwards (wrapper pushfd)
  fused-dead  setter; jcc   with no flags live afterwards (the setter computes nothing)
  setcc       setter; setcc  (both liveness variants)
  locals      setter; mov; jcc   (not adjacent: the consumer reads flag locals and the
              setter must keep exactly the flags the condition needs)
  label       setter; jcc a; setter2; a: jcc  (consumer at a join point)
plus: two consumers of one setter; inc/dec followed by conditions that mix their ZF
with an older CF; shifts by zero between a setter and its consumer; flags handed back
through `ret` to a caller that branches on them (cpu.flags); multi-word idioms
(add/adc, sub/sbb, shr/rcr, neg/sbb, cmp/sbb, cmp/adc).
"""
import struct

from lib.harness import Snippet, make_input, rand_val, OPS, ARITH, AF, FLAGS_IN

CCS = ['o', 'no', 'b', 'ae', 'e', 'ne', 'be', 'a', 's', 'ns', 'p', 'np', 'l', 'ge', 'le', 'g']
CC_READS = {'o': 0x800, 'no': 0x800, 'b': 1, 'ae': 1, 'e': 0x40, 'ne': 0x40, 'be': 0x41, 'a': 0x41, 's': 0x80,
            'ns': 0x80, 'p': 4, 'np': 4, 'l': 0x880, 'ge': 0x880, 'le': 0x8C0, 'g': 0x8C0}
M32 = 'dword ptr ds:[%#x]' % OPS
M16 = 'word ptr ds:[%#x]' % OPS
M8 = 'byte ptr ds:[%#x]' % OPS

# (form, asm, defined flags after it)
NOAF = ARITH & ~AF
SETTERS = [
    ('cmp r32,r32', 'cmp eax, ebx', ARITH), ('cmp r32,imm8to32', 'cmp eax, 1', ARITH),
    ('cmp r32,imm8to32 neg', 'cmp eax, -1', ARITH), ('cmp r32,imm32', 'cmp eax, 0x80000000', ARITH),
    ('cmp r32,imm32 b', 'cmp ecx, 0x7fffffff', ARITH), ('cmp r32,m32', 'cmp eax, %s' % M32, ARITH),
    ('cmp m32,r32', 'cmp %s, ebx' % M32, ARITH), ('cmp m32,imm8to32', 'cmp %s, 0' % M32, ARITH),
    ('cmp m32,imm32', 'cmp %s, 0x12345678' % M32, ARITH),
    ('cmp r16,r16', 'cmp ax, bx', ARITH), ('cmp r16,imm16', 'cmp ax, 0x8000', ARITH),
    ('cmp r16,imm8to16', 'cmp ax, -1', ARITH), ('cmp r16,m16', 'cmp ax, %s' % M16, ARITH),
    ('cmp m16,r16', 'cmp %s, bx' % M16, ARITH), ('cmp m16,imm16', 'cmp %s, 0x1234' % M16, ARITH),
    ('cmp m16,imm8to16', 'cmp %s, 1' % M16, ARITH),
    ('cmp r8,r8', 'cmp al, bl', ARITH), ('cmp r8,imm8', 'cmp al, 0x80', ARITH), ('cmp r8,m8', 'cmp al, %s' % M8, ARITH),
    ('cmp m8,r8', 'cmp %s, bl' % M8, ARITH), ('cmp m8,imm8', 'cmp %s, 0x7f' % M8, ARITH),
    ('cmp r8,r8h', 'cmp al, bh', ARITH), ('cmp r8h,r8', 'cmp ah, bl', ARITH), ('cmp r8h,m8', 'cmp ah, %s' % M8, ARITH),
    ('sub r32,r32', 'sub eax, ebx', ARITH), ('sub r32,imm8to32', 'sub eax, 1', ARITH),
    ('sub r32,imm32', 'sub eax, 0x80000000', ARITH), ('sub r32,m32', 'sub eax, %s' % M32, ARITH),
    ('sub r8,r8', 'sub al, bl', ARITH), ('sub r32,same', 'sub eax, eax', ARITH),
    ('test r32,same', 'test eax, eax', NOAF), ('test r32,r32', 'test eax, ebx', NOAF),
    ('test r32,imm32', 'test eax, 0x80000001', NOAF), ('test r16,same', 'test ax, ax', NOAF),
    ('test r16,imm16', 'test ax, 0x8001', NOAF), ('test r8,same', 'test al, al', NOAF),
    ('test r8,imm8', 'test al, 0x81', NOAF), ('test r8h,imm8', 'test ah, 0x41', NOAF),
    ('test r8h,same', 'test ah, ah', NOAF), ('test r8,r8', 'test al, bl', NOAF), ('test r8,r8h', 'test al, bh', NOAF),
    ('test r8h,r8', 'test ah, bl', NOAF),
    ('test m8,imm8', 'test %s, 0x80' % M8, NOAF), ('test m8,r8', 'test %s, bl' % M8, NOAF),
    ('test m16,imm16', 'test %s, 0x8000' % M16, NOAF), ('test m32,r32', 'test %s, ebx' % M32, NOAF),
    ('test m32,imm32', 'test %s, 0x80000000' % M32, NOAF),
    ('and r32,imm32', 'and eax, 0x80000003', NOAF), ('and r32,imm8to32', 'and eax, 6', NOAF),
    ('and r32,r32', 'and eax, ebx', NOAF), ('and r16,imm8to16', 'and ax, -4', NOAF), ('and r8,imm8', 'and al, 0x81', NOAF),
    ('and m32,imm8to32', 'and %s, 0x18' % M32, NOAF),
    ('or r32,same', 'or eax, eax', NOAF), ('or r32,r32', 'or eax, ebx', NOAF), ('or r32,m32', 'or eax, %s' % M32, NOAF),
    ('or r8,same', 'or al, al', NOAF), ('or r8h,same', 'or ah, ah', NOAF),
    ('xor r32,imm8to32', 'xor eax, 1', NOAF), ('xor r32,same', 'xor eax, eax', NOAF), ('xor r32,r32', 'xor eax, ebx', NOAF),
    ('add r32,r32', 'add eax, ebx', ARITH), ('add r32,same', 'add eax, eax', ARITH),
    ('add r32,imm32', 'add eax, 0x7fffffff', ARITH), ('add r32,imm8to32', 'add eax, -1', ARITH),
    ('add r32,m32', 'add eax, %s' % M32, ARITH), ('add m32,r32', 'add %s, ebx' % M32, ARITH),
    ('add r8,m8', 'add al, %s' % M8, ARITH), ('add r8,r8', 'add al, bl', ARITH),
    ('inc r32', 'inc eax', ARITH), ('inc r8', 'inc al', ARITH), ('inc m32', 'inc %s' % M32, ARITH),
    ('dec r32', 'dec eax', ARITH), ('dec r8', 'dec al', ARITH), ('dec m32', 'dec %s' % M32, ARITH),
    ('dec m8', 'dec %s' % M8, ARITH), ('dec r16', 'dec ax', ARITH),
    ('neg r32', 'neg eax', ARITH), ('neg r16', 'neg ax', ARITH), ('neg r8', 'neg al', ARITH),
    ('shl r32,1', 'shl eax, 1', ARITH & ~AF), ('shr r32,1', 'shr eax, 1', ARITH & ~AF),
    ('shr r32,imm8', 'shr eax, 3', ARITH & ~AF & ~0x800), ('sar r32,imm8', 'sar eax, 5', ARITH & ~AF & ~0x800),
    ('sbb r32,same', 'sbb eax, eax', ARITH), ('sbb r8,same', 'sbb al, al', ARITH), ('adc r32,imm8to32', 'adc eax, 0', ARITH),
    ('sahf', 'sahf', ARITH), ('popfd', 'push ebx\npopfd', ARITH),
]


def pair_regs(rng, inp):
    """eax/ebx (and the memory operand) equal, adjacent, or edge values often."""
    r = rng.random()
    a = rand_val(rng)
    if r < 0.25:
        b = a
    elif r < 0.45:
        b = (a + rng.choice((1, -1))) & 0xFFFFFFFF
    elif r < 0.55:
        b = a ^ 0x80000000
    else:
        b = rand_val(rng)
    if rng.random() < 0.3:     # make the low byte / word the interesting part
        k = rng.choice((0xFF, 0xFFFF))
        b = (a & ~k) | (b & k)
    inp.regs[0], inp.regs[3] = a, b
    m = b if rng.random() < 0.5 else a if rng.random() < 0.5 else rand_val(rng)
    inp.mem[0x10:0x14] = struct.pack('<I', m)
    if 'popfd' in inp.meta.get('setter', ''):
        inp.regs[3] = 0x202 | (b & ARITH)


def inputs(rng, n, setter=''):
    out = []
    for _ in range(n):
        inp = make_input(rng, 0x40, meta={'setter': setter})
        pair_regs(rng, inp)
        out.append(inp)
    return out


def jcc_body(setter, cc, mid=''):
    return [setter] + ([mid] if mid else []) + [
        'j%s {L}t' % cc, 'mov edi, 0x11111111', 'jmp {L}end', '{L}t:', 'mov edi, 0x22222222', '{L}end:']


def unwrapped(body):
    """No wrapper pushfd: no flag is live after the body."""
    return ['push dword ptr ds:[%#x]' % FLAGS_IN, 'popfd'] + body + ['ret']


def make(rng):
    S = []
    n = 24
    for form, asm, defined in SETTERS:
        k0 = len(S)
        for cc in CCS:
            if CC_READS[cc] & ~defined:
                continue        # the condition reads a flag this setter leaves undefined
            base = 'flags/%s -> %s' % (form, cc)
            S.append(Snippet(base + ' fused-live', 'flags', jcc_body(asm, cc), inputs(rng, n, asm)))
            S.append(Snippet(base + ' fused-dead', 'flags', unwrapped(jcc_body(asm, cc)), inputs(rng, n, asm), wrap=False))
            S.append(Snippet(base + ' setcc-live', 'flags', [asm, 'set%s dl' % cc], inputs(rng, n, asm)))
            S.append(Snippet(base + ' setcc-dead', 'flags', unwrapped([asm, 'set%s cl' % cc, 'set%s ch' % cc]),
                             inputs(rng, n, asm), wrap=False))
            S.append(Snippet(base + ' locals', 'flags', unwrapped(jcc_body(asm, cc, 'mov esi, edx')),
                             inputs(rng, n, asm), wrap=False))
            S.append(Snippet(base + ' label', 'flags', unwrapped([
                asm, 'je {L}a', 'cmp ecx, edx', '{L}a:', 'j%s {L}t' % cc, 'mov edi, 1', 'ret', '{L}t:', 'mov edi, 2']),
                inputs(rng, n, asm), wrap=False))
        for s in S[k0:]:
            for inp in s.inputs:
                inp.meta['defined'] = defined
    # two consumers of one setter (the second reads locals the fused first must keep)
    for form, asm, defined in SETTERS[:30]:
        for cc in CCS:
            if CC_READS[cc] & ~defined:
                continue
            S.append(Snippet('flags/%s -> je, %s' % (form, cc), 'flags', unwrapped(
                [asm, 'je {L}x', 'j%s {L}y' % cc, 'mov edi, 1', 'ret', '{L}x:', 'mov edi, 2', 'ret', '{L}y:', 'mov edi, 3']),
                inputs(rng, 16, asm), wrap=False))
    # inc/dec keep CF: conditions mixing the new ZF/SF/OF with an older CF
    for older in ('cmp eax, ebx', 'add eax, ebx', 'stc', 'clc', 'sub ecx, edx'):
        for upd in ('inc ecx', 'dec ecx', 'inc byte ptr ds:[%#x]' % OPS, 'dec dx'):
            for cc in ('b', 'ae', 'be', 'a', 'e', 'l', 'g'):
                S.append(Snippet('flags/%s; %s -> %s' % (older, upd, cc), 'flags',
                                 unwrapped([older] + jcc_body(upd, cc)), inputs(rng, 24), wrap=False))
                S.append(Snippet('flags/%s; %s -> set%s live' % (older, upd, cc), 'flags',
                                 [older, upd, 'set%s al' % cc], inputs(rng, 24)))
    # shifts and rotates by a zero count between a setter and its consumer
    for z in ('shl ecx, 0', 'shr ecx, 32', 'sar ecx, 64', 'rol ecx, 0', 'ror ecx, 32', 'rcl ecx, 0', 'rcr ecx, 32',
              'shl ecx, cl', 'shrd edx, esi, 0', 'shld edx, esi, cl', 'rcl cl, 9', 'rcr cx, 17', 'rol cl, 8'):
        for cc in ('b', 'e', 'l', 'be', 's', 'o', 'p'):
            if cc == 'o' and z.startswith('rol cl'):
                continue        # rol by 8: masked count 8 != 1, OF undefined
            def zcl(rng, n=24):
                ins = inputs(rng, n)
                for inp in ins:
                    inp.regs[1] &= 0xFFFFFF00 if 'cl' in z.split(',')[-1] else 0xFFFFFFFF
                    if z.startswith(('rcl cl', 'rol cl')):
                        inp.regs[1] = (inp.regs[1] & 0xFFFFFF00) | 0x5A
                return ins
            S.append(Snippet('flags/cmp; %s -> %s' % (z, cc), 'flags',
                             unwrapped(['cmp eax, ebx', z] + jcc_body('nop', cc)), zcl(rng), wrap=False))
            S.append(Snippet('flags/add; %s -> set%s live' % (z, cc), 'flags',
                             ['add eax, ebx', z, 'set%s dl' % cc], zcl(rng)))
    # flags handed back through ret (the 0x46bc95 pattern) and through a tail call
    for form, asm, defined in SETTERS[:40:3]:
        for cc in CCS:
            if CC_READS[cc] & ~defined:
                continue
            S.append(Snippet('flags/call f; %s -> j%s (f: %s; ret)' % ('', cc, form), 'flags', unwrapped(
                ['call {L}f', 'j%s {L}t' % cc, 'mov edi, 1', 'ret', '{L}t:', 'mov edi, 2']),
                inputs(rng, 16), wrap=False, tail='{L}f:\n%s\nret' % asm))
    for cc in ('e', 'ne', 'l', 'b', 'a'):
        S.append(Snippet('flags/call f -> j%s (f: cmp; je g (tail call); g: test; ret 4)' % cc, 'flags', unwrapped(
            ['push ecx', 'call {L}g', 'push ecx', 'call {L}f', 'j%s {L}t' % cc, 'mov edi, 1', 'ret', '{L}t:', 'mov edi, 2']),
            inputs(rng, 24), wrap=False,
            tail='{L}g:\ntest eax, ebx\nret 4\n.balign 16, 0xcc\n{L}f:\ncmp eax, 3\nje {L}g\nmov esi, eax\ncmp eax, ebx\nret 4'))
        S.append(Snippet('flags/call f -> set%s live (f: dec; ret)' % cc, 'flags',
                         ['call {L}f', 'set%s al' % cc], inputs(rng, 24), tail='{L}f:\nsub eax, ebx\nret'))
    # a loop counter set long before its branch, with x87 code in between (the shape of the
    # game's vertex loops: dec/cmp, then dozens of fld/fadd/fstp, then jne/jg)
    x87blk = ['fld dword ptr ds:[%#x]' % OPS, 'fld st(0)', 'fadd st, st(1)', 'fstp dword ptr ds:[%#x]' % (OPS + 4),
              'fld dword ptr ds:[%#x]' % (OPS + 8), 'fxch', 'fsub st, st(1)', 'fmul dword ptr ds:[%#x]' % (OPS + 12),
              'fstp dword ptr ds:[%#x]' % (OPS + 16), 'fstp st(0)'] * 5
    for setter, cc in (('dec ecx', 'ne'), ('cmp ecx, 3', 'g'), ('sub ecx, 1', 'ne'), ('cmp ecx, 2', 'ge')):
        body = ['and ecx, 7', 'add ecx, 2', 'fninit', '{L}l:', setter if setter.startswith('dec') or setter.startswith('sub')
                else 'dec ecx', setter if setter.startswith('cmp') else 'nop'] + x87blk + ['j%s {L}l' % cc, 'fninit']
        ins = inputs(rng, 24)
        for inp in ins:
            inp.mem[0x10:0x20] = struct.pack('<4f', 1.5, -2.25, 0.5, 3.0)
        S.append(Snippet('flags/%s; 50 x87 instructions; j%s (loop)' % (setter, cc), 'flags', body, ins))
    # multi-word idioms
    idioms = [
        ('add/adc 64', 'add eax, ecx\nadc edx, ebx'), ('sub/sbb 64', 'sub eax, ecx\nsbb edx, ebx'),
        ('shr/rcr 64', 'shr edx, 1\nrcr eax, 1'), ('sar/rcr 64', 'sar edx, 1\nrcr eax, 1'),
        ('shl/rcl 64', 'shl eax, 1\nrcl edx, 1'), ('neg/sbb', 'neg eax\nsbb eax, eax'),
        ('neg/adc 64 negate', 'neg edx\nneg eax\nsbb edx, 0'), ('cmp/sbb', 'cmp eax, 1\nsbb eax, eax'),
        ('cmp/adc', 'cmp eax, ebx\nadc ecx, 0'), ('sub/sbb same', 'sub eax, ebx\nsbb ecx, ecx'),
        ('test/setne', 'xor ecx, ecx\ntest eax, eax\nsetne cl'), ('cmp/setl movzx', 'cmp eax, ebx\nsetl cl\nmovzx ecx, cl'),
        ('cmc chain', 'cmp eax, ebx\ncmc\nadc ecx, edx'), ('stc/rcr', 'stc\nrcr eax, 1'),
        ('adc chain 3', 'add eax, eax\nadc ebx, ebx\nadc ecx, ecx\nadc edx, edx'),
        ('sbb borrow loop', 'sub al, bl\nsbb ah, bh\nsbb cl, ch\nsbb dl, dh'),
        ('lahf after cmp', 'cmp eax, ebx\nlahf'), ('sahf then adc', 'sahf\nadc ecx, edx'),
        ('dec loop', 'and ecx, 7\ninc ecx\nxor eax, eax\n{L}l:\nadd eax, ecx\ndec ecx\njnz {L}l'),
        ('loop with jcc on carry', 'and ecx, 15\ninc ecx\n{L}l:\nadd eax, ebx\njc {L}c\ndec ecx\njnz {L}l\njmp {L}e\n{L}c:\nmov esi, ecx\n{L}e:'),
    ]
    for name, asm in idioms:
        S.append(Snippet('flags/idiom %s' % name, 'flags', asm, inputs(rng, 64)))
        S.append(Snippet('flags/idiom %s dead' % name, 'flags', unwrapped(asm.split('\n')), inputs(rng, 64), wrap=False))
    return S
