"""Operand-form keys: one short string per distinct way the lifter can see an instruction.

`form_key(ins)` is shared by `tools/inventory.py` (what occurs in the lifted exe) and by
the differential tests in `tests/` (what the suite exercises), so the two can be
compared mechanically. A key is the mnemonic, the prefixes that change semantics, and
one descriptor per explicit operand:

    r8 / r8h / r16 / r32   general registers (r8h: ah ch dh bh, lifted differently)
    same                   second operand is the same register as the first (xor eax,eax)
    cl                     shift/rotate count in cl
    1 / imm8 / ...         immediates (shift/rotate counts: '1', 'imm8')
    m8 m16 m32 m64         integer memory operands; 'fs:' prefix for fs-relative ones
    m32fp m64fp m80fp      x87 memory operands, m16int m32int m64int x87 integer forms
    st0 / sti              x87 stack registers
    rel                    near branch target

String instructions keep only their prefix (rep, repe, repne) and mnemonic.
"""
import iced_x86 as X

OK = X.OpKind
R = X.Register
MS = X.MemorySize
M = X.Mnemonic

_REG32 = {R.EAX, R.ECX, R.EDX, R.EBX, R.ESP, R.EBP, R.ESI, R.EDI}
_REG16 = {R.AX, R.CX, R.DX, R.BX, R.SP, R.BP, R.SI, R.DI}
_REG8L = {R.AL, R.CL, R.DL, R.BL}
_REG8H = {R.AH, R.CH, R.DH, R.BH}
_ST = {getattr(R, 'ST%d' % i) for i in range(8)}

_MNAMES = {getattr(M, n): n.lower() for n in dir(M) if n.isupper()}
_RNAMES = {getattr(R, n): n.lower() for n in dir(R) if n.isupper()}
_MSNAMES = {getattr(MS, n): n for n in dir(MS) if n.isupper()}

SHIFTS = {M.SHL, M.SAL, M.SHR, M.SAR, M.ROL, M.ROR, M.RCL, M.RCR}
STRING_KINDS = {OK.MEMORY_ESDI, OK.MEMORY_ESEDI, OK.MEMORY_SEG_ESI, OK.MEMORY_SEG_EDI,
                OK.MEMORY_SEG_DI, OK.MEMORY_SEG_SI}
_INT_MEM = {MS.UINT8: 'm8', MS.INT8: 'm8', MS.UINT16: 'm16', MS.INT16: 'm16', MS.UINT32: 'm32',
            MS.INT32: 'm32', MS.DWORD_OFFSET: 'm32', MS.WORD_OFFSET: 'm16', MS.UINT64: 'm64', MS.INT64: 'm64'}
_FPU_MEM = {MS.FLOAT32: 'm32fp', MS.FLOAT64: 'm64fp', MS.FLOAT80: 'm80fp', MS.INT16: 'm16int',
            MS.INT32: 'm32int', MS.INT64: 'm64int', MS.UINT16: 'm16', MS.FPU_STATE108: 'm108',
            MS.FPU_ENV28: 'm28', MS.BCD: 'm80bcd'}
_IMM = {OK.IMMEDIATE8: 'imm8', OK.IMMEDIATE16: 'imm16', OK.IMMEDIATE32: 'imm32',
        OK.IMMEDIATE8TO16: 'imm8to16', OK.IMMEDIATE8TO32: 'imm8to32', OK.IMMEDIATE8_2ND: 'imm8'}


def mnem(ins):
    return _MNAMES.get(ins.mnemonic, 'unknown%d' % ins.mnemonic)


def is_x87(ins):
    return mnem(ins).startswith('f') or ins.mnemonic in (M.WAIT,)


def is_string(ins):
    return any(ins.op_kind(i) in STRING_KINDS for i in range(ins.op_count))


def operand_desc(ins, i):
    k = ins.op_kind(i)
    if k == OK.REGISTER:
        r = ins.op_register(i)
        if r in _ST:
            return 'st0' if r == R.ST0 else 'sti'
        if r == R.CL and ((ins.mnemonic in SHIFTS and i == 1) or (ins.mnemonic in (M.SHLD, M.SHRD) and i == 2)):
            return 'cl'
        if i == 1 and ins.op_count >= 2 and ins.op0_kind == OK.REGISTER and ins.op0_register == r:
            return 'same'
        if r in _REG32:
            return 'r32'
        if r in _REG16:
            return 'r16'
        if r in _REG8L:
            return 'r8'
        if r in _REG8H:
            return 'r8h'
        return _RNAMES.get(r, 'reg%d' % r)
    if k == OK.MEMORY:
        if ins.mnemonic == M.LEA:
            return 'm'
        if is_x87(ins):
            d = _FPU_MEM.get(ins.memory_size)
        else:
            d = _INT_MEM.get(ins.memory_size)
        if d is None:
            d = 'm:' + _MSNAMES.get(ins.memory_size, str(ins.memory_size)).lower()
        if ins.memory_segment == R.FS:
            d = 'fs:' + d
        elif ins.memory_segment not in (R.DS, R.SS, R.ES, R.NONE):
            d = _RNAMES.get(ins.memory_segment, '?') + ':' + d
        return d
    if k in _IMM:
        if ins.mnemonic in SHIFTS and i == 1:
            return '1' if (ins.immediate(1) & 31) == 1 else 'imm8'
        return _IMM[k]
    if k in (OK.NEAR_BRANCH32, OK.NEAR_BRANCH16):
        return 'rel'
    if k in STRING_KINDS:
        return None
    return 'kind%d' % k


def form_key(ins):
    name = mnem(ins)
    pre = ''
    if ins.has_lock_prefix:
        pre += 'lock '
    if is_string(ins):
        if ins.has_repne_prefix:
            pre += 'repne '
        elif ins.has_repe_prefix:
            pre += 'repe ' if ins.mnemonic in (M.CMPSB, M.CMPSW, M.CMPSD, M.SCASB, M.SCASW, M.SCASD) else 'rep '
        return pre + name
    ops = [operand_desc(ins, i) for i in range(ins.op_count)]
    ops = [o for o in ops if o is not None]
    return pre + name + ((' ' + ','.join(ops)) if ops else '')
