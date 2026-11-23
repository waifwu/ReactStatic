# Differential tests of the lifter

Instruction-level tests of `mbrecomp/lift.py` and the x87 helpers in `runtime/rt.c` against real x86. Results, bugs found and the x87 measurements are in [`../PROGRESS-lifter-tests.md`](../PROGRESS-lifter-tests.md).

## Run it

From `recompiler/` (after `make venv`):

```bash
make -C tests
```

That runs every group, checks coverage against the inventory of `mbr.exe`, and ends with a summary and `RESULT: PASS` or `RESULT: FAIL` (exit status 0 or 1). It takes about 45 s, plus about 25 s the first time while Wine creates its prefix. The full report is written to `out/tests/report.txt`.

Options (`../.venv/bin/python run_tests.py --help`):

| | |
|---|---|
| `--only x87,flags_opt` | some groups only (`oracle_check int_ops flags_opt strings control x87`); skips the coverage check |
| `--filter TEXT` | only snippets whose name contains TEXT |
| `--examples N` | failing inputs shown per failing snippet (default 3) |
| `--no-cache` | rerun the oracle even if its result for this exact case file is cached |
| `-v` | list the snippets behind each known deviation |
| `MBR_TEST_DEEP=8` | 8× larger x87 sweeps (`make -C tests deep`, about 1 min) |
| `MBR_TEST_WINEPREFIX` | Wine prefix for the oracle (default `$TMPDIR/mbr-lifter-tests-wineprefix`); the reference prefix `port-work/prefix` is refused |

## Requirements

- `clang`, and `recompiler/.venv` with `iced-x86` (`make venv`).
- mingw-w64 for i686: `i686-w64-mingw32-as`, `-ld`, `-objcopy`, `-nm`, `-gcc` (Homebrew `mingw-w64`).
- `wine64` that runs 32-bit code (the installed Game Porting Toolkit 1.1, wine-7.7).
- Optional: the game's `mbr.exe` (found like the Makefile finds it, or `GAME_DIR=`). Without it the coverage check is skipped and the summary says so.

## How it works

A test is a **snippet**: a few x86 instructions in Intel syntax, run for many **inputs**: the eight registers plus a data block at `0x00F00000`. All snippets are assembled into one image at `0x00D00000` with the mingw binutils. The image is then run two ways:

- **Oracle:** `harness/oracle.c` + `harness/oracle_stub.S`, a 32-bit Windows program run under Wine (Rosetta 2 on Apple silicon). It loads the image at its link address and calls each snippet natively. An exception (such as a divide error) is caught by a vectored handler and reported as a trap. Its results are cached by the hash of the case file, so a lifter change reruns only the native side.
- **Lifted:** the real generator path. `Discovery` runs over the image with the snippets as seeds, then `compute_ret_flags` and `FuncLifter` run exactly as in `python -m mbrecomp`. The output is compiled with the `COMMON`/`GENFLAGS`/`RTFLAGS` read from `../Makefile` and linked with the unmodified `runtime/rt.c` (its `main` renamed). `harness/lifted_main.c` stubs the HLE layer, maps the image, the data block and a stack, and calls each lifted function. Lifter traps (`divide_error`, `unimplemented`, a return-address mismatch) longjmp back and count as traps.

Both sides read the same case file on stdin and write results in the same format (`harness/layout.h`). The snippet's checker compares the two:

- Registers and the data block must be equal.
- **Flags:** most snippets are wrapped in `push [FLAGS_IN]; popfd … pushfd; pop [FLAGS_OUT]`, so the input flags are random and all six arithmetic flags are live at the end. Only the flags the SDM defines for that instruction and those inputs are compared (table below). Snippets without the wrapper leave no flag live, which exercises the liveness pass.
- **x87:** the snippet takes `fnstsw` right after the instruction, stores the result as m32 and m64, then saves the whole state with `fnsave`. Compared are the stores, the control word, TOP, the condition codes the SDM defines for that instruction, and each ST(i) the oracle's tag word marks valid, as 80 bits. A difference is put into a named class (`cases/x87.py`). At 24- and 53-bit precision with round-to-nearest, any difference outside the universal classes (NaN sign, exponent range) is a failure.

Flags not compared because the SDM leaves them undefined (`cases/int_ops.py`, `cases/flags_opt.py`):

| Instruction | Undefined |
|---|---|
| `and`, `or`, `xor`, `test` | AF |
| `mul`, `imul` | SF, ZF, AF, PF |
| `div`, `idiv` | all six |
| `shl`, `sal`, `shr`, `sar` | none if the masked count is 0; otherwise AF, OF unless the count is 1, CF of `shl`/`shr` when the count ≥ the operand size |
| `rol`, `ror`, `rcl`, `rcr` | OF unless the masked count is 1 |
| `shld`, `shrd` | AF, OF unless the count is 1 |

Condition-code tests skip conditions that read a flag the setter leaves undefined (for example `jl` after `shr eax,3`).

### Groups (`cases/`)

| Group | What |
|---|---|
| `oracle_check` | The oracle against hand-derived answers: integer flags, a divide-by-zero trap, 1/3 under all 12 precision/rounding combinations, √2, `fldpi`, `fild` of 2^63−1 at 24-bit precision, and 1+2^−60 at each precision. It also reports the oracle's transcendentals against exact series values, including Intel's `fsin(double π)` |
| `int_ops` | Every integer operand form at 8/16/32 bits (r8h separately), every shift/rotate count 0–33, by `cl` too, mul/imul/div/idiv (traps included), moves, conversions, setcc, stack forms |
| `flags_opt` | Fused jcc/setcc for every setter form and all 16 conditions, with flags live or dead; consumers reading flag locals or at join points; two consumers of one setter; inc/dec mixing a new ZF with an old CF; zero-count shifts; flags handed back through `ret` (including through a tail call); multi-word idioms; loop counters set dozens of x87 instructions before their branch |
| `strings` | movs/stos/lods/scas/cmps at all sizes; no prefix, rep, repe or repne; DF clear or set; counts from 0; overlapping copies; strlen/memcpy/memmove/memset/memcmp shapes |
| `control` | Direct and indirect calls, `ret imm16`, jump tables (cmp/ja, and-mask, byte index), jecxz, tail jumps, recursion, fs-relative forms |
| `x87` | Every x87 form under all 12 control words; comparison idioms (`fnstsw ax; test ah,…`, `sahf`); state instructions; regression tests for the fixed bugs; sweeps of the transcendentals over game-range inputs (128 per execution), measured at m80, m64 and m32, plus how often a truncating (`_ftol`), rounding or sign-testing consumer would see a different value. With `mbr.exe` present it also sweeps `int(A*sin(k*step))` exactly as the game's nine `fsin`→`_ftol` sites compute it, for every k in [−65536, 65536); the step and amplitudes are read from the exe at run time and are not stored in the tests |

### Coverage

The runner regenerates `out/inventory/` with `tools/inventory.py`, which counts the operand form (`mbrecomp/forms.py`) of every instruction in every lifted function of `mbr.exe`. It then compares those forms with the forms in the test image. A form that is neither tested nor listed in `untested.txt` (with a reason) fails the run. Today: 341 forms, 338 tested, 3 listed (`cpuid`, `rdtsc`, `out`).

The run also compares how the lifter evaluates each condition (`mbrecomp/forms.py` `flag_consumer_keys`). Every *fused* kind in the exe (setter form × jcc/setcc × condition, 273 today) must occur in the tests, or the run fails. For conditions that read flag locals, it only reports how many have the same nearest writer in the tests; the writers' flags are computed through the general path that `int_ops` checks for every form.

The suite does not cover these paths: calls through the IAT (`CALL_IMPORT`, `call/jmp dword ptr [IAT]`; the form `call m32` is tested via a non-IAT pointer), `jump_indirect`/`call_indirect` into HLE thunks, and threads. The start-up run (`make run`) and its trace comparison exercise them.

## Adding a test

Add to a module's `make(rng)` list: `Snippet(name, group, body_lines, inputs, mem_size, wrap=True|False, check=…)`. `{L}` in the body is a label prefix unique to the snippet. `tail=` holds code placed after it (callees, jump tables). Build inputs with `lib.harness.make_input` and put `{'defined': mask}` in `meta` when some flags are undefined. Snippet names must be unique.

## Notes for merging with other branches

- The lifted side links `runtime/rt.c` itself, behind the stubs in `harness/lifted_main.c`. The graphics-hle branch's `rt.c` also references `hle_clock`, `imgdiff_main`, `hle_frame_init` and `rt_override`; weak stubs for those are already in `lifted_main.c`. If `rt.c` gains other external references, add stubs there.
- The compiler flags come from `../Makefile`. Variables the parser cannot expand, such as `$(SDL_CFLAGS)`, are dropped; `rt.c` does not need them.
