# Transpiler round 16: the 13 programs of round 15, the strict agent's two old-backend bugs, fresh seeds 201-205

Branch `tp16/diffs`, from `94b46b0`. Scratch (generated programs, checker caches) lived on the big partition, never in the repository.
Tools as in round 15 (`scripts/hunt/`), with one change in how they were run: the `one.sh` / `red.sh` scripts take `HUNT` from the
environment; a precompiled header under `$HUNT/one/pch` is keyed by nothing, so it has to be deleted after every edit of
`transpiler_runtime.hpp` (otherwise every program "fails to compile" with `redefinition of 'VM transpiled_vm'`).

## Result

| set | before | after |
|---|---:|---:|
| seeds 101-105 (1,500, default flags) | 13 (12 differ + 1 timeout) | 7 (6 differ + 1 timeout) |
| seeds 201-205 (1,500, fresh) | 19 on the first build of the round (18 differ + 1 timeout) | 13 (12 differ + 1 timeout) |

The target for the new seeds was under 10; it is not reached (13). Every one is classified below (two classes are not understood or not examined), none is a crash or a compile error. Counts are from a run of the final binary.

## Causes found, by program (old seeds, then new)

| cause | programs | at fault | state |
|---|---|---|---|
| the finally code of a `return` / `break` / `continue` in a try body runs inside the C++ try, so a `throw` / `return` in it was caught by the catch clauses of the same try (VM: it leaves the try) | g101_00232, g103_00179, g105_00014 (g103_00073 passed after it too) | native | fixed: the catch clauses rethrow when the try's finally flag is set; the finally code is emitted without the jump to an open handler (`statements.cpp`). Test `r16_finally_throw` |
| a list comprehension `[k for _ in ...]` over a `let const k` lost the const flag of its elements (`xs.reject(f)` with a function that assigns its parameter raises in the VM). This was the "unknown trigger" of round 15: the const reached `a.reject(pf19)` through such a list | g102_00246 and `tests/transpile_todo/r15_const_arg_unknown_trigger` | native | fixed (`flagArg` on the element). Test `r16_comp_const`. The repro is deleted from `transpile_todo` |
| `let i := pf1(x, MAX + pf1(10, 2))`: the name of the typed parameter for an overflow (`g_ckName`) was cleared by the nested call's own arguments, so the outer add raised the store text instead of `Type mismatch for 'b'` | g105_00261 | native | fixed: `formatArg0` saves and restores it. Test `r16_arg_overflow_nested` |
| a `try` / `finally` + destructor warning on a half-built object (`C17(bigint)` fails in the typed constructor, the destructor then reads a field that does not exist) | g103_00186, and see the new seeds | native | **left**: the VM defers the warning to a point of its own, native raises it at the next safe point; the known destructor-timing class (`tests/transpile_todo/gc_cycle_destructor_timing`). Minimal: `tests/transpile_todo/r16_ctor_fail_destructor.ymm` (a typed constructor refuses its argument, the destructor of the half-built object reads `self.n`: the VM prints one warning and exits 0, native raises it later and exits 1) |
| the typed return value `-> int` whose expression passes through a BigInt (`(c if f else d) * 5 // 3`): the checked native `*` raised on the overflow although the `// 3` brings it back (new g203_00021) | g203_00021 | native | fixed: a checked `//` `%` `>>` `&` `\|` `^` over a `+ - *` below it goes through the boxed code (`wideBelow`, `analysis.cpp`) |
| the return type check of the VM runs after the return left its try blocks; native checks inside the C++ try, so a `catch Error` of the same function took the `Return type mismatch` | g204_00078 | native | fixed: the failing check marks the depth of its function (`g_retChkDepth`), the catch clauses of that function rethrow. Test `r16_return_check_try` |
| a ternary argument `(i if false else k)` of a const `k` lost the flag | g203_00046 | native | fixed (`flagArg` on a ternary). Test `r16_ternary_const_arg` |
| two typed arguments that can fail in one call: C++ evaluates the arguments in no fixed order (GCC: last first), the VM binds left to right, so the `Type mismatch for 'x'` named the wrong parameter | g202_00258, g204_00230, parts of g202_00184 | native | fixed for calls with two or more fallible pieces (they take the sequenced form of `seqCall`) |

## What is left on the old seeds (7)

| programs | symptom | at fault |
|---|---|---|
| g102_00023 | VM `Division by zero`, native `Modulo by zero` (two pure operands that both raise) | native, the known order rule |
| g102_00191, g104_00102, g105_00192, g103_00186 | destructor timing / warning on a half-built object | native, known class |
| g102_00196 | value stack exhausted (VM) against the call-count limit (native) | by nature |
| g103_00232 | native timeout (deep recursion with try / catch in every frame) | by nature |

## What is left on the new seeds (13: 12 differ, 1 timeout)

| programs | symptom | at fault |
|---|---|---|
| g204_00015, g204_00217, g204_00271, g205_00123 | `__destruct__ of CN failed ... no attribute 'n'` / `~CN` order: destructor of a half-built object (typed constructor refused its argument) | native, destructor timing (known) |
| g204_00293, g205_00105 | VM `List index out of range`, native `Modulo by zero` / `boom` | looks like the known order rule for two operands that can raise; **not examined in detail** |
| g203_00129 | the same list grown by recursion has 2 more elements natively (limit reached at a different depth) | by nature (`recursion_limit` is the same: 19,997 against 19,998 frames) |
| g205_00241 | `Maximum recursion depth exceeded` raised at a different point | by nature |
| g202_00299 | native timeout: the program runs 0.7 s in the VM and 10.2 s natively at -O0 | native, **not understood** (the shape is deep recursion with exceptions again, as g103_00232; not minimised) |
| g202_00120, g202_00184, g204_00187, g204_00199 | which of two failures is raised first: `Type mismatch for 'a'` against `'b'`, or against `Cannot assign to const variable` / `List index out of range` | native, typed int parameter that receives a BigInt or a const in the same call as another failing argument; not minimised |

## The two bugs of the strict work (old backend)

(a) A `cached` function that returns None ran its body on every call natively (`nn(1); nn(1)` printed twice). The memo wrapper was only
emitted for functions with a result; `returnTypeStr == "void"` now gets a wrapper that stores `None` (`statements.cpp`). Test `r16_cached_none`.

(b) Wrong native output for bigint programs, found by running `tests/strict/native` and `tests/strict/ported` through the checker with
`YMM_STRICT_OLD=1` (382 programs: 307 pass at the start, 44 C++ compile errors, 25 output differences). After the fixes 373 pass, 2 do not
compile (below), 1 differs (`recursion_limit`, by nature) and 1 times out (`binary_tree`, the old backend is slow on it, the VM needs 1.7 s). Causes, each also a
plain-mode bug (checked by running the same program without `#mode=strict`):

| cause | programs | state |
|---|---|---|
| `-> bigint` (and `-> list`, `-> set`, `-> dict`, `-> tuple`, `-> vector`, `-> range`) return types were not checked or converted at all natively: `return 5` from `-> list` must give `[5]`, an int from `-> bigint` must be a BigInt, a wrong type must raise `Return type mismatch` | `s9_bigint_basic`, many fuzz programs | fixed: `__y_ret_vt` in the runtime, the VM's OP_RETURN rules. Tests `r16_return_type`, `r16_return_bigint`, `r16_bigint_basic` |
| `a: int \| float` parameters: the converted value (an overflowing int becomes a float) was thrown away (enforceType ran on a copy) | `num_store` | fixed. Test `r16_num_store` |
| the error of a return type spec carried no position (`e.line` / `e.col`): it takes the position of the `return` | `tuple_big` | fixed (`__y_ret_spec` gets the line and column). Test `r16_tuple_big` |
| typed string operands (`s * n`, `s - t`, `s < n`, ...) were passed as `std::string` to helpers that take Values: **a C++ compile error** | 44 `fuzzb_11_*` programs | fixed (operands boxed). Test `r16_string_ops` |
| `@s: string` parameters were `std::string&`, which cannot alias an Env slot: a C++ compile error | `param_semantics` | fixed: a Value reference. Test `r16_ref_string_param` |
| unary minus of a float: the C++ compiler folds `0.0 - x` into `-x` (`-0.0`), the VM's negation is `0 - x` | `neg_zero`, `float_basic` | fixed (`__y_negd`). Test `r16_neg_zero` |
| error positions of method calls (`None() has no method 'get'`, `Element not found in set`) and of `delete d[k]` | `none_nn*`, `fuzzn_*`, `dict_errors` | fixed (`__Y_AT` around method calls and delete; the method resolver gets the call site). Tests `r16_none_nn1`, `r16_dict_errors` |
| an ordered operand that is itself an ordered operator was declared `long long` and emitted as a Value lambda | `eval_order` | the C++ error is fixed; the program still differs: the VM evaluates all arguments and then binds, so `sum3(t("a", MAX) + t("a2", 1), t("b", 1), t("c", 1))` fails after `abc` ran, native fails after `a`, `a2` (the overflow is raised inside the first argument). **Left**, no repro file |

## A VM bug left alone

`0.0` and `-0.0` are one constant of the constant pool (`Chunk::addConstant` compares with `strictEquals`), so a folded `0.0 * -1.0` prints `0.0` in a chunk
that already has `0.0`, and `-0.0` otherwise; native prints `-0.0`. A one-line fix (compare `std::signbit`) made `tests/strict/native/float_basic` differ from the strict
backend, whose expected file was written with the bug. I reverted it and left `tests/transpile_todo/r16_neg_zero_constant_pool.ymm`; it needs the strict side to move too.

## Speed leftovers

Not done: the C++ `switch`, `//` `**` `<<` and float arithmetic on the native path, `self.f = self.f + v` in place, string literals built once, and the +1.1 % / +1.2 % of the plain-return check. The time went to the correctness items;
a code change after the proof run would have invalidated it. The cost of this round's changes is in the table below.

Instructions of the native `-O3` benchmarks (`perf stat -e instructions:u`, best of 3, millions, `94b46b0` against the final binary, `tests/transpile/bench` and `tests/hunt/bench`):

| program | before (M instr.) | after (M instr.) | change |
|---|---:|---:|---:|
| b_listops | 996 | 995 | -0.02% |
| b_recobj | 1796 | 1796 | +0.00% |
| b_strings | 2405 | 2409 | +0.18% |
| b_trycatch | 1982 | 1975 | -0.33% |
| comprehension | 286 | 286 | +0.00% |
| dict_insert_lookup | 864 | 864 | -0.00% |
| fib_typed | 1050 | 1050 | -0.00% |
| fib_untyped | 1239 | 1239 | -0.00% |
| float_loop | 25 | 25 | -0.00% |
| list_build_sum | 378 | 378 | -0.00% |
| loop_sum_untyped | 945 | 945 | -0.00% |
| loop_sum | 515 | 515 | -0.00% |
| method_calls | 497 | 497 | -0.00% |
| nested_loops | 72 | 72 | -0.00% |
| n_queens | 2522 | 2522 | +0.02% |
| prime_sieve | 632 | 632 | -0.00% |
| string_build | 425 | 425 | -0.00% |
| while_loop | 159 | 159 | -0.00% |
| h_bigint | 2709 | 2709 | -0.00% |
| h_dictlists | 377 | 377 | -0.00% |
| h_nestedcomp | 1371 | 1371 | +0.00% |
| h_objupdate | 1097 | 1097 | -0.00% |
| h_statemachine | 1932 | 1932 | -0.00% |
| h_strfmt | 1595 | 1595 | +0.02% |
| h_treerec | 1328 | 1328 | -0.00% |
| h_typedkernel | 1147 | 1147 | -0.00% |

No program is more than 0.35 % away from before; the +1.1 % / +1.2 % of round 15 (`fib_untyped`, `n_queens`) are unchanged (+0.00 % / +0.02 %).

## Checks (final binary)

`tests/run.sh`: 231 passed, 0 failed (no new `.ymm` in `tests/`: the one VM test of this round went away with the VM change that was reverted).
`tests/strict/run.sh`: 123 passed. `tests/strict/native/run.sh`: all programs pass. `tests/transpile/run.sh`: transpile 168 + typed 11 pass, nothing else.
`scripts/transpile_opt_check.sh`: 169 same, 1 skipped (`rt_references`), no DIFF.
`tests` folder through the checker: only `nested_function_scope`, `enum_local_type`, `gc_cycle_destructor_timing` and the new `transpile_todo/r16_neg_zero_constant_pool` differ; 3 programs vm_skip.
Corpus (`example programs` and book `ch*`, 3,870 programs, 30 of them modules): pass 3,745, vm_skip 90, by_nature 5, nothing else (the task text expected 3,750 / 91: the same count as round 15's agent got, 3,745 / 90; no program fails, the folder simply has these numbers).
Seeds 101-105 and 201-205 (3,000 programs, `-j 4`, run on the final binary): pass 2,964, runtime_diff 18, timeout 2, vm_skip 16.
The first corpus run of the round (before the last commit) had one difference, `ch08/nodefault.ymm` (`-> dict(): { return }`: the VM leaves `return` and `return None` alone, native had converted them to `{:}`); fixed, and the proof was run again from the start.
Not run: sanitizers, Clang, the generator `--order` mode, the generator with other flags.

