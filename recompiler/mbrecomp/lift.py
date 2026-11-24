"""Lifter: one discovered guest function -> one C function.

Model (see recompiler/README.md):
  * The eight GPRs live in C locals for the duration of a function and are synced
    with the global `cpu` struct around every call/return (SYNC_IN/SYNC_OUT).
  * Arithmetic flags live in C locals (cf pf af zf sf of). A backward liveness pass
    over the function's instructions decides which flags each instruction must
    compute; dead flag computations are not emitted at all. A jcc/setcc that
    directly follows its flag setter (and is not itself a jump target) is "fused":
    its condition is computed from the setter's operands (fa, fb, fr).
  * Flags are not carried across calls or returns. A flag read that can see an
    entry or a call without an intervening setter is reported as a warning.
  * Guest memory is accessed with rd8/rd16/rd32/wr* on 32-bit guest addresses.
  * x87 state lives in `cpu` and is manipulated through helpers in runtime/rt.h.
"""
import iced_x86 as X

FC = X.FlowControl
OK = X.OpKind
R = X.Register
M = X.Mnemonic
MS = X.MemorySize
RF = X.RflagsBits

ARITH = RF.OF | RF.SF | RF.ZF | RF.AF | RF.CF | RF.PF
FLAG_NAMES = [(RF.CF, 'cf'), (RF.PF, 'pf'), (RF.AF, 'af'), (RF.ZF, 'zf'), (RF.SF, 'sf'), (RF.OF, 'of')]

REG32 = {R.EAX: 'eax', R.ECX: 'ecx', R.EDX: 'edx', R.EBX: 'ebx',
         R.ESP: 'esp', R.EBP: 'ebp', R.ESI: 'esi', R.EDI: 'edi'}
REG16 = {R.AX: 'eax', R.CX: 'ecx', R.DX: 'edx', R.BX: 'ebx', R.SP: 'esp', R.BP: 'ebp', R.SI: 'esi', R.DI: 'edi'}
REG8L = {R.AL: 'eax', R.CL: 'ecx', R.DL: 'edx', R.BL: 'ebx'}
REG8H = {R.AH: 'eax', R.CH: 'ecx', R.DH: 'edx', R.BH: 'ebx'}
ST_REGS = {getattr(R, 'ST%d' % i): i for i in range(8)}

UTYPE = {8: 'uint8_t', 16: 'uint16_t', 32: 'uint32_t', 64: 'uint64_t'}
STYPE = {8: 'int8_t', 16: 'int16_t', 32: 'int32_t', 64: 'int64_t'}
MASK = {8: '0xFFu', 16: '0xFFFFu', 32: '0xFFFFFFFFu'}

# condition code of jcc/setcc/cmovcc mnemonics
CC_OF = {}
for _cc, _ms in {
    'o': ['JO', 'SETO'], 'no': ['JNO', 'SETNO'], 'b': ['JB', 'SETB'], 'ae': ['JAE', 'SETAE'],
    'e': ['JE', 'SETE'], 'ne': ['JNE', 'SETNE'], 'be': ['JBE', 'SETBE'], 'a': ['JA', 'SETA'],
    's': ['JS', 'SETS'], 'ns': ['JNS', 'SETNS'], 'p': ['JP', 'SETP'], 'np': ['JNP', 'SETNP'],
    'l': ['JL', 'SETL'], 'ge': ['JGE', 'SETGE'], 'le': ['JLE', 'SETLE'], 'g': ['JG', 'SETG'],
}.items():
    for _m in _ms:
        CC_OF[getattr(M, _m)] = _cc

CC_FLAGS = {'o': RF.OF, 'no': RF.OF, 'b': RF.CF, 'ae': RF.CF, 'e': RF.ZF, 'ne': RF.ZF,
            'be': RF.CF | RF.ZF, 'a': RF.CF | RF.ZF, 's': RF.SF, 'ns': RF.SF, 'p': RF.PF, 'np': RF.PF,
            'l': RF.SF | RF.OF, 'ge': RF.SF | RF.OF, 'le': RF.ZF | RF.SF | RF.OF, 'g': RF.ZF | RF.SF | RF.OF}


def cc_from_flags(cc, F):
    """C expression for a condition from flag expressions F (dict name->expr)."""
    o, c, z, s, p = F['of'], F['cf'], F['zf'], F['sf'], F['pf']
    return {
        'o': '(%s)' % o, 'no': '!(%s)' % o, 'b': '(%s)' % c, 'ae': '!(%s)' % c,
        'e': '(%s)' % z, 'ne': '!(%s)' % z, 'be': '((%s) | (%s))' % (c, z), 'a': '!((%s) | (%s))' % (c, z),
        's': '(%s)' % s, 'ns': '!(%s)' % s, 'p': '(%s)' % p, 'np': '!(%s)' % p,
        'l': '((%s) != (%s))' % (s, o), 'ge': '((%s) == (%s))' % (s, o),
        'le': '((%s) | ((%s) != (%s)))' % (z, s, o), 'g': '(!(%s) & ((%s) == (%s)))' % (z, s, o),
    }[cc]


LOCAL_FLAGS = {'cf': 'cf', 'pf': 'pf', 'af': 'af', 'zf': 'zf', 'sf': 'sf', 'of': 'of'}


class Unsupported(Exception):
    pass


class FuncLifter:
    def __init__(self, ctx, fn):
        self.ctx = ctx              # LiftContext
        self.fn = fn
        self.out = []
        self.warnings = []
        self.unsupported = []
        self.addrs = sorted(fn.insns)
        self.need_labels = set()
        self.ret_flags = ctx.ret_flags.get(fn.entry, 0) if hasattr(ctx, 'ret_flags') else 0

    # ---------------------------------------------------------------- naming
    @staticmethod
    def fname(a):
        return 'f_%06x' % a

    def label(self, a):
        self.need_labels.add(a)
        return 'L_%06x' % a

    # ---------------------------------------------------------------- liveness
    def succs(self, a, ins):
        fn = self.fn
        fc = ins.flow_control
        nxt = a + ins.len
        if fc == FC.NEXT:
            return [nxt]
        if fc == FC.CONDITIONAL_BRANCH:
            t = ins.near_branch_target
            return [nxt] + ([t] if t in fn.insns and t not in fn.tails else [])
        if fc == FC.UNCONDITIONAL_BRANCH:
            t = ins.near_branch_target
            return [t] if t in fn.insns and t not in fn.tails else []
        if fc == FC.INDIRECT_BRANCH:
            jt = fn.jtables.get(a)
            return list(jt[1]) if jt else []
        if fc in (FC.CALL, FC.INDIRECT_CALL):
            return [] if a in fn.noreturn_calls else [nxt]
        return []

    def flags_rw(self, ins):
        """(read, killed) arithmetic flag sets for liveness."""
        m = ins.mnemonic
        if ins.flow_control in (FC.CALL, FC.INDIRECT_CALL):
            return 0, ARITH                      # callee defines flags (passed back via cpu.flags if needed)
        if ins.flow_control == FC.RETURN:
            return self.ret_flags, 0             # flags some caller branches on after calling us
        rd = ins.rflags_read & ARITH
        mod = ins.rflags_modified & ARITH
        if m in (M.SHL, M.SAL, M.SHR, M.SAR, M.ROL, M.ROR, M.RCL, M.RCR) and ins.op_count > 1 and \
                ins.op1_kind == OK.REGISTER:
            return rd, 0                         # count may be 0: live flags pass through
        if m in (M.SHLD, M.SHRD) and ins.op_count > 2 and ins.op2_kind == OK.REGISTER:
            return rd, 0
        if (ins.has_rep_prefix or ins.has_repne_prefix) and m in (M.SCASB, M.SCASW, M.SCASD, M.CMPSB, M.CMPSW, M.CMPSD):
            return rd, 0                         # ecx may be 0: live flags pass through
        if m == M.PUSHFD or m == M.PUSHF:
            return ARITH, 0
        return rd, mod

    def liveness(self):
        fn = self.fn
        self.succ = {a: [s for s in self.succs(a, fn.insns[a]) if s in fn.insns] for a in self.addrs}
        self.rw = {a: self.flags_rw(fn.insns[a]) for a in self.addrs}
        live_in = {a: 0 for a in self.addrs}
        live_out = {a: 0 for a in self.addrs}
        changed = True
        order = list(reversed(self.addrs))
        while changed:
            changed = False
            for a in order:
                lo = 0
                for s in self.succ[a]:
                    lo |= live_in[s]
                rd, kill = self.rw[a]
                li = rd | (lo & ~kill)
                if lo != live_out[a] or li != live_in[a]:
                    live_out[a] = lo
                    live_in[a] = li
                    changed = True
        self.live_in, self.live_out = live_in, live_out
        if live_in[fn.entry] & ARITH:
            self.warnings.append('flags %s live at function entry' % self.flagstr(live_in[fn.entry]))
        # flags live right after a call: direct callees hand them back through cpu.flags
        self.flags_after_call = {}
        for a in self.addrs:
            ins = fn.insns[a]
            if ins.flow_control in (FC.CALL, FC.INDIRECT_CALL) and live_out[a] & ARITH:
                t = ins.near_branch_target if ins.flow_control == FC.CALL else None
                self.flags_after_call[a] = (t, live_out[a] & ARITH)
                if t is None or t not in self.ctx.func_entries:
                    self.warnings.append('flags %s live after indirect/import call at %#x' % (self.flagstr(live_out[a]), a))

    @staticmethod
    def flagstr(bits):
        return ''.join(n.upper() for b, n in FLAG_NAMES if bits & b)

    # ---------------------------------------------------------------- operands
    def addr(self, ins, lea=False):
        parts = []
        if ins.memory_base != R.NONE:
            if ins.memory_base not in REG32:
                raise Unsupported('address base %s' % ins.memory_base)
            parts.append(REG32[ins.memory_base])
        if ins.memory_index != R.NONE:
            if ins.memory_index not in REG32:
                raise Unsupported('address index')
            s = ins.memory_index_scale
            parts.append(REG32[ins.memory_index] + ('*%d' % s if s != 1 else ''))
        d = ins.memory_displacement & 0xFFFFFFFF
        if parts:
            if d:
                if d >= 0x80000000 and d > 0xFFFF0000:
                    parts.append('- 0x%xu' % ((-d) & 0xFFFFFFFF))
                else:
                    parts.append('+ 0x%xu' % d)
        else:
            parts.append('0x%xu' % d)
        e = parts[0]
        for p in parts[1:]:
            e += (' ' + p) if p.startswith(('-', '+')) else (' + ' + p)
        seg = ins.memory_segment
        if not lea and seg == R.FS:
            e = 'cpu.fs_base + ' + e
        elif not lea and seg not in (R.DS, R.SS, R.ES, R.NONE):
            raise Unsupported('segment %s' % seg)
        return '(uint32_t)(%s)' % e

    def opsize(self, ins, i):
        k = ins.op_kind(i)
        if k == OK.REGISTER:
            r = ins.op_register(i)
            if r in REG32:
                return 32
            if r in REG16:
                return 16
            if r in REG8L or r in REG8H:
                return 8
            raise Unsupported('register %s' % r)
        if k == OK.MEMORY:
            b = {MS.UINT8: 8, MS.INT8: 8, MS.UINT16: 16, MS.INT16: 16, MS.UINT32: 32, MS.INT32: 32,
                 MS.DWORD_OFFSET: 32, MS.WORD_OFFSET: 16}.get(ins.memory_size)
            if b is None:
                raise Unsupported('memory operand size %d' % ins.memory_size)
            return b
        if k in (OK.IMMEDIATE8,):
            return 8
        if k in (OK.IMMEDIATE16, OK.IMMEDIATE8TO16):
            return 16
        if k in (OK.IMMEDIATE32, OK.IMMEDIATE8TO32):
            return 32
        raise Unsupported('operand kind %s' % k)

    def rd(self, ins, i, size=None):
        k = ins.op_kind(i)
        if k == OK.REGISTER:
            r = ins.op_register(i)
            if r in REG32:
                return REG32[r]
            if r in REG16:
                return '(uint16_t)%s' % REG16[r]
            if r in REG8L:
                return '(uint8_t)%s' % REG8L[r]
            if r in REG8H:
                return '(uint8_t)(%s >> 8)' % REG8H[r]
            raise Unsupported('register %s' % r)
        if k == OK.MEMORY:
            bits = size or self.opsize(ins, i)
            return 'rd%d(%s)' % (bits, self.addr(ins))
        if k in (OK.IMMEDIATE8, OK.IMMEDIATE16, OK.IMMEDIATE32, OK.IMMEDIATE8TO16, OK.IMMEDIATE8TO32):
            bits = size or self.opsize(ins, i)
            v = ins.immediate(i) & ((1 << bits) - 1)
            return '0x%xu' % v
        raise Unsupported('operand kind %s' % k)

    def wr(self, ins, i, val):
        k = ins.op_kind(i)
        if k == OK.REGISTER:
            r = ins.op_register(i)
            if r in REG32:
                return '%s = %s;' % (REG32[r], val)
            if r in REG16:
                n = REG16[r]
                return '%s = (%s & 0xFFFF0000u) | (uint16_t)(%s);' % (n, n, val)
            if r in REG8L:
                n = REG8L[r]
                return '%s = (%s & 0xFFFFFF00u) | (uint8_t)(%s);' % (n, n, val)
            if r in REG8H:
                n = REG8H[r]
                return '%s = (%s & 0xFFFF00FFu) | ((uint32_t)(uint8_t)(%s) << 8);' % (n, n, val)
            raise Unsupported('register %s' % r)
        if k == OK.MEMORY:
            return 'wr%d(%s, %s);' % (self.opsize(ins, i), self.addr(ins), val)
        raise Unsupported('write to operand kind %s' % k)

    # ---------------------------------------------------------------- flags
    def flag_exprs(self, kind, size):
        """Expressions for each flag after an operation of `kind` on fa, fb -> fr (masked)."""
        sb = size - 1
        sign = '((fr >> %d) & 1u)' % sb
        z = '(fr == 0)'
        p = 'PF8(fr)'
        F = {}
        if kind in ('add', 'adc'):
            F['cf'] = '(fr < fa)' if kind == 'add' else '(cin ? (fr <= fa) : (fr < fa))'
            F['of'] = '((((fa ^ fr) & (fb ^ fr)) >> %d) & 1u)' % sb
            F['af'] = '(((fa ^ fb ^ fr) >> 4) & 1u)'
        elif kind in ('sub', 'sbb'):
            F['cf'] = '(fa < fb)' if kind == 'sub' else '(cin ? (fa <= fb) : (fa < fb))'
            F['of'] = '((((fa ^ fb) & (fa ^ fr)) >> %d) & 1u)' % sb
            F['af'] = '(((fa ^ fb ^ fr) >> 4) & 1u)'
        elif kind == 'logic':
            F['cf'] = '0u'
            F['of'] = '0u'
            F['af'] = '0u'
        elif kind == 'inc':
            F['of'] = '(fr == 0x%xu)' % (1 << sb)
            F['af'] = '((fr & 0xFu) == 0)'
        elif kind == 'dec':
            F['of'] = '(fa == 0x%xu)' % (1 << sb)
            F['af'] = '((fa & 0xFu) == 0)'
        elif kind == 'neg':
            F['cf'] = '(fa != 0)'
            F['of'] = '(fa == 0x%xu)' % (1 << sb)
            F['af'] = '((fa & 0xFu) != 0)'
        elif kind == 'shl':   # fb = count (1..31)
            F['cf'] = '((fb <= %d) ? ((fa >> (%d - fb)) & 1u) : 0u)' % (size, size)
            F['of'] = '(((fr >> %d) & 1u) ^ ((fb <= %d) ? ((fa >> (%d - fb)) & 1u) : 0u))' % (sb, size, size)
            F['af'] = '0u'
        elif kind == 'shr':
            F['cf'] = '((fa >> (fb - 1)) & 1u)'
            F['of'] = '((fa >> %d) & 1u)' % sb
            F['af'] = '0u'
        elif kind == 'sar':
            F['cf'] = '(((uint32_t)((int32_t)(%s)fa >> (fb - 1))) & 1u)' % STYPE[size]
            F['of'] = '0u'
            F['af'] = '0u'
        elif kind == 'mul':   # fr is the low half, fb holds the overflow indicator
            F['cf'] = '(fb != 0)'
            F['of'] = '(fb != 0)'
            F['af'] = '0u'
        else:
            raise ValueError(kind)
        F['zf'] = z
        F['sf'] = sign
        F['pf'] = p
        return F

    def emit_flags(self, a, kind, size, written=ARITH, cond=None):
        """Assign the live flags (as decided by liveness) from fa/fb/fr."""
        need = self.need_flags(a) & written
        if not need:
            return
        F = self.flag_exprs(kind, size)
        parts = []
        for bit, name in FLAG_NAMES:
            if need & bit and name in F:
                parts.append('%s = %s;' % (name, F[name]))
        if parts:
            s = ' '.join(parts)
            self.emit(('if (%s) { %s }' % (cond, s)) if cond else s)

    def need_flags(self, a):
        """Flags this instruction must materialize into the flag locals."""
        nxt = self.fused_consumer.get(a)
        if nxt is not None:
            return self.live_out[nxt]
        return self.live_out[a]

    def find_fusions(self):
        """setter address -> consumer address, for jcc/setcc that directly follow their setter."""
        self.fused_consumer = {}
        self.fused_setter = {}
        fn = self.fn
        for i, a in enumerate(self.addrs[:-1]):
            ins = fn.insns[a]
            kind = self.setter_kind(ins)
            if kind is None:
                continue
            b = self.addrs[i + 1]
            if b != a + ins.len or b in fn.labels:
                continue
            nx = fn.insns[b]
            if nx.mnemonic not in CC_OF:
                continue
            cc = CC_OF[nx.mnemonic]
            written = ins.rflags_modified & ARITH
            if CC_FLAGS[cc] & ~written:
                continue   # consumer reads a flag the setter does not write (e.g. CF after inc)
            self.fused_consumer[a] = b
            self.fused_setter[b] = (a, kind)

    @staticmethod
    def setter_kind(ins):
        m = ins.mnemonic
        if m in (M.CMP, M.SUB):
            return 'sub'
        if m in (M.TEST, M.AND, M.OR, M.XOR):
            return 'logic'
        if m == M.ADD:
            return 'add'
        if m == M.INC:
            return 'inc'
        if m == M.DEC:
            return 'dec'
        if m == M.NEG:
            return 'neg'
        return None

    def cond_expr(self, a, cc):
        """Condition for consumer at a."""
        fs = self.fused_setter.get(a)
        if fs is None:
            return cc_from_flags(cc, LOCAL_FLAGS)
        sa, kind = fs
        size = self.setter_size[sa]
        st = STYPE[size]
        if kind == 'sub':
            direct = {'e': 'fa == fb', 'ne': 'fa != fb', 'b': 'fa < fb', 'ae': 'fa >= fb',
                      'be': 'fa <= fb', 'a': 'fa > fb',
                      'l': '(%s)fa < (%s)fb' % (st, st), 'ge': '(%s)fa >= (%s)fb' % (st, st),
                      'le': '(%s)fa <= (%s)fb' % (st, st), 'g': '(%s)fa > (%s)fb' % (st, st),
                      's': '(%s)fr < 0' % st, 'ns': '(%s)fr >= 0' % st}
            if cc in direct:
                return '(%s)' % direct[cc]
        if kind == 'logic':
            direct = {'e': 'fr == 0', 'ne': 'fr != 0', 's': '(%s)fr < 0' % st, 'ns': '(%s)fr >= 0' % st,
                      'l': '(%s)fr < 0' % st, 'ge': '(%s)fr >= 0' % st,
                      'le': '(%s)fr <= 0' % st, 'g': '(%s)fr > 0' % st,
                      'b': '0', 'ae': '1', 'be': 'fr == 0', 'a': 'fr != 0', 'o': '0', 'no': '1'}
            if cc in direct:
                return '(%s)' % direct[cc]
        if kind in ('add', 'inc', 'dec', 'neg'):
            if cc in ('e', 'ne', 's', 'ns'):
                return {'e': '(fr == 0)', 'ne': '(fr != 0)', 's': '((%s)fr < 0)' % st, 'ns': '((%s)fr >= 0)' % st}[cc]
        F = self.flag_exprs(kind, size)
        F.setdefault('cf', 'cf')
        return cc_from_flags(cc, F)

    # ---------------------------------------------------------------- output
    def emit(self, s):
        self.out.append('    ' + s)

    def lift(self):
        fn = self.fn
        self.liveness()
        self.setter_size = {}
        for a in self.addrs:
            ins = fn.insns[a]
            if self.setter_kind(ins) is not None and ins.op_count >= 1:
                try:
                    self.setter_size[a] = self.opsize(ins, 0)
                except Unsupported:
                    pass
        self.find_fusions()
        body = []
        prev_falls = False
        for i, a in enumerate(self.addrs):
            ins = fn.insns[a]
            self.out = []
            if a in fn.labels or a == fn.entry:
                self.out.append('%s:;' % self.label(a))
            self.out.append('    /* %06x: %s */' % (a, self.ctx.fmt(ins)))
            try:
                self.insn(a, ins)
            except Unsupported as e:
                self.unsupported.append((a, str(e), self.ctx.fmt(ins)))
                self.emit('SYNC_OUT(); unimplemented(0x%xu, "%s"); return;' % (a, str(e).replace('"', "'")))
            # fall-through to a non-adjacent instruction
            falls = self.falls_through(a, ins)
            if falls:
                nxt = a + ins.len
                if i + 1 >= len(self.addrs) or self.addrs[i + 1] != nxt:
                    if nxt in fn.insns:
                        self.emit('goto %s;' % self.label(nxt))
                    else:
                        self.emit('SYNC_OUT(); fell_off(0x%xu); return;' % nxt)
            body.extend(self.out)
        # labels referenced but not at an instruction start (jump into an instruction)
        missing = self.need_labels - set(fn.insns)
        for m in sorted(missing):
            self.warnings.append('jump target %#x is not an instruction start' % m)
            body.append('L_%06x:; SYNC_OUT(); fell_off(0x%xu); return;' % (m, m))
        # declare only labels that are used, to avoid unused-label noise
        lines = []
        for ln in body:
            if ln.startswith('L_') and ln.endswith(':;'):
                la = int(ln[2:8], 16)
                if la not in self.need_labels and la != fn.entry:
                    continue
            lines.append(ln)
        head = ['void %s(void)' % self.fname(fn.entry), '{',
                '    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;',
                '    uint32_t cf = 0, pf = 0, af = 0, zf = 0, sf = 0, of = 0;',
                '    uint32_t fa = 0, fb = 0, fr = 0, cin = 0;',
                '    (void)cf; (void)pf; (void)af; (void)zf; (void)sf; (void)of; (void)fa; (void)fb; (void)fr; (void)cin;',
                '    ENTER_FN(0x%xu);' % fn.entry,
                '    SYNC_IN();']
        # Blocks are emitted in address order. A function that pulls in code below its entry
        # (a jump into another function's body, e.g. `mov ecx,obj; jmp ctor_body`) must still
        # start at the entry, not at the lowest-address block.
        if self.addrs and self.addrs[0] != fn.entry:
            self.need_labels.add(fn.entry)
            head.append('    goto %s;' % self.label(fn.entry))
        if fn.entry not in self.need_labels:
            lines = [ln for ln in lines if ln != 'L_%06x:;' % fn.entry]
        return '\n'.join(head + lines + ['}', ''])

    def falls_through(self, a, ins):
        fc = ins.flow_control
        if fc in (FC.NEXT, FC.CONDITIONAL_BRANCH):
            return True
        if fc in (FC.CALL, FC.INDIRECT_CALL):
            return a not in self.fn.noreturn_calls
        return False

    # ---------------------------------------------------------------- control flow
    def goto_or_tail(self, t):
        fn = self.fn
        if t in fn.tails or t not in fn.insns:
            if t in self.ctx.func_entries:
                return 'SYNC_OUT(); %s(); return;' % self.fname(t)
            return 'SYNC_OUT(); jump_indirect(0x%xu, 0x%xu); return;' % (t, self.cur)
        return 'goto %s;' % self.label(t)

    def call_target(self, a, ins):
        ret = a + ins.len
        push = 'esp -= 4; wr32(esp, 0x%xu); SYNC_OUT();' % ret
        after = ' SYNC_IN(); CHECK_RET(0x%xu, 0x%xu);' % (ret, a)
        if a in self.flags_after_call:
            after += ' FLAGS_FROM_CPU();'
        if a in self.fn.noreturn_calls:
            after = ' noreturn_returned(0x%xu); return;' % a
        if ins.flow_control == FC.CALL:
            t = ins.near_branch_target
            if t in self.ctx.func_entries:
                self.emit('%s %s();%s' % (push, self.fname(t), after))
            else:
                self.emit('%s call_indirect(0x%xu, 0x%xu);%s' % (push, t, a, after))
            return
        imp = self.ctx.import_index(ins)
        if imp is not None:
            self.emit('%s CALL_IMPORT(%d);%s' % (push, imp, after))
            return
        tgt = self.rd(ins, 0, 32)
        self.emit('{ uint32_t t = %s; %s call_indirect(t, 0x%xu);%s }' % (tgt, push, a, after))

    # ---------------------------------------------------------------- instructions
    def insn(self, a, ins):
        self.cur = a
        m = ins.mnemonic
        h = getattr(self, 'i_' + self.ctx.mnem_name(m), None)
        if h is None:
            raise Unsupported('instruction %s' % self.ctx.mnem_name(m))
        h(a, ins)

    # --- data movement
    def i_mov(self, a, ins):
        if ins.op0_kind == OK.REGISTER and ins.op0_register in (R.ES, R.CS, R.SS, R.DS, R.FS, R.GS) or \
                ins.op1_kind == OK.REGISTER and ins.op1_register in (R.ES, R.CS, R.SS, R.DS, R.FS, R.GS):
            raise Unsupported('segment register move')
        size = self.opsize(ins, 0)
        self.emit(self.wr(ins, 0, self.rd(ins, 1, size)))

    def i_movzx(self, a, ins):
        self.emit(self.wr(ins, 0, '(uint32_t)%s' % self.rd(ins, 1)))

    def i_movsx(self, a, ins):
        s = self.opsize(ins, 1)
        self.emit(self.wr(ins, 0, '(uint32_t)(int32_t)(%s)%s' % (STYPE[s], self.rd(ins, 1))))

    def i_lea(self, a, ins):
        self.emit(self.wr(ins, 0, self.addr(ins, lea=True)))

    def i_xchg(self, a, ins):
        size = self.opsize(ins, 0)
        self.emit('{ %s t = %s; %s %s }' % (UTYPE[size], self.rd(ins, 0), self.wr(ins, 0, self.rd(ins, 1)),
                                           self.wr(ins, 1, 't')))

    def i_push(self, a, ins):
        if ins.op0_kind == OK.REGISTER and ins.op0_register not in REG32:
            raise Unsupported('push %s' % ins.op0_register)
        size = 32
        if ins.op0_kind in (OK.IMMEDIATE8TO32, OK.IMMEDIATE32, OK.IMMEDIATE8):
            v = '0x%xu' % (ins.immediate(0) & 0xFFFFFFFF)
        elif ins.op0_kind == OK.MEMORY:
            if self.opsize(ins, 0) != 32:
                raise Unsupported('push m16')
            v = self.rd(ins, 0)
        else:
            if self.opsize(ins, 0) != 32:
                raise Unsupported('push r16')
            v = self.rd(ins, 0)
        self.emit('{ uint32_t v = %s; esp -= 4; wr32(esp, v); }' % v)

    def i_pop(self, a, ins):
        if ins.op0_kind == OK.REGISTER and ins.op0_register not in REG32:
            raise Unsupported('pop %s' % ins.op0_register)
        if self.opsize(ins, 0) != 32:
            raise Unsupported('pop 16')
        self.emit('{ uint32_t v = rd32(esp); esp += 4; %s }' % self.wr(ins, 0, 'v'))

    def i_pushad(self, a, ins):
        self.emit('{ uint32_t t = esp; esp -= 32; wr32(esp+28, eax); wr32(esp+24, ecx); wr32(esp+20, edx); '
                  'wr32(esp+16, ebx); wr32(esp+12, t); wr32(esp+8, ebp); wr32(esp+4, esi); wr32(esp, edi); }')

    def i_popad(self, a, ins):
        self.emit('{ edi = rd32(esp); esi = rd32(esp+4); ebp = rd32(esp+8); ebx = rd32(esp+16); '
                  'edx = rd32(esp+20); ecx = rd32(esp+24); eax = rd32(esp+28); esp += 32; }')

    def i_leave(self, a, ins):
        self.emit('esp = ebp; ebp = rd32(esp); esp += 4;')

    def i_cdq(self, a, ins):
        self.emit('edx = (uint32_t)((int32_t)eax >> 31);')

    def i_cwde(self, a, ins):
        self.emit('eax = (uint32_t)(int32_t)(int16_t)eax;')

    def i_cbw(self, a, ins):
        self.emit('eax = (eax & 0xFFFF0000u) | (uint16_t)(int16_t)(int8_t)eax;')

    def i_cwd(self, a, ins):
        self.emit('edx = (edx & 0xFFFF0000u) | (((int16_t)eax < 0) ? 0xFFFFu : 0u);')

    def i_nop(self, a, ins):
        pass

    def i_fwait(self, a, ins):
        pass

    def i_wait(self, a, ins):
        pass

    # --- arithmetic
    def binop(self, a, ins, kind, op, write=True):
        size = self.opsize(ins, 0)
        t = UTYPE[size]
        src = self.rd(ins, 1, size)
        if ins.op1_kind in (OK.IMMEDIATE8TO32, OK.IMMEDIATE8TO16):
            src = '0x%xu' % (ins.immediate(1) & ((1 << size) - 1))
        dst = self.rd(ins, 0, size)
        if ins.op_count == 2 and ins.op0_kind == OK.REGISTER and ins.op1_kind == OK.REGISTER and \
                ins.op0_register == ins.op1_register and op == '^':
            if self.need_flags(a) or a in self.fused_consumer:
                self.emit('fa = %s; fb = fa; fr = 0;' % dst)
            self.emit(self.wr(ins, 0, '0u'))
            self.emit_flags(a, kind, size)
            return
        if kind in ('adc', 'sbb'):
            expr = '(%s)(fa %s fb %s cin)' % (t, op, op)
            self.emit('cin = cf; fa = %s; fb = %s; fr = %s;' % (dst, src, expr))
        else:
            self.emit('fa = %s; fb = %s; fr = (%s)(fa %s fb);' % (dst, src, t, op))
        if write:
            self.emit(self.wr(ins, 0, 'fr'))
        self.emit_flags(a, kind, size)

    def i_add(self, a, ins):
        self.binop(a, ins, 'add', '+')

    def i_adc(self, a, ins):
        self.binop(a, ins, 'adc', '+')

    def i_sub(self, a, ins):
        self.binop(a, ins, 'sub', '-')

    def i_sbb(self, a, ins):
        self.binop(a, ins, 'sbb', '-')

    def i_cmp(self, a, ins):
        self.binop(a, ins, 'sub', '-', write=False)

    def i_and(self, a, ins):
        self.binop(a, ins, 'logic', '&')

    def i_or(self, a, ins):
        self.binop(a, ins, 'logic', '|')

    def i_xor(self, a, ins):
        self.binop(a, ins, 'logic', '^')

    def i_test(self, a, ins):
        self.binop(a, ins, 'logic', '&', write=False)

    def i_inc(self, a, ins):
        size = self.opsize(ins, 0)
        self.emit('fa = %s; fb = 1; fr = (%s)(fa + 1u);' % (self.rd(ins, 0), UTYPE[size]))
        self.emit(self.wr(ins, 0, 'fr'))
        self.emit_flags(a, 'inc', size, ARITH & ~RF.CF)

    def i_dec(self, a, ins):
        size = self.opsize(ins, 0)
        self.emit('fa = %s; fb = 1; fr = (%s)(fa - 1u);' % (self.rd(ins, 0), UTYPE[size]))
        self.emit(self.wr(ins, 0, 'fr'))
        self.emit_flags(a, 'dec', size, ARITH & ~RF.CF)

    def i_neg(self, a, ins):
        size = self.opsize(ins, 0)
        self.emit('fa = %s; fb = 0; fr = (%s)(0u - fa);' % (self.rd(ins, 0), UTYPE[size]))
        self.emit(self.wr(ins, 0, 'fr'))
        self.emit_flags(a, 'neg', size)

    def i_not(self, a, ins):
        size = self.opsize(ins, 0)
        self.emit(self.wr(ins, 0, '(%s)~%s' % (UTYPE[size], self.rd(ins, 0))))

    def shift(self, a, ins, kind):
        size = self.opsize(ins, 0)
        t = UTYPE[size]
        if ins.op_count == 1:
            cnt, const = '1u', 1
        elif ins.op1_kind == OK.REGISTER:
            cnt, const = '(%s & 31u)' % self.rd(ins, 1), None
        else:
            const = ins.immediate(1) & 31
            cnt = '%du' % const
        if const == 0:
            return
        if kind == 'shl':
            res = '(%s)(fa << fb)' % t
        elif kind == 'shr':
            res = '(%s)(fa >> fb)' % t
        else:
            res = '(%s)((%s)fa >> fb)' % (t, STYPE[size])
        if const is not None and const >= size:
            # count >= operand width (only possible for 8/16-bit operands)
            res = {'shl': '0u', 'shr': '0u', 'sar': '(%s)((%s)fa >> %d)' % (t, STYPE[size], size - 1)}[kind]
        self.emit('fa = %s; fb = %s;' % (self.rd(ins, 0), cnt))
        if const is None:
            self.emit('if (fb) { fr = %s; %s }' % (res, self.wr(ins, 0, 'fr')))
            self.emit_flags(a, kind, size, cond='fb')
        else:
            self.emit('fr = %s; %s' % (res, self.wr(ins, 0, 'fr')))
            self.emit_flags(a, kind, size)   # OF is undefined for counts > 1; computed as for 1

    def i_shl(self, a, ins):
        self.shift(a, ins, 'shl')

    def i_sal(self, a, ins):
        self.shift(a, ins, 'shl')

    def i_shr(self, a, ins):
        self.shift(a, ins, 'shr')

    def i_sar(self, a, ins):
        self.shift(a, ins, 'sar')

    def rotate(self, a, ins, kind):
        size = self.opsize(ins, 0)
        t = UTYPE[size]
        if ins.op_count == 1:
            cnt = '1u'
        elif ins.op1_kind == OK.REGISTER:
            cnt = '(%s & 31u)' % self.rd(ins, 1)
        else:
            cnt = '%du' % (ins.immediate(1) & 31)
        need = self.need_flags(a)
        sb = size - 1
        if kind in ('rol', 'ror'):
            self.emit('fa = %s; fb = %s %% %du;' % (self.rd(ins, 0), cnt, size))
            if kind == 'rol':
                res = '(%s)((fa << fb) | (fa >> ((%d - fb) %% %d)))' % (t, size, size)
            else:
                res = '(%s)((fa >> fb) | (fa << ((%d - fb) %% %d)))' % (t, size, size)
            self.emit('if (%s) { fr = %s; %s' % (cnt, res, self.wr(ins, 0, 'fr')))
            if need & RF.CF:
                self.emit('  cf = %s;' % ('fr & 1u' if kind == 'rol' else '(fr >> %d) & 1u' % sb))
            if need & RF.OF:
                self.emit('  of = %s;' % ('((fr >> %d) ^ fr) & 1u' % sb if kind == 'rol' else
                                          '((fr >> %d) ^ (fr >> %d)) & 1u' % (sb, sb - 1)))
            self.emit('}')
            return
        # rcl / rcr through carry: (size+1)-bit rotation
        self.emit('fa = %s; fb = %s %% %du;' % (self.rd(ins, 0), cnt, size + 1))
        self.emit('if (fb) { uint64_t v = ((uint64_t)cf << %d) | fa; uint64_t mk = (1ull << %d) - 1;' % (size, size + 1))
        if kind == 'rcr':
            self.emit('  uint32_t o1 = ((fa >> %d) & 1u) ^ cf;' % sb)
            self.emit('  v = ((v >> fb) | (v << (%d - fb))) & mk;' % (size + 1))
        else:
            self.emit('  v = ((v << fb) | (v >> (%d - fb))) & mk;' % (size + 1))
        self.emit('  fr = (%s)v; %s cf = (uint32_t)(v >> %d) & 1u;' % (t, self.wr(ins, 0, 'fr'), size))
        if kind == 'rcr':
            self.emit('  of = o1;')
        else:
            self.emit('  of = ((fr >> %d) & 1u) ^ cf;' % sb)
        self.emit('}')

    def i_rol(self, a, ins):
        self.rotate(a, ins, 'rol')

    def i_ror(self, a, ins):
        self.rotate(a, ins, 'ror')

    def i_rcl(self, a, ins):
        self.rotate(a, ins, 'rcl')

    def i_rcr(self, a, ins):
        self.rotate(a, ins, 'rcr')

    def i_shld(self, a, ins):
        self.dshift(a, ins, 'shld')

    def i_shrd(self, a, ins):
        self.dshift(a, ins, 'shrd')

    def dshift(self, a, ins, kind):
        if self.opsize(ins, 0) != 32:
            raise Unsupported('16-bit double shift')
        if ins.op2_kind == OK.REGISTER:
            cnt = '(%s & 31u)' % self.rd(ins, 2)
        else:
            cnt = '%du' % (ins.immediate(2) & 31)
        src = self.rd(ins, 1)
        self.emit('fa = %s; fb = %s; if (fb) {' % (self.rd(ins, 0), cnt))
        if kind == 'shld':
            self.emit('  fr = (fa << fb) | (%s >> (32 - fb)); cf = (fa >> (32 - fb)) & 1u;' % src)
        else:
            self.emit('  fr = (fa >> fb) | (%s << (32 - fb)); cf = (fa >> (fb - 1)) & 1u;' % src)
        self.emit('  %s zf = (fr == 0); sf = fr >> 31; pf = PF8(fr); of = ((fa ^ fr) >> 31) & 1u; }' %
                  self.wr(ins, 0, 'fr'))

    def i_imul(self, a, ins):
        if ins.op_count == 1:
            size = self.opsize(ins, 0)
            if size == 32:
                self.emit('{ int64_t p = (int64_t)(int32_t)eax * (int64_t)(int32_t)%s; eax = (uint32_t)p; '
                          'edx = (uint32_t)((uint64_t)p >> 32); fr = eax; fb = (p != (int64_t)(int32_t)eax); }' % self.rd(ins, 0))
            elif size == 16:
                self.emit('{ int32_t p = (int32_t)(int16_t)eax * (int32_t)(int16_t)%s; '
                          'eax = (eax & 0xFFFF0000u) | (uint16_t)p; edx = (edx & 0xFFFF0000u) | (uint16_t)((uint32_t)p >> 16); '
                          'fr = (uint16_t)p; fb = (p != (int32_t)(int16_t)p); }' % self.rd(ins, 0))
            else:
                self.emit('{ int32_t p = (int32_t)(int8_t)eax * (int32_t)(int8_t)%s; '
                          'eax = (eax & 0xFFFF0000u) | (uint16_t)p; fr = (uint8_t)p; fb = (p != (int32_t)(int8_t)p); }' % self.rd(ins, 0))
            self.emit_flags(a, 'mul', size)
            return
        size = self.opsize(ins, 0)
        if size not in (16, 32):
            raise Unsupported('imul %d-bit' % size)
        if ins.op_count == 2:
            x, y = self.rd(ins, 0), self.rd(ins, 1)
        else:
            x, y = self.rd(ins, 1), '0x%xu' % (ins.immediate(2) & ((1 << size) - 1))
        st = STYPE[size]
        self.emit('{ int64_t p = (int64_t)(%s)%s * (int64_t)(%s)%s; fr = (%s)p; '
                  'fb = (p != (int64_t)(%s)fr); %s }' % (st, x, st, y, UTYPE[size], st, self.wr(ins, 0, 'fr')))
        self.emit_flags(a, 'mul', size)

    def i_mul(self, a, ins):
        size = self.opsize(ins, 0)
        if size == 32:
            self.emit('{ uint64_t p = (uint64_t)eax * (uint64_t)%s; eax = (uint32_t)p; edx = (uint32_t)(p >> 32); '
                      'fr = eax; fb = edx; }' % self.rd(ins, 0))
        elif size == 16:
            self.emit('{ uint32_t p = (uint32_t)(uint16_t)eax * (uint32_t)%s; eax = (eax & 0xFFFF0000u) | (uint16_t)p; '
                      'edx = (edx & 0xFFFF0000u) | (p >> 16); fr = (uint16_t)p; fb = p >> 16; }' % self.rd(ins, 0))
        else:
            self.emit('{ uint32_t p = (uint32_t)(uint8_t)eax * (uint32_t)%s; eax = (eax & 0xFFFF0000u) | (uint16_t)p; '
                      'fr = (uint8_t)p; fb = p >> 8; }' % self.rd(ins, 0))
        self.emit_flags(a, 'mul', size)

    def i_div(self, a, ins):
        size = self.opsize(ins, 0)
        d = self.rd(ins, 0)
        if size == 32:
            self.emit('{ uint32_t d = %s; uint64_t n = ((uint64_t)edx << 32) | eax; if (d == 0 || n / d > 0xFFFFFFFFull) '
                      'divide_error(0x%xu); eax = (uint32_t)(n / d); edx = (uint32_t)(n %% d); }' % (d, a))
        elif size == 8:
            self.emit('{ uint32_t d = %s; uint32_t n = (uint16_t)eax; if (d == 0 || n / d > 0xFF) divide_error(0x%xu); '
                      'eax = (eax & 0xFFFF0000u) | ((n %% d) << 8) | (n / d); }' % (d, a))
        else:
            self.emit('{ uint32_t d = %s; uint32_t n = ((edx & 0xFFFFu) << 16) | (uint16_t)eax; '
                      'if (d == 0 || n / d > 0xFFFF) divide_error(0x%xu); eax = (eax & 0xFFFF0000u) | (n / d); '
                      'edx = (edx & 0xFFFF0000u) | (n %% d); }' % (d, a))

    def i_idiv(self, a, ins):
        size = self.opsize(ins, 0)
        d = self.rd(ins, 0)
        if size == 32:
            self.emit('{ int32_t d = (int32_t)%s; int64_t n = (int64_t)(((uint64_t)edx << 32) | eax); '
                      'if (d == 0) divide_error(0x%xu); int64_t q = n / d; if (q != (int32_t)q) divide_error(0x%xu); '
                      'eax = (uint32_t)q; edx = (uint32_t)(n %% d); }' % (d, a, a))
        elif size == 8:
            self.emit('{ int32_t d = (int8_t)%s; int32_t n = (int16_t)eax; if (d == 0) divide_error(0x%xu); '
                      'int32_t q = n / d; if (q != (int8_t)q) divide_error(0x%xu); '
                      'eax = (eax & 0xFFFF0000u) | ((uint32_t)(uint8_t)(n %% d) << 8) | (uint8_t)q; }' % (d, a, a))
        else:
            self.emit('{ int32_t d = (int16_t)%s; int32_t n = (int32_t)(((edx & 0xFFFFu) << 16) | (uint16_t)eax); '
                      'if (d == 0) divide_error(0x%xu); int32_t q = n / d; if (q != (int16_t)q) divide_error(0x%xu); '
                      'eax = (eax & 0xFFFF0000u) | (uint16_t)q; edx = (edx & 0xFFFF0000u) | (uint16_t)(n %% d); }' % (d, a, a))

    # --- flags-only / misc
    def i_cld(self, a, ins):
        self.emit('cpu.df = 0;')

    def i_std(self, a, ins):
        self.emit('cpu.df = 1;')

    def i_clc(self, a, ins):
        self.emit('cf = 0;')

    def i_stc(self, a, ins):
        self.emit('cf = 1;')

    def i_cmc(self, a, ins):
        self.emit('cf ^= 1u;')

    def i_sahf(self, a, ins):
        self.emit('{ uint32_t h = (eax >> 8) & 0xFFu; cf = h & 1u; pf = (h >> 2) & 1u; af = (h >> 4) & 1u; '
                  'zf = (h >> 6) & 1u; sf = (h >> 7) & 1u; }')

    def i_lahf(self, a, ins):
        self.emit('eax = (eax & 0xFFFF00FFu) | ((cf | 2u | (pf << 2) | (af << 4) | (zf << 6) | (sf << 7)) << 8);')

    def i_pushfd(self, a, ins):
        self.emit('{ uint32_t v = cpu.eflags_hi | 2u | cf | (pf << 2) | (af << 4) | (zf << 6) | (sf << 7) | '
                  '(cpu.df << 10) | (of << 11); esp -= 4; wr32(esp, v); }')

    def i_popfd(self, a, ins):
        self.emit('{ uint32_t v = rd32(esp); esp += 4; cf = v & 1u; pf = (v >> 2) & 1u; af = (v >> 4) & 1u; '
                  'zf = (v >> 6) & 1u; sf = (v >> 7) & 1u; cpu.df = (v >> 10) & 1u; of = (v >> 11) & 1u; '
                  'cpu.eflags_hi = v & 0x003F7200u; }')

    def i_cpuid(self, a, ins):
        self.emit('hle_cpuid(&eax, &ebx, &ecx, &edx);')

    def i_rdtsc(self, a, ins):
        self.emit('{ uint64_t t = hle_rdtsc(); eax = (uint32_t)t; edx = (uint32_t)(t >> 32); }')

    def i_int3(self, a, ins):
        self.emit('SYNC_OUT(); trap_int(0x%xu, 3); return;' % a)

    def i_int(self, a, ins):
        self.emit('SYNC_OUT(); trap_int(0x%xu, %d); return;' % (a, ins.immediate(0)))

    def i_hlt(self, a, ins):
        self.emit('SYNC_OUT(); trap_int(0x%xu, -1); return;' % a)

    def i_ud2(self, a, ins):
        self.emit('SYNC_OUT(); trap_int(0x%xu, -2); return;' % a)

    # --- conditional
    def jcc(self, a, ins):
        cc = CC_OF[ins.mnemonic]
        self.emit('if %s { %s }' % (self.wrap(self.cond_expr(a, cc)), self.goto_or_tail(ins.near_branch_target)))

    @staticmethod
    def wrap(e):
        return e if e.startswith('(') and e.endswith(')') and e.count('(') == 1 else '(%s)' % e

    def setcc(self, a, ins):
        cc = CC_OF[ins.mnemonic]
        self.emit(self.wr(ins, 0, '(%s ? 1u : 0u)' % self.wrap(self.cond_expr(a, cc))))

    def i_jecxz(self, a, ins):
        self.emit('if (ecx == 0) { %s }' % self.goto_or_tail(ins.near_branch_target))

    def i_jmp(self, a, ins):
        if ins.flow_control == FC.UNCONDITIONAL_BRANCH:
            self.emit(self.goto_or_tail(ins.near_branch_target))
            return
        # indirect
        imp = self.ctx.import_index(ins)
        if imp is not None:
            self.emit('SYNC_OUT(); CALL_IMPORT(%d); return;' % imp)
            return
        jt = self.fn.jtables.get(a)
        if jt:
            disp, targets, how = jt
            cases = ' '.join('case 0x%xu: goto %s;' % (t, self.label(t)) for t in sorted(set(targets)) if t in self.fn.insns)
            self.emit('{ uint32_t t = %s; /* table %#x, %s */' % (self.rd(ins, 0, 32), disp, how))
            self.emit('  switch (t) { %s default: SYNC_OUT(); jump_indirect(t, 0x%xu); return; } }' % (cases, a))
            return
        self.emit('{ uint32_t t = %s; SYNC_OUT(); jump_indirect(t, 0x%xu); return; }' % (self.rd(ins, 0, 32), a))

    def i_call(self, a, ins):
        self.call_target(a, ins)

    def i_ret(self, a, ins):
        n = ins.immediate(0) if ins.op_count else 0
        if self.ret_flags:
            self.emit('FLAGS_TO_CPU();')
        self.emit('cpu.ret_addr = rd32(esp); esp += %du; SYNC_OUT(); return;' % (4 + n))

    # --- string instructions
    def strop(self, a, ins, op, size):
        step = size // 8
        rep = ins.has_rep_prefix or ins.has_repe_prefix
        repne = ins.has_repne_prefix
        d = '(cpu.df ? -%d : %d)' % (step, step)
        t = UTYPE[size]
        acc = {8: '(uint8_t)eax', 16: '(uint16_t)eax', 32: 'eax'}[size]
        if op == 'movs':
            body = 'wr%d(edi, rd%d(esi)); esi += %s; edi += %s;' % (size, size, d, d)
            if rep:
                self.emit('{ if (!cpu.df && (uint32_t)(edi - esi) >= ecx * %du) { guest_memmove(edi, esi, ecx * %du); '
                          'esi += ecx * %du; edi += ecx * %du; ecx = 0; } else while (ecx) { %s ecx--; } }' %
                          (step, step, step, step, body))
            else:
                self.emit(body)
            return
        if op == 'stos':
            body = 'wr%d(edi, %s); edi += %s;' % (size, acc, d)
            if rep:
                if size == 8:
                    self.emit('{ if (!cpu.df) { guest_memset(edi, (uint8_t)eax, ecx); edi += ecx; ecx = 0; } '
                              'else while (ecx) { %s ecx--; } }' % body)
                else:
                    self.emit('{ while (ecx) { %s ecx--; } }' % body)
            else:
                self.emit(body)
            return
        if op == 'lods':
            if rep or repne:
                raise Unsupported('rep lods')
            w = {8: 'eax = (eax & 0xFFFFFF00u) | rd8(esi);', 16: 'eax = (eax & 0xFFFF0000u) | rd16(esi);',
                 32: 'eax = rd32(esi);'}[size]
            self.emit('%s esi += %s;' % (w, d))
            return
        if op in ('scas', 'cmps'):
            if op == 'scas':
                one = 'fa = %s; fb = rd%d(edi); edi += %s;' % (acc, size, d)
            else:
                one = 'fa = rd%d(esi); fb = rd%d(edi); esi += %s; edi += %s;' % (size, size, d, d)
            if rep or repne:
                stop = 'fa == fb' if repne else 'fa != fb'
                self.emit('if (ecx) { do { %s ecx--; if (%s) break; } while (ecx); fr = (%s)(fa - fb);' % (one, stop, t))
                self.emit_flags(a, 'sub', size)
                self.emit('}')
            else:
                self.emit('%s fr = (%s)(fa - fb);' % (one, t))
                self.emit_flags(a, 'sub', size)
            return
        raise Unsupported(op)

    def i_movsb(self, a, ins): self.strop(a, ins, 'movs', 8)
    def i_movsw(self, a, ins): self.strop(a, ins, 'movs', 16)
    def i_stosb(self, a, ins): self.strop(a, ins, 'stos', 8)
    def i_stosw(self, a, ins): self.strop(a, ins, 'stos', 16)
    def i_stosd(self, a, ins): self.strop(a, ins, 'stos', 32)
    def i_lodsb(self, a, ins): self.strop(a, ins, 'lods', 8)
    def i_lodsw(self, a, ins): self.strop(a, ins, 'lods', 16)
    def i_lodsd(self, a, ins): self.strop(a, ins, 'lods', 32)
    def i_scasb(self, a, ins): self.strop(a, ins, 'scas', 8)
    def i_scasw(self, a, ins): self.strop(a, ins, 'scas', 16)
    def i_scasd(self, a, ins): self.strop(a, ins, 'scas', 32)
    def i_cmpsb(self, a, ins): self.strop(a, ins, 'cmps', 8)
    def i_cmpsw(self, a, ins): self.strop(a, ins, 'cmps', 16)

    def i_movsd(self, a, ins):
        if ins.op_count == 0 or ins.op0_kind in (OK.MEMORY_ESDI, OK.MEMORY_SEG_ESI, OK.MEMORY_SEG_DI, OK.MEMORY_ESEDI):
            self.strop(a, ins, 'movs', 32)
        else:
            raise Unsupported('SSE movsd')

    def i_cmpsd(self, a, ins):
        if ins.op_count == 0 or ins.op0_kind in (OK.MEMORY_SEG_ESI, OK.MEMORY_ESEDI, OK.MEMORY_ESDI):
            self.strop(a, ins, 'cmps', 32)
        else:
            raise Unsupported('SSE cmpsd')

    # ---------------------------------------------------------------- x87
    def fmem(self, ins):
        """(kind, expr) for an x87 memory operand read as double."""
        ms = ins.memory_size
        ad = self.addr(ins)
        if ms == MS.FLOAT32:
            return 'f32', '(double)rdf32(%s)' % ad
        if ms == MS.FLOAT64:
            return 'f64', 'rdf64(%s)' % ad
        if ms == MS.FLOAT80:
            return 'f80', 'rdf80(%s)' % ad
        if ms == MS.INT16:
            return 'i16', '(double)(int16_t)rd16(%s)' % ad
        if ms == MS.INT32:
            return 'i32', '(double)(int32_t)rd32(%s)' % ad
        if ms == MS.INT64:
            return 'i64', '(double)(int64_t)rd64(%s)' % ad
        raise Unsupported('x87 memory size %s' % ms)

    def st(self, ins, i):
        r = ins.op_register(i)
        if r not in ST_REGS:
            raise Unsupported('x87 operand')
        return ST_REGS[r]

    def farith(self, a, ins, op, rev=False, pop=False):
        # forms: op m32/m64/mint ; op st0, st(i) ; op st(i), st0 ; opp st(i), st0
        if ins.op_count == 1 and ins.op0_kind == OK.MEMORY:
            _, src = self.fmem(ins)
            dst = 'ST(0)'
            srcv = src
        elif ins.op_count == 2:
            d, s = self.st(ins, 0), self.st(ins, 1)
            dst, srcv = 'ST(%d)' % d, 'ST(%d)' % s
        elif ins.op_count == 0:
            dst, srcv = 'ST(1)', 'ST(0)'
            pop = True
        else:
            raise Unsupported('x87 arith form')
        if op == '-' and rev:
            expr = '%s - %s' % (srcv, dst)
        elif op == '/' and rev:
            expr = '%s / %s' % (srcv, dst)
        else:
            expr = '%s %s %s' % (dst, op, srcv)
        self.emit('%s = FPREC(%s);%s' % (dst, expr, ' fpop();' if pop else ''))

    def i_fadd(self, a, ins): self.farith(a, ins, '+')
    def i_faddp(self, a, ins): self.farith(a, ins, '+', pop=True)
    def i_fiadd(self, a, ins): self.farith(a, ins, '+')
    def i_fmul(self, a, ins): self.farith(a, ins, '*')
    def i_fmulp(self, a, ins): self.farith(a, ins, '*', pop=True)
    def i_fimul(self, a, ins): self.farith(a, ins, '*')
    def i_fsub(self, a, ins): self.farith(a, ins, '-')
    def i_fsubp(self, a, ins): self.farith(a, ins, '-', pop=True)
    def i_fisub(self, a, ins): self.farith(a, ins, '-')
    def i_fsubr(self, a, ins): self.farith(a, ins, '-', rev=True)
    def i_fsubrp(self, a, ins): self.farith(a, ins, '-', rev=True, pop=True)
    def i_fisubr(self, a, ins): self.farith(a, ins, '-', rev=True)
    def i_fdiv(self, a, ins): self.farith(a, ins, '/')
    def i_fdivp(self, a, ins): self.farith(a, ins, '/', pop=True)
    def i_fidiv(self, a, ins): self.farith(a, ins, '/')
    def i_fdivr(self, a, ins): self.farith(a, ins, '/', rev=True)
    def i_fdivrp(self, a, ins): self.farith(a, ins, '/', rev=True, pop=True)
    def i_fidivr(self, a, ins): self.farith(a, ins, '/', rev=True)

    def i_fld(self, a, ins):
        if ins.op0_kind == OK.MEMORY:
            self.emit('fpush(%s);' % self.fmem(ins)[1])
        else:
            self.emit('{ double t = ST(%d); fpush(t); }' % self.st(ins, 0))

    def i_fild(self, a, ins):
        self.emit('fpush(%s);' % self.fmem(ins)[1])

    def fstore(self, a, ins, pop):
        if ins.op0_kind == OK.MEMORY:
            ms = ins.memory_size
            ad = self.addr(ins)
            if ms == MS.FLOAT32:
                self.emit('wrf32(%s, fround_f32(ST(0)));' % ad)
            elif ms == MS.FLOAT64:
                self.emit('wrf64(%s, ST(0));' % ad)
            elif ms == MS.FLOAT80:
                self.emit('wrf80(%s, ST(0));' % ad)
            else:
                raise Unsupported('fst size')
        else:
            self.emit('ST(%d) = ST(0);' % self.st(ins, 0))
        if pop:
            self.emit('fpop();')

    def i_fst(self, a, ins): self.fstore(a, ins, False)
    def i_fstp(self, a, ins): self.fstore(a, ins, True)

    def fistore(self, a, ins, pop, trunc=False):
        ms = ins.memory_size
        ad = self.addr(ins)
        fn = {MS.INT16: ('wr16', 'fist16'), MS.INT32: ('wr32', 'fist32'), MS.INT64: ('wr64', 'fist64')}.get(ms)
        if fn is None:
            raise Unsupported('fist size')
        self.emit('%s(%s, %s(ST(0)%s));%s' % (fn[0], ad, fn[1], ', 1' if trunc else ', 0', ' fpop();' if pop else ''))

    def i_fist(self, a, ins): self.fistore(a, ins, False)
    def i_fistp(self, a, ins): self.fistore(a, ins, True)
    def i_fisttp(self, a, ins): self.fistore(a, ins, True, trunc=True)

    def fcompare(self, a, ins, pops):
        if ins.op_count == 0:
            src = 'ST(1)'
        elif ins.op0_kind == OK.MEMORY:
            src = self.fmem(ins)[1]
        elif ins.op_count == 2:
            src = 'ST(%d)' % self.st(ins, 1)
        else:
            src = 'ST(%d)' % self.st(ins, 0)
        self.emit('fcom_set(ST(0), %s);%s' % (src, ' fpop();' * pops))

    def i_fcom(self, a, ins): self.fcompare(a, ins, 0)
    def i_fcomp(self, a, ins): self.fcompare(a, ins, 1)
    def i_fcompp(self, a, ins): self.fcompare(a, ins, 2)
    def i_fucom(self, a, ins): self.fcompare(a, ins, 0)
    def i_fucomp(self, a, ins): self.fcompare(a, ins, 1)
    def i_fucompp(self, a, ins): self.fcompare(a, ins, 2)
    def i_ficom(self, a, ins): self.fcompare(a, ins, 0)
    def i_ficomp(self, a, ins): self.fcompare(a, ins, 1)

    def i_ftst(self, a, ins):
        self.emit('fcom_set(ST(0), 0.0);')

    def i_fxam(self, a, ins):
        self.emit('fxam_set();')

    def i_fnstsw(self, a, ins):
        if ins.op0_kind == OK.REGISTER:
            self.emit('eax = (eax & 0xFFFF0000u) | fsw_get();')
        else:
            self.emit('wr16(%s, fsw_get());' % self.addr(ins))

    def i_fstsw(self, a, ins):
        self.i_fnstsw(a, ins)

    def i_fnstcw(self, a, ins):
        self.emit('wr16(%s, cpu.fcw);' % self.addr(ins))

    def i_fstcw(self, a, ins):
        self.i_fnstcw(a, ins)

    def i_fldcw(self, a, ins):
        self.emit('fldcw_set(rd16(%s));' % self.addr(ins))

    def i_fnclex(self, a, ins):
        self.emit('cpu.fsw &= 0x7F00u;')

    def i_fclex(self, a, ins):
        self.i_fnclex(a, ins)

    def i_fninit(self, a, ins):
        self.emit('fpu_init();')

    def i_finit(self, a, ins):
        self.i_fninit(a, ins)

    def i_fnsave(self, a, ins):
        self.emit('fpu_save(%s); fpu_init();' % self.addr(ins))

    def i_fsave(self, a, ins):
        self.i_fnsave(a, ins)

    def i_frstor(self, a, ins):
        self.emit('fpu_restore(%s);' % self.addr(ins))

    def i_fxch(self, a, ins):
        i = self.st(ins, 1) if ins.op_count == 2 else (self.st(ins, 0) if ins.op_count == 1 else 1)
        if i == 0 and ins.op_count == 2:
            i = self.st(ins, 0)
        self.emit('{ double t = ST(0); ST(0) = ST(%d); ST(%d) = t; }' % (i, i))

    def fconst(self, v):
        self.emit('fpush(%s);' % v)

    def i_fld1(self, a, ins): self.fconst('1.0')
    def i_fldz(self, a, ins): self.fconst('0.0')
    def i_fldpi(self, a, ins): self.fconst('FPU_PI')
    def i_fldl2e(self, a, ins): self.fconst('FPU_L2E')
    def i_fldl2t(self, a, ins): self.fconst('FPU_L2T')
    def i_fldlg2(self, a, ins): self.fconst('FPU_LG2')
    def i_fldln2(self, a, ins): self.fconst('FPU_LN2')

    def i_fchs(self, a, ins): self.emit('ST(0) = -ST(0);')
    def i_fabs(self, a, ins): self.emit('ST(0) = fabs(ST(0));')
    def i_fsqrt(self, a, ins): self.emit('ST(0) = FPREC(sqrt(ST(0)));')
    # Precision control rounds only fadd/fsub/fmul/fdiv/fsqrt results (SDM vol. 1 8.1.5.2); the
    # transcendentals and fscale deliver full-width results whatever the precision, so no FPREC.
    def i_fsin(self, a, ins): self.emit('ST(0) = sin(ST(0)); cpu.fsw &= ~0x0400u;')
    def i_fcos(self, a, ins): self.emit('ST(0) = cos(ST(0)); cpu.fsw &= ~0x0400u;')
    def i_fptan(self, a, ins): self.emit('ST(0) = tan(ST(0)); cpu.fsw &= ~0x0400u; fpush(1.0);')
    def i_fpatan(self, a, ins): self.emit('ST(1) = atan2(ST(1), ST(0)); fpop();')
    def i_fyl2x(self, a, ins): self.emit('ST(1) = ST(1) * log2(ST(0)); fpop();')
    # 2^x - 1 as expm1(x ln 2): exp2(x) - 1.0 cancels for small |x| (x87 keeps full relative accuracy)
    def i_f2xm1(self, a, ins): self.emit('ST(0) = expm1(ST(0) * 0.69314718055994530942);')
    def i_fscale(self, a, ins): self.emit('ST(0) = ldexp(ST(0), (int)trunc(ST(1)));')
    def i_frndint(self, a, ins): self.emit('ST(0) = fround_int(ST(0));')
    def i_fprem(self, a, ins): self.emit('ST(0) = fmod(ST(0), ST(1)); cpu.fsw &= ~0x0400u;')
    def i_fdecstp(self, a, ins): self.emit('cpu.ftop = (cpu.ftop - 1) & 7;')
    def i_fincstp(self, a, ins): self.emit('cpu.ftop = (cpu.ftop + 1) & 7;')

    def i_ffree(self, a, ins):
        pass

    def i_fnop(self, a, ins):
        pass


# setcc and jcc handlers
for _cc in ['o', 'no', 'b', 'ae', 'e', 'ne', 'be', 'a', 's', 'ns', 'p', 'np', 'l', 'ge', 'le', 'g']:
    setattr(FuncLifter, 'i_j' + _cc, FuncLifter.jcc)
    setattr(FuncLifter, 'i_set' + _cc, FuncLifter.setcc)
