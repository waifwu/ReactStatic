#!/usr/bin/env python3
"""Inventory of what the lifter has to translate in mbr.exe.

    .venv/bin/python tools/inventory.py --exe GAME/mbr.exe [--ghidra DIR] --out out/inventory

Runs discovery exactly as the generator does (mbrecomp.__main__.discover_program), then
counts, over every instruction of every lifted function:
  * operand forms (mbrecomp/forms.py), with the functions that contain each;
  * shift/rotate immediate counts;
  * flag consumers (jcc/setcc): fused by the lifter with which setter and size, or
    reading flag locals, with the nearest flag writer before them;
  * flag setters whose flags the liveness pass keeps (which flags);
  * calls after which flags are live (flags handed back through cpu.flags);
  * x87 usage per function: transcendentals, control-word loads, constants, 80-bit and
    64-bit-integer memory forms, stack save/restore.

Writes inventory.txt (readable) and inventory.json (forms -> count, functions; used by
the test suite's coverage check). Both are derived from the user's exe: they stay in
out/ and are never committed.
"""
import argparse
import collections
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))

import iced_x86 as X  # noqa: E402

from mbrecomp.pe import load_pe  # noqa: E402
from mbrecomp.__main__ import LiftContext, discover_program, compute_ret_flags  # noqa: E402
from mbrecomp.lift import FuncLifter, CC_OF, CC_FLAGS, ARITH, Unsupported  # noqa: E402
from mbrecomp.forms import form_key, mnem, is_x87, flag_consumer_keys  # noqa: E402

M = X.Mnemonic
FC = X.FlowControl
MS = X.MemorySize

X87_CATEGORIES = {
    'transcendental': {M.FSIN, M.FCOS, M.FSINCOS, M.FPTAN, M.FPATAN, M.FYL2X, M.FYL2XP1, M.F2XM1, M.FSCALE,
                       M.FPREM, M.FPREM1},
    'sqrt': {M.FSQRT},
    'control word load': {M.FLDCW},
    'constant load': {M.FLDPI, M.FLDL2E, M.FLDL2T, M.FLDLG2, M.FLDLN2},
    'round/int store': {M.FRNDINT, M.FIST, M.FISTP, M.FISTTP},
    'classify': {M.FXAM, M.FTST},
    'state save/restore': {M.FNSAVE, M.FSAVE, M.FRSTOR, M.FNSTENV, M.FLDENV, M.FNINIT, M.FINIT},
    'stack pointer': {M.FINCSTP, M.FDECSTP, M.FFREE},
}


def first_consumer(seq):
    """Coarse class of the first instruction after a transcendental that turns x87 values into
    something observable: a store (m32/m64/m80), an integer conversion (fist*, call to _ftol),
    a comparison, a return, a call, or a branch."""
    for ins in seq:
        m = ins.mnemonic
        if m in (M.FST, M.FSTP) and ins.op0_kind == X.OpKind.MEMORY:
            return {MS.FLOAT32: 'store m32', MS.FLOAT64: 'store m64', MS.FLOAT80: 'store m80'}.get(ins.memory_size, 'store ?')
        if m in (M.FIST, M.FISTP):
            return 'fist/fistp'
        if m in (M.FCOM, M.FCOMP, M.FCOMPP, M.FUCOM, M.FUCOMP, M.FUCOMPP, M.FTST, M.FICOM, M.FICOMP):
            return 'compare'
        if ins.flow_control == FC.CALL:
            return 'call _ftol (truncate)' if ins.near_branch_target == 0x468810 else 'call %#x' % ins.near_branch_target
        if ins.flow_control == FC.RETURN:
            return 'return in ST0'
        if ins.flow_control in (FC.CONDITIONAL_BRANCH, FC.UNCONDITIONAL_BRANCH, FC.INDIRECT_BRANCH, FC.INDIRECT_CALL):
            return 'branch (not followed)'
    return 'none within 15 instructions'


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', required=True)
    ap.add_argument('--ghidra')
    ap.add_argument('--seeds', default=os.path.join(HERE, '..', 'seeds.txt'))
    ap.add_argument('--out', required=True)
    args = ap.parse_args(argv)

    pe = load_pe(args.exe)
    disc = discover_program(pe, args.seeds, args.ghidra, True, lambda s: None)
    funcs = disc.funcs
    entries = sorted(funcs)
    ctx = LiftContext(pe, disc, set(entries))
    ret_flags = compute_ret_flags(ctx, funcs, entries)

    forms = collections.defaultdict(lambda: [set(), set()])        # key -> (addrs, funcs)
    shift_counts = collections.defaultdict(collections.Counter)    # form -> count value -> n
    consumers = collections.defaultdict(lambda: [set(), set()])
    setters = collections.defaultdict(lambda: [set(), set()])
    x87 = collections.defaultdict(lambda: collections.defaultdict(set))   # category -> fn -> mnemonics
    x87_fns = set()
    std_sites = []
    ctx_lines = []
    trans_use = collections.Counter()
    trans_use_sites = []
    flags_after_call = []

    for e in entries:
        fn = funcs[e]
        fl = FuncLifter(ctx, fn)
        fl.liveness()
        fl.setter_size = {}
        for a in fl.addrs:
            ins = fn.insns[a]
            if fl.setter_kind(ins) is not None and ins.op_count >= 1:
                try:
                    fl.setter_size[a] = fl.opsize(ins, 0)
                except Unsupported:
                    pass
        fl.find_fusions()
        prev = {}
        for a in fl.addrs:
            prev[a + fn.insns[a].len] = a
        for a in fl.addrs:
            ins = fn.insns[a]
            k = form_key(ins)
            forms[k][0].add(a)
            forms[k][1].add(e)
            m = ins.mnemonic
            if m in (M.SHL, M.SAL, M.SHR, M.SAR, M.ROL, M.ROR, M.RCL, M.RCR, M.SHLD, M.SHRD):
                last = ins.op_count - 1
                if ins.op_kind(last) in (X.OpKind.IMMEDIATE8, X.OpKind.IMMEDIATE8_2ND):
                    shift_counts[k][ins.immediate(last)] += 1
            if m == M.STD:
                std_sites.append((e, a))
            # setters whose flags are materialized
            if ins.rflags_modified & ARITH and ins.flow_control == FC.NEXT:
                need = fl.need_flags(a) & ins.rflags_modified & ARITH
                if need:
                    key = '%-26s keeps %s%s' % (k, fl.flagstr(need), ' (fused)' if a in fl.fused_consumer else '')
                    setters[key][0].add(a)
                    setters[key][1].add(e)
            if is_x87(ins) and m != M.WAIT:
                x87_fns.add(e)
                for cat, ms in X87_CATEGORIES.items():
                    if m in ms:
                        x87[cat][e].add(mnem(ins))
                if ins.op_count and ins.op0_kind == X.OpKind.MEMORY and ins.memory_size in (MS.FLOAT80, MS.INT64):
                    x87['80-bit or int64 memory'][e].add(k)
        for a, (t, bits) in fl.flags_after_call.items():
            flags_after_call.append((e, a, t, fl.flagstr(bits)))
        for a, key in flag_consumer_keys(fl):
            consumers[key][0].add(a)
            consumers[key][1].add(e)
        # x87 contexts: what feeds each fldcw, what follows each fnstsw, what precedes fild m64
        order = fl.addrs
        for i, a in enumerate(order):
            ins = fn.insns[a]
            m = ins.mnemonic
            if m == M.FLDCW or (m == M.FILD and ins.memory_size == MS.INT64):
                ctx_lines.append((e, a, mnem(ins), [ctx.fmt(fn.insns[b]) for b in order[max(0, i - 6):i + 1]]))
            elif m in (M.FNSTSW, M.FSTSW):
                ctx_lines.append((e, a, mnem(ins), [ctx.fmt(fn.insns[b]) for b in order[i:i + 4]]))
            elif m in (M.FSIN, M.FCOS, M.FPTAN, M.FPATAN, M.FSINCOS):
                nxt = order[i:i + 16]
                ctx_lines.append((e, a, mnem(ins), [ctx.fmt(fn.insns[b]) for b in nxt]))
                trans_use[first_consumer([fn.insns[b] for b in nxt[1:]])] += 1
                trans_use_sites.append((e, a, mnem(ins), first_consumer([fn.insns[b] for b in nxt[1:]])))

    os.makedirs(args.out, exist_ok=True)
    out = []
    out.append('# Lifter inventory of %s (SHA-256 %s)' % (os.path.basename(args.exe), pe.sha256))
    out.append('# Generated from the user\'s exe: do not commit.')
    out.append('functions: %d, x87-using functions: %d' % (len(entries), len(x87_fns)))
    out.append('distinct instruction addresses: %d' % len({a for f in funcs.values() for a in f.insns}))
    out.append('')
    out.append('== operand forms (sites, functions) ==')
    for k in sorted(forms, key=lambda k: (k.split()[0], k)):
        out.append('%6d %5d  %s' % (len(forms[k][0]), len(forms[k][1]), k))
    out.append('')
    out.append('== shift/rotate immediate counts ==')
    for k in sorted(shift_counts):
        out.append('%-28s %s' % (k, ' '.join('%d:%d' % kv for kv in sorted(shift_counts[k].items()))))
    out.append('')
    out.append('== flag consumers (sites, functions) ==')
    for k in sorted(consumers):
        out.append('%6d %5d  %s' % (len(consumers[k][0]), len(consumers[k][1]), k))
    out.append('')
    out.append('== flag setters whose flags the liveness pass keeps (sites, functions) ==')
    for k in sorted(setters):
        out.append('%6d %5d  %s' % (len(setters[k][0]), len(setters[k][1]), k))
    out.append('')
    out.append('== flags live after a call (handed back through cpu.flags) ==')
    for e, a, t, fs in flags_after_call:
        out.append('  in %#x at %#x: call %s, flags %s' % (e, a, '%#x' % t if t else 'indirect', fs))
    out.append('functions returning flags: %s' % ', '.join('%#x' % e for e in sorted(ret_flags)))
    out.append('')
    out.append('== std sites (direction flag set) ==')
    for e, a in std_sites:
        out.append('  in %#x at %#x' % (e, a))
    out.append('')
    out.append('== x87 usage by category: functions (instructions) ==')
    for cat in list(X87_CATEGORIES) + ['80-bit or int64 memory']:
        fns = x87.get(cat, {})
        out.append('%s: %d functions' % (cat, len(fns)))
        for e in sorted(fns):
            out.append('  %#x  %s' % (e, ', '.join(sorted(fns[e]))))
    out.append('')
    out.append('== x87 exposure: functions holding values wider than a double, and their callers (3 levels) ==')
    callers = collections.defaultdict(set)
    for e in entries:
        for t in funcs[e].calls | funcs[e].tails:
            callers[t].add(e)
    sources = collections.defaultdict(set)
    for e in x87.get('transcendental', {}):
        sources[e].add('transcendental')
    for e in x87.get('constant load', {}):
        sources[e].add('constant')
    for e, ms in x87.get('80-bit or int64 memory', {}).items():
        if any('m80fp' in m for m in ms):
            sources[e].add('m80')
    for e in sorted(sources):
        lvl, seen, chain = {e}, {e}, []
        for _ in range(3):
            nxt = set()
            for f in lvl:
                nxt |= callers.get(f, set())
            nxt -= seen
            seen |= nxt
            chain.append(' '.join('%x' % c for c in sorted(nxt)) or '-')
            lvl = nxt
        out.append('  %#x [%s]  callers: %s' % (e, ','.join(sorted(sources[e])), ' | '.join(chain)))
    out.append('')
    out.append('== first consumer after each fsin/fcos/fptan/fpatan (straight-line, up to 15 instructions) ==')
    for k, v in trans_use.most_common():
        out.append('%6d  %s' % (v, k))
    for e, a, m, k in trans_use_sites:
        out.append('  %#x in %#x: %s -> %s' % (a, e, m, k))
    out.append('')
    out.append('x87-using functions: ' + ' '.join('%x' % e for e in sorted(x87_fns)))
    open(os.path.join(args.out, 'inventory.txt'), 'w').write('\n'.join(out) + '\n')
    js = {
        'exe_sha256': pe.sha256,
        'forms': {k: {'sites': len(v[0]), 'functions': sorted(v[1])} for k, v in forms.items()},
        'consumers': {k: {'sites': len(v[0]), 'functions': sorted(v[1])} for k, v in consumers.items()},
        'x87': {cat: {'%#x' % e: sorted(m) for e, m in fns.items()} for cat, fns in x87.items()},
        'x87_functions': sorted(x87_fns),
        'shift_counts': {k: dict(v) for k, v in shift_counts.items()},
    }
    json.dump(js, open(os.path.join(args.out, 'inventory.json'), 'w'), indent=1, sort_keys=True)
    with open(os.path.join(args.out, 'x87_contexts.txt'), 'w') as f:
        f.write('# Instruction context around fldcw, fnstsw and fild m64int (derived from the exe: do not commit)\n')
        for e, a, m, lines in ctx_lines:
            f.write('%s at %#x in %#x:\n    %s\n' % (m, a, e, '\n    '.join(lines)))
    print('%d forms, %d consumer contexts; wrote %s' % (len(forms), len(consumers), args.out))
    return 0


if __name__ == '__main__':
    sys.exit(main())
