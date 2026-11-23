"""Integer instructions, one instruction per snippet, every operand form at every size.

Each snippet is `popfd` (random input flags) / the instruction / `pushfd`, so all six
arithmetic flags are live and the lifter computes them through its general path.
Flags the SDM leaves undefined for the given inputs are not compared:
  and/or/xor/test: AF; mul/imul: SF ZF AF PF; div/idiv: all;
  shl/shr/sar: none if the masked count is 0, otherwise AF, OF unless the count is 1,
  CF of shl/shr when the count >= the operand size;
  rol/ror/rcl/rcr: OF unless the masked count is 1;
  shld/shrd: AF, OF unless the count is 1.
"""
import struct

from lib.harness import Snippet, make_input, rand_val, OPS, ARITH, AF, OF, CF, PF, ZF, SF, DATA

N = 40          # inputs per snippet
BIN = ['add', 'adc', 'sub', 'sbb', 'cmp', 'and', 'or', 'xor', 'test']
LOGIC = {'and', 'or', 'xor', 'test'}
M32 = 'dword ptr ds:[%#x]' % OPS
M16 = 'word ptr ds:[%#x]' % OPS
M8 = 'byte ptr ds:[%#x]' % OPS
M8B = 'byte ptr ds:[%#x]' % (OPS + 5)

IMM8 = [0, 1, 5, 0x7F, -1, -0x80]
IMM32 = [0x80, 0x7FFFFFFF, 0x80000000, 0xFFFF, 0x12345678, 0xFFFFFF00]
IMM16 = [0x80, 0x7FFF, 0x8000, 0xFFFF, 0x1234]


def ins_inputs(rng, n=N, meta_fn=None, regs_fn=None, mem_size=0x40):
    out = []
    for _ in range(n):
        inp = make_input(rng, mem_size)
        if regs_fn:
            regs_fn(rng, inp)
        if meta_fn:
            inp.meta.update(meta_fn(inp))
        out.append(inp)
    return out


def snip(name, body, rng, defined=ARITH, meta_fn=None, regs_fn=None, n=N):
    if meta_fn is None:
        meta_fn = (lambda inp: {'defined': defined})
    return Snippet(name, 'int', body, ins_inputs(rng, n, meta_fn, regs_fn))


def binop_forms(op):
    """(form name, asm) for every operand form of a two-operand ALU op."""
    f = []
    f += [('r32,r32', '%s eax, ebx' % op), ('r32,r32 b', '%s esi, edi' % op), ('r32,same', '%s ecx, ecx' % op)]
    f += [('r32,imm8to32 %d' % i, '%s ecx, %d' % (op, i)) for i in IMM8]
    f += [('r32,imm32 %#x' % i, '%s edx, %#x' % (op, i)) for i in IMM32]
    f += [('eax,imm32', '%s eax, 0x12345678' % op)]
    if op != 'test':
        f += [('r32,m32', '%s ecx, %s' % (op, M32))]
        f += [('m32,imm8to32 %d' % i, '%s %s, %d' % (op, M32, i)) for i in (1, -1, 0x7F)]
    f += [('m32,r32', '%s %s, ecx' % (op, M32))]
    f += [('m32,imm32', '%s %s, 0x80000000' % (op, M32))]
    f += [('r16,r16', '%s ax, bx' % op), ('r16,same', '%s cx, cx' % op)]
    f += [('r16,imm16 %#x' % i, '%s dx, %#x' % (op, i)) for i in IMM16]
    if op != 'test':
        f += [('r16,imm8to16 %d' % i, '%s dx, %d' % (op, i)) for i in (1, -1, 0x7F)]
        f += [('r16,m16', '%s cx, %s' % (op, M16)), ('m16,imm8to16', '%s %s, -2' % (op, M16))]
    f += [('m16,r16', '%s %s, si' % (op, M16)), ('m16,imm16', '%s %s, 0x8001' % (op, M16))]
    f += [('r8,r8', '%s al, bl' % op), ('r8,r8h', '%s cl, bh' % op), ('r8h,r8', '%s ah, dl' % op),
          ('r8h,r8h', '%s ch, dh' % op), ('r8,same', '%s bl, bl' % op), ('r8h,same', '%s dh, dh' % op)]
    f += [('r8,imm8 %d' % i, '%s cl, %d' % (op, i)) for i in (0, 1, 0x7F, -0x80, -1)]
    f += [('r8h,imm8', '%s bh, 0x41' % op), ('al,imm8', '%s al, 0x80' % op)]
    if op != 'test':
        f += [('r8,m8', '%s dl, %s' % (op, M8)), ('r8h,m8', '%s ch, %s' % (op, M8B))]
    f += [('m8,r8', '%s %s, al' % (op, M8)), ('m8,r8h', '%s %s, bh' % (op, M8B)), ('m8,imm8', '%s %s, 0x81' % (op, M8))]
    return f


def shift_defined(m, size, cnt):
    if cnt == 0:
        return ARITH
    d = ARITH & ~AF
    if cnt != 1:
        d &= ~OF
    if m in ('shl', 'sal', 'shr') and cnt >= size:
        d &= ~CF
    return d


def rot_defined(m, size, cnt):
    if cnt == 0:
        return ARITH
    return ARITH if cnt == 1 else ARITH & ~OF


def make(rng):
    S = []
    # ---- two-operand ALU
    for op in BIN:
        d = ARITH & ~AF if op in LOGIC else ARITH
        for form, asm in binop_forms(op):
            S.append(snip('int/%s %s' % (op, form), asm, rng, d))
    # ---- one-operand ALU
    for op in ('inc', 'dec', 'neg', 'not'):
        for form, asm in (('r32', '%s eax' % op), ('r32 b', '%s edi' % op), ('r16', '%s cx' % op), ('r8', '%s dl' % op),
                          ('r8h', '%s ah' % op), ('m32', '%s %s' % (op, M32)), ('m16', '%s %s' % (op, M16)),
                          ('m8', '%s %s' % (op, M8))):
            S.append(snip('int/%s %s' % (op, form), asm, rng))
    # ---- shifts and rotates
    targets = [('r32', 'eax', 32), ('r16', 'dx', 16), ('r8', 'bl', 8), ('r8h', 'ah', 8), ('m32', M32, 32),
               ('m16', M16, 16), ('m8', M8, 8)]
    for op in ('shl', 'sal', 'shr', 'sar', 'rol', 'ror', 'rcl', 'rcr'):
        dfn = rot_defined if op in ('rol', 'ror', 'rcl', 'rcr') else shift_defined
        for tname, t, size in targets:
            counts = range(0, 34) if tname == 'r32' else (0, 1, 2, 7, 8, 9, 15, 16, 17, 31, 32)
            for c in counts:
                asm = '%s %s, %d' % (op, t, c)
                S.append(snip('int/%s %s,%s' % (op, tname, '1' if c == 1 else 'imm8 %d' % c), asm, rng,
                              dfn(op, size, c & 31)))

            def cl_regs(rng, inp):
                c = rng.choice([0, 1, 2, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 255, rng.getrandbits(8)])
                inp.regs[1] = (inp.regs[1] & 0xFFFFFF00) | c

            S.append(snip('int/%s %s,cl' % (op, tname), '%s %s, cl' % (op, t), rng, n=80, regs_fn=cl_regs,
                          meta_fn=(lambda inp, op=op, size=size, dfn=dfn:
                                   {'defined': dfn(op, size, inp.regs[1] & 31)})))
    for op in ('shld', 'shrd'):
        for c in range(0, 33):
            S.append(snip('int/%s r32,r32,imm8 %d' % (op, c), '%s eax, ebx, %d' % (op, c), rng,
                          shift_defined('sh', 32, c & 31)))
        S.append(snip('int/%s m32,r32,imm8' % op, '%s %s, ebx, 7' % (op, M32), rng, shift_defined('sh', 32, 7)))

        def cl_regs(rng, inp):
            inp.regs[1] = (inp.regs[1] & 0xFFFFFF00) | rng.choice([0, 1, 2, 16, 31, 32, 33, rng.getrandbits(8)])

        S.append(snip('int/%s r32,r32,cl' % op, '%s esi, edi, cl' % op, rng, n=80, regs_fn=cl_regs,
                      meta_fn=lambda inp: {'defined': shift_defined('sh', 32, inp.regs[1] & 31)}))
    # ---- multiply
    MULD = CF | OF
    for op in ('mul', 'imul'):
        for form, asm in (('r32', '%s ebx' % op), ('m32', '%s %s' % (op, M32)), ('r16', '%s cx' % op),
                          ('m16', '%s %s' % (op, M16)), ('r8', '%s dl' % op), ('r8h', '%s bh' % op),
                          ('m8', '%s %s' % (op, M8)), ('r32 same', '%s eax' % op)):
            S.append(snip('int/%s %s' % (op, form), asm, rng, MULD))
    for form, asm in (('r32,r32', 'imul ecx, ebx'), ('r32,same', 'imul esi, esi'), ('r32,m32', 'imul edx, %s' % M32),
                      ('r16,r16', 'imul cx, bx'), ('r16,m16', 'imul dx, %s' % M16),
                      ('r32,same,imm8to32', 'imul eax, eax, 100'), ('r32,same,imm8to32 neg', 'imul eax, eax, -3'),
                      ('r32,same,imm32', 'imul ecx, ecx, 0x12345'), ('r32,r32,imm8to32', 'imul ecx, ebx, 7'),
                      ('r32,r32,imm32', 'imul ecx, ebx, -100000'), ('r32,m32,imm32', 'imul edi, %s, 0x10001' % M32),
                      ('r16,r16,imm16', 'imul dx, cx, 0x1234')):
        S.append(snip('int/imul %s' % form, asm, rng, MULD))
    # ---- divide (inputs mostly in range; the rest must trap on both sides)
    def div_regs(signed, size):
        def f(rng, inp):
            r = rng.random()
            dv = rand_val(rng)
            if size == 32:
                if r < 0.1:
                    dv = 0
                elif r < 0.8:
                    if signed:
                        q = rng.getrandbits(31) >> rng.randrange(31)
                        if rng.random() < 0.5:
                            inp.regs[0] = (-rng.getrandbits(31)) & 0xFFFFFFFF
                        inp.regs[2] = 0xFFFFFFFF if inp.regs[0] & 0x80000000 else 0
                    else:
                        inp.regs[2] = rng.getrandbits(32) % max(1, (dv & 0xFFFFFFFF))
                inp.regs[3] = dv
                inp.mem[0x10:0x14] = struct.pack('<I', dv & 0xFFFFFFFF)
            elif size == 16:
                d16 = dv & 0xFFFF
                if r < 0.1:
                    d16 = 0
                elif r < 0.8:
                    hi = (0xFFFF if (inp.regs[0] & 0x8000) else 0) if signed else rng.getrandbits(16) % max(1, d16)
                    inp.regs[2] = (inp.regs[2] & 0xFFFF0000) | hi
                inp.regs[1] = (inp.regs[1] & 0xFFFF0000) | d16
                inp.mem[0x10:0x12] = struct.pack('<H', d16)
            else:
                d8 = dv & 0xFF
                if r < 0.1:
                    d8 = 0
                elif r < 0.8:
                    if signed:
                        inp.regs[0] = (inp.regs[0] & 0xFFFF0000) | (((-(inp.regs[0] & 0x7F)) if rng.random() < 0.5 else (inp.regs[0] & 0x7F)) & 0xFFFF)
                    else:
                        inp.regs[0] = (inp.regs[0] & 0xFFFF00FF) | ((rng.getrandbits(8) % max(1, d8)) << 8)
                inp.regs[3] = (inp.regs[3] & 0xFFFFFF00) | d8
                inp.mem[0x10] = d8
        return f
    for op in ('div', 'idiv'):
        sg = op == 'idiv'
        for form, asm, size in (('r32', '%s ebx' % op, 32), ('m32', '%s %s' % (op, M32), 32), ('r16', '%s cx' % op, 16),
                                ('m16', '%s %s' % (op, M16), 16), ('r8', '%s bl' % op, 8), ('m8', '%s %s' % (op, M8), 8)):
            S.append(snip('int/%s %s' % (op, form), asm, rng, 0, regs_fn=div_regs(sg, size), n=80))
    # ---- data movement, conversions, flags instructions
    moves = [
        ('mov r32,r32', 'mov eax, ebx'), ('mov r32,m32', 'mov ecx, %s' % M32), ('mov m32,r32', 'mov %s, edx' % M32),
        ('mov r32,imm32', 'mov esi, 0x89abcdef'), ('mov m32,imm32', 'mov %s, 0x12345678' % M32),
        ('mov r32,same', 'mov edi, edi'), ('mov eax,moffs', 'mov eax, ds:[%#x]' % (OPS + 4)),
        ('mov moffs,eax', 'mov ds:[%#x], eax' % (OPS + 4)),
        ('mov r16,r16', 'mov ax, bx'), ('mov r16,m16', 'mov cx, %s' % M16), ('mov m16,r16', 'mov %s, dx' % M16),
        ('mov m16,imm16', 'mov %s, 0x8001' % M16), ('mov r8,r8', 'mov al, bl'), ('mov r8,r8h', 'mov cl, ah'),
        ('mov r8h,r8', 'mov dh, bl'), ('mov r8h,m8', 'mov ah, %s' % M8), ('mov r8,m8', 'mov bl, %s' % M8),
        ('mov m8,r8', 'mov %s, cl' % M8), ('mov m8,r8h', 'mov %s, ch' % M8), ('mov r8,imm8', 'mov dl, 0x9c'),
        ('mov m8,imm8', 'mov %s, 0x7f' % M8),
        ('movzx r32,r8', 'movzx eax, bl'), ('movzx r32,r8h', 'movzx ecx, ah'), ('movzx r32,r16', 'movzx edx, si'),
        ('movzx r32,m8', 'movzx esi, %s' % M8), ('movzx r32,m16', 'movzx edi, %s' % M16),
        ('movzx r16,r8', 'movzx ax, cl'), ('movzx r16,m8', 'movzx bx, %s' % M8),
        ('movsx r32,r8', 'movsx eax, bl'), ('movsx r32,r8h', 'movsx ecx, dh'), ('movsx r32,r16', 'movsx edx, si'),
        ('movsx r32,m8', 'movsx esi, %s' % M8), ('movsx r32,m16', 'movsx edi, %s' % M16),
        ('movsx r16,r8', 'movsx ax, cl'), ('movsx r16,m8', 'movsx bx, %s' % M8),
        ('xchg r32,r32', 'xchg ebx, esi'), ('xchg eax,r32', 'xchg eax, edx'), ('xchg r8,r8h', 'xchg al, ah'),
        ('xchg r8,r8', 'xchg cl, dl'), ('xchg m32,r32', 'xchg %s, ecx' % M32), ('xchg r16,r16', 'xchg ax, bx'),
        ('cdq', 'cdq'), ('cwde', 'cwde'), ('cbw', 'cbw'), ('cwd', 'cwd'),
        ('lahf', 'lahf'), ('sahf', 'sahf'), ('clc', 'clc'), ('stc', 'stc'), ('cmc', 'cmc'),
        ('cld', 'cld'), ('std', 'std'), ('nop', 'nop'),
        ('lea r32,[base+disp8]', 'lea eax, [ebx+0x10]'), ('lea r32,[base-disp]', 'lea ecx, [edx-0x1234]'),
        ('lea r32,[base+index*4+disp]', 'lea esi, [ebx+ecx*4+0x7fffffff]'),
        ('lea r32,[index*8]', 'lea edi, [eax*8]'), ('lea r32,[index*2+disp32]', 'lea edi, [esi*2-8]'),
        ('lea r32,[base+index]', 'lea edx, [esi+edi]'), ('lea r32,[esp+disp]', 'lea eax, [esp+0x20]'),
        ('lea r32,[ebp+index*1]', 'lea eax, [ebp+eax*1+3]'), ('lea r32,[same]', 'lea ecx, [ecx+ecx*2]'),
        ('lea r32,[disp32]', 'lea ebx, ds:[0x12345678]'),
        ('mov r32,[base+index*4+disp]', 'mov eax, dword ptr [ebx+esi*4-0x10]'),
        ('mov [base+disp],r8', 'mov byte ptr [ebx+0x13], dh'),
    ]
    def addr_regs(rng, inp):   # ebx -> data block, esi small index
        inp.regs[3] = OPS + 0x10
        inp.regs[6] = rng.randrange(0, 8)
    for name, asm in moves:
        d = ARITH
        if name == 'sahf':
            d = ARITH   # OF passes through, the rest come from ah
        rf = addr_regs if '[base+index*4+disp]' in name and name.startswith('mov') or '[base+disp],r8' in name else None
        S.append(snip('int/' + name, asm, rng, d, regs_fn=rf))
    # setcc from popfd'd flags (consumers reading flag locals)
    for cc in ('o', 'no', 'b', 'ae', 'e', 'ne', 'be', 'a', 's', 'ns', 'p', 'np', 'l', 'ge', 'le', 'g'):
        S.append(snip('int/set%s r8 (flags from popfd)' % cc, 'set%s al\nset%s ah' % (cc, cc), rng))
        S.append(snip('int/set%s m8 (flags from popfd)' % cc, 'set%s %s' % (cc, M8), rng))
    # ---- stack forms
    S.append(snip('int/push pop forms',
                  'push eax\npush 5\npush -100000\npush %s\npush esp\npop ecx\npop edx\npop esi\npop %s\npop edi' %
                  (M32, M32), rng))
    S.append(snip('int/pushad popad', 'pushad\nmov eax, 1\nmov ebp, 2\nmov edi, 3\npopad', rng))
    S.append(snip('int/pushad then read', 'pushad\nmov eax, [esp+12]\nmov ecx, [esp+28]\nmov edx, [esp]\nadd esp, 32', rng))
    S.append(snip('int/leave', 'push ebp\nmov ebp, esp\nsub esp, 0x20\nmov [ebp-4], eax\nleave', rng))
    S.append(snip('int/pop esp-relative', 'push eax\npush ebx\npop dword ptr [esp]\npop ecx', rng))
    S.append(snip('int/pushfd popfd modify', 'pushfd\nxor dword ptr [esp], 0x8d5\npopfd', rng))
    return S
