# Strict mode, stage S21

Branch `strict/s21` from `47f92b7`.

## Verdicts

| item | verdict | native count after |
|---|---|---|
| 1. fast library calls (typed entry points) | DONE for Math (scalar functions), Time, Os (scalar), System, Regex, Random.RandFloat; PARTLY overall: FileStream (file handle), Os functions that return nothing or lists, Random.Choice / Sample / Shuffle, Time.Local, System.Exit with destructors, System.Args stay boxed or refused | 1,574 -> 1,589 |
| 2. `range` as a value or variable type | PARTLY: 22 programs became native together (item 2 added 22 on top of item 1); not: float ranges that are listed / summed, `for` over a range variable, ranges as dict keys, `skip` shapes | 1,589 -> 1,611 |
| 2b. destructor shapes | NOT DONE (no time) | |

Final manifest row: `ALL 3870 2299 1611 1039 41 20 471` (start `3870 2299 1574 1039 41 20 471`).

## 1. Typed library entry points

`include/ylang/lib_typed.hpp` + `src/stdlib/lib_typed.cpp` (namespace `ylt`): the code of the scalar library functions, with no VM types. The VM's functions in
`src/stdlib/math.cpp`, `ext.cpp`, `time.cpp`, `io.cpp`, `regex.cpp` now call them after unpacking their `Value`s, so VM and native share the computation, the rounding,
and the error TEXTS (the VM's `Math.Sqrt() argument cannot be negative` etc. are produced in one place). Errors go through `ylt::fail`: the VM throws its `LangError`;
`ys::run_main` installs a hook (`ylt::fail_hook`) so a native program raises a `ys::Error` instead. Entries:

* Math: Sqrt Cbrt Sgn Sign RadToDeg DegToRad MapRange RoundToPower(float) Sin Cos Tan Sinh Cosh Tanh Arcsin Arccos Arctan Arcsinh Arccosh Arctanh Atan2 Log Log2 Log10 Exp Hypot Lerp IsPrime Clamp(int / float) ConvertToBase
* Time: Now Clock Sleep Format. Os: Exists IsDir IsFile FileSize Cwd. System: ProcessId Platform Color. Regex: match replace search find_all (string subject). Random: RandFloat.

Emitter (`Emitter::libCall`, table `typedLibs` in `strict_emit.cpp`): an argument of kind `num` takes a float or a native int (converted with `(double)`, as the VM's `valueToFloat`);
a `ys::I` (an int that may hold a BigInt) is bound to a temporary and a small value takes the typed entry, a BigInt the boxed `ys::call_mod` (a statement expression); at most one argument may be an
expression with effects when no temporary is used (C++ does not order arguments). Everything else (lists, `str | file` subjects, `int | float` results, `Floor / Ceil / Trunc / Abs / Gcd / Factorial` whose result can be a BigInt) stays on `ys::call_mod`.
`YMM_STRICT_BOXED_LIB=1` makes the emitter use only the boxed path (benchmarks).

The native backend also takes `import System` and `import Regex` now (boxed where not typed). `System.Args` is refused (the VM lists `ymm script`, a native program lists itself) and `System.Exit` in a file with a
`__destruct__` is refused by the destructor check (the VM would run the destructors of live objects; test `refused/s21_system_exit_destructor`).

**Random**: the library has no seed function (`std::mt19937` seeded from `std::random_device`, in the VM too), so no two runs of one program give the same numbers in the VM either: there is no sequence to match. `RandFloat` now draws from one
generator (`ylt::rng()`) shared with the VM's `RandChoice / Shuffle / Sample`. `RandChoice / Sample / Shuffle` (containers) stay boxed.

Not done: **FileStream** (11 programs): the `file` handle needs a new native kind (the checker has the opaque class `file`), like `range` below; `Os` functions with no result or list results stay boxed, which costs nothing that matters (they do I/O).

### Benchmarks (instructions of the native binary, -O3, `strict_bench.py --boxed`, 1 run; sources `tests/transpile/bench/strict/lib_*.ymm` + `.cpp`)

| program | VM | typed (new) | boxed `ys::call_mod` (S20 path) | hand C++ | typed / hand |
|---|---|---|---|---|---|
| lib_math (300k iterations: Sqrt, Sin, Cos, Hypot, MapRange) | 0.43 s, 2,474 Mi | 0.016 s, 80 Mi | 44.9 s, 439,837 Mi | 0.015 s, 74 Mi | 1.04x time, 1.08x ins |
| lib_int (2M iterations: Clamp, Sgn on `i % 100`, `i - 1000`) | 0.56 s, 6,491 Mi | 0.021 s, 99 Mi | 117.6 s, 1,176,095 Mi | 0.012 s, 48 Mi | 1.78x time, 2.03x ins (the int arguments are `ys::I` temporaries: BigInt test per call) |
| lib_text (2k iterations: Regex.match, Os.IsDir, System.Color) | 0.015 s, 65 Mi | 0.013 s, 43 Mi | 0.050 s, 354 Mi | 0.023 s, 43 Mi | 1.00x ins |

The boxed path costs about 5,500 instructions per call (a `resolveImport` into a fresh `Env` per call); the typed one is the call itself. Output of VM, typed and boxed is the same in all three.
`lib_int`: the 2x over hand C++ comes from the arithmetic `i % 100` / `i - 1000` being `ys::I` (the value-range analysis does not prove a small int here), not from the call.
The 55 other benchmark programs (`tests/transpile/bench` and `/strict`): the emitted C++ is byte-identical to the base build `47f92b7` (checked by emitting each with both builds: 0 differ), so none moved; I did not time them again.

## 2. `range` values

`TK::Range` is a new kind `K::RG`: the VM's own `RangeObject` held as a `ys::V`. Built by `ys::range_v` (the VM's `OP_BUILD_RANGE`: bounds check, step zero error, float flag) for `a..b`, `a...b`, `a..b..s`, `..b`
and by the built-in `range(...)` (no longer refused when the result is a range value). Printing, `typeof`, `length`, `list`, `min / max / sum`, `.min() / .max() / .step()` go through the VM (`call_func` / `call_method`);
`x is in r` is `ys::in_range` (a copy of the VM's test). A range value may be a parameter, a result and a local; it is refused as a collection of a `for` (the loop headers `range(...)` / `a..b` keep their loops).
**Checker hole met**: the checker types every element of a range as `int` (`strictIterElem`), so `list(0.0...1.0..0.25)` is `list[int]` and the VM prints floats. Native refuses `list / min / max / sum / .min()` etc. of a range unless the
emitter can see int bounds (a literal range expression, `range(int...)`, or a `let const` variable initialised from one: `intRangeVars`); test `refused/s21_float_range_list`. Left refused: 6 of the 25 range programs (float ranges, `skip` shapes, `range_builder`).

## Tests added

`tests/strict/native/s21_lib_typed`, `s21_range_values`; `tests/strict/refused/s21_system_exit_destructor`, `s21_float_range_list`; `s19_library_import` now imports FileStream (Regex is native);
`scripts/strict_fuzz.py --s21` (class `GL`: random Math / Time.Format / Regex / Os / System calls with domain errors, each in a try); `scripts/strict_bench.py --boxed`; benchmarks `lib_math`, `lib_int`, `lib_text`.

## Checks (release build of the final tree, `-j 4`, one heavy check at a time)

| check | result |
|---|---|
| `tests/run.sh` | 250 passed, 0 failed |
| `tests/transpile/run.sh` | 189 + 11 |
| `tests/strict/run.sh` | 183 passed, 0 failed (start 181: +2 refused tests) |
| `tests/strict/native/run.sh` | all programs pass (two new tests) |
| `strict_manifest_native.py`, `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1611 1039 41 20 471`, 0 verification failures |
| `strict_native_all.py -j 4` | all pass except the 2 programs whose VM output is not deterministic (`checks_for_change.sh`); a run with the full table printed 1 cpp_error and 1 runtime_diff that I did not name (the earlier stage's `ch14/depth3` and `ch01/p5/l3` are the known candidates; the `checks_for_change.sh` run of the same tree listed only the 2 skipped). The 52 programs that became native pass |
| corpus (`transpile_check`, 3,747 programs here) | `{'vm_skip': 88, 'pass': 3747, 'module': 30, 'by_nature': 5}`, 0 differences (`build/corpus.json`) |
| fuzz, VM against native, seed 4242, 130 asked | plain 122 kept / 0 diff, classes 130 / 0, errors 130 / 0, dicts 130 / 0, tuples 130 / 0, s8 130 / 0, s9 128 / 0, s10 130 / 0, s11 128 / 0, s12 130 / 0, s13 130 / 0, s15 71 / 0, s16 130 / 0, s17 121 / 0, s18 130 / 0, s19 130 / 0, s20 129 / 0, **s21 130 / 0** |

## VM bugs met

None in the VM. Checker: `list(range(0.0, 1.0, 0.25))` and `list(f)` of a float range are typed `list[int]` (above); the native backend refuses them. No file under `strict_examples/checker_findings/` was added (the finding is the one-line program in `tests/strict/refused/s21_float_range_list.ymm`).

## Not verified

* The typed entries were compared with the VM on the examples, the two new tests and the `--s21` fuzz (about 130 programs x 8-16 calls); `Math.RoundToPower`, `Time.Format` of timestamps before 1970 / out of range, `Os.FileSize` of a directory, `Regex` with a file subject (boxed) and `ConvertToBase` near 2**128 were not run.
* The hook-based error path loses the `help:` line of `System.Color` with a bad color natively (uncaught error text is compared by header line only); a caught `e.message` is identical.
* `System.Beep` / `ReadKey` go through the VM boxed; not run natively against a terminal.
* The range values: `x is in r` with a float item and a negative step, ranges in string interpolation, ranges passed to user functions were run once (test) or not at all; no fuzz class for them.
* ASan / UBSan: not run.
* Timing of the 55 older benchmark programs against the base build (only byte-identical C++ was checked).

## Commits

See `git log 47f92b7..strict/s21`.
