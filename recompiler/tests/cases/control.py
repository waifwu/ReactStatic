"""Calls, returns, jumps: direct and indirect calls (call_indirect through the guest
function table), `ret imm16`, jump tables (bounded by cmp/ja and by and), jecxz, tail
jumps into another function, recursion (the C stack mirrors the guest stack), and a
function reached both by call and by jump."""
from lib.harness import Snippet, make_input, OPS, check_int, CF, OF


def check_indirect(snip, inp, o, l):
    """Flags after an indirect call or a tail jump through a register are not handed
    back to the caller (lifter model: only direct callees store flags in cpu.flags).
    mbr.exe never reads flags after such a call (tools/inventory.py lists the flag
    consumers that follow calls)."""
    r = check_int(snip, inp, o, l)
    if r and r[1].startswith('flags ') and ';' not in r[1]:
        return ('known', 'flags not handed back across an indirect call (lifter model)', r[1])
    return r

M32 = 'dword ptr ds:[%#x]' % OPS


def inputs(rng, n, fix=None):
    out = []
    for _ in range(n):
        inp = make_input(rng, 0x40)
        if fix:
            fix(rng, inp)
        out.append(inp)
    return out


def small_eax(k):
    def f(rng, inp):
        inp.regs[0] = rng.randrange(0, k)
    return f


def make(rng):
    S = []
    S.append(Snippet('ctl/call rel + ret', 'ctl', ['call {L}f', 'add eax, 1'], inputs(rng, 20),
                     tail='{L}f:\nadd eax, ebx\nret'))
    S.append(Snippet('ctl/call rel + ret imm16 (stdcall)', 'ctl', ['push ecx', 'push edx', 'call {L}f', 'mov esi, eax'],
                     inputs(rng, 20), tail='{L}f:\nmov eax, [esp+4]\nsub eax, [esp+8]\nret 8'))
    S.append(Snippet('ctl/call r32', 'ctl', ['mov edx, offset {L}f', 'call edx', 'xor eax, 5'], inputs(rng, 20),
                     tail='{L}f:\nshl eax, 2\nret'))
    S.append(Snippet('ctl/call m32', 'ctl', ['mov %s, offset {L}f' % M32, 'call %s' % M32], inputs(rng, 20),
                     tail='{L}f:\nneg ebx\nret', check=check_indirect))
    S.append(Snippet('ctl/jmp r32 (tail call through register)', 'ctl', ['call {L}g', 'inc eax'], inputs(rng, 20),
                     check=check_indirect, tail='{L}g:\nmov ecx, offset {L}f\njmp ecx\n.balign 16, 0xcc\n{L}f:\nadd eax, 7\nret'))
    S.append(Snippet('ctl/jump table cmp/ja', 'ctl', [
        'cmp eax, 4', 'ja {L}d', 'jmp dword ptr [eax*4 + {L}tab]',
        '{L}c0:', 'mov edi, 10', 'jmp {L}e', '{L}c1:', 'mov edi, 11', 'jmp {L}e', '{L}c2:', 'mov edi, 12', 'jmp {L}e',
        '{L}c3:', 'mov edi, 13', 'jmp {L}e', '{L}d:', 'mov edi, 99', '{L}e:'],
        inputs(rng, 40, small_eax(7)), tail='.balign 4, 0xcc\n{L}tab: .long {L}c0, {L}c1, {L}c2, {L}c3, {L}c1'))
    S.append(Snippet('ctl/jump table and mask', 'ctl', [
        'and eax, 3', 'jmp dword ptr [eax*4 + {L}tab]',
        '{L}c0:', 'mov edi, 10', 'jmp {L}e', '{L}c1:', 'mov edi, 11', 'jmp {L}e', '{L}c2:', 'mov edi, 12', 'jmp {L}e',
        '{L}c3:', 'mov edi, 13', '{L}e:'],
        inputs(rng, 40), tail='.balign 4, 0xcc\n{L}tab: .long {L}c0, {L}c1, {L}c2, {L}c3'))
    S.append(Snippet('ctl/jump table byte index', 'ctl', [
        'cmp eax, 5', 'ja {L}d', 'movzx eax, byte ptr [eax + {L}idx]', 'jmp dword ptr [eax*4 + {L}tab]',
        '{L}c0:', 'mov edi, 10', 'jmp {L}e', '{L}c1:', 'mov edi, 11', 'jmp {L}e', '{L}d:', 'mov edi, 99', '{L}e:'],
        inputs(rng, 40, small_eax(8)), tail='.balign 4, 0xcc\n{L}tab: .long {L}c0, {L}c1, {L}d\n{L}idx: .byte 0, 1, 1, 0, 2, 1'))
    S.append(Snippet('ctl/jecxz', 'ctl', ['jecxz {L}z', 'mov edi, 1', 'jmp {L}e', '{L}z:', 'mov edi, 2', '{L}e:'],
                     inputs(rng, 40, lambda rng, inp: inp.regs.__setitem__(1, rng.choice((0, 0, 1, 0x80000000, 0xFFFFFFFF))))))
    S.append(Snippet('ctl/tail jump to another function', 'ctl', ['call {L}f', 'mov esi, eax'], inputs(rng, 20),
                     tail='{L}g:\nadd eax, 100\nret\n.balign 16, 0xcc\n{L}f:\ncall {L}g\nadd eax, ebx\njmp {L}g'))
    # mbr.exe 0x453950 (`mov ecx, obj; jmp ctor_body`): the callee's jump target lies below
    # its entry, so the lifted function holds a block at a lower address than its entry and
    # must still start at the entry (regression test: it used to start at the lower block)
    S.append(Snippet('ctl/entry above a pulled-in lower block', 'ctl', ['call {L}w', 'mov esi, eax'], inputs(rng, 20),
                     tail='{L}body:\nmov eax, ecx\nadd eax, edx\nret\n.balign 16, 0xcc\n{L}w:\nmov ecx, 0x12345\njmp {L}body'))
    S.append(Snippet('ctl/recursion (factorial mod 2^32)', 'ctl', ['and eax, 15', 'push eax', 'call {L}f', 'add esp, 4'],
                     inputs(rng, 20), tail='{L}f:\nmov eax, [esp+4]\ncmp eax, 1\njbe {L}r\ndec eax\npush eax\ncall {L}f\n'
                                           'add esp, 4\nimul eax, [esp+4]\nret\n{L}r:\nmov eax, 1\nret'))
    S.append(Snippet('ctl/stack frame with locals', 'ctl', [
        'push ebp', 'mov ebp, esp', 'sub esp, 16', 'mov [ebp-4], eax', 'mov [ebp-8], ebx', 'mov dword ptr [ebp-12], 7',
        'mov eax, [ebp-8]', 'add eax, [ebp-4]', 'imul eax, [ebp-12]', 'mov esp, ebp', 'pop ebp'], inputs(rng, 20)))
    for inp in S[-1].inputs:
        inp.meta['defined'] = CF | OF
    S.append(Snippet('ctl/loop with call', 'ctl', ['and ecx, 7', 'inc ecx', 'xor esi, esi', '{L}l:', 'push ecx',
                                                  'call {L}f', 'pop ecx', 'add esi, eax', 'dec ecx', 'jnz {L}l'],
                     inputs(rng, 20), tail='{L}f:\nlea eax, [ecx*2+1]\nret'))
    # fs-relative forms on the TEB's application-owned slot (fs:[0x14], ArbitraryUserPointer):
    # save, write, read back, restore. Exercises the lifter's fs addressing on both sides.
    S.append(Snippet('ctl/fs:[0x14] save write read restore', 'ctl', [
        'push dword ptr fs:[0x14]', 'mov dword ptr fs:[0x14], ebx', 'mov eax, dword ptr fs:[0x14]',
        'pop dword ptr fs:[0x14]'], inputs(rng, 20)))
    return S
