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

RESULTS_PLACEHOLDER
