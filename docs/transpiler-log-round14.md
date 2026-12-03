# Transpiler round 14: faster generated code (dynamic backend)

Branch `tp14/speed`, from `b19000b`. Goal: the generated C++ of the current (boxed) backend runs with fewer instructions,
with behaviour identical to the VM. Every optimisation keeps today's general code as the fallback, taken when a guard
fails. One commit each; tests are `tests/transpile/r14_*.ymm` (their `.expected` files come from the VM).
Instruction counts are `perf stat -e instructions:u` (millions), native `-O3`.

## 1. Native int expressions with an overflow fallback (`analysis.cpp` `optOps` / `optCompare` / `optLambda`)

Before: `(i + j) % 5 === 0` on two native loop counters was
`__y_strict_eq(__y_binop(MOD, __y_val(__y_add(i, j)), __y_val(Value::Int(5))), Value::Int(0))`.
After:

    [&]() -> bool { long long _o0; if (__builtin_expect(__builtin_add_overflow(i, j, &_o0), 0)) return __y_is_truthy(<the boxed code>);
                    long long _o1 = __y_imod(_o0, 5LL); return (_o1 == 0LL); }()

Guard: every leaf is a native int (typed local or parameter, literal, `let const`, loop counter), so the boxed code can
evaluate the same expression again; every `+ - *` is a step that leaves through the boxed code on overflow, `%` and `>>`
are steps too (errors come in the VM's order), `& | ^` are inline. Comparison of two such trees (and `===` / `!==` of two
native ints, which was boxed before) is a native `bool`; an int tree with two or more operators in a value context is a
lambda returning `Value::Int(r)` or the boxed `Value` (BigInt growth). Not touched: `//` (its native form raises where an
untyped VM grows to a BigInt), `**`, `<<`, floats. Programs that read `.line` / `.col` (`g_usesPos`) keep the old code.
Second part: the ordered operands of `fib(n-1) + fib(n-2)` (two typed calls) are summed with `__builtin_*_overflow`; on
overflow the boxed code runs, so a BigInt result is the store's / return's error. That path raised the locked-variable
text instead of `Return type mismatch in 'f': expected int(), got bigint()`: `__y_to_int_n(value, name)` fixes the text
(this is the shape of the leftover difference of item 8).
Tests: `r14_arith.ymm` (overflow in the middle of an expression, `%` after an overflow, zero modulus before and after an
overflow, loops, untyped BigInt growth between iterations), `r14_ordered.ymm`.
Numbers: `nested_loops` 1,156 -> 72; `fib_typed` 1,513 -> 1,051.

## 2. Typed scalars stay native next to typed collections (`analysis.cpp` `analyzeFunction`, `__y_st_int` ...)

Why: the collections were not the cause. `let s: int = 0; ...; s += xs[i] * ys[i] % 1000` has a store whose type the
analysis cannot prove (`xs[i]` is a `Value`), so the join went to `Value` and the typed local moved to the Env.
Now a store of an untyped value into a typed `int` / `float` / `bool` local keeps the local native; the store is
`s = __y_st_int_add(s, <Value>, "s")` (int + int inline, overflow and every other case through the VM arithmetic) or
`__y_st_int(<Value>, "s")`, which run `enforceType` and then the lock check, the two steps of the Env path, so the error
texts are the VM's. The analysis could oscillate (a skipped store flips the type back and forth); a local that went to
`Value` once stays there (`poisoned`). Only stores are relaxed, never the initialiser.
Test: `r14_typedscalar.ymm` (elements of every type into int / float / bool locals with `=`, `+=`, `-=`, `*=`, `%=`, BigInt results).
Numbers: `h_typedkernel` 2,536 -> 1,503 (-> 1,156 with item 5).

## 3. In-place helpers (`transpiler_runtime.hpp`)

`x++;` on a boxed int `__y_inc_local`; `s += x` / `j += i` in place for a plain int (`__y_iadd_to`), `s += xs[i]`
reads the element in place (`__y_iadd_to_ix`); `if xs[i]` `__y_index_truthy`; a scalar element store copies the flags and
the 8-byte union (`__y_assign_scalar`) when neither slot holds a heap object; `xs.append(v)` on a list held in a boxed local
(`__y_append_stmt` / `__y_append_val`, no receiver copy, no argument vector). Guards: the variable is an INT without
const / address flag and not at the limit, the element exists and is INT / BOOL, the list is not const and has no element
type; anything else is the old general call. Test: `r14_inplace.ymm`.
Numbers: `prime_sieve` 1,542 -> 922; `list_build_sum` 988 -> 378.

## 4. Per-site direct method call, in-place field update

`obj.m(args)` on a boxed local receiver: `__y_invoke_d(op, __y_dsite<N>(), recv, {args})`. The first call goes through
`__y_invoke` and, when the site's cache (`acHit`: class, calling class, `g_classEpoch`) says the method is a plain
`__YNative` with a `direct` entry (new field, set by `__y_method` for methods whose parameters are all plain: untyped, by
value, no variadics, no cached / typed / const result), the site remembers class pointer, epoch, the C++ function and the
class value. Later calls with the same class and epoch, argument count and no field named like the method call the
C++ method with the receiver by reference (nothing can rebind a local), the arguments bound as `__y_invoke_fast` binds
them. A subclass, a second class, a field hiding the method, a changed epoch: the general call (it refills the site).
`self.f += v`: `__y_field_iadd` adds in place when both sites' caches say the field is plain and the field is an
unlocked, unflagged INT and no overflow; everything else is `set_prop(get_prop + v)` as before.
Test: `r14_methods.ymm` (subclass override at one site, a second class with the same method name, a field named like the
method, private access, typed parameter, defaults, wrong argument counts, const receiver, `None` receiver, typed / const
fields, `__plus_eq__` on a field, int field growing into a BigInt, a deleted field).
Not done: the per-class "has field named X" flag (VM change; `fields.count` stays), `self.f = self.f + v`.
Numbers: `method_calls` 1,192 -> 498; `h_objupdate` 1,666 -> 1,117.

## 5. Comprehensions

A list comprehension is filled in place (`Value _res = Value::List(...)`, `auto &_out = ... ->elements`): no vector copied
into the list, and `let x = [..]` no longer copies the fresh list (`letValue`). `[f(i) for i in range(a, b, c)]`: with native
int bounds a counted loop on a native int (`__y_range_check`, `__y_range_at`, `reserve` for a filter-less list, capped
at 4M elements); other bounds `__YRangeLoop` (looks `range` up, calls it when it is not the built-in or an argument
is not an int). Comprehensions over a list still walk the live list (`__YLoop`, round 13's rule). Not used when the
program has `delete` / destructors, for bodies with a lambda or `@` reference, or with `g_usesPos`.
Test: `r14_comp.ymm` (steps, empty, zero step, float bound, shadowed `range`, a body that appends to the list it walks,
nested and shadowed variables, dict / set / tuple forms, BigInt products).
VM bug seen: `{i: [j for j in range(i)] for i in range(3)}` gives `{2 : [1, 2], 1 : [1], 0 : []}` in the VM (the inner
list loses its first element in a dict comprehension's value); native gives the right lists. Not in the test.
Numbers: `prime_sieve` 922 -> 632; `comprehension` 496 -> 286; `h_nestedcomp` 1,803 -> 1,384 (VM 1,262: still slower
natively; the rest is `grid[i][j]` copying the row and `row.sum()`); `h_typedkernel` 1,503 -> 1,156.

## 6. Small ones

Done: int literals are `long long` operands of the dynamic helpers (`operand`): `fib_untyped` 1,324 -> 1,225 (test `r14_literals.ymm`).
Tried and reverted: `__YFrame` with the two throws out of line and `__builtin_expect`: `fib_typed` 1,051 -> 1,080 (worse).
Left: string literals built once, no Env in methods that only look names up, `None` as a constant, `__y_val` copies in
untyped arithmetic.

## 7. Native `switch`

The compiler's rule is ported (`noteEnumT`, `switchKeyT`, `classes.cpp`): case values that are int literals, `-literal`,
or public int members of an enum defined earlier at the top level of the same file (single `Enum` parent or a foldable
parent enum, no duplicate names, no method named like a member, every member a literal), all cases foldable and a key
range of at most 254. The class name must not be a local or parameter. Then every compare is
`(__swi ? __swv == K : __y_strict_eq(__switch_target, Value::Int(K)))`: an int target compares natively, anything else (float,
bool, string, BigInt, reference, object with `__identical__`) takes the old `===` with the same case order and the case
value as an int, as the VM's table path does. Not done: a C++ `switch` table (the if-chain is kept so `break` inside bodies keeps
its meaning); `let const` cases.
Test: `r14_switch.ymm` is `tests/switch_table.ymm` (VM table against chain for every target type); `h_statemachine`
2,052 -> 1,931. Enum-member cases no longer fetch an attribute per compare (not measured here; `docs/enum-types.md` had 58x).

## 8. Leftover differences of round 13

The `-> int` function returning a BigInt from two ordered typed calls is fixed (item 1). See the generator section for
what is still there.

## Results

Benchmark table: instructions are `perf stat -e instructions:u` of the native `-O3` binary (millions), "before" is `b19000b`
(measured here, same machine), times are one run under a loaded machine (noisy; the instruction counts are the measure).
No program rises by more than 0.3%. `b_strings` / `b_trycatch` print `DIFF` in the bench script before and after: it compares the
VM's stderr warnings too, not a difference in output (the checker passes both).

| program | VM s | native s before | native s after | instructions M before | after | change |
|---|---:|---:|---:|---:|---:|---:|
| b_listops | 0.21 | 0.11 | 0.10 | 1078 | 999 | -7.3% |
| b_recobj | 0.36 | 0.27 | 0.28 | 2082 | 2050 | -1.5% |
| b_strings | 0.37 | 0.25 | 0.25 | 2396 | 2403 | +0.3% |
| b_trycatch | 0.43 | 0.22 | 0.20 | 2076 | 1982 | -4.5% |
| comprehension | 0.07 | 0.06 | 0.03 | 551 | 286 | -48.1% |
| dict_insert_lookup | 0.32 | 0.20 | 0.20 | 874 | 868 | -0.7% |
| fib_typed | 1.24 | 0.10 | 0.08 | 1513 | 1051 | -30.5% |
| fib_untyped | 0.30 | 0.10 | 0.09 | 1324 | 1225 | -7.5% |
| float_loop | 0.20 | 0.01 | 0.01 | 26 | 26 | +0.0% |
| list_build_sum | 0.13 | 0.10 | 0.04 | 988 | 378 | -61.7% |
| loop_sum_untyped | 0.25 | 0.12 | 0.12 | 1005 | 1006 | +0.1% |
| loop_sum | 0.88 | 0.03 | 0.03 | 515 | 516 | +0.2% |
| method_calls | 0.21 | 0.11 | 0.04 | 1192 | 498 | -58.2% |
| nested_loops | 0.39 | 0.15 | 0.01 | 1156 | 72 | -93.8% |
| n_queens | 0.31 | 0.23 | 0.25 | 2542 | 2493 | -1.9% |
| prime_sieve | 0.61 | 0.21 | 0.18 | 1542 | 632 | -59.0% |
| string_build | 0.08 | 0.04 | 0.04 | 448 | 425 | -5.1% |
| while_loop | 0.98 | 0.02 | 0.02 | 159 | 159 | +0.0% |
| h_bigint | 0.21 | 0.19 | 0.21 | 2711 | 2711 | +0.0% |
| h_dictlists | 0.11 | 0.05 | 0.05 | 402 | 376 | -6.5% |
| h_nestedcomp | 0.17 | 0.24 | 0.23 | 1803 | 1377 | -23.6% |
| h_objupdate | 0.46 | 0.16 | 0.12 | 1680 | 1097 | -34.7% |
| h_statemachine | 0.38 | 0.17 | 0.18 | 2060 | 1929 | -6.4% |
| h_strfmt | 0.27 | 0.17 | 0.17 | 1600 | 1595 | -0.3% |
| h_treerec | 0.44 | 0.25 | 0.22 | 1480 | 1476 | -0.3% |
| h_typedkernel | 0.16 | 0.22 | 0.11 | 2536 | 1147 | -54.8% |

Still slower natively than in the VM (native time above VM time): `h_nestedcomp` (1,377 M against about 1,262 M in the VM) and `h_bigint` /
`h_typedkernel` are on par (BigInt arithmetic is library code; `h_typedkernel` is now 0.11 s native against 0.16 s in the VM).

Checks after the last code change (`3e94f77`):
- `bash tests/run.sh build/release/ymm`: 228 passed, 0 failed (the VM was not changed).
- `tests/transpile` 144 pass (checker against `.expected`), `tests` folder: only `tests/hunt/vm/nested_function_scope.ymm`,
  `tests/transpile_todo/enum_local_type.ymm`, `tests/transpile_todo/gc_cycle_destructor_timing.ymm` differ (the three known ones).
- Corpus (`example programs` and book `ch*`, -O0): pass 3,745, vm_skip 89, by_nature 5, cpp_error 0, runtime_diff 1:
  `ch14/perf3.ymm`, which prints elapsed milliseconds (`5` in the VM, `9` natively under the load of the run; not a difference of the programs).
  A first corpus run (before the cap below) had 4 `cpp_error` (`ch01/p5/m_add1000`, `m_add3000`, `n_add4000`, `p6/ops3900`: C++ compile timeouts):
  the first form of `optLambda` copied the boxed fallback into every overflow step, so a 1,000-term sum became a quadratic program. Fixed: one shared
  fallback label, trees capped at 48 operators (the walk has a budget as well); test `r14_longchain.ymm`.
- `transpile_opt_check.sh`: 144 same, 1 skipped (`rt_references`, no C++ by design); `depth_probe.py`: the same rows as `transpiler-log-round9.md`
  (plain call by name 19,997 VM / 19,998 native, `dtor` 497, through-a-value rows equal).
- Generator, 1,500 programs (`gen.py --seed 101..105 --count 300`, default flags, -O0): pass 1,423, runtime_diff 68, vm_skip 8, timeout 1. At `b19000b`
  the same programs: every one of the 69 non-passing programs of the final build also differs there (the first batch had 20 differing programs at
  `b19000b`, 14 now: the six typed-argument texts are the fix of item 8). So the round introduces no new difference. What the 68 are: about 40 are
  `Cannot assign to const variable` raised by the VM in the second iteration of a loop that declares `let const` in its body (the VM's own behaviour,
  e.g. `for k, v in dict do: { let const c = v }`, native continues), the rest are evaluation-order differences between two
  operands that both raise (`a // k > max(0 % k, ..)`: the language rule leaves pure operands to C++), argument-binding order when two
  typed parameters both fail, destructor texts, an unminimised cached-function case (`g103_00073`). None was minimised in this round.
- Not run: ASan / UBSan, generated code under Clang, `--order` generator mode.

## Left

- Item 6: string literals built once (`h_statemachine` 1,400 in the experiment), `None` as a constant and no Env in methods that only look names up
  (`b_recobj` still 2,050), `__y_val` copies in untyped arithmetic; the inlined `__YFrame` guard was tried and made `fib_typed` worse (1,051 -> 1,080).
- Item 7: no C++ `switch` table and no `let const` case values; only the compare is native.
- Item 4: the per-class "field of that name exists" flag (needs a VM hook), `self.f = self.f + v`, typed-parameter methods.
- Item 3: the loop variable of `for x in xs` by reference; `grid[i][j]` still copies the row.
- Item 8: the leftover `-> int` BigInt return is fixed for the shapes found (ordered typed calls, int arguments, `return x` through `__y_arg_int`);
  the generator programs of round 13 (`g1_00098`, `g2_00115`) are not in this corpus; the typed-argument error text of this round matches the VM's now.
