# Typed collection arguments: measurement and decision (D156)

Question (Perf 1, D151): does a call `f(xs)` with `define function f(xs: list[int])` re-validate every element on every call?

## Reading the code (src/vm_ops.cpp)

`enforceType` runs on every call of a typed parameter (also typed returns, typed `let`, fields). It does:

1. `fitSpec` -> `fitAlt`: one pass over the elements (`fitsAny` per element).
2. `attachSpec`: sets `elemSpec` on the collection, then a second pass, `attachElements` per element (a second `fitSpec`, `widenForSpec`, a recursive `attachSpec`). For dicts, per key and per value.
3. `markConstElements`: a third loop, only when the declared element type is `const`.

So yes: two O(n) passes per call (three for `const` elements), and for `list[list[int]]` the passes recurse into every inner list. Typed returns and typed `let x: list[int] = ...` go through the same function (vm.cpp:5385, :5129).

## Measurements (before, Release build, wall clock, whole process, `f` returns `length(xs)`)

u = untyped parameter, t = typed parameter. Seconds.

| collection | n | calls | u | t (before) |
|---|---|---|---|---|
| list[int] | 10 | 200000 | 0.045 | 0.114 |
| list[int] | 1000 | 3000 | 0.016 | 0.055 |
| list[int] | 100000 | 30 | 0.023 | 0.064 |
| list[str] | 1000 | 3000 | 0.024 | 0.064 |
| list[str] | 100000 | 30 | 0.117 | 0.150 |
| dict[str,int] | 1000 | 3000 | 0.050 | 0.194 |
| dict[str,int] | 100000 | 30 | 0.168 | 0.313 |
| list[list[int]] | 1000 | 3000 | 0.007 | 0.067 |
| list[list[int]] | 100000 | 30 | 0.014 | 0.078 |

Realistic pattern, 1000 elements, 3000 calls in a loop: body `for x in xs { s = s + x }`: 0.075 untyped, 0.119 typed (+55%). Body `xs[i]`: 0.016 vs 0.055 (3.4x). The check is well above the 10% bar.

`perf record` (`xs[i]` body, before): `fitAlt` 30%, `attachElements` 21%, `fitSpec` 10%, `attachSpec` 7%, `widenForSpec` 5% = 72% in the type check; `Value::List` + list destructor + vector destructor 19% (the per-call shallow copy of a typed argument, see below).

## Decision: no validated-flag cache

The decision rule asks for an invalidation that is provably complete. It is not available:

- `ListObject::elements`, `DictObject::items` (and sets, vectors) are public containers written directly: about 130 sites touch `elements` / `items` outside any method (`vm.cpp` 31, `interpreter.cpp` 26, `methods.cpp` 23, `transpiler_runtime.hpp` 13, `objects.cpp` 12, `vm_ops.cpp` 13, strict runtime, native bridge, ...). There is no mutation choke point; a counter would need every one of them to bump it, and a missed one lets a wrong element through silently.
- Nested collections: an inner `append` goes through a `Value` copy that holds the inner object, which has no pointer to its outer collections, so the outer cache cannot be invalidated.
- The collection passed to a typed parameter is a fresh shallow copy per call (plain argument = copy), so a flag on the source would also have to travel through every copy path.

Making `elements` private to get a choke point is a refactor of the whole VM and the native runtime, for a speedup that can be had without a cache.

## What was done instead: safe single pass for plain scalars

No cached state, so nothing can go stale. In `fitAlt` (LIST case) a collection whose element spec is one plain scalar type (`int`, `string`, `bool`, ...: no alternatives, no arguments, not `@`, not a class, not float/fixed/enum, which widen or tag) is validated by a tight loop that calls `baseFits` directly (`allFit`); and `attachSpec` skips the second pass for it, because for such a spec `attachElements` provably does nothing (`widenForSpec` only touches float / fixed, `attachSpec` returns at once without arguments). For dicts the attach pass is skipped per side (key and value) when that side is plain. Anything else (unions, nested collections, float, classes) takes the old path unchanged. Nested `list[list[int]]` benefits too: each inner list is a plain `list[int]`.

## After

| collection | n | calls | u | t (after) |
|---|---|---|---|---|
| list[int] | 10 | 200000 | 0.047 | 0.088 |
| list[int] | 1000 | 3000 | 0.017 | 0.020 |
| list[int] | 100000 | 30 | 0.030 | 0.029 |
| list[str] | 1000 | 3000 | 0.024 | 0.028 |
| list[str] | 100000 | 30 | 0.142 | 0.160 |
| dict[str,int] | 1000 | 3000 | 0.047 | 0.073 |
| dict[str,int] | 100000 | 30 | 0.213 | 0.262 |
| list[list[int]] | 1000 | 3000 | 0.007 | 0.023 |
| list[list[int]] | 100000 | 30 | 0.015 | 0.033 |

Realistic loop (1000 elements, 3000 calls): sum body 0.119 -> 0.082 (untyped 0.078: +5%); `xs[i]` body 0.055 -> 0.020. The typed-call overhead for list[int] at 1000 elements fell from 3.4x to 1.2x.

Remaining cost after the change (`perf`, `xs[i]` body): `Value::List` 30% + list destructor 19% + vector destructor 6% (the per-call copy of a typed argument), `fitAlt` 16% (the validation loop). The copy is now the larger part; untyped parameters do not copy a list that is only read. That is a separate ruling (copy semantics of plain arguments), not changed here. Dict key validation still goes through `fitSpec` per key and value (no tight loop yet).

## Tests

`tests/typed_args_flat`: after every mutation path (append, insert, extend, index store, slice store, `+=`, alias, `@` out-param inside a called function, sort/reverse, dict value store, dict key store, nested inner append, `list[int | str]`, `list[float]` widening, bool in `list[int]`) the typed call still raises on a wrong element. Note: once a list has been passed to a typed parameter it keeps its `elemSpec`, so a later wrong write is already refused at the write (`fl inner write TypeError`).

## Checks (D156)

`tests/run.sh` 344/0, `tests/strict/run.sh` 256/0, `checks_for_change.sh feature-transpiler` (VM change: corpus, native-all, fuzz) exit 0, `strict_examples_check.py --all`: 3866 rows, 1 verification failure `book/ch04/conv_int.ymm` (`int(2 ** 80)` raises OverflowError; the same on a ymm built before this change, so not from this work), `strict_sanitize.py tests/strict/native`: clean 1004.
