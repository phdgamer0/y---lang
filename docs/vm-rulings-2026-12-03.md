# VM rulings of 2026-12-03: what was done

Branch `vm/rulings` (from `b7e58b3`). One section per ruling: verdict, what each backend does, tests.
The measurements and check results are at the end.

Backends: VM = the bytecode VM (`ymm file.ymm`); `.ymc` / `.yb` = compiled files; old native = `ymm -t` on a dynamic
file (`include/ylang/transpiler_runtime.hpp`, `src/transpiler/`); strict native = `ymm -t` on a `#mode=strict` file
(`src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`).

## Ruling 1: `int == float` and the other int/float comparisons are exact above 2^53 (DONE)

`==` is truthiness in y-- (`2 == 5` is true, lint W0018) and `===` needs equal types, so no operator ever compared an
int with a float for equality (see `docs/hunt-vm.md`). `<`, `<=`, `>`, `>=` between int, bigint and float were already
exact (`numCompare`: ties after rounding are decided with `floorToInt`); a table of 17 x 15 value pairs checked against
Python's exact comparison found no difference (`min`/`max`/sort give the same on ties as before). The one place that
rounded was `x is in vector` (`item.asFloat() == lhs.asFloat()`): fixed with `numExactEqual` (`src/vm_ops.cpp`), so
`9007199254740992.0 is in vector(9007199254740993, 2)` is false.
Backends: the old native backend uses `__y_lt` etc. for mixed int/float and was already exact; the strict native backend
too (`tests/strict/ok_numeric_exact.ymm` builds natively and prints the VM's text). `.ymc` equals the VM (same instructions).
Tests: `tests/num_exact_negzero.ymm`, `tests/num_exact_vector.ymm`, `tests/transpile/num_exact_negzero.ymm`,
`tests/strict/ok_numeric_exact.ymm`, `tests/strict/native/numeric_exact.ymm`.
Open point for the owner: `9007199254740993 == 9007199254740992.0` is still true, as every `==` between two truthy values is.
If "exact `==`" meant a value `==`, that is a different, larger decision (it would change `==` for all types).

## Ruling 2: sign of zero (DONE)

`OP_NEGATE` now negates a float with IEEE negation, the compile-time fold of `-literal` / `-const` does the same
(`src/compiler.cpp`), so `-0.0`, `-z` (z = 0.0) and `-(0.0)` give `-0.0` with folding on and off (`YMM_NO_FOLD=1`),
from `.ymc` and from `.yb`. Old native: `__y_negd` and `__y_neg` (`transpiler_runtime.hpp`). Strict native: `ys::fneg`
(`strict_rt.hpp`) and `foldConst` (`strict_emit.cpp`). `0.0 - 0.0` stays `0.0` (binary minus).
Tests: `tests/num_exact_negzero.ymm` (+ transpile + strict copies); seven `tests/strict/native/*.expected` and
`tests/transpile/r16_neg_zero.expected` changed (list below).

## Ruling 3: const arguments (DONE)

A value passed by value loses its `isConst` flag in the callee unless the parameter is declared `const` (VM binder in
three places: `inlineCall` in `src/vm.cpp`, the fast and the general path of `VM::callValue` in `src/vm_ops.cpp`; also
the elements of `*args` / `**kwargs`). References (`@x`) keep their const rule; type locks (`x: int`) are kept; the
receiver (`self`) of a method stays const (a const object still cannot be changed by a method call).
What the VM did before and does now (`tests/const_args_by_value.ymm`, a const argument written in the callee):

| passed by value | before | now |
|---|---|---|
| number, bool | ConstError | writable copy |
| string | writable (a copy) | writable (a copy) |
| list, dict (set and tuple not probed) | writable (a copy of the container) | writable; the elements that are shared stay const, as for `let c2 = c` (`shallowCopy` marks them) |
| object | ConstError | the same object, its fields are writable (it is shared: the const original changes) |
| `@x` | ConstError | ConstError |
| `$x` | writable copy | writable copy |

The object case follows the ruling literally; note that `let c = o` of a const object still keeps `c` const (the ruling
speaks about arguments only). Old native: the binder (`__y_bind`) and the generated entry code clear the flag the same
way (`transpiler_runtime.hpp`, `src/transpiler/statements.cpp`, `classes.cpp`); the operator stubs of the runtime
(`__YOp`) hand their operands through (`FunctionObject::keepArgFlags`). Strict native: the checker decides constness
by name, so nothing changes (`tests/strict/native/const_args_by_value.ymm` proves equal output). A reference parameter of the old native backend takes the const flag from the argument or from what it points to
(`__y_ref_const`), so `@o` of a const object still raises ConstError natively. The full VM test is also a native test (`tests/transpile/const_args_by_value.ymm`).

## Ruling 4: call depth limit (DONE)

`ymm --max-depth N file.ymm` (100 to 5,000,000), `"max_call_depth": N` anywhere in a `ymm.json` next to the program
(a plain key scan, not a JSON parse), or the environment variable `YMM_MAX_DEPTH`; order: flag, manifest, environment,
default 20,000. `ymm.json` was not read by `ymm` before (only by Yenv); Yenv runs `ymm <entry_point>`, so the key works
from the project folder without a change in Yenv. The value stack grows with the limit (26 slots per frame). Old and
strict native programs read `YMM_MAX_DEPTH` at start-up (`__y_max_depth`, `ys::max_depth`); they do not read `ymm.json`
(a compiled program has no project folder). The native C stack must hold the frames: a native program with a very
large limit raises the stack-overflow RecursionError of its stack guard first. `ymm --help` and `ymm explain
RecursionError` describe it. Test: `tests/depth_limit.sh` (run by `tests/run.sh`; `NATIVE=1` also builds the two native
backends).

## Ruling 5: fast `throw` (DONE)

The prototype (`archive/vm-throw-proto-2026-11-29`) is applied to the current `VM::run`: the body of
`catch (LangError &)` is a local function (`handleLangError`) and `OP_THROW` calls it directly and jumps to the handler.
Beyond the prototype: `throw err` of an error instance, `OP_RETHROW` and the re-raise at `OP_END_FINALLY` also take the
direct path (`buildThrownError` in `src/error_runtime.cpp`; a value that is not an error still raises the TypeError the
old way). A throw with no handler in this `run()` is rethrown as a C++ exception, so traces, destructors during
unwinding, warning rules and error texts are as before (`tests/throw_direct.ymm` prints the same on the old and the new
binary). Errors the VM raises itself and errors from natives still use the C++ unwinder. The prototype's one failing test
(`bugfix_transpiler_files`) passes. Only where `USE_COMPUTED_GOTOS` is defined (GCC/Clang), as in the prototype.

## Ruling 6: closures with a capture list (DONE for the VM and `.ymc`/`.yb`; the native backends refuse)

Syntax: `define lambda function<<@a, $b, c, *>>(x: int) -> int: { ... }` and `define function name<<...>>(...)` for a
nested function. `@a` by reference, `$b` deep copy, `c` shallow copy (like `let c2 = c`), `*` / `@*` / `$*` every name the
body uses that is a local of the enclosing function or a top-level `let` of the file (functions, classes and built-ins
stay global; a probe compile of the body finds the names). Names and one wildcard can be mixed; `<<>>` is allowed; the
list is optional and without it nothing changes. The captured values are taken when the function value is created; a
missing name fails then (NameError). A `@` capture of a local whose scope ended reads NoType like any dead reference.
A captured name is a local variable of the function, so a number captured by copy is reset at every call (a captured
list or object is shared between calls; use `@` to keep state in a number).
Implementation: the compiler adds the captured names as locals after the parameters, then calls the built-in `__closure`
with the function and the captured values; it makes a copy of the function object that holds the values
(`FunctionObject::captured`, `captureSlots`, `origin`), and every call pushes them after the arguments. `.ymc` stores the
slot count in the high bits of the `returnsRef` byte (a file without closures is byte-identical to before), `.yb` in a
`.captures N` line, the loader's stack check counts the slots. Strict mode types the captures (`S0037 capture-unknown`,
`S0038 capture-name`, `ymm explain`), the linters count the capture list as a use of the names. Old and strict native
backends refuse a capture list with a reason (`tests/strict/refused/closure_capture.*`; the old backend lists it as an
unsupported construct).
Tests: `tests/closures_capture*.ymm`, `tests/strict/ok_closure_capture.ymm`, `tests/strict/bad_capture_unknown.ymm`,
`tests/strict/refused/closure_capture.ymm`.

## Throw benchmarks (ruling 5)

`perf stat -e instructions:u`, median of 3 runs, release build, base = `b7e58b3`, new = this branch (instructions in
millions, task-clock in ms). `b_throw_depth` and `b_throw_instance` are new (`tests/transpile/bench/`); the others are
no-throw controls to see the layout effect the audit warned about.

| program | base instr | new instr | change | base ms | new ms |
|---|---:|---:|---:|---:|---:|
| b_trycatch | 18,372 | 1,921 | -89.5% | 1,219 | 192 |
| b_throw_depth (throw 0 to 19 frames deep) | 2,772 | 304 | -89.0% | 189 | 31 |
| b_throw_instance (`throw AppError(..)` and `throw KeyError, ".."`, finally) | 17,936 | 1,573 | -91.2% | 1,210 | 161 |
| fib_untyped (control) | 3,905 | 4,053 | +3.8% | 308 | 350 |
| method_calls (control) | 2,598 | 2,667 | +2.7% | 213 | 222 |
| b_recobj (control) | 3,588 | 3,626 | +1.1% | 368 | 374 |
| loop_sum_untyped (control) | 3,556 | 3,606 | +1.4% | 275 | 264 |
| n_queens (control) | 3,569 | 3,579 | +0.3% | 303 | 306 |
| b_listops (control) | 2,111 | 2,122 | +0.5% | 190 | 188 |
| refs_call (control) | 7,625 | 7,504 | -1.6% | 638 | 637 |

The call-heavy controls got 1 to 4% slower: the binder now clears the const flag of each argument (ruling 3, one more
branch per argument) and the code moved. Not chased.

## Programs whose output changes

Found by running every program of `example programs/`, the book examples (`ch*`), and `tests/` with the base binary and the
new one (5,157 programs, a second base run filters out programs with unstable output): 64 differ. 15 of them are new
tests of the rulings. The rest:

Ruling 2 (`-0.0`):
- `book/examples/ch01/p4/e4.ymm`: `3 2 4 0.0 100000000000000000000.00` becomes `3 2 4 -0.0 100000000000000000000.00`
- `book/examples/ch01/p6/z2.ymm`: `0.0 0.0 -0.0 0.0 0.0 0.0 true true` becomes `-0.0 -0.0 -0.0 -0.0 -0.0 -0.0 true true`
- `book/examples/ch15/p7/d/c08.ymm`: `inf 0.0 3` becomes `inf -0.0 3`
- `book/examples/ch01/p6/z1.ymm`: line 39 `0.1 100.0 1e+16 0.00001 0.0 1000000000000000.0 123456789.0` becomes `... 0.00001 -0.0 ...`
- `tests/strict/native/` (36 programs, only the sign of a zero changes; `.expected` updated): `float_basic`, `neg_zero`,
  `print_forms`, `conversions`, `fuzzb_11_{0,1,2,10,14,16,19,21,22,26,27,35,40,43,45}`, `fuzzn_2_{3,8,14,16,18}`,
  `fuzzn_3_{1,8,9,10,11,12}`, `fuzztup_2_{50,75,175,200,275,325}`
- `tests/transpile/r16_neg_zero.ymm`: `0.0 0.0 0.0 0.0 0.0 0.0` becomes `-0.0 -0.0 -0.0 0.0 -0.0 0.0`

Ruling 3 (const arguments; the programs are the tests written for the old rule, `.expected` updated; the old output
was `... Cannot assign to const variable`, the new one is the value the callee computes):
- `tests/transpile/r13_const_lock_args.ymm` (its header comment said the flag travels; rewritten), `r15_bigint_const`,
  `r15_constargs`, `r15_constparam`, `r15_let_copy`, `r15_none_const`, `r16_comp_const`, `r16_ternary_const_arg`.
  Example: `r15_constargs` line 5 `w6 Cannot assign to const variable` becomes `5`.

Not caused by a ruling: `tests/transpile_todo/gc_cycle_destructor_timing.ymm` prints `true 199858` (base) and
`true 199856` (new): its own header says the collector schedule differs between runs of the VM and native; the new
`__closure` built-in is one more global object. `book/examples/ch13/h1.ymm` prints the path of the ymm binary.
No program of `example programs/` changes. No book example changes because of ruling 1, 3, 4, 5 or 6.

## Check results (final build, commit `3916575` plus the docs commit)

| check | result |
|---|---|
| `tests/run.sh` (VM suite, `.ymc` and `.yb` round trips, transpile suite, strict suite, depth limit, example programs) | 259 passed, 0 failed (start value 250; +9 files: 6 closure/const/numeric tests, throw_direct, depth_limit, ...) |
| `tests/transpile/run.sh` | 191 pass + 11 typed pass, 0 differences (start 189 + 11) |
| `tests/strict/run.sh` (includes `refused/`, `native/`) | 191 passed, 0 failed (start 186) |
| `scripts/strict_examples_check.py --all` | 3,870 rows, 0 verification failures |
| `scripts/strict_native_all.py` | 0 differences; 2 programs skipped because their VM output is not deterministic (as before) |
| quick strict fuzz (`checks_for_change.sh`, 60 each x 5 modes, seed 4242) | 300 pass, 0 differences |
| full strict fuzz (`strict_fuzz.py` plain, --classes, --errors, --dicts, --tuples; seed 4242, 130 each, built natively and compared) | 650 pass, 0 differences (642 strict native, 8 old backend) |
| corpus (`example programs` + book examples, `transpile_check.py`) | `{'pass': 3747, 'vm_skip': 88, 'module': 30, 'by_nature': 5}`, 0 differences (this worktree lacks 6 ignored programs) |
| `ref_fuzz.py` seeds 1-300 (release, `.ymc`, `YMM_NO_FOLD=1`) | 300 programs, 0 crashes, 0 sanitizer reports, 0 differing |
| `ref_oracle.py` seeds 1-300 | 300 programs, 0 violations |
| `fold_fuzz.py` seeds 1-300 (release, no-fold, `.ymc`, no-fold `.ymc`) | 300 programs, 0 differing |
| ASan+UBSan `tests/run.sh build/asan/ymm` (`YMM_NO_TRANSPILE=1 STRICT_NATIVE=0`, `ASAN_OPTIONS=detect_leaks=0`) | 256 passed, 2 failed: `bugfix3_runtime_values` (stack overflow of the native stack in nested `VM::run`) and `bugfix3_front_lints` (60 s timeout); both fail the same way on an ASan build of the base `b7e58b3`; no other sanitizer report |

## Not verified

- Intermediate commits are not built one by one: the per-ruling commits were cut from one working tree by hunk, the last
  commit moves hunks that landed in the wrong place. Only the final tree was built and tested.
- The fuzzers do not generate capture lists, `--max-depth`, or const arguments passed to callee-written parameters; the
  ruling 3 and 6 coverage is the hand-written tests only.
- Ruling 3 for sets and tuples passed by value was not probed.
- `--max-depth` above a few hundred thousand was not run on the VM (the value stack reserves `26 * N` slots up front);
  native programs with a large limit are bounded by their C stack.
- The Windows path (`ymm.json` read, `std::getenv`) was not built.
- ASan was not run with the native suites (they build C++ with the ASan `ymm`); the two ASan failures are pre-existing.
- `ymm.json` is found by scanning the file for `"max_call_depth"`; a key of that name inside a string or comment would be read.
- The old native backend's refusal of a capture list was checked by hand (`ymm -t tests/closures_capture.ymm` prints `error[unsupported]` with the reason); no suite covers it.
