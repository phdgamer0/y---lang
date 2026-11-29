# Transpiler hunt: bugs and speed (branch hunt/transpiler, from 61355a4)

No transpiler source was changed. Output: 17 minimal programs in `tests/hunt/transpiler/` (first line: VM output against native
output), 8 benchmark programs in `tests/hunt/bench/`, the tools in `scripts/hunt/`, this report. Scratch (probes, generated
programs, experiment files): `/run/media/phd/New Volume1/ymm-work/hunt-tp/`. All numbers: GCC 16.2.1, x86-64, `-std=c++17`.
The machine was shared (load 4 to 130): wall times are best of 5 and noisy, instruction counts (`perf stat -e instructions:u`)
are exact.

Note: a recursive checker run over `tests/` now also meets `tests/hunt/transpiler/*.ymm`: 16 of them are `runtime_diff` /
`cpp_error` by design (as `tests/transpile_todo/`), `vm_comprehension_filter_else.ymm` is a compile error on both sides.
`tests/run.sh` (top-level files only) is not affected.

Line numbers are those of 61355a4. T = `src/transpiler/`, R = `include/ylang/transpiler_runtime.hpp`.

## 1. Bugs, most severe first

Severity: W = silent wrong result, C = crash or C++ compile error, E = wrong error (text, type, or an error only on one
side), O = cosmetic (output order).

| # | sev | repro (`tests/hunt/transpiler/`) | what |
|---|---|---|---|
| 1 | W | `typed_int_compound_wraps.ymm` | `b -= v`, `b *= v`, `b /= v` on a typed int parameter wraps silently |
| 2 | W | `list_callback_string_not_copied.ymm` | `select / find / map` callback changes the caller's list |
| 3 | W | `method_ctor_string_arg_not_copied.ymm` | string argument of `Class(a)` / `o.m(a)` bound uncopied |
| 4 | W | `order_binary_operand.ymm` | `x + f()` reads `x` after `f` changed it |
| 5 | W | `order_call_argument.ymm` | `h(x, f())` passes `x` as changed by `f` |
| 6 | W | `order_compound_assign.ymm` | `x += f()` reads `x` after `f` |
| 7 | W | `compound_target_evaluated_twice.ymm` | `a[i()] += v` runs `i()` (and the base) twice |
| 8 | W | `order_receiver_index_slice.ymm` | `g[f()]`, `g[f():]`, `o.m(f())` read `g` / `o` after `f`; slice bounds right to left |
| 9 | W | `nt_jump_skips_finally.ymm` | no-unwind jump from a catch / else block skips `finally` |
| 10 | W | `const_and_lock_flag_of_argument_dropped.ymm` | a const (or type-locked) argument can be assigned in the callee |
| 11 | W | `comprehension_iterates_snapshot.ymm` | a comprehension walks a copy of its list |
| 12 | C | `typed_return_default_arg_cpp_error.ymm` | `let x = f()` with `f(a = -1) -> int`: C++ does not compile |
| 13 | E | `order_error_vs_call.ymm` | `l[9] + f()`: `f` runs (side effects) and its error wins |
| 14 | E | `typed_store_intermediate_overflow.ymm` | `x = (MAX + c) - c` into a typed int raises natively |
| 15 | O/W | `destructor_order_block.ymm` | objects of a block die oldest first (VM: newest first) |
| 16 | O | `destructor_temporaries.ymm` | temporaries die after the statement's output, and in reverse |
| 17 | C | `inferred_let_in_loop_keeps_lock.ymm` | `let x := v` in a loop body: the second iteration dies with `variable 'x' is type-locked` |
| V1 | VM | `vm_comprehension_filter_else.ymm` | VM parser: `[x for x in r if c]` is a syntax error when a later line has `else` |

Counts: 11 W, 2 C, 2 E, 2 O, 1 VM finding. Five programs of the generator differ for reasons not minimised (end of section 2).

### 1. Typed int parameter: compound assignment wraps (W)
`define function f(b: int): { b -= big() b -= big() return b }` with `f(-5)`: VM raises `Cannot change type of locked
variable (an int() stays an int(); no growing into a BigInt)`, native returns `-3`. Also `b *= v` (`9223372036854775803`),
`b -= a` with an untyped parameter `a`, and `b /= 2` (native `2`, an integer division; the VM raises `... got float()`).
Cause: T `statements.cpp:441-457`. When the right side is not statically `long long` (a call of an untyped function, an
untyped parameter), the store is emitted as a raw C++ operator: `a_b -= __y_to_int(yf_big());`. No overflow check (signed
overflow is undefined behaviour in C++), and `/=` is C++ integer division. The checked path (`statements.cpp:432-437`,
`emitNative(rhs, true)`) is taken only when `exprType(rhs) == bt`. A typed LOCAL in the same position is correct (it takes
the `__y_typed` path), so only parameters (and locals that are native without an Env) are hit.

### 2. List callbacks change the caller's list (W)
`words.select(define lambda function(w): { return w.lower() === "ab" })` lower-cases `words` itself natively. The VM hands
the callback a deep copy of the element: a string is copied, a nested list `[[1]]` given to `map` is not changed by
`r[0].append(9)`. Native: a string is passed uncopied and a container as a shallow copy.
Cause: R `:2052` in `__y_list_functional`: `if (e.ref && (LIST || SET || TUPLE || DICT)) full[0] = shallowCopy(e)`; `STRING`
is missing and the copy is one level deep. Only the "plain" branch (transpiled function, one plain parameter) is wrong; the
`__y_call` branch is right. Realistic: most string methods mutate by default, so any callback that calls one is hit.

### 3. String argument of a constructor or method call bound uncopied (W)
`define function __construct__(s): { s.upper() ... }` with `C(a)`: `a` is `"AA"` afterwards natively, `"aa"` in the VM. The
same for `c.m(b)`. A call of a function, a function value, a lambda, `__call__`, operators and bound methods are correct.
Cause: the two exact-fit binders copy containers only: R `:2279` (`__y_invoke_fast`) and R `:2443` (`Class(args)` in
`__y_call_vm`), the same line as in bug 2.

### 4, 5, 6, 8, 13. Order of evaluation (W, E)
The VM evaluates left to right. Generated code puts operands into the arguments of one C++ call, whose order C++ does not
fix (GCC: right to left), and reads variables by reference. The transpiler orders two operands only when BOTH contain a
call (`needsOrder`, T `helpers.cpp:182`; arguments: `effectful >= 2`, T `expressions.cpp:347-351`). So one operand that
reads state plus one call that changes that state (or raises) is wrong:
- binary operators (T `expressions.cpp:661`): `t + f()` gives 102 for VM 2; `f() + t` on typed ints gives 102 for VM 202;
  strings, fields (`c.n + c.bump()`), list elements, objects with `__plus__`.
- direct call of a user function: `h(t, f())` gives `101,1` for VM `1,1`. Calls of methods, constructors, lambdas,
  built-ins, list / dict / tuple literals and f-strings are correct (braced lists).
- `x += f()`: variable, field, list and dict element, `@` reference (T `statements.cpp:418-426`, `:494`, `:505`).
- `g[f()]`, `g[f():]`, `o.m(f())`, `g.count(f())`: the base / receiver is evaluated after the index / arguments
  (T `expressions.cpp:566`, `:572`); `__y_slice(start, end, step)` evaluates right to left (T `expressions.cpp:800`).
- errors: `l[9] + f()`, `1 // z + f()`, `show(d["zz"], f())`, `nope.method(f())`: `f` runs first, so its side effects
  happen and its error is the one raised; `f() + l[9]` is wrong the other way round (the IndexError is raised and `f` never runs).
A realistic shape: `self.pos + self.advance()`, `total += next_value()` where the callee updates the same field / global.
With Clang (left to right) the set of wrong programs differs but is not empty: a variable passed as `const Value &` is
still read after the call inside the helper (not run under Clang: see section 9).
Fix direction (not done): when any operand contains a call, copy every EARLIER operand that is not a literal into a
temporary first (one `Value` copy, only on such expressions).

### 7. `a[i()] += v` evaluates `i()` twice (W)
T `statements.cpp:494-495`: `valStr = compoundCall(op, "__y_get_index(" + baseStr + ", " + idxStr + ")", valStr)`, and then
`baseStr` / `idxStr` are emitted again for the store. `l[i()] += 10`, `d[i()] *= 5`, `mk(c).l[0] += 1` run `i` / `mk` twice.

### 9. No-unwind jump skips `finally` (W)
```
try: {
   try: { f(1) } catch ValueError as e do: { g(2) } finally do: { println("fin") }
} catch KeyError as e do: { ... }
```
`g` is an `ntThrow` function, the statement `g(2)` in the catch body is rewritten to `g<true>` and `goto` the handler of
the OUTER try; the inner `finally` never runs. Same for a call in the `else` block. Cause: T `statements.cpp:973-977` pops
the inner try from `ntTryStack` after its body; the catch bodies (`:1010`) and the else block (`:1024`) are then emitted
with the outer try on top, and nothing checks that they sit inside a try that has a `finally` (`blocked` only describes
the try whose body is being emitted). Everything else I tried on the no-unwind path was equal to the VM: 16 probes
(statement forms, `let v` visibility in handler and finally, nested frames, recursion, mutual recursion, both calling ways
from one function, warnings, user error classes, rethrow, `finally` with return / continue, typed and const targets,
conditions, loop headers, switch, default arguments, comprehensions, callbacks, methods, the 20,000 limit).

### 10. Const and type lock of an argument are dropped (W)
VM: `let const c = 5  inner(c)` where `inner(a)` does `a += 1` raises `Cannot assign to const variable`; a typed parameter
passed on (`outer_t(a: int)` calling `inner(a)`, `a` then growing past int64) raises the lock error. Native: 6, and the
BigInt. Every call shape (direct, method, function value, lambda, `map`). Cause: a parameter is a C++ `Value` whose stores
go through `__y_assign_local` (R `:369-372`), which passes `isConst = false, isLocked = false` ("a local kept as a C++
Value is never const or locked"): true for a `let`, false for a parameter, whose value arrives with the caller's flags
(T `statements.cpp:412-428`). This was the most frequent difference in the generator's default mode.

### 11. Comprehension over a list that changes (W)
`[grow(x) for x in l]` where `grow` appends to `l`: VM `[1, 2, 3, 11, 12, 13]`, native `[1, 2, 3]`; with `l.clear()`: VM
`[1]`, native `[1, 2, 3]`. The `for` statement is equal in both. Cause: T `expressions.cpp:803` onwards iterates
`__y_iter_vector(__y_val(...))`, a copy of the elements.

### 12. C++ compile error (C)
`define function f(a = -1) -> int` and `let x = f()`: `error: cannot convert 'Value' to 'long long int' in initialization`.
Cause: T `analysis.cpp:30-37` types any call of a user function by its declared return type; T `expressions.cpp:63-69`
sends a call that leaves out a parameter whose default is not a plain literal (`-1` is `0 - 1`, also `1 + 1`) through the
general `__y_call`, which returns `Value`. Also a speed cliff: every call that relies on a `-1` default is a VM-bound call.

### 14. Typed store checks intermediates (E)
`let x: int = 1  x = (9223372036854775807 + c) - c`: VM stores 9223372036854775807, native raises `Type mismatch for 'x'`.
T `statements.cpp:432-437`: the whole right side is emitted with overflow-checked native arithmetic.

### 15, 16. Destructors (O, W for code that releases resources in order)
- Block locals: `if true: { let a = C(10) let b = C(11) }` prints `~11 ~10` in the VM and `~10 ~11` natively; the same for
  else, loop bodies, try, case and finally blocks. At the end of a function both print oldest first. Cause: R `:1547-1574`
  `__y_release_env` releases oldest first unless unwinding.
- Temporaries: `println(C(1).n)` prints `~1` then `1` in the VM, the reverse natively (the C++ temporary lives to the end
  of the full expression); `(C(5) + C(6)).n` destroys 5 then 6 in the VM, 6 then 5 natively (`_sl`, `_sr` of the ordered
  binary, T `expressions.cpp:661`).

### 17. `let x := v` in a loop body (C: a correct program dies)
`for e in ("a", 7, 1.5) do: { let x := e println(x) }`: VM prints the three values; native prints `a` and stops with
`RuntimeError: Type mismatch: variable 'x' is type-locked.` The body's `let` is emitted as
`__y_let(current_env, "x", ..., true, false)` into the function's Env and nothing removes `x` between iterations, so the
second declaration meets the lock of the first (the VM's block scope ends with each iteration). Found by the generator
(`g2_00085`).

### V1. VM parser
`let l = [q for q in range(3) if q > 0]` followed on the next line by a statement that contains `else` is a
`SyntaxError: Expected 'else' in ternary operator`. The comprehension alone compiles. Native has the same front end.

### Probed and found equal to the VM
Constructor cache and field stores: conditional field declarations, typed / const / `:=` fields with 8 argument types,
parent and child constructed alternately at one site (4 classes, 3 levels, inherited constructors), constructors that
throw half-way with `self` in a global list, recursive constructors, `self` stored in a global during construction, a
field deleted and the constructor run again, `__copy__` / `__identical__` / `__distinct__` added after first use,
`__construct__` replaced or added later, a class name rebound, defaults / named / `*rest` / `**kw` in constructors, shared
list and dict arguments stored in fields. List callbacks: callback that appends to / pops / clears the list, throws,
recurses into the same built-in (to the 500 limit), has defaults, varargs, kwargs, typed, const, `$`, `@` parameters, is a
bound method, an overload set, a cached function, a class, a built-in, not callable, wrong arity. Lifetimes: a method that
drops the last reference to its receiver (global, `@` local, list element, dict value), loops and comprehensions over a
container that is cleared / rebound in the body, element references across `clear`, by-value list parameters with `@`
aliases: equal output, and nothing that looked like a use after free.

## 2. Generator

`scripts/hunt/gen.py --seed N --count M --out DIR [--order] [--dtor P] [--quiet-known]`: programs of 100 to 400 lines
from templates over typed / const / inferred locals, `@` references, `$` copies, defaults, named arguments, varargs,
overloads, `cached`, lambdas, nested functions, classes (inheritance, 9 magic methods, destructors), try / catch / else /
finally with typed catches and rethrow, comprehensions, `switch`, `for` over range / list / dict / string / tuple /
`__traverse__` object, `delete`, multiple assignment, f-strings with format specs, BigInt growth, tuple dict keys, list
callbacks. Every segment of `main` ends with a checkpoint `println`. Same seed, same programs. Calls that change outer
state are hoisted into their own statement unless `--order` (then evaluation-order differences drown everything).
`--quiet-known` leaves out what bugs 1, 10 and 12 need, to see what is left.

Tools: `chk.sh DIR` (checker + list of non-passes; a `pass` that is a compile error on both sides is listed),
`one.sh prog.ymm` (VM against native diff), `vmrc.sh DIR` (probes that die early), `reduce.py` + `differs.sh` + `red.sh`
(line-based delta reduction; `VMPAT` / `NATPAT` keep one symptom, `VMONLY=1` reduces on the VM alone).

Runs (through `scripts/transpile_check.py`, VM against native -O0):

| run | programs | pass | runtime_diff | cpp_error | vm_skip (VM timeout) |
|---|---:|---:|---:|---:|---:|
| `--seed 1` (default mode) | 200 | 163 | 29 | 5 | 3 |
| `--seed 2 --quiet-known --dtor 0` | 300 | 291 | 7 | 0 | 2 |
| `--seed 3 --quiet-known --dtor 0` (1,500 generated) | 0 finished | | | | |

500 programs ran, not the few thousand asked for: one batch of 300 took 25 to 65 minutes with the other agents' compiles
(up to 90% I/O wait), and the third run was stopped twice without a result (the checker writes its result at the end).
The 1,500 programs are in `<scratch>/gen/q3`; with a free machine the run is about 4 s per program divided by the jobs.
The first run gave bugs 1, 10, 12, 13, 14 and 15 / 16 (29 + 5 differing programs, most of them bug 10), the second
bug 17 and more cases of 6 and 13. Hand-written probes (about 110 programs in 12 bundles, `<scratch>/probes/*.bundle`)
gave bugs 2 to 9 and 11.

Rerun: `python3 scripts/hunt/gen.py --seed 1 --count 200 --out D && scripts/hunt/chk.sh D` (from the repository root;
`J=4` sets the jobs).

Not minimised (reduction needs a native compile per step, 5 to 15 s on the loaded machine): `g1_00098` (VM: `Return type
mismatch in 'pf13': expected int(), got bigint()`, native goes on), `g1_00175` (VM `E 4611686018427387880`, native a
BigInt), `g1_00139` (a global ends as -1 / -2), `g2_00115` (error text). Read by hand instead: `g2_00174` is bug 6
(`i += ef(i, @i, 5)`), `g2_00085` became bug 17, `g2_00033` / `g2_00192` / `g1_00069` are bug 13, `g2_00197` / `g2_00252` and
most of the first run are bug 10. Programs: `<scratch>/gen/s1`, `<scratch>/gen/q2`; partial reductions in
`<scratch>/red/`.

## 3. Sanitizers and -O0 against -O3

`scripts/transpile_opt_check.sh` over the repro programs and the probe folders: started twice, stopped both times (the machine
was at 90% I/O wait with the other agents' compiles; nothing finished). Not run.
ASan / UBSan over generated programs: not run (dropped for time). Bug 1 is undefined behaviour (signed overflow in
`a_b -= ...`) that UBSan would report; the -O0 and -O3 builds of its repro print the same wrapped values here.
Read in the header for lifetime errors: the per-site variable cache (`__YSite`, R `:474-492`) holds a raw `Var *` and
`Env *`; safe, because `~Env` bumps `g_envShape` (objects.hpp:1002), which also means every function that owns an Env
empties all site caches when it returns (a speed cost, section 5). `__y_invoke_fast` moves the receiver copy into the
argument vector, so `self` (a `const Value &`) stays valid when the method drops the last other reference (probed).

## 4. Profiles and hand-written C++

VM and native -O3, user instructions in millions (wall seconds in brackets, best of 5):

| program | VM | native | native / VM | top symbols of the native run |
|---|---:|---:|---:|---|
| fib_typed | 17206 (1.00) | 1513 (0.11) | 0.09 | `yf_fib` 67%, `__YFrame::__YFrame()` 32% (not inlined) |
| fib_untyped | 4053 (0.32) | 1316 (0.11) | 0.32 | the lambda in `yf_fib` 42%, `yf_fib` 41%, `__y_sub(Value, Value)` 10%, `Value` copy 6% |
| loop_sum | 12006 (0.94) | 515 (0.03) | 0.04 | `y_user_main` 97% |
| loop_sum_untyped | 3796 (0.28) | 855 (0.08) | 0.23 | `y_user_main` 98% |
| while_loop | 12267 (1.00) | 159 (0.02) | 0.01 | `y_user_main` |
| float_loop | 2956 (0.22) | 25 (0.01) | 0.01 | `y_user_main` |
| nested_loops | 4766 (0.46) | 1156 (0.19) | 0.24 | `EvaluateConstBinary` (library `%` on two Values) 75% |
| method_calls | 2558 (0.23) | 1155 (0.17) | 0.45 | `__y_invoke_fast` 17%, field hash lookup 13%, `__y_set_prop` 9%, `__y_get_prop` 7%, `EvaluateConstBinary` 6%, `~vector<Value>` 6% |
| b_recobj | 3581 (0.42) | 2053 (0.30) | 0.57 | `Value` copy 10%, field hash 7%, malloc / free 9%, `__y_get_site` 5%, refcount release 4% |
| b_trycatch | 9503 (0.79) | 2061 (0.39) | 0.22 | free 6%, `findErrorType` 6%, `LangError` move 5%, string hash 4% |
| b_listops | 2104 (0.20) | 1042 (0.16) | 0.50 | sort 11%, `VM::run` 8% (one run per callback), `lessValue` 7% |
| b_strings | 3751 (0.41) | 2381 (0.28) | 0.63 | dict hash 9%, refcount 7%, string `==` 5%, `Resolve_methods` 4% |
| comprehension | 683 (0.10) | 507 (0.09) | 0.74 | `y_user_main` 26%, `__YLoop::next` 16%, vector growth 22%, `Value::List` copy 11% |
| dict_insert_lookup | 1413 (0.78) | 864 (0.23) | 0.61 | dict hash table 42% |
| list_build_sum | 3916 (0.36) | 968 (0.10) | 0.25 | `y_user_main` 29%, `Value` copy 13%, `__YLoop::next` 10%, `__y_get_index` 7%, `__y_invoke` 7% |
| n_queens | 3715 (0.36) | 2518 (0.29) | 0.68 | `yf_is_safe` 11%, refcount 5%, `Value` copy 5%, free 5% (the list argument is copied per call) |
| prime_sieve | 4862 (0.51) | 1433 (0.31) | 0.29 | `__shared_count::operator=` 40% (element store), `y_user_main` 10%; 32 M cache misses (32-byte elements) |
| string_build | 728 (0.07) | 439 (0.04) | 0.60 | malloc / free 19%, `strictEquals` 8% |
| h_strfmt | 1829 (0.23) | 1564 (0.17) | 0.86 | malloc / free 9%, f-string lambda 5%, `applyFormatSpec` 4% |
| h_dictlists | 1473 (0.14) | 397 (0.05) | 0.27 | dict hash 15%, `Value` copy 14% |
| h_objupdate | 3167 (0.31) | 1666 (0.16) | 0.53 | field hash 21%, `__y_get_prop` 10%, `__y_invoke_fast` 8% |
| h_treerec | 4064 (0.71) | 1486 (0.24) | 0.37 | `Value` copy 23%, field hash 20%, refcount 10%; 19 M cache misses |
| h_statemachine | 2737 (0.26) | 2052 (0.18) | 0.75 | refcount 9%, malloc / free 14%, `Value::String` + `std::string` constructor 12% (a literal built per comparison) |
| h_bigint | 2838 (0.19) | 2708 (0.18) | 0.95 | `BigIntObject::absAdd` 68% (library; nothing to gain in generated code) |
| **h_nestedcomp** | 1262 (0.15) | 1686 (0.24) | **1.34** | comprehension lambda 12%, `Value` copy 9%, `EvaluateConstBinary` 4% (three copies of every result list) |
| **h_typedkernel** | 2077 (0.27) | 2480 (0.26) | **1.19** | `fitAlt` 12% (element type check per store), `EvaluateConstBinary` 7%, `Value` copy 7% |

Two ordinary programs are SLOWER than the VM natively (more instructions): nested comprehensions and the typed kernel
with typed lists (cause in section 5, items 9 and 12).

Hand-written C++ (`<scratch>/experiments/hand/*.cpp`, `g++ -O3`), instructions in millions:

| program | hand-written | generated | ratio | what the generated code does that the hand-written does not |
|---|---:|---:|---:|---|
| fib(35) typed | 220 | 1513 | 6.9 | depth counter and stack check per call, overflow checks on `n - 1`, `n - 2` and the sum, the sum boxed and unboxed |
| fib(32) untyped | 56 | 1316 | 24 | all of that on 32-byte `Value`s passed by value (a `shared_ptr` each), a lambda per call, type dispatch per operator |
| prime_sieve | 25 | 1433 | 58 | a 64 MB `vector<Value>` for `range(n + 1)`, the list copied three times, 32 bytes per flag, generic element store, boxed counters |
| method_calls | 20 | 1155 | 59 | method found per call (site cache + a hash lookup for a field of the same name), an argument vector, `std::function`, two field hash lookups, the `+=` in the library |
| dict_insert_lookup | 203 | 865 | 4.3 | `string(i)` through a built-in call with an argument vector, `Value` keys (hash of a variant), copies of the dict handle |
| b_recobj | 134 | 2053 | 15 | fields in a per-object hash map, an Env per method call, `None` looked up by name |

## 5. Wasted operations seen in generated code (hot paths)

1. `__YFrame` is an out-of-line call in recursive functions (its constructor contains a `throw`): 32% of fib_typed.
2. Native operands boxed for one operator: `(i + j) % 5 === 0` on two `long long` loop variables becomes
   `__y_strict_eq(__y_binop(MOD, __y_val(__y_add(i, j)), Value::Int(5)), Value::Int(0))`, 75% of nested_loops in a library
   call. The same for `fib(n-1) + fib(n-2)` with `-> int`: `__y_to_int(__y_val(__y_add(_sl, _sr)))`.
3. Literals as `Value`s although an overload for `long long` exists: `__y_lt(a_n, Value::Int(2LL))`,
   `__y_sub(a_n, Value::Int(1LL))`, `__y_mul(i, Value::Int(2LL))`.
4. `__y_val(...)` copies of values that are only read: `__y_invoke(op, __y_val(__y_rd(c)), ...)` (receiver),
   `__y_iadd_to(s, __y_val(__y_rd(x)))`, `__y_get_index(__y_val(__y_rd(d)), ...)`, `return __y_val(__y_rd(a_n))`. Each is
   a `Value` copy constructor call (not inlined at -O3) plus an atomic reference count for anything on the heap.
5. An immediately-called lambda for an ordered binary (`[&]() -> Value { Value _sl = ...; Value _sr = ...; return ...; }()`)
   and for `x++` (`[&]() { Value tmp = __y_inc_stmt(...); __y_assign_local(x, tmp); return tmp; }()`), also as statements.
6. Method call: `__y_invoke_fast` per call does `inst->fields.count(op.name)` (string hash), builds a
   `std::vector<Value> full`, calls through `std::function`, and the wrapper lambda copies the arguments out of the vector.
   `self.n += k` is `__y_set_prop(op, o, __y_iop(..., __y_get_prop(op2, o), k))`: two hash lookups and a library call.
7. `xs.append(v)` on a list: `__y_invoke(op, copy of xs, {v})` fails the instance fast path, builds a
   `std::vector<Value>` from the initializer list, then compares `op.name == "append"` per call.
8. String literals built per use: `ch === " "` constructs `Value::String(" ")` (a `make_shared` and a `std::string`) on
   every comparison.
9. Comprehensions: `range(n)` is materialised as a `vector<Value>`, the loop variable is copied, `_out` grows without
   `reserve`, `Value::List(_out)` copies the vector (the parameter is `const &`) and `__y_sc(...)` copies the fresh list
   again.
10. `None` is `__y_get_site(site, env, "None")`; a method that needs any name makes
    `auto current_env = std::make_shared<Env>()` per call only to look names up (functions already skip that), and `~Env`
    bumps `g_envShape`, which empties every site cache in the program.
11. `switch` on a native int: `Value __switch_target = __y_val(state)` and `__y_strict_eq(target, Value::Int(k))` per case.
12. One typed collection in a function (`let xs: list[int]`, a `list[int]` parameter) puts EVERY typed scalar of that
    function into the Env: `let s: int = 0` becomes `current_env->set("s", ...)` and `s += e` becomes
    `__y_assign(current_env, "s", __y_typed(__y_iadd(__y_get(current_env, "s"), ...), parseTypeSpec..., "s"))`. Typed code
    is then slower than untyped code and than the VM (h_typedkernel).
13. `for r in 0..row` (range operator) allocates a `Range` value and a `__YLoop`; `range(0, row)` is a native loop.
14. By-value list argument copied per call (`yf_is_safe(__y_shallow(queens), ...)` in n_queens) when the caller holds the
    list through an `@` parameter.
15. Per-site statics: 23 to 40 guarded function-local statics per program (`__y_site<N>()`), one `cmpb; je` per use.
16. A call that relies on a default like `-1` goes through the VM's binder (bug 12).
17. Range loops keep `if (_iter_idx < 0) _iter_idx = 0;` and `__y_range_at(...)` per iteration (GCC removes most of it).

## 6. Hand-edit experiments

The emitted C++ of a benchmark was edited by hand (`<scratch>/experiments/<program>/`: `before.cpp`, `after_*.cpp`, the
edit as `*.py`, the diff as `after_*.diff`; shared helper code in `fastframe.inc`, `fields.inc`, `index.inc`). Both sides
`-O3`, same output checked. Instructions in millions, wall seconds best of 5 (noisy).

| # | program | edit | before | after | gain |
|---|---|---|---:|---:|---:|
| 1 | nested_loops | native `(i + j) % 5` with an overflow fallback to the general path | 1156 (0.19 s) | 72 (0.01 s) | 16x |
| 2 | method_calls | (a) `self.n += k`: one field lookup, int + int in place | 1155 (0.17 s) | 804 | 1.4x |
|   |   | (b) + per-site direct call of the method (class + epoch check), receiver not copied, no vector | | 272 (0.03 s) | 4.2x |
|   |   | (c) + no `fields.count(name)` per call (needs a per-class flag in the VM) | | 188 (0.02 s) | 6.1x |
| 3 | prime_sieve | (a) comprehension fills the list in place, with `reserve`, no copies | 1433 (0.31 s) | 1168 | 1.2x |
|   |   | (b) + scalar store into a scalar slot without `shared_ptr` assignment | | 1007 | 1.4x |
|   |   | (c) + `sieve[i]` truthiness read in place, `x++` / `j += i` on a boxed int in place | | 438 (0.09 s) | 3.3x |
| 4 | list_build_sum | (a) `append` without receiver copy, vector, name compare | 968 (0.10 s) | 588 | 1.6x |
|   |   | (b) + `s += x`, `t += xs[i]` in place; (c) + loop variable by reference | | 322 (0.03 s) | 3.0x |
| 5 | fib_typed | (a) sum stays native (`__builtin_add_overflow`, slow path raises the VM's error) | 1513 (0.11 s) | 1065 | 1.4x |
|   |   | (c) only the call guard inlined (cold out-of-line throw) | | 1259 | 1.2x |
|   |   | (d) a + guard without the stack check; (e) no guard at all; (f) a + no check on `n - 1` | | 886; 632; 946 | |
| 6 | fib_untyped | (a) `long long` overloads for literals | 1316 (0.11 s) | 1218 | 1.1x |
|   |   | (b) + no lambda, no `__y_val` copies; (c) + inlined guard | | 936; 865 | 1.5x |
| 7 | h_typedkernel | (a) typed scalars native although the function has typed lists | 2480 (0.26 s) | 1311 | 1.9x |
|   |   | (b) + the typed lists read from the Env once per loop | | 1126 (0.13 s) | 2.2x |
| 8 | h_statemachine | (a) compared string literals built once | 2052 (0.18 s) | 1400 | 1.5x |
|   |   | (b) + native `switch`; (c) + `x++` in place, loop variable by reference | | 1366; 1215 | 1.7x |
| 9 | b_recobj | (a) no Env in the method; (b) + `None` a constant; (c) + field temporaries moved into the call | 2053 (0.30 s) | 1859; 1788; 1721 | 1.2x |

Relevant diff lines:

1. `- if (__y_strict_eq(__y_binop(TokenType::MOD, __y_val(__y_add(y_i_1, y_j_2)), __y_val(Value::Int(5LL))), Value::Int(0LL))) {`
   `+ long long _t0; bool _c0;`
   `+ if (__builtin_expect(!__builtin_add_overflow(y_i_1, y_j_2, &_t0), 1)) _c0 = __y_imod(_t0, 5LL) == 0LL;`
   `+ else _c0 = __y_strict_eq(__y_binop(TokenType::MOD, __y_val(__y_add(y_i_1, y_j_2)), __y_val(Value::Int(5LL))), Value::Int(0LL));`
   Sound without range analysis: the operands are native variables, so the general path can evaluate them again.
2. `- __y_invoke(__op7, __y_val(__y_rd(y_c_1)), {__y_val(__y_imod(y_i_2, 3LL))});`
   `+ { static __YDirect _d; const Value &_rv = __y_rd(y_c_1);`
   `+   InstanceObject *_in = _rv.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(_rv.ref.get()) : nullptr;`
   `+   if (_in && _in->klass == _d.k && _d.ep == g_classEpoch && !_in->fields.count(__op7.name))`
   `+       m_Counter_add_2(_rv, _d.kv, Value::Int(__y_imod(y_i_2, 3LL)));`
   `+   else { __y_invoke(...); if (_in && __op7.acHit(_in->klass, nullptr) && __op7.acOk && __op7.acNm == __nm_Counter_add) { _d.k = _in->klass; _d.ep = g_classEpoch; _d.kv = __y_class_value(_in->klass); } } }`
   and in the method: `+ Value *_f = __y_field_rw(__op3, _o_0); long long _r;`
   `+ if (_f && _f->type == ValueType::INT && _k.type == ValueType::INT && !__builtin_add_overflow(_f->iVal, _k.iVal, &_r)) _f->iVal = _r; else <the old line>`
   The receiver is passed by reference: only for a receiver that is a C++ local nothing else can rebind.
3. `- { ...; auto &&_sv = __y_val(Value::Bool(false)); __y_set_index(_sb, _si, _sv); }` to `__y_set_index_scalar` (list, int index
   in range, no element type, value and slot without a heap part: copy type, flags and the 8-byte union);
   `- if (__y_is_truthy(__y_get_index(__y_rd(y_sieve_1), __y_rd(y_k_6), 16, 43))) {` to `__y_index_truthy(...)`;
   `- [&]() { Value tmp = __y_inc_stmt(__y_rd(y_c_5)); __y_assign_local(y_c_5, tmp); return tmp; }();` to `__y_inc_local(y_c_5);`
5. `- return __y_to_int([&]() -> Value { long long _sl = ...; long long _sr = ...; return __y_val(__y_add(_sl, _sr)); }());`
   `+ { long long _sl = ...; long long _sr = ...; long long _r; if (__builtin_expect(__builtin_add_overflow(_sl, _sr, &_r), 0)) return __y_to_int(__y_val(__y_add(_sl, _sr))); return _r; }`
7. `- { Value _tv = __y_val(Value::Int(0LL)); enforceType(_tv, ..."int()"..., "'s'", 3, 4); current_env->set("s", _tv, false, false); }`
   `+ long long y_s_n = 0LL;` and the loop body `y_s_n = __y_ckn_add(y_s_n, __y_to_int(...), "s");`

## 7. Opportunities, by gain per effort

| # | change | measured / estimated gain | size | risk | where |
|---|---|---|---|---|---|
| 1 | Arithmetic and comparison on native operands stay native, with `__builtin_*_overflow` and the general path as fallback (expression level, not locals) | 16x nested_loops, 1.4x fib_typed (exp. 1, 5a); every loop with `i + j`, `i * 2`, `n % k` | S | low: the fallback is today's code | T `expressions.cpp` BINARY (`emitNative` / `needsOrder` branch), `analysis.cpp` `exprType` |
| 2 | Typed scalars stay native in functions that have typed collections | 1.9x h_typedkernel (exp. 7a); removes a case where typed code is slower than the VM | S/M | low | T `analysis.cpp` `analyzeFunction` (what forces ENV), `prepass.cpp` |
| 3 | Per-site direct method call + in-place field update | 4.2x method_calls (exp. 2b), 6x with a VM flag; h_objupdate, b_recobj, h_treerec are the same code | M | medium: receiver by reference only for locals; cache keyed on class + `g_classEpoch` as today | T `expressions.cpp:541-566`, `statements.cpp:500-510`; R `__y_invoke_fast`, new `__y_field_rw` |
| 4 | In-place helpers for boxed ints and list elements: `x++`, `x += y`, `acc += xs[i]`, `if xs[i]`, scalar element store, `xs.append(v)` | 3.3x sieve, 3x list_build_sum (exp. 3, 4) | S | low: each helper falls back to the general one | R (new helpers), T `statements.cpp:412-428`, `:494`, `expressions.cpp:566-610` |
| 5 | Comprehension over `range` / list without materialising, with `reserve`, result moved | 1.2x sieve (exp. 3a); fixes h_nestedcomp being slower than the VM (estimated from its profile: 3 list copies) | S | low; note bug 11 when touching this | T `expressions.cpp:803-880` |
| 6 | No `__y_val` copy of read-only operands; `long long` overloads for literals; no lambda for ordered binaries and `x++` statements | 1.5x fib_untyped (exp. 6) | S | low | T `expressions.cpp` (`operand`, BINARY, INC_DEC) |
| 7 | Call guard inlined with cold failure functions; drop the stack check where 20,000 frames provably fit | 1.2x fib_typed (exp. 5c), up to 1.7x without the stack check (5d) | S | low for inlining; medium for dropping the check | R `:269-283` |
| 8 | String literals that are only read: one static per literal | 1.5x h_statemachine (exp. 8a) | S | low (the literal must not reach a mutating method) | T `expressions.cpp` STRING, comparison operands |
| 9 | `None` as a constant when no binding named `None` exists; no Env in methods that only look names up | 1.15x b_recobj (exp. 9) | S | low | T `expressions.cpp` VAR, `classes.cpp` `transpileMethod` |
| 10 | Native `switch` on a native target with literal cases | 2% (exp. 8b) | S | low | T `statements.cpp` SWITCH |
| 11 | `a..b` loops as native range loops; defaults like `-1` bound at the call | not measured (n_queens uses `0..n` in its two hot loops) | S | low | T `statements.cpp` FOR_EACH, `expressions.cpp:63-69` |

Not proposed: an unboxed backend (the strict mode will do that), intrusive reference counts or field slots (VM changes).

## 8. Compile time

One program (`fib_untyped`, 52 lines of C++), `-O0`, `scripts/hunt/ctime.sh`:

| | time | memory |
|---|---:|---:|
| precompiled header (once) | 13.2 s | 183 MB file |
| compile without it | 7.8 s | 528 MB |
| compile with it | 4.4 s (3.6 s on the quiet machine) | 423 MB |
| link | 0.2 s | |

`-ftime-report` with the precompiled header: total 4.00 s = code generation ("phase opt and generate") 2.47 s (62%) +
deferred template instantiation 1.44 s (36%); parsing is gone. Without it: parsing 3.37 s (46%), code generation 2.73 s,
instantiation 1.93 s. Preprocessed: 179,393 lines.

What is generated: the object of this program holds 5,032 functions: 4,481 `std::` template instances (277 KB),
397 from the VM headers (27 KB), 154 from the runtime header and the program (49 KB). An empty program that only includes
the header: 2.4 s, 1,471 functions (its `inline` variables and their initialisers). So a 50-line program pays about 2 s
and 3,500 functions for the `std::vector<Value>`, `unordered_map`, `shared_ptr`, `std::function` instances that the ~150
inline helpers it reaches pull in.

Prototype (`scripts/hunt/outofline.sh`, -O0, precompiled header in both columns):

| program | normal | `rt.o` + `-fno-implicit-templates` | no template instance at all (`-fno-implicit-inline-templates` too, compile only) |
|---|---:|---:|---:|
| fib_untyped | 4.75 s, 4,088 functions | 3.76 s, 2,592 | 2.15 s, 1,021 |
| method_calls | 4.99 s, 4,396 | 4.03 s, 2,781 | |
| n_queens | 6.32 s, 4,813 | 4.59 s, 3,088 | 2.65 s, 1,250 |
| b_strings | 6.04 s, 4,705 | 4.14 s, 3,039 | 2.46 s, 1,159 |
| prime_sieve | 6.49 s, 4,442 | 4.63 s, 2,879 | |

`rt.o` is the header compiled once with `-fkeep-inline-functions` (51 s, 6.1 MB). The middle column does not link as it
is (40 to 53 undefined symbols per program: instances the header itself never uses, such as `vector<ParamSpec>::emplace_back`
and `std::function` over program lambdas), so its run time could not be measured; it shows the compile-time side only.
Reading: template instances are 55 to 60% of a -O0 compile. Moving the non-template helpers of the runtime header into
`libylang_core.so` (declared only in the header), with explicit instantiation (`extern template`) of the dozen `std::`
types they use, should bring a program from 4.7-6.5 s to about 2.5-3 s; the floor is the empty program (2.4 s), which
needs the `inline` variables moved too. Cost at -O3: not measured. The experiments say which helpers must stay inline:
value reads and conversions (`__y_rd`, `__y_val`, `__y_cv`), the arithmetic and comparison fast paths, `__YFrame`, the
index / field / invoke fast paths (they are the hot code of every benchmark); the candidates to move are the cold and
large ones (`__YOp::build` 3.7 KB, `__y_call_vm` 3.2 KB, `__y_define_function`, `__y_binop`, `__y_obj_binop`,
`__y_gc_*`, `__y_func`, `__y_param`, `__y_list_functional`, the error report), which no profile above shows above 2%.

## 9. Newer C++ standards

Can generated code use another standard than the library? Tried: `fib_untyped` compiled with `-std=c++20` and `-std=c++23`
against the C++17 `libylang_core.so` builds, links and prints the right result. The headers have no `__cplusplus` or
`__cpp_*` conditional, and libstdc++ keeps the layout of `string`, `vector`, `shared_ptr`, `unordered_map`, `optional`,
`function` across `-std` levels, so the shared types match. The risks are ODR ones: the executable is linked `-rdynamic`,
so the library can bind to the executable's copy of an inline function compiled under the other standard. Where the two
standards give one token sequence two meanings, behaviour could differ: rewritten comparison operators (`a == b` may pick
a reversed candidate in C++20; `Value` has user comparison helpers, so this needs a look), `u8""` literals (`char8_t`),
aggregate rules for classes with user-declared constructors, `[=]` capturing `this`. None was seen in this one program;
the whole corpus was not run under C++20. With MSVC the standard library ABI is also stable across `/std`, but mixing is
less usual there: build the library and the programs with one standard on Windows.

Compile time of generated code by standard (same program, -O0, best of 3 with a precompiled header / without):
C++17 3.58 s / 7.2 s, C++20 4.13 s / 7.2 s, C++23 4.61 s / 10.5 s; preprocessed lines 179 k / 214 k / 236 k; precompiled
header 183 / 222 / 242 MB. So a newer standard costs 15 to 30% compile time before any feature is used.

| candidate | where it would be used | buys | costs / verdict |
|---|---|---|---|
| `[[likely]]` / `[[unlikely]]` | slow paths of the inline helpers (overflow, non-int operands), the no-unwind slot test | nothing new: `__builtin_expect` and `[[gnu::cold]]` do it in C++17 on GCC and Clang (experiment 5c used them: 1.2x from a cold out-of-line throw); MSVC has only the C++20 spelling | use a macro: `[[likely]]` when `__cplusplus >= 202002L`, `__builtin_expect` otherwise |
| `[[assume]]` (C++23) | range facts (loop index in range, value is INT after a check) | small; a wrong assumption is undefined behaviour in code that must never be wrong silently | no |
| `std::unreachable` (C++23) | after `[[noreturn]]` throw helpers | `__builtin_unreachable()` exists | no |
| `[[gnu::musttail]]` | not a standard feature; self-recursion in tail position | would break the 20,000-frame error and positions | no |
| `std::string_view` (C++17 already) | names passed to `__y_get_site`, `__YOp`, error types (`const char *` / `std::string` today) | fewer `std::string` constructions (`__y_throw_typed`, `findErrorType(const std::string &)` 6% of b_trycatch) | yes, no standard change needed |
| `std::span` (C++20) | the argument pack of native bodies: `(const std::vector<Value> &)` today forces a heap vector per call (experiment 2: the vector and `std::function` are most of a method call); a later `span[T]` view type | a pointer + length parameter does the same in C++17 (`__y_invoke_fast` already takes `const Value *, size_t`) | useful type, not a reason to switch alone; a 20-line `__y_span` covers it |
| heterogeneous lookup (`is_transparent`) | `inst->fields.find(name)`, `Env::vars.find`, dict lookups with a temporary key | for UNORDERED maps this is C++20 (`unordered_map::find` with a transparent hash); avoids building a `std::string` / `Value` key. Field lookup is 13 to 21% of the object benchmarks, but the cost there is hashing, not key construction (`op.name` is already a `std::string`) | small gain; a cached hash or slot index (C++17) gains more |
| `std::bit_cast` (C++20) | nowhere hot: the union in `Value` is read directly | nothing | no |
| `std::expected` (C++23) | the no-unwind error path, instead of `__y_nt_slot` + `goto` | a typed return instead of a global slot; but every `Value` return would become `expected<Value, LangError>` (bigger, checked at every call), today's slot costs one load and one predicted branch per call site | no: the slot is cheaper; the bug found there (9) is in the emitter's try stack, not in the mechanism |
| `std::flat_map` (C++23) | object fields (few keys per object) | fewer cache misses and allocations than `unordered_map<string, Value>` per object (b_recobj: malloc / free 9%, field hash 7%) | the field map is a VM type: a VM change, and a sorted small vector in C++17 does the same |
| `std::format` / `std::print` (C++20 / 23) | f-strings, `println` | the format rules are the language's own (`applyFormatSpec`), so only the float / int formatting core could use it; `<format>` adds to every compile | no; `std::to_chars` (C++17) for numbers instead |
| `consteval` / `constexpr` tables, `constinit` | the per-site statics: 23 to 40 guarded function-local statics per program (`__y_site<N>()`, `_tc_N`), one `cmpb; je` on a guard byte per use (checked in the -O3 assembly: 57 to 128 guard references per program) | removing the guard is possible in C++17: make `__YSite` constant-initialisable (`const char *name` instead of `std::string`) and a namespace-scope `inline` variable template; `constinit` (C++20) only turns a missed constant initialisation into a compile error | do the C++17 change; gain under 1% (the test is 2 predictable instructions per site use) |
| concepts instead of overload sets | `__y_add` / `__y_lt` families (5 to 8 overloads each) and the catch-all templates at R `:1934`, `:2571` | clearer errors; overload resolution is not where compile time goes (section 8: code generation and instantiation) | no measurable gain |
| modules / header units | the runtime header | removes parsing, as the precompiled header already does (parsing is 0 of the 4.0 s with it); does not remove code generation of inline functions and template instances, which is the 4 s. GCC 16 header units were not tried | no expected gain over the precompiled header; the out-of-line move of section 8 is the lever |
| coroutines (C++20) | `__traverse__` iterators | none: `__advance__(i)` is an indexed call, not a generator | no |
| designated initialisers, `<=>` | emitted structs: there are none (programs are functions over `Value`) | nothing today; relevant for a strict-mode backend that emits structs | later |
| `std::to_chars` (C++17) | number formatting in `valueToString`, f-strings | faster and locale-free; library side | yes, in the VM library, no standard change |

Recommendation: keep generated code at C++17 now. Nothing measured in this hunt needs C++20: every gain in section 6 is
plain C++17 plus two GCC / Clang builtins that the header already uses. A newer standard costs 15 to 30% compile time per
program, and compile time is already the weak point of `ymm -t`. Write the header so that it compiles as C++17, C++20 and
C++23 (CI: compile the header and the benchmark programs under all three), and use feature macros for the two things worth
having when present (`[[likely]]` spelling for MSVC, transparent unordered lookup). Revisit with the strict typed backend:
`std::span`, `<=>`, designated initialisers and concepts fit emitted typed structs and `span[T]`. If C++20 is chosen then,
the minimum compilers for users of `ymm -t` are GCC 11, Clang 14 (libc++ 15 for the library parts), MSVC 19.29 (VS 2019
16.10), Apple Clang 14; C++23 (`std::expected`, `std::print`, `flat_map`) would need GCC 14 / 15, Clang 18 with libc++ 18,
MSVC 19.37, and Apple's toolchain lags on the library parts: too new to require. (Compiler versions from memory of the support tables: check before publishing them.)

## 10. What I did not check

- ASan / UBSan over generated programs, and the -O0 / -O3 script (section 3): not run.
- The six generator programs listed at the end of section 2 are not minimised.
- Generated code under Clang (order of evaluation differs there, so the set of wrong programs of bugs 4 to 8 differs).
- The run-time cost at -O3 of moving helpers out of line (the prototype did not link); header units / modules on GCC 16.
- The driver (`ymm -t`, `--emit-cpp` options) beyond what the second review covered: nothing new tried.
- The 500 limit when the no-unwind error path is taken exactly at the limit; error `.line` / `.col` (programs that read
  them switch the no-unwind path off); the no-unwind path with destructors (switched off there too: only read in the code).
- Classes of the same name from two modules; imports inside functions combined with the new mechanisms.
- `--order` mode of the generator beyond the first hand probes (it reports bugs 4 to 8 in most programs).
- Whether the findings still reproduce on `feature-transpiler` after 2cfad78: not run (a build of that commit did not
  finish on the stalled machine; `scripts/hunt/recheck.sh <built tree>` does it in one go). By reading
  `git diff 61355a4 2cfad78 -- src/transpiler include/ylang/transpiler_runtime.hpp` (76 lines added: `std::string` index
  overloads, the strict return spec of `__YCell`, the shared Env of nested functions and lambdas): none of the lines named
  as a cause in section 1 is touched, so all 17 are expected to reproduce there. One thing seen in that diff: the new
  markers `\x02` / `\x03` in the output text share the byte `\x02` with `NT_MARK` (`"\x02NTCALL\x02"`,
  `statements.cpp:76`); `transpileStmt` replaces its mark before the function ends, so no clash was constructed, but the
  two passes now depend on that order.
- Memory use; Windows and macOS.
