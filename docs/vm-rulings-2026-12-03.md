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
