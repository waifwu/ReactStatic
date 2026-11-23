#!/usr/bin/env python3
"""Run the lifter's differential test suite (see README.md in this directory).

    ../.venv/bin/python run_tests.py [--only GROUP,...] [--filter TEXT] [-v]

Builds every snippet for both sides, runs the oracle under Wine (cached by the
content of the case file) and the lifted build natively, compares, checks that every
operand form in the inventory of mbr.exe is tested or listed in untested.txt, and
prints a pass/fail summary. Exit status 0 when nothing failed.
"""
import argparse
import collections
import hashlib
import importlib
import json
import os
import random
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from lib import harness as H  # noqa: E402

GROUPS = ['oracle_check', 'int_ops', 'flags_opt', 'strings', 'control', 'x87']
RECOMP = os.path.dirname(HERE)


def find_game_exe():
    cands = [os.path.join(RECOMP, '..', 'port-work', 'prefix', 'drive_c', 'Games', 'MeltyBloodReACT', 'mbr.exe'),
             os.path.join(RECOMP, '..', '..', '..', '..', 'port-work', 'prefix', 'drive_c', 'Games',
                          'MeltyBloodReACT', 'mbr.exe')]
    if os.environ.get('GAME_DIR'):
        cands.insert(0, os.path.join(os.environ['GAME_DIR'], 'mbr.exe'))
    for c in cands:
        if os.path.exists(c):
            return os.path.abspath(c)
    return None


def find_ghidra():
    for c in (os.path.join(RECOMP, '..', 'port-work', 'analysis', 'mbr_ft_decomp'),
              os.path.join(RECOMP, '..', '..', '..', '..', 'port-work', 'analysis', 'mbr_ft_decomp')):
        if os.path.isdir(c):
            return os.path.abspath(c)
    return None


def load_untested():
    out = {}
    for ln in open(os.path.join(HERE, 'untested.txt')):
        ln = ln.rstrip('\n')
        if not ln.strip() or ln.startswith('#'):
            continue
        form, _, why = ln.partition('|')
        out[form.strip()] = why.strip()
    return out


def coverage(prog, out_dir, log):
    """Inventory forms vs forms the snippets contain vs untested.txt."""
    inv_dir = os.path.join(RECOMP, 'out', 'inventory')
    inv_path = os.path.join(inv_dir, 'inventory.json')
    exe = find_game_exe()
    if exe:
        py = sys.executable
        subprocess.run([py, os.path.join(RECOMP, 'tools', 'inventory.py'), '--exe', exe, '--out', inv_dir] +
                       (['--ghidra', find_ghidra()] if find_ghidra() else []), check=True, capture_output=True)
    if not os.path.exists(inv_path):
        log('coverage: SKIPPED (no mbr.exe found and no out/inventory/inventory.json; set GAME_DIR)')
        return None
    inv = json.load(open(inv_path))['forms']
    untested = load_untested()
    tested = set(prog['forms'])
    missing, listed, covered = [], [], []
    for form, info in sorted(inv.items()):
        if form in tested:
            covered.append(form)
            if form in untested:
                log('coverage note: %s is listed in untested.txt but is now tested' % form)
        elif form in untested:
            listed.append((form, info['sites'], untested[form]))
        else:
            missing.append((form, info['sites']))
    log('coverage: %d forms in the exe: %d tested, %d listed as untested, %d MISSING' %
        (len(inv), len(covered), len(listed), len(missing)))
    for form, n, why in listed:
        log('  untested: %-28s %5d sites  %s' % (form, n, why))
    for form, n in missing:
        log('  MISSING:  %-28s %5d sites' % (form, n))
    # how the lifter evaluates each condition: fused (setter form x condition) must all be tested
    inv_c = json.load(open(inv_path)).get('consumers', {})
    tc = prog['consumers']
    fused = [k for k in inv_c if k.startswith('fused')]
    miss_f = sorted(k for k in fused if k not in tc)
    loc = [k for k in inv_c if k.startswith('locals')]
    miss_l = sorted(k for k in loc if k not in tc)
    log('coverage: %d fused condition kinds (setter form x jcc/setcc x cc) in the exe: %d tested, %d MISSING' %
        (len(fused), len(fused) - len(miss_f), len(miss_f)))
    for k in miss_f:
        log('  MISSING:  %s  (%d sites)' % (k, inv_c[k]['sites']))
    log('coverage: %d flag-local condition kinds in the exe, %d with the same nearest writer in the tests (informational;'
        ' every writer form computes its flags through the general path that int_ops checks)' % (len(loc), len(loc) - len(miss_l)))
    return len(missing) + len(miss_f)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--only', help='comma-separated groups (%s)' % ','.join(GROUPS))
    ap.add_argument('--filter', help='only snippets whose name contains this text')
    ap.add_argument('--seed', type=int, default=20261122)
    ap.add_argument('--out', default=os.path.join(RECOMP, 'out', 'tests'))
    ap.add_argument('--no-cache', action='store_true', help='rerun the oracle even if cached')
    ap.add_argument('--examples', type=int, default=3, help='failing inputs shown per snippet')
    ap.add_argument('-v', '--verbose', action='store_true')
    args = ap.parse_args(argv)

    t0 = time.time()
    args.out = os.path.abspath(args.out)     # Wine runs from the temp directory
    os.makedirs(args.out, exist_ok=True)
    work = os.path.join(args.out, 'work')
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    report = []

    def log(s=''):
        print(s)
        report.append(s)

    groups = args.only.split(',') if args.only else GROUPS
    mods = {}
    snippets = []
    for g in groups:
        mod = importlib.import_module('cases.' + g)
        mods[g] = mod
        seed = int(hashlib.sha256(('%d:%s' % (args.seed, g)).encode()).hexdigest()[:8], 16)
        ss = mod.make(random.Random(seed))
        for s in ss:
            s.group = g
        snippets += ss
    if args.filter:
        snippets = [s for s in snippets if args.filter in s.name]
    names = collections.Counter(s.name for s in snippets)
    dup = [n for n, c in names.items() if c > 1]
    if dup:
        raise SystemExit('duplicate snippet names: %s' % dup[:5])
    n_inputs = sum(len(s.inputs) for s in snippets)
    log('snippets: %d, inputs: %d (groups: %s)' % (len(snippets), n_inputs, ', '.join(groups)))

    code, _ = H.assemble(snippets, work)
    prog = H.lift_program(code, snippets, work)
    if prog['unsupported']:
        log('lifter refused %d instructions in test code:' % len(prog['unsupported']))
        for e, a, why, txt in prog['unsupported'][:20]:
            log('  %#x: %s [%s]' % (a, why, txt))
    cases_path = os.path.join(work, 'cases.bin')
    cases = H.write_cases(code, snippets, cases_path)

    oracle_exe, okey = H.build_oracle(args.out)
    cache_dir = os.path.join(args.out, 'oracle_cache')
    os.makedirs(cache_dir, exist_ok=True)
    ckey = hashlib.sha256(cases + okey.encode()).hexdigest()[:24]
    opath = os.path.join(cache_dir, ckey + '.bin')
    t1 = time.time()
    if args.no_cache or not os.path.exists(opath):
        H.run_oracle(oracle_exe, cases_path, opath + '.tmp')
        os.replace(opath + '.tmp', opath)
        log('oracle: ran under Wine in %.1f s' % (time.time() - t1))
    else:
        log('oracle: cached result %s' % os.path.basename(opath))
    lifted_exe, genflags = H.build_lifted(work)
    lpath = os.path.join(work, 'lifted.bin')
    H.run_lifted(lifted_exe, cases_path, lpath, os.path.join(work, 'lifted.log'))
    ores = H.read_results(opath, snippets)
    lres = H.read_results(lpath, snippets)

    # ---- compare
    stats = collections.OrderedDict()
    known = collections.defaultdict(lambda: [0, 0, set()])   # class -> [inputs, snippets, names]
    failing = []
    for s, os_, ls_ in zip(snippets, ores, lres):
        st = stats.setdefault(s.group, collections.Counter())
        st['snippets'] += 1
        fails = []
        kinds = set()
        for inp, o, l in zip(s.inputs, os_, ls_):
            st['inputs'] += 1
            r = s.check(s, inp, o, l)
            if r is None:
                st['pass'] += 1
            elif r[0] == 'known':
                st['known'] += 1
                known[r[1]][0] += 1
                kinds.add(r[1])
            else:
                st['fail'] += 1
                fails.append((inp, o, l, r[1]))
        for k in kinds:
            known[k][1] += 1
            known[k][2].add(s.name)
        if fails:
            st['failing snippets'] += 1
            failing.append((s, fails))

    log('')
    log('== failures ==' if failing else '== no failures ==')
    for s, fails in failing:
        log('FAIL %s: %d of %d inputs  [%s]' % (s.name, len(fails), len(s.inputs), s.body.replace('\n', '; ')[:160]))
        for inp, o, l, why in fails[:args.examples]:
            log('    in: %s flags=%s%s' % (' '.join('%s=%08x' % (H.REGS[i], inp.regs[i]) for i in (0, 1, 2, 3, 6, 7)),
                                         H.flagstr(int.from_bytes(inp.mem[0:4], 'little')),
                                         (' ' + str(inp.meta['show'])) if 'show' in inp.meta else ''))
            log('    -> %s' % why)
    log('')
    if known:
        log('== known deviations (inputs, snippets) ==')
        for k in sorted(known):
            log('  %-58s %7d %5d' % (k, known[k][0], known[k][1]))
            if args.verbose:
                log('      ' + ', '.join(sorted(known[k][2])[:20]))
        log('')
    for g, mod in mods.items():
        if hasattr(mod, 'summarize'):
            sel = [(s, o, l) for s, o, l in zip(snippets, ores, lres) if s.group == g]
            lines = mod.summarize(sel)
            if lines:
                log('== %s measurements ==' % g)
                for ln in lines:
                    log(ln)
                log('')
    missing = None
    if not args.filter and not args.only:
        missing = coverage(prog, args.out, log)
        log('')
    log('== summary ==')
    tot = collections.Counter()
    for g, st in stats.items():
        log('  %-14s %5d snippets %8d inputs: %8d pass %7d known %6d FAIL' %
            (g, st['snippets'], st['inputs'], st['pass'], st['known'], st['fail']))
        tot.update(st)
    log('  %-14s %5d snippets %8d inputs: %8d pass %7d known %6d FAIL' %
        ('total', tot['snippets'], tot['inputs'], tot['pass'], tot['known'], tot['fail']))
    if prog['warnings'] and args.verbose:
        log('lifter warnings in test code: %d' % len(prog['warnings']))
    ok = tot['fail'] == 0 and not prog['unsupported'] and not missing
    log('RESULT: %s (%.0f s)%s' % ('PASS' if ok else 'FAIL', time.time() - t0,
                                   '' if missing is not None or args.filter or args.only else ' [coverage not checked]'))
    with open(os.path.join(args.out, 'report.txt'), 'w') as f:
        f.write('\n'.join(report) + '\n')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
