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

# Part B: speed (branch tp11b/speed, from 6d2232e)

Measuring: the machine was loaded the whole time (load 10 to 40, other agents), so wall times are noisy. `build/w/t.sh` style numbers below are best of 5 user+sys seconds and the user
instruction count (`perf stat -e instructions:u`, independent of load) of the VM run and of the native -O3 binary of the same program.

## Before (profiles, `perf record`, no callgraph on this machine)

| program | VM s (Minstr) | native s (Minstr) | profile |
|---|---:|---:|---|
| b_trycatch | 0.49 (4576) | 1.38 (7654) | 68% in libgcc_s / libstdc++ unwinder (`_Unwind_Find_FDE`, `__gxx_personality_v0`), `findErrorType`, hash maps of `LangError`; 3 C++ throws per y-- throw |
| b_recobj | 0.68 (3571) | 0.87 (3726) | `VM::run` 13%, `Sp_counted_base::_M_release` 11%, `Value` copy 8%, string hash 6%; VM runs came from `let self.f = v` (OP_SET_PROPERTY with the declaration flag was not on the fast path), `__y_sc` of an instance (OP_SHALLOW_COPY run) and `obj !== None` (OP_STRICT_NEQ run): 655,000 `VM::run` for 327,670 objects |
| b_listops | 0.30 (2077) | 0.26 (2331) | `Interpreter::Resolve_methods` runs one `VM` plus one `Chunk` per element of `map` (200,001 VM runs): malloc/free 16%, `quickenChunk`, `Chunk::write`, `VM::VM()` |
| b_strings | 0.52 (3755) | 0.28 (2381) | refcounts 10%, `Resolve_methods` + `extDispatch` ~10%, dict hashing 13% |

## Changes (each its own commit, each with a test `tests/transpile/r11b_*.ymm`)

1. `native throw` (dbf51d1): `__y_throw_typed` builds the error without a local throw/catch; `__y_current_error` checks `abi::__cxa_current_exception_type()` and reads the object from the
   `exception_ptr` (libstdc++ / libc++ only; the rethrow path stays for others); helpers are `always_inline`. b_trycatch 1.38 s (7654 M) -> 0.66 s. Kept. Test `r11b_trycatch`, `r11b_trycatch_uncaught`.
2. `native objects` (b267112): after the VM has run a `let self.f = v` declaration once for (class, caller, `g_classEpoch`), repeats store directly (flags from the op); the first run stores the
   value itself over the op's binder copy; `obj !== None`, `===`, `!=` against a non-object skip the VM unless the class has `__identical__` / `__distinct__`; `let a = obj` skips OP_SHALLOW_COPY unless
   the class has `__copy__` (per class and epoch: `__y_no_dunder`). b_recobj 0.87 s (3726 M) -> 0.32 s (2169 M); VM runs 655,327 -> 7. Kept. Test `r11b_objects`.
   Found on the way (fixed): `let self.x = v` emitted a shallow copy of `v` natively; the VM stores `v` as it is. A global list stored in a field stayed shared in the VM and was copied natively, and
   `__copy__` ran natively only. `classes.cpp` `transpileFieldLet` no longer uses `letValue`. The same copy still happens in `OP_SET_PROPERTY` with a declared type (`let self.x: list = g`)
   and in a plain `self.x = g` that takes the slow VM path (the op's binder copies a container argument): not changed.
3. `native try/catch` (a5a1b2f): a function with a `throw Type, msg` outside any try is a template `template <bool NT = false> yf_f`. A statement inside a try body that is just a call of such a function
   (expression statement, `let v = f()`, `v = f()`, `v op= f()`, `return f()`) is rewritten by `transpileStmt`: the call runs as `f<true>`, whose `throw` puts the error in `__y_nt_slot` and returns;
   the caller checks the slot and `goto`s the handler of the innermost try, which is then emitted after the C++ try (outside the catch clause; unmatched errors go on with `__y_rethrow`).
   Counted: 200,000 C++ throws before, 0 after. b_trycatch 0.66 s (7654 M -> 2028 M) -> 0.23 s. Kept. Not used when the program reads `.line` / `.col` of errors (`g_usesPos`: positions are stamped by the statement wrapper) or has
   destructors / `delete` (`programHasDelete`); a try with only `finally` blocks the jump (the error must pass the finally code); sites in lambdas, `for` step lambdas and nested functions use the plain call.
   If the marker of the call is not found exactly once in the statement text the plain call is put back, so a call is never run twice. Test `r11b_trycatch_jump` (statement forms, nesting, finally, loops, break / continue,
   recursion, else, warnings, function values, errors in catch and finally, uncaught).
   Not done: methods are not templated; `throw expr` (an instance) and throws inside a try of the same function still use C++ throws; a function that throws only through a callee does not flag.
4. `native list.map` etc. (2d1bea2): `__y_list_functional` loops over a snapshot of the elements for `map select reject find Any_Of All_Of None_Of` on a list with a function argument. One VM run per element is kept (a
   leased VM, one prebuilt chunk) because the VM counts nested runs (500): `tests/transpile/r7_depth_builtin.ymm` failed with a loop without it. A transpiled function with one plain parameter is bound
   directly (as the binder: container copy, const flag) and its body called inside that run. b_listops 0.26 s (2331 M) -> 0.11 s (1040 M). Kept. Test `r11b_listops` (also a recursion through `map`, errors, wrong arity, typed parameter, set / string / tuple / dict receivers).
5. `native Class(args)` (414ff31): the constructor found per class and epoch (one entry). b_recobj 2169 M -> 2053 M instructions (5%). Kept (small).
6. Not done: item 4 of the brief (string method resolution per call site). b_strings native is already below the VM (2381 M against 3755 M instructions); the resolver is a chain of `m->method == "..."` in
   `src/methods.cpp` (VM side), a per-site cache needs a change there or a native copy of the semantics of every string method (most mutate by default); not worth the risk for ~10%.

## After (bench script, load average 40 at the time, so only the ratio counts)

| program | vm s | native s | ratio |
|---|---:|---:|---:|
| b_trycatch | 0.44 | 0.23 | 0.52 |
| b_recobj | 0.42 | 0.28 | 0.68 |
| b_listops | 0.26 | 0.11 | 0.43 |
| b_strings | 0.41 | 0.26 | 0.65 |
| comprehension | 0.07 | 0.08 | 1.16 |
| dict_insert_lookup | 1.35 | 0.26 | 0.19 |
| fib_typed | 1.38 | 0.11 | 0.08 |
| fib_untyped | 0.32 | 0.11 | 0.35 |
| float_loop | 0.22 | 0.01 | 0.06 |
| list_build_sum | 0.34 | 0.11 | 0.31 |
| loop_sum_untyped | 0.30 | 0.08 | 0.25 |
| loop_sum | 0.90 | 0.03 | 0.04 |
| method_calls | 0.21 | 0.10 | 0.46 |
| nested_loops | 0.42 | 0.14 | 0.34 |
| n_queens | 0.35 | 0.25 | 0.72 |
| prime_sieve | 0.48 | 0.25 | 0.52 |
| string_build | 0.06 | 0.04 | 0.56 |
| while_loop | 0.95 | 0.01 | 0.02 |

`comprehension` (0.07 / 0.08, 1.03 in the review) is within noise at this size and untouched. (The `DIFF` marks of b_trycatch and b_strings in the script are the VM's compile-time warnings in its output, not a difference in results.)

## Checks after the last code change

- Corpus (`example programs` + book `ch*`): pass 3,744, runtime_diff 0, cpp_error 0, native_crash 0, timeout 0, by_nature 5, vm_skip 91, module 30; no program left `pass`.
- `tests`: 308 pass, 1 runtime_diff (`tests/transpile_todo/gc_cycle_destructor_timing.ymm`, B8, known), 1 vm_skip.
- `tests/run.sh`: 217 passed, 0 failed. `tests/transpile` strict: all pass (119 with the new ones).
- `scripts/transpile_opt_check.sh`: 120 same, 1 skipped (`rt_references`, no C++ for it, as before); no -O0 / -O3 difference.
- `scripts/depth_probe.py`: same table as round 9 (the direct-harness +1, `x++` with `__increment__` 248, destructor chain 497).

## Also found, not fixed

- A lambda inside a function cannot call a sibling nested function by name natively (`Undefined variable 'deep'`; the VM runs it). Repro: a `define function` inside `main` called from a `define lambda function` in `main`.
- `__y_strict_neq` on two objects asks `__distinct__` through the VM instruction, `__y_strict_eq` `__identical__`: consistent with the VM. (The generic template at the top of the header that negates strict_eq is shadowed.)
