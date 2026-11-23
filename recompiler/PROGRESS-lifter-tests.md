# Lifter differential tests: progress notes (2026-11-23)

Branch `claude/lifter-tests-028fd8`. The suite is described in [`tests/README.md`](tests/README.md); run it with `make -C tests`.

## Summary

- **Oracle:** a 32-bit Windows test program run under the installed Wine (GPTK 1.1, wine-7.7), so x86 executes through Rosetta 2. It uses a throwaway prefix in `$TMPDIR`. It passed every check against literal answers, and it returns Intel's own `fsin(double π)`.
- **Scope:** 11,621 snippets and 326,855 inputs in 46 s. **0 failures.** 7,762 inputs show known, classified deviations: 21 are flags after indirect calls (lifter model), the rest are x87.
- **Coverage:** of the 341 operand forms in the lifted code of `mbr.exe`, 338 are tested and 3 are listed with reasons (`cpuid`, `rdtsc`, `out`). All 273 fused-condition kinds the game uses (setter form × jcc/setcc × condition) are tested too, checked mechanically against the inventory.
- **Integer side, all exact against real x86:** every ALU, shift, rotate, multiply, divide, string and control form; the fused conditions for every setter form the game uses with all 16 condition codes; the liveness pass; flags handed back through `ret`. 300,928 inputs (21 of them in the documented class of flags after an indirect call).
- **Two lifter bugs, both x87, both fixed** (one commit each, with its test). After the fixes, the sampled game-range results at the game's precisions match the oracle in every m32 store.
- **What remains of x87:** the game runs at 53-bit precision (and at 24-bit on real Windows), never at 64-bit. So "64-bit precision approximated by doubles" does not affect it. The extended values it does see come from the transcendentals, `fldpi`/`fldl2e` and 80-bit CRT constants. Measured:
  - **m32 stores** (32 of the game's 46 `fsin`/`fcos`/`fptan`/`fpatan` sites store m32 first): no difference in 262,144 float-valued samples per instruction (95% bound 0.0011%). With angles that are exact multiples of π/180 computed in a register, 0.5–0.7% of `sin·r`/`cos·r` m32 results differ. All of those are near-zero results (about 1e-14) and differ in the low bits only.
  - **Truncation** (`_ftol`): 9 game sites truncate `A·sin(k·step)` directly. Swept exactly as the game computes it, with its own constants, for every k in [−65536, 65536): **0 differences in 1,310,720 evaluations** at 53- and 24-bit precision. The generic shapes do flip at 53-bit precision, though: `sin(k·π/180)·r` in 0.020%, with m32 angles in 0.16%, `cos` alone near 1 in 4%. Code with that shape would see different integers.
  - **m64 results** differ in 0.1–38% of samples, depending on the instruction (list below).

## Oracle: choice and validation

**Wine (Rosetta 2).** Chosen because it is real x86 semantics, including 80-bit x87, precision and rounding control and Intel's transcendental behaviour, and it is already installed. The test program (`tests/harness/oracle.c` + `oracle_stub.S`) reserves fixed addresses for the snippets, data and stack before anything else is allocated. It runs each input natively and catches exceptions with a vectored handler. Wine startup is about 1 s, the first run about 25 s for prefix creation, and results are cached by the hash of the case file.

**Unicorn** was not evaluated. It was not needed once the Wine oracle passed every literal check below.

The `oracle_check` group checks the oracle only, against answers that come neither from the lifter nor from a model of x87:

| Check | Expected (source) | Oracle |
|---|---|---|
| `add al,1` (0x7F), `sub eax,1` (0), `shl`, `stc; rcr`, `mul`, `idiv`, `sar 31`, `neg 0x80000000`, `stc; inc al` | registers and defined flags worked out by hand | all equal |
| `div` by zero | exception C0000094 | C0000094 |
| 1/3 under PC 24/53/64 × RC nearest/down/up/chop | hand-derived mantissas `AAAAAB…`, `…A800`/`…B000`, `…AAAB`/`…AAAA` | all 12 equal |
| √2 at PC64, each RC | `B504F333F9DE6484` / `…6485` (up) | equal |
| `fldpi` at PC 24/53/64, each RC | `C90FDAA22168C235` (nearest, up), `…C234` (down, chop) | equal; precision control does not apply |
| `fild qword 2^63−1` at PC 24/53/64 | `403D:FFFFFFFFFFFFFFFE` | equal; precision control does not apply |
| 1 + 2^−60 at PC 64/53/24 | `…0008` / `…0000` / `…0000` | equal |
| `fsin(1)` at PC24 | 64-bit result (precision control does not apply) | `3FFE:D76AA47848677021`, the correctly rounded value |
| `fsin(double π)` | Intel x87: 1.2246063538223773e-16 (66-bit π); true: 1.2246467991473532e-16 | **1.2246063538223773e-16** |
| `fsin(1e10)` | | 2.1e8 ulp from the true value, consistent with the 66-bit π reduction |
| `fcos(1)`, `fpatan(1,1)` | exact series values rounded to 64 bits | equal (0 ulp) |

So Rosetta reproduces x87's precision and rounding control and Intel's argument reduction, not just a correctly rounded `sin`. One caveat: the original game's x87 transcendental results depend on the CPU it runs on (Intel and AMD differ in the last bits), so for those instructions "ground truth" is Intel's behaviour as Rosetta reproduces it.

## Inventory (`tools/inventory.py`, output in `out/inventory/`, not committed)

- 341 operand forms over 1,213 functions; per-form site and function counts. Nothing the lifter refuses besides `out`.
- Flag consumers: 470 contexts. Most are fused (setter + jcc/setcc); the rest read flag locals after the setter, including across labels and after long x87 blocks (loop counters). One call site needs flags handed back (`0x4692dc` → `0x46bc95`, ZF). `std` occurs in 3 CRT functions.
- **Control words:**
  - CRT start-up calls `_controlfp(_PC_53, _MCW_PC)` at `0x4697e5`, so the game runs at 53-bit precision. The reference trace shows 0x027F.
  - `_ftol` (`0x468810`) sets truncation only around one `fistp m64int`. The lifter honours that.
  - The CRT math helpers restore the caller's word or force round-to-nearest with the caller's precision.
  - 64-bit precision is selected only in `0x470510`, MSVC's FDIV-bug-safe division (constant multiplies, `fldcw` with `or 0x33f`). It is reached from `0x470d01` ← `0x46daa1`, which divides with `fdivrp` unless the dword at `0xa54388` is 1 (by its use, the CRT's FDIV-bug flag). So it runs only on a flawed Pentium.
- **Status word:** after the 174 `fnstsw` sites the game tests `ah` with 0x41 (61), 1 (44), 0x40 (33), or uses `sahf` (26): only C0, C2 and C3. The one `and ax,0x20` (precision exception, `0x46bd39`) is reached only when the precision exception is unmasked, which it never is. The lifter does not model exception flags, and the game does not observe them.
- **`fild m64int`:** the 34 sites in game code build the qword from a 32-bit value, the unsigned-32-bit idiom. 24 of them verifiably store a zero high dword (an immediate 0, or a register zeroed with `xor`/`mov 0`). For the other 10 (in `0x417550`, `0x41a310`, `0x43e170`, `0x446a00`) a straight-line scan cannot settle the high dword's value. If one held a value above 2^53, the class "`fild m64int` above 2^53" would apply there.

## Bugs found and fixed

1. **Precision control applied to transcendental results** (`abcf5ca`).
   - The SDM (vol. 1 §8.1.5.2) applies precision control only to add/sub/mul/div/sqrt. The lifter wrapped `fsin`, `fcos`, `fptan`, `fpatan`, `fyl2x`, `f2xm1` and `fscale` in `FPREC`.
   - So at 24-bit precision (Direct3D 7's setting on Windows) every result was rounded to float before the next instruction used it.
   - Measured before the fix: `sin(a)*r` stored as m32 differed from x87 in 20.8% of 32,768 inputs, a textbook x87 `pow` in 73.8%. After: 0 of 262,144 and 0 of 65,536.
   - Test: `x87/precision control does not round <op>`.
2. **`f2xm1` cancellation** (`dee0b95`).
   - `exp2(x) - 1.0` loses almost all relative accuracy for small |x|. x87 does not.
   - Before: m32 stores differed in 24% of inputs in [−1, 1] and down to 1e−18, the worst by 6e8 ulps. After, using `expm1(x·ln2)`: m64 within 2 ulps, no m32 difference in 65,536.
   - Test: `x87/f2xm1 relative accuracy`.

Both changes are in `mbrecomp/lift.py`. The generated C changes only in those instructions: 24 `fsin`, 15 `fcos`, 6 `fpatan`, 4 `fscale`, 2 `f2xm1`, 1 `fyl2x` and 1 `fptan` lines. The generator output is byte-identical across runs, and `make gen build run` still stops at `DirectDrawCreateEx` (called from `0x41837b`) after 254 HLE calls, with no traps.

## Known deviations (not fixed), with measurements

Counts are from one full run (`out/tests/report.txt`), split by the game's control words. **PC53/RC0** is Wine's 0x027F; **PC24/RC0** is Windows with Direct3D 7.

| Class | PC53/RC0 | PC24/RC0 | other words | Where in mbr.exe |
|---|---|---|---|---|
| Transcendental via libm in double (x87 keeps 64 bits) | 198 | 197 | 143 | see the table below |
| `fld` constant rounded to double (`fldpi`, `fldl2e`, …) | 7 | 5 | 36 | `0x46daa1` (`fldl2e`, CRT exp-like; no direct caller in the lifted code), `0x4721ea` (`fldpi`, under the CRT math-error path `0x46ec62` ← `0x46bbf0`/`0x46bc07`) |
| m80 operand rounded to double | 4 | 2 | 11 | CRT constants: `0x4692b2`, `0x46bb32`, `0x46bc95`, `0x46dbe1`, `0x46dbee`, `0x470510`, `0x470d01`, `0x4721ea` |
| `fild m64int` above 2^53 | 5 | 4 | 20 | none in practice: every game site loads a 32-bit value (above) |
| Exponent range (x87 keeps a 15-bit exponent; at PC24 the lifter's registers overflow at float range) | 1 | 14 | 123 | any overflow or underflow |
| NaN sign/payload (x86's default NaN is negative, arm64's positive; `wrf80` drops payloads) | 11 | 9 | 92 | only after invalid operations (0/0, ∞−∞, √−1) |
| 24-bit double rounding of operands wider than 24 bits | – | 5 (constructed) | – | PC24 only, when an operand has more than 24 significant bits (`fild` of ints above 2^24, m64 loads, transcendental results); about 2^−29 per such operation |
| 64-bit precision approximated | 0 | 0 | 345 | only the FDIV-bug path `0x470510` |
| Rounding control not applied to arithmetic and m32/m64 stores | 0 | 0 | 1,969 | none: only `_ftol`'s `fistp` runs under a non-nearest mode, and `fist`/`frndint` honour it |
| Stack overflow/underflow, empty tags, `fnsave` tag word | 3 | 3 | 21 | only in buggy code |
| `fxam` reports double subnormals as denormal | 1 | 2 | 8 | `fxam` does not occur in mbr.exe |
| Control-word reserved bits (`fnstcw` after `fldcw` of a word without bit 6, or with bits 7, 13–15) | 4 | 0 | 0 | the game's words always have bit 6 set |
| Flags after an indirect call or a register tail jump are not handed back (lifter model) | 21 inputs (integer) | | | none: the inventory finds no flag consumer after an indirect call |

**Transcendental sweeps.** `make -C tests deep`: float inputs in game ranges, mostly angles in [−2π, 2π], also degree steps, up to ±1000, and tiny values. "m80 diff" means the lifted 80-bit value is not identical, which is expected since it is a double.

| Instruction | Precision | Values | m80 diff | m64 diff (max ulp) | m32 diff |
|---|---|---|---|---|---|
| `fsin` | 53 / 24 | 262,144 each | 98.8% | 3.4% / 3.3% (3,667) | 0 (95% bound 0.0011%) |
| `fcos` | 53 / 24 | 262,144 each | 99.4% | 3.6% / 3.7% (3,667) | 0 |
| `fptan` | 53 / 24 | 65,536 each | 99.1% | 38.2% (3,667) | 0 (bound 0.0046%) |
| `fpatan` | 53 / 24 | 262,144 each | 97.1% | 0.13% (1) | 0 |
| `fsin(a) * r` | 53 / 24 | 262,144 each | 23.1% / 0% | 23.0% (4,583) / 0% | 0 |
| `fcos(a) * r` | 53 / 24 | 262,144 each | 22.3% / 0% | 22.3% (4,572) / 0% | 0 |
| `fyl2x` | 53 / 24 | 65,536 each | 99.96% | 25.3% (1) | 0 |
| `f2xm1` | 53 / 24 | 65,536 each | 99.96% | 30.9% (2) | 0 |
| `fscale` | 53 / 24 | 65,536 each | 0.6% (all beyond double's exponent range) | 0 | 0 |
| textbook `pow` (`fyl2x f2xm1 fscale`) | 53 / 24 | 65,536 each | 77.1% / 0% | 77.1% (21) / 0% | 0 |
| `fsqrt` | 53 / 24 | 65,536 each | 0 | 0 | 0 |

Notes on these numbers:

- **The large m64 distances (3,667 ulps).** These are arguments near multiples of π, where x87 reduces with a 66-bit π and libm reduces exactly. Here the lifted result is the more accurate one.
- **Why `* r` at PC24 matches exactly.** The product is rounded to 24 bits on both sides, and that hides the difference in the `sin` value.

**Integer and sign consumers.** The sweeps also count how often a truncating (`_ftol`), rounding (`fistp` at round-to-nearest) or sign-testing consumer of the 80-bit result would see a different value. Results at 53-bit precision, 262,144 samples each (`make -C tests deep`); all three counts are 0 at 24-bit precision, and 0 for sign throughout:

| Shape | m32 diff | truncation flips | rounding flips |
|---|---|---|---|
| `fsin` / `fcos` / `fptan` / `fpatan` of float inputs | 0 | 0 / 10,376 (4.0%: `cos` just below 1 on x87, exactly 1.0 lifted) / 0 / 0 | 0 |
| `sin(a)·r`, `cos(a)·r`, float a and r | 0 | 0 | 0 |
| `sin(k·step)·r`, step = π/180 or 2π/2ⁿ in a register, integer k and r | 0.49% (near-zero results, up to 554 float ulps) | 53 (0.020%), e.g. x87 145.0, lifted 144.99999999999997 | 28 (0.011%) |
| `sin(a)·r`, a = float(k·π/180), integer r | 0 | 427 (0.16%) | 0 |
| `cos(k·step)·r` | 0.71% (near-zero results) | 0 | 0 |
| **the game's 9 `fsin`→`_ftol` sites**: `fild k; fmul m32 step; fsin; fmul m64 A; _ftol` with the game's step (`0x473348`) and its five amplitudes (`0x473350`, `0x473358`, `0x473370`, `0x473408`, `0x473410`), all k in [−65536, 65536) | n/a | **0 of 1,310,720** (0 of 131,072 per A and precision; bound 0.0023% each) | n/a |

The flips come from the x87 sine being wider than a double. The intermediate is exact (or one ulp from it) on x87 but rounded twice in the lifted code, so a product landing on an integer can fall just below it. The game's step constant (`0x473348`, slightly below π/180) keeps its angles off the exact multiples where this happens. The first consumer of each transcendental result in game code (inventory, straight-line): store m32 32, `_ftol` 9, store m64 3, branch 2.

**Guest functions exposed** (inventory "x87 exposure"; callers three levels up):

- Game functions containing transcendentals: `0x40b940`, `0x40ba30`, `0x40d300`, `0x4142b0`, `0x420e20`, `0x429b60`, `0x456150`, `0x456670`, `0x4566a0`, `0x463830`, `0x464150`, `0x464880`, `0x465250`. Their callers converge on `0x446040`, `0x45d1a0`, `0x41a310`, `0x45f5d0`/`0x45fcf0`, `0x41bf70` and `0x43e170`.
- The CRT's `fyl2x`/`f2xm1`/`fscale` helper (`0x4692b2` via `0x469290`, with `0x46bc50`/`0x46bc95`/`0x46bd39`) is called from game functions `0x45ff90`, `0x465300`, `0x465970`, `0x465a80`.
- Whether any of these run during a battle, as opposed to effects and menus, is not known yet (next steps).

## Proposed fixes (not done; each is cheap)

- **Control word reserved bits** (runtime, graphics-hle's file): `cpu.fcw = (v & 0x1F3F) | 0x0040` in `fldcw_set`. graphics-hle already sets bit 6. The oracle reads back `0x1F7F` for `0xFFFF`.
- **`fxam`**: a double subnormal is a normal number in an x87 register, so classify `FP_SUBNORMAL` as normal (C2) in `fxam_set`. Not used by the game.
- **24-bit precision exactly** without double rounding: compute the double result with round-to-odd (an exact error term from `fma`: `fma(a,b,-p)` for products, TwoSum for sums, `fma(-q,b,a)` for quotients, `fma(-s,s,x)` for roots), then round to float. That requires `FADD24(a,b)`-style helpers instead of `FPREC(a op b)`, a lifter and `rt.h` change. Only worth it if 24-bit precision becomes the target (a Windows-faithful oracle).
- **Software 80-bit for 64-bit precision**: not needed for this game, since 64-bit precision is only selected on the FDIV-bug path.
- **Closer transcendentals**: reduce the argument with x87's 66-bit π (exact in double-double, then libm on the reduced value). That should remove the large m64 distances near multiples of π and reproduce `fsin(double π)`. Bit-matching x87 at 64 bits in general would need Intel's algorithms. Measured m32 exposure is already 0 in 262,144 samples per instruction.

## Corrections to the plan and README

- README "x87 model", "Precision control 24-bit rounds every result to float": wrong for the transcendentals and `fscale` (fixed; see bug 1). Precision control applies to add/sub/mul/div/sqrt only.
- README and plan Phase 2 note: "64-bit precision mode is approximated by doubles" is true but does not affect this game. CRT start-up sets 53-bit precision, and only the FDIV-bug path selects 64-bit. The approximation that matters at 53/24-bit precision is that values wider than a double never exist in the lifted registers: transcendental results, `fldpi`/`fldl2e`, and the CRT's m80 constants.
- README: "Transcendentals use libm, which can differ from x87 in the last bits." This holds for arguments of moderate size. Near multiples of π, x87's 66-bit π gives m64 results up to 3,667 ulps from libm's. m32 results did not differ in any sample.
- Plan Phase 2 note, instruction mix: `fptan` also occurs (1 site, `0x40d300`).

## Notes for the other sessions

- **graphics-hle:** its native record-against-native playback divergence cannot be explained by the x87 deviations above, because both runs use the same lifted arithmetic. The bugs fixed here do change results at 24-bit precision, and at 53-bit precision for small `f2xm1` arguments, so frame hashes may move after merging. The thread switch saves and restores the whole `cpu` struct, x87 included (checked on the branch).
- **Merging:** `tests/harness/lifted_main.c` has weak stubs for `hle_clock`, `imgdiff_main`, `hle_frame_init` and `rt_override` (graphics-hle's `rt.c` references them). The Makefile flag parser drops `$(SDL_CFLAGS)`. This branch does not touch `runtime/` or the Makefile.

## Next steps

- Find out whether the transcendental functions run during battles (the 9 `_ftol` sites are covered exhaustively above; the m32 and m64 stores are where differences could remain). Count calls to the 13 functions and to `0x469290` per frame during a replay (an `RT_TRACE`-style counter in `ENTER_FN`). If they do, log their float inputs and outputs natively and under the Phase 0 probe for the same replay frames, to see whether any stored float differs in real play.
- Optionally implement the 66-bit π reduction for `fsin`/`fcos`/`fptan` and re-measure m64.
- If a Windows-faithful oracle (24-bit precision) becomes the target, implement exact 24-bit rounding (above) and rerun the suite under 0x007F.
- The m64 rates above are specific to Apple's libm. Rerun the lifted side once a wasm build exists, since Emscripten's libm will differ.
- Keep the suite in the loop: rerun `make -C tests` after any `lift.py` or `rt.c` change (46 s; the oracle reruns only when the snippets change).
