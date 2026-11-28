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

See the table at the end (filled in from `scripts/transpile_bench.sh`).

## Not done

- Goal 7 (unboxed `std::vector<long long>` lists): not implemented. Reasons: a local list is a `Value` that most programs hand to
  `println`, to untyped functions, to `length`/index helpers that take `Value`, store in other collections or alias with `@`, so
  the "never escapes" proof would fire on very few corpus programs and every escape needs a conversion point that keeps list
  identity (a VM list is shared by reference: `let b = a` copies, but `f(xs)` and `ys.append(xs)` do not alias the way a value
  `vector` would). Measured cost of the boxed list today: see `list_build_sum`, `comprehension`, `prime_sieve` below.
- Per-corpus counts of why locals stay `ENV` (`YMM_TP_STATS=1 ymm --emit-cpp prog.ymm` prints one `TPSTAT` line per local):
  see the end of this file.
- Calls to untyped user functions still pass and return `Value`.

## VM findings (not changed)

- `indexValue` (`src/vm_ops.cpp`) copies the whole string (`string s = base.asString();`) to read one character: `s[i]` in a loop over
  a long string is quadratic in the VM (string_build: 6 to 7 s).
- `for` over a string in `ymm` is fine, but `s += "ab"` builds a new string each time (also quadratic).
