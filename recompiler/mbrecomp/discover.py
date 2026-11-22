"""Code discovery: recursive descent over guest functions.

A *function* is an entry address plus every instruction reachable from it through
intra-procedural control flow (fall-through, conditional and unconditional jumps,
resolved jump tables). Calls end nothing: the call target becomes another function
entry and decoding continues after the call unless the target never returns.
A jump to another function's entry is a tail call. A jump into the middle of another
function simply pulls those instructions into this function as well (they are
emitted twice; that is correct and rare).

Seeds (BROWSER_PORT_PLAN.md §4.1): the PE entry point, every .text address used as
an immediate operand, code pointers found in data sections, an optional list of
Ghidra function starts, and an optional hand-written seed list.
"""
import struct
from dataclasses import dataclass, field

import iced_x86 as X

FC = X.FlowControl
OK = X.OpKind
R = X.Register

# Imports that never return.
NORETURN_IMPORTS = {'ExitProcess', 'ExitThread', 'FatalAppExitA', 'FatalExit', 'RaiseException'}


@dataclass
class Func:
    entry: int
    insns: dict = field(default_factory=dict)       # addr -> iced Instruction
    labels: set = field(default_factory=set)         # addresses that are jump targets
    calls: set = field(default_factory=set)          # direct call targets (guest)
    tails: set = field(default_factory=set)          # tail-jump targets (other function entries)
    jtables: dict = field(default_factory=dict)      # jmp addr -> (table addr, [targets], how)
    problems: list = field(default_factory=list)
    returns: bool = False                            # some path reaches a ret
    noreturn_calls: set = field(default_factory=set) # call sites treated as not returning


class Discovery:
    def __init__(self, pe, log=print):
        self.pe = pe
        self.log = log
        t = pe.text
        self.text_lo, self.text_hi = t.va, t.va + t.vsize
        self.text_bytes = pe.bytes_at(t.va, t.vsize)
        self.iat = {imp.slot: imp for imp in pe.imports}
        self.decode_cache = {}
        self.funcs = {}
        self.seed_reasons = {}
        self.noreturn = set()          # guest function entries known not to return
        self.data_refs = []            # (where, target) code pointers found in data

    # ---------------- decoding ----------------
    def decode(self, addr):
        ins = self.decode_cache.get(addr)
        if ins is None:
            if not (self.text_lo <= addr < self.text_hi):
                return None
            off = addr - self.text_lo
            dec = X.Decoder(32, self.text_bytes[off:off + 16], ip=addr)
            ins = dec.decode()
            self.decode_cache[addr] = ins
        return ins

    def in_text(self, a):
        return self.text_lo <= a < self.text_hi

    def iat_import(self, ins):
        """Import referenced by `call/jmp dword ptr [abs]`, or None."""
        if ins.op_count >= 1 and ins.op0_kind == OK.MEMORY and ins.memory_base == R.NONE \
                and ins.memory_index == R.NONE:
            return self.iat.get(ins.memory_displacement)
        return None

    # ---------------- seeds ----------------
    def add_seed(self, addr, why):
        if not self.in_text(addr):
            return
        if addr not in self.seed_reasons:
            self.seed_reasons[addr] = why

    def scan_immediates(self, insn_addrs):
        """Code addresses used as immediates (push imm32, mov r/m32, imm32)."""
        found = []
        for a in sorted(insn_addrs):
            ins = self.decode_cache[a]
            for i in range(ins.op_count):
                k = ins.op_kind(i)
                if k in (OK.IMMEDIATE32, OK.IMMEDIATE8TO32):
                    v = ins.immediate(i) & 0xFFFFFFFF
                    if self.in_text(v) and ins.mnemonic in (X.Mnemonic.PUSH, X.Mnemonic.MOV):
                        found.append((a, v))
        return found

    def scan_data_pointers(self):
        """Dwords in non-code sections that point into .text."""
        out = []
        for s in self.pe.sections:
            if s.executable or s.name == '.rsrc':
                continue
            lo = s.va
            hi = s.va + min(s.vsize, s.raw_size) if s.raw_size else s.va
            for a in range(lo, hi - 3, 4):
                v = self.pe.u32(a)
                if self.in_text(v):
                    out.append((a, v))
        return out

    # ---------------- jump tables ----------------
    def resolve_jtable(self, fn, ins, ends):
        """`jmp dword ptr [idx*4 + disp]`: bound the index from the instructions before it.

        Walks back along the linear predecessors already decoded in this function:
          cmp idx, N  (+ ja)          -> N+1 entries
          and idx, M                  -> M+1 entries
          mov{zx} idx8, [r + BYTETAB] -> index comes from a byte table indexed by r
        Otherwise scans the maximal run of code pointers around disp in both
        directions (MSVC's memcpy uses negative and offset indices) and reports it.
        """
        if not (ins.op0_kind == OK.MEMORY and ins.memory_base == R.NONE and
                ins.memory_index != R.NONE and ins.memory_index_scale == 4):
            fn.problems.append('indirect jump at %#x is not a table jump: %s' % (ins.ip, ins))
            return None
        disp = ins.memory_displacement
        idx = full_reg(ins.memory_index)
        count = None
        how = None
        byte_tab = None
        cur = ins.ip
        for _ in range(12):
            p = ends.get(cur)
            if p is None:
                break
            cur = p.ip
            m = p.mnemonic
            w0 = p.op_count > 0 and p.op0_kind == OK.REGISTER and full_reg(p.op0_register) == idx
            if m in (X.Mnemonic.MOVZX, X.Mnemonic.MOV) and w0 and p.op1_kind == OK.MEMORY and \
                    p.memory_size in (X.MemorySize.UINT8, X.MemorySize.INT8) and p.memory_index == R.NONE \
                    and p.memory_base != R.NONE and byte_tab is None:
                byte_tab = p.memory_displacement
                idx = full_reg(p.memory_base)
                continue
            if m == X.Mnemonic.CMP and w0 and p.op1_kind in (OK.IMMEDIATE8, OK.IMMEDIATE32, OK.IMMEDIATE8TO32):
                n = (p.immediate(1) & 0xFFFFFFFF) + 1
                if n > 4096:
                    break
                if byte_tab is not None:
                    vals = [self.pe.u8(byte_tab + i) for i in range(n)]
                    count = max(vals) + 1
                    how = 'cmp bound + byte table %#x[%d]' % (byte_tab, n)
                else:
                    count = n
                    how = 'cmp bound'
                break
            if m == X.Mnemonic.AND and w0 and p.op1_kind in (OK.IMMEDIATE8, OK.IMMEDIATE32, OK.IMMEDIATE8TO32) \
                    and byte_tab is None:
                mask = p.immediate(1) & 0xFFFFFFFF
                if mask < 256:
                    count = mask + 1
                    how = 'and mask'
                break
            if w0 and m not in (X.Mnemonic.CMP, X.Mnemonic.TEST):
                break   # index computed some other way
        if count is not None:
            targets = [self.pe.u32(disp + 4 * i) for i in range(count)]
            bad = [t for t in targets if not self.in_text(t)]
            targets = [t for t in targets if self.in_text(t)]
            if bad:
                how += ', %d non-code entries skipped' % len(bad)
            return disp, targets, how
        # heuristic: maximal run of code pointers near disp, both directions
        def ok(v):
            return self.in_text(v) and abs(v - ins.ip) < 0x4000
        targets = []
        k = 0
        while k < 256 and ok(self.pe.u32(disp + 4 * k)):
            targets.append(self.pe.u32(disp + 4 * k))
            k += 1
        k = -1
        while k > -64 and ok(self.pe.u32(disp + 4 * k)):
            targets.append(self.pe.u32(disp + 4 * k))
            k -= 1
        how = 'heuristic scan'
        fn.problems.append('jump table at %#x (disp %#x) bounded heuristically: %d targets' % (ins.ip, disp, len(targets)))
        return disp, sorted(set(targets)), how

    # ---------------- per-function exploration ----------------
    def explore(self, entry):
        fn = Func(entry)
        ends = {}
        work = [entry]
        fn.labels.add(entry)
        while work:
            a = work.pop()
            while True:
                if a in fn.insns:
                    break
                ins = self.decode(a)
                if ins is None:
                    fn.problems.append('flow leaves .text at %#x' % a)
                    break
                if ins.is_invalid:
                    fn.problems.append('invalid instruction at %#x' % a)
                    break
                fn.insns[a] = ins
                nxt = a + ins.len
                ends[nxt] = ins
                fc = ins.flow_control
                if fc == FC.NEXT:
                    a = nxt
                    continue
                if fc == FC.RETURN:
                    fn.returns = True
                    break
                if fc == FC.CONDITIONAL_BRANCH:
                    t = ins.near_branch_target
                    if ins.mnemonic in (X.Mnemonic.LOOP, X.Mnemonic.LOOPE, X.Mnemonic.LOOPNE, X.Mnemonic.JECXZ):
                        pass
                    fn.labels.add(t)
                    if t in self.funcs_entries and t != entry:
                        fn.tails.add(t)
                    else:
                        work.append(t)
                    a = nxt
                    continue
                if fc == FC.UNCONDITIONAL_BRANCH:
                    t = ins.near_branch_target
                    if t in self.funcs_entries and t != entry:
                        fn.tails.add(t)
                    else:
                        fn.labels.add(t)
                        work.append(t)
                    break
                if fc == FC.INDIRECT_BRANCH:
                    imp = self.iat_import(ins)
                    if imp is None:
                        jt = self.resolve_jtable(fn, ins, ends)
                        if jt:
                            fn.jtables[a] = jt
                            for t in jt[1]:
                                fn.labels.add(t)
                                work.append(t)
                    break
                if fc == FC.CALL:
                    t = ins.near_branch_target
                    fn.calls.add(t)
                    if t in self.noreturn:
                        fn.noreturn_calls.add(a)
                        break
                    a = nxt
                    continue
                if fc == FC.INDIRECT_CALL:
                    imp = self.iat_import(ins)
                    if imp is not None and imp.name in NORETURN_IMPORTS:
                        fn.noreturn_calls.add(a)
                        break
                    a = nxt
                    continue
                if fc == FC.INTERRUPT:
                    # int3 / int n: treat as a trap that ends the path
                    break
                if fc == FC.EXCEPTION:  # ud2 etc.
                    break
                if fc == FC.XBEGIN_XABORT_XEND:
                    fn.problems.append('unsupported flow at %#x' % a)
                    break
                fn.problems.append('unhandled flow control %d at %#x' % (fc, a))
                break
        # a function "returns" if a ret is reachable or a tail call goes to a returning function
        return fn

    def run(self, seeds):
        """seeds: dict addr -> reason. Runs discovery to a fixpoint (including no-return analysis)."""
        for a, why in seeds.items():
            self.add_seed(a, why)
        prev_entries = None
        for it in range(16):
            self.funcs_entries = set(self.seed_reasons)
            prev_entries = set(self.funcs_entries)
            self.funcs = {}
            pending = sorted(self.seed_reasons)
            while pending:
                a = pending.pop()
                if a in self.funcs:
                    continue
                fn = self.explore(a)
                self.funcs[a] = fn
                for t in sorted(fn.calls | fn.tails):
                    if self.in_text(t) and t not in self.funcs and t not in self.funcs_entries:
                        self.funcs_entries.add(t)
                        self.seed_reasons.setdefault(t, 'call target')
                        pending.append(t)
                    elif self.in_text(t) and t not in self.funcs:
                        pending.append(t)
            # immediates and data pointers can add seeds
            all_insns = set()
            for fn in self.funcs.values():
                all_insns.update(fn.insns)
            added = 0
            for where, v in self.scan_immediates(all_insns):
                if v not in self.seed_reasons and self.plausible_entry(v):
                    self.seed_reasons[v] = 'immediate at %#x' % where
                    added += 1
            # noreturn fixpoint
            new_noreturn = self.compute_noreturn()
            if added == 0 and new_noreturn == self.noreturn and set(self.seed_reasons) == prev_entries:
                break
            self.noreturn = new_noreturn
            self.log('discovery pass %d: %d functions, +%d immediate seeds, %d no-return' %
                     (it, len(self.funcs), added, len(self.noreturn)))
        return self.funcs

    def plausible_entry(self, v):
        ins = self.decode(v)
        return ins is not None and not ins.is_invalid

    def compute_noreturn(self):
        """Functions with no reachable ret and no tail call to a returning function."""
        ret = {e for e, f in self.funcs.items() if f.returns}
        changed = True
        while changed:
            changed = False
            for e, f in self.funcs.items():
                if e in ret:
                    continue
                if any(t in ret or t not in self.funcs for t in f.tails) or \
                        any(True for a in f.insns if f.insns[a].flow_control == FC.INDIRECT_BRANCH and a not in f.jtables):
                    ret.add(e)
                    changed = True
        return {e for e in self.funcs if e not in ret}


GPR32 = {
    R.AL: R.EAX, R.AH: R.EAX, R.AX: R.EAX, R.EAX: R.EAX,
    R.CL: R.ECX, R.CH: R.ECX, R.CX: R.ECX, R.ECX: R.ECX,
    R.DL: R.EDX, R.DH: R.EDX, R.DX: R.EDX, R.EDX: R.EDX,
    R.BL: R.EBX, R.BH: R.EBX, R.BX: R.EBX, R.EBX: R.EBX,
    R.SP: R.ESP, R.ESP: R.ESP, R.BP: R.EBP, R.EBP: R.EBP,
    R.SI: R.ESI, R.ESI: R.ESI, R.DI: R.EDI, R.EDI: R.EDI,
}


def full_reg(r):
    return GPR32.get(r, r)


def load_ghidra_starts(index_dir):
    """Function entry addresses from a REA/Ghidra decompile_all export (functions/0x*.c)."""
    import os
    import re
    out = {}
    fdir = os.path.join(index_dir, 'functions')
    for name in sorted(os.listdir(fdir)):
        m = re.match(r'0x([0-9a-f]+)\.c$', name)
        if m:
            out[int(m.group(1), 16)] = 'ghidra'
    return out
