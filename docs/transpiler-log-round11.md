# Transpiler round 11 (branch tp11/review2-fixes, from 5642142)

Work stopped early (machine restart). Part A is done and committed; Part B is not started in code.

## Part A, per finding

- **B6 command injection, driver small items**: `src/yrun.cpp` built `system()` strings from the source path. Now `runArgv` (fork+execvp; `_spawnvp` with quoting on Windows) is used in the installed mode and in the source-tree mode. `-t` honours `-o` (binary at the path, C++ at `<path>.cpp`). An unwritable output directory prints `cannot write ...` (exit 1), no "Internal C++ Error". Test: `tests/transpile/driver_paths.sh` (names with `$(..)`, backtick, `;`, quotes, newline, spaces; `-o`; read-only directory; both layouts; run by `tests/transpile/run.sh`).
- **B5 parallel `-t`**: source-tree mode shares `transpiled.cpp` and the `transpiled_bin` target; now an exclusive `flock` on `<runtime dir>/transpiled.lock` covers write, build and copy. The shared `transpiled.cpp` stays (the CMake target needs the file). Test: the parallel part of `driver_paths.sh` (3 programs at once).
- **B1 read-only list parameter**: the `RoWalk` optimisation is kept but made sound: the call passes the caller's list uncopied only if the list (or dict keys and values) holds only scalars (`__y_only_scalars`, run-time scan in `__y_shallow_ro`), and the walk reads/writes no variable but the parameter and its own block-scoped locals (no globals, no other parameters). Test: `tests/transpile/r11_ro_param.ymm` (plus, less, bool, count, at, `__to_string__` in f-string and println, dict key, nested list element, global object read, global assign dropping an object with a destructor, scalar-only fast path, dict parameter).
- **B3 compound assignment type lock**: the Env path and the typed boxed-Value path now wrap the result of `+= -= *= /= ...` in `__y_typed` (`statements.cpp`). The matrix test also found that multiple assignment stored first target first; the VM stores last target first (matters for the type-lock error); fixed. Test: `tests/transpile/r11_typed_stores.ymm` (native, Env, global, field, reference, loop variable, swap, multi-assign, float/string/list/bool typed).
- **B2 `++` at the limit**: an untyped int stays native for `++/--` only if it starts from a small literal (`analysis.cpp`); any other init becomes Value and grows into a BigInt. Test: `tests/transpile/r11_int_limits.ymm` (inits from variable, parameter, field, list element, call, global; `++ -- += -= *=`, unary minus and abs of INT64_MIN).
- **B4 default writing through `@`**: root cause: the default-value chunk built by `__y_param` loaded earlier parameters with `OP_GET_LOCAL` (a copy), so `@x` in a default was a copy. Now `OP_REF_LOCAL` for reference parameters (new `refMask` argument, `refMaskStr` in `transpiler.hpp`, three emit sites). Test: `tests/transpile/r11_ref_default.ymm` (function, function value, method, bound method, lambda, recursion, onward `@`, keyword/given argument, `@l[0]`).
- **B7 deleted local read**: with a `delete` anywhere in the program, a returned Value goes through `__y_nt` (NoType -> None). Test: `tests/transpile/r11_deleted_read.ymm`.
- **Chunk question (`__y_finish_return`)**: no leak. `FunctionObject::~FunctionObject` deletes its chunk. Measured 2,000,000 calls through a function value with a float return conversion: max RSS 7 MB native, 10 MB VM.
- B8: not fixed, repro stays in `tests/transpile_todo/`.

Fixed repros were removed from `tests/transpile_todo/`.

## Checks run

After the last Part A source change (B7 commit): `tests/transpile/run.sh` (114 pass, 0 else), each topic's tests. `tests/run.sh` was run after the B3 commit (all pass except the then-untracked new test without `.expected`; fixed in the B2 commit). Corpus run of `example programs` alone (wrong book path, 54 pass, 12 vm_skip) before the B2-B7 commits.

## NOT run after the last code change

Full corpus (`example programs` + book `ch*`; correct book path is `/home/phd/Desktop/CppStuff/Projects/y--lang/ylang-book-work/examples/ch*`), `tests` folder checker, `scripts/transpile_bench.sh` (before/after), `scripts/transpile_opt_check.sh`, `scripts/depth_probe.py`, `tests/run.sh` after B2-B7, `docs/transpiler-status.md` update. The B1 run-time scan and B2 Value demotion may cost speed in benchmarks: measure first.

## Part B state (no source changes)

Bench programs added: `tests/transpile/bench/b_trycatch.ymm`, `b_recobj.ymm`, `b_listops.ymm`, `b_strings.ymm` (not yet measured natively; VM runs: b_recobj 0.68 s, b_trycatch 0.66 s, b_listops 0.36 s, b_strings 0.35 s on a loaded machine, not comparable with the review).

Findings from reading:
- b_trycatch: the throw is in a callee (`risky`), so a same-function jump does not help this program. Each throw costs three C++ throws: `__y_throw_typed` throws and catches locally, `__y_throw_or_warn` throws for real, and `__y_current_error()` (first line of every generated `catch (...)`) rethrows with `throw;` to find the type. Plan: build the error without the local throw/catch; make `__y_current_error` take a fast path when `abi::__cxa_current_exception_type()` is `LangError` (object pointer from `std::current_exception()` on libstdc++/libc++, fallback to the rethrow). Then measure best of 5 at -O3. Further: skip handler-less intermediate frames only if still identical for `finally`, destructors, positions.
- b_recobj: `Class(args)` already has a fast path in `__y_call_vm` (`transpiler_runtime.hpp` ~2270). Remaining cost per call: argument `std::vector`, `__y_call` dispatch, `std::string("__construct__")` lookup in the MRO per call, the `full` vector, Instance creation. Plan: cache the resolved `__YNative` constructor per call site, keyed on class pointer and `g_classEpoch` (as the round 8 `__YOp` caches), and call the body without the vectors. Profile with `perf` first.
