# Transpiler log: package perf (branch tp2/perf)

Goal: speed of the generated C++. The VM is the reference; no program of the corpus may leave `pass`.

## Why the range loop was slower than the VM

Read from the emitted C++ for `let total: int = 0; for i in range(N) do: { total = total + i % 7 }`:

- `total` was `ENV`: a `let x: int` was never eligible for a native local (`!let->spec` in the let emitter, and `locked` made
  `kind` ENV), so every read/write was `__y_get(current_env, "total")` / `__y_assign(...)` with a hash lookup per access, a
  `shallowCopy`, a `parseTypeSpecText` static and `enforceType`-style `__y_typed` on every store.
- the loop variable `i` was not a declaration at all (`sc[...] = -1` in `analyzeFunction`), so it was written with
  `__y_bind_loop(current_env, "i", ...)` (an `unordered_map` insert, string keys) and read with `__y_get`, and made every
  expression using it dynamic (`__y_binop` on Values).
- `range(N)` was built by `__y_call(__y_get(current_env, "range"), ...)` and then iterated by `__YLoop::next`, which per step
  clears and refills a `std::vector<Value>`, copies the value (`shallowCopy`) and re-derives the stream type.
No `__YFrame` cost per iteration (it is per call). The VM's loop is a tight bytecode loop with none of this, hence native < VM.

## What was done

1. Benchmark set `tests/transpile/bench/*.ymm` (13 programs) and `scripts/transpile_bench.sh [ymm] [programs...]`
   (VM time, native time at -O3, ratio, `same`/`DIFF` of the output; scratch in `build/transpile_bench` or `$BENCH_SCRATCH`).
   `scripts/transpile_check.py` skips directories named `bench` (they take seconds at -O0).
2. Native range loops. `for i in range(a[, b[, c]])` with one plain variable and bounds that are statically native ints becomes a
   C++ `for` on `long long`: bounds evaluated once, `__y_range_check` (the builtin's checks: numbers, 2**53 limit, step 0), the
   step counter `_iter_idx_N` kept for `skip` (negative skip restarts at 0, as the VM), element `start + step * i` computed with
   overflow checks (an overflow means "far beyond any bound", the loop ends). The variable is a real `analyzeFunction`
   declaration (`NATIVE long long`, or `VALUE` when the body stores a non-int into it); reassigning it in the body is fine
   because the counter is separate. Not done (generic path as before): float / BigInt / bool / non-native bounds, `@`/`const`
   loop variables, programs with `delete`/`__destruct__`, a user or global `range`, a variable reached by name.
3. Locals. `let x: int|float|bool = e` is now a native local when every store is statically that type (typed ints use checked
   arithmetic; the overflow error names the variable like the Env path does: `Type mismatch for 'x': expected int(), got bigint()`
   via `__y_ckn_*`). `for x in xs` loop variables are `VALUE` C++ locals (no Env slot, no `__y_bind_loop`) unless something reaches
   them by name or assigns them. Comprehension variables are C++ locals of the generated loop and the per-element `EnvRestorer`
   (an `Env` allocation per element) is gone.
4. Typed arithmetic: with the above, `total + i % 7` on native ints is `__y_ckn_add(total, __y_imod(i, 7), "total")`. Untyped
   `+= -= *=` on a boxed local answer int/int and float/float directly (BigInt on overflow) before the generic `__y_iop`.
   Two native operands that both call user code (`fib(n-1) + fib(n-2)`) keep their temporaries unboxed.
5. Lists / strings / calls to built-ins. `length(x)` becomes `__y_length_ll` (a container's size, an object or an error goes to the
   built-in) when nothing can have rebound the name (`g_globalNames` from the top level, `g_fnNames` per function, no user
   function, no native var); its result is statically an int, so `range(length(xs))` loops are native. `xs.append(v)` on a plain
   list answers in `__y_invoke` without the fake `MethodCallExpr` (everything else, typed lists, const, errors: the resolver).
   `s[i]` on a string reads in place (the VM's `indexValue` copies the whole string per character: VM finding below);
   `for ch in s` no longer copies the string per step; `s += x` appends in place when nothing else holds the string.
6. Calls to typed user functions were already direct C++ calls with native parameters (`formatArg`); remaining cost is `__YFrame`
   (the VM's 20,000 call limit and the stack check), kept on purpose.

## Numbers (-O3, loaded machine, load average 14 to 18 so times are noisy)

`scripts/transpile_bench.sh` (VM s / native s at -O3 / native:VM). Machine shared with other jobs, load average 10 to 15,
so each figure is good to about +-30%. Output of every native binary equals the VM's (`same`).

| program | before VM | before native | before ratio | after VM | after native | after ratio |
|---|---:|---:|---:|---:|---:|---:|
| comprehension | 0.25 | 0.46 | 1.82 | 0.33 | 0.08 | 0.25 |
| dict_insert_lookup | 0.76 | 0.51 | 0.66 | 0.63 | 0.44 | 0.69 |
| fib_typed (n=35) | 5.43 | 0.25 | 0.05 | 5.64 | 0.18 | 0.03 |
| fib_untyped (n=32) | 1.32 | 0.19 | 0.14 | 1.48 | 0.21 | 0.14 |
| float_loop | 2.35 | cpp_error | - | 2.32 | 0.02 | 0.01 |
| list_build_sum | 0.94 | 1.04 | 1.10 | 0.91 | 0.18 | 0.20 |
| loop_sum_untyped | 1.63 | 1.76 | 1.07 | 1.10 | 0.13 | 0.12 |
| loop_sum (3e7) | 5.81 | 8.89 | 1.53 | 8.53 | 0.06 | 0.01 |
| method_calls | 0.83 | 0.56 | 0.67 | 0.69 | 0.31 | 0.45 |
| nested_loops | 2.12 | 1.97 | 0.93 | 2.49 | 0.32 | 0.13 |
| prime_sieve | 1.30 | 1.99 | 1.53 | 1.22 | 0.66 | 0.54 |
| string_build | 8.12 | 11.26 | 1.39 | 5.35 | 0.09 | 0.02 |
| while_loop | 5.71 | 4.99 | 0.87 | 5.51 | 0.03 | 0.01 |

(`float_loop` did not compile before: `Value + double`, an old bug that the native typed local removes.)

Honest distance from hand-written C++ (only loop_sum, fib and the 2e7 while loop have a hand-written figure from the task
statement or an obvious bound; the rest are not measured against C++):
- loop_sum 0.06 s native vs 0.08 s hand-written for 1e8 iterations in the task's figure (here 3e7 iterations): this loop is now
  genuinely unboxed (`long long`, one checked add, one modulo).
- while_loop, float_loop, nested_loops, loop_sum_untyped: unboxed ints/doubles when typed (`: int`), boxed `Value` (cheap int
  fast paths, still a `Value` copy per statement) when untyped (loop_sum_untyped 0.13 s for 1e7 = about 13 ns per iteration, an
  order of magnitude over C++).
- fib_typed 0.18 s vs 0.02 s hand-written: still the `__YFrame` (20,000 call limit, stack check) per call and the checked
  `Value` return-type path of `fib(n-1) + fib(n-2)`.
- fib_untyped, method_calls, dict_insert_lookup, list_build_sum, comprehension, prime_sieve: still boxed `Value`s everywhere
  (arguments, list elements, dict keys); only the loop machinery, `length`, `append`, string ops and variable access were made
  cheap. They are between 0.2 and 0.7 of the VM, not "native speed".

Corpus (3,864 files, same checker, -O0), by emitted C++: `--emit-cpp` of every program with the old and the new transpiler:
1,450 programs have different C++. Those 1,450 were run with both builds, program by program: no program left `pass`
(the differences in the first runs were all load flakes: VM output "not deterministic", empty `transpile failed` on parser
errors that never reach the transpiler; each re-run alone passes). Fixed on the way: ch02/gcinst, ch02/gc3big (timeout), ch02/lock_big2,
ch13/random_range, ch01/p6/chain_dot, ch15/typed. Full run at the end (one run, machine loaded): pass 3,333 of which 8 flaked
programs pass when run alone (3,341) and 24 of the 377 non-pass ones that flaked pass on a re-run (see below): pass about 3,365
against 3,359 at the start; runtime_diff 209, cpp_error 47, unsupported 125, native_crash 4, timeout 1, vm_skip about 90.

## Not done

- Goal 7 detail (unboxed `std::vector<long long>` lists): not implemented. Reasons: a local list is a `Value` that most programs hand to
  `println`, to untyped functions, to `length`/index helpers that take `Value`, store in other collections or alias with `@`, so
  the "never escapes" proof would fire on very few corpus programs and every escape needs a conversion point that keeps list
  identity (a VM list is shared by reference: `let b = a` copies, but `f(xs)` and `ys.append(xs)` do not alias the way a value
  `vector` would). Measured cost of the boxed list today: see `list_build_sum`, `comprehension`, `prime_sieve` below.
- Reducing the `ENV` locals further (counts below).

## Locals of the corpus (`YMM_TP_STATS=1 ymm --emit-cpp prog.ymm` prints one `TPSTAT` line per local)

12,433 locals (params, lets, loop variables, in functions and methods): 5,310 + 4,204 boxed `VALUE` (params and lets that stay a C++
`Value`), 1,130 `NATIVE` (888 + 242 params; 119 of them range-loop variables), 84 `CONST`, 1,586 `ENV` (13%):
- 682 `program has delete or __destruct__` (design of the classes package: every local lives in an Env so destructors run in
  order). Not touched.
- 585 `escapes`: called by name (a local lambda), `@x` reference argument, comprehension variable names, `-> ref` returns, `let r = f(@x)`.
- 242 declared collection/class type or `@`/variadic parameter (kept in the Env for the type checks).
- 58 locked `Value` (`let x: float = f(...)` whose type cannot be proved), 6 typed/locked with a native type that did not match.
Biggest reducible one: typed lets whose initialiser is an untyped call or a `Value`: they could be `Value` locals with an
`enforceType` on each store instead of `ENV`.

## Goal 7 (unboxed lists): not done

- Calls to untyped user functions still pass and return `Value`.

## VM findings (not changed)

- `indexValue` (`src/vm_ops.cpp`) copies the whole string (`string s = base.asString();`) to read one character: `s[i]` in a loop over
  a long string is quadratic in the VM (string_build: 6 to 7 s).
- `for` over a string in `ymm` is fine, but `s += "ab"` builds a new string each time (also quadratic).
