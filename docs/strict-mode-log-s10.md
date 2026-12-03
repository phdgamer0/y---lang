# Strict mode, stage S10: log (variadics, operators, magic methods, stdlib imports, module file names; stage PARTLY done)

Branch `strict/s10`, base `3162cae`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, checker `src/strict_types.cpp` `src/strict_expr.cpp`
`src/strict_sigs.cpp` `include/ylang/strict_sigs.hpp`, `scripts/strict_fuzz.py` (`--s10`), tests in `tests/strict/` (`bad_variadic_mutate`, `ok_variadic_use`) and
`tests/strict/native/` (`s10_*`, `mod_s10_err`), benchmark `tests/transpile/bench/strict/variadic_calls`.

## State of the work items

| item | state |
|---|---|
| 1 checker: variadic `*xs: T` is a tuple, not a list | DONE. New static type `tuple[T, ...]` (`tVarTuple`: a Tuple type with `flex` set). `xs.append(1)` is now refused (`a tuple[int, ...] has no method 'append'`), `return xs` into a `list[int]` result too. Tests `bad_variadic_mutate`, `ok_variadic_use`. |
| 1 native variadics, kwargs, spread, omit | DONE for the shapes below; `ok_functions` is native. |
| 2 `ok_operators` | PARTLY. Native now: tuple `+`, set `+ - \|\| && ^^` and the inclusion order `< <= > >=`, list ordering, `str + int` and the other mixed cases (already native), `and` / `or` that yield an operand (`int \| float`, same-kind scalars, objects of one class), `a & b` / `a \| b` on ints. NOT: a variable of type `int \| bool` (`let c2: int \| bool = flag or a`): no representation, so `ok_operators` stays on the old backend. |
| 3 `dict[str, list[int]]`, dicts in fields / lists / results, `list \| None`, bigint fields / methods / lambdas | NOT started (time). Nothing was measured, nothing emitted. |
| 4 magic methods | `__to_bool__` and `__lacks__` DONE. `__traverse__` NOT started (its program also needs `list[int \| str]`). `__put__`, `__clone__`: measured below, NOT emitted. `__copy__`: measured, cannot be matched (depends on the VM's reference count), stays a fallback. |
| 5 destructors | measured fully (table below); emitted for ONE shape only (a single event). `ok_classes_typed` stays on the old backend: its first blocker is now the static fields `obj.count` (see below), not the destructor. |
| 6 stdlib imports | DONE: `import Random`, `Time`, `Os` (and `import * from`, `import X, Y from Math`) through the VM library bridge. `ok_modules` is native. |
| 7 module file in an uncaught error | DONE: the header line of an uncaught error raised in an imported strict module names the module's file. (The native error report still has no source excerpt, no `in fail()` and no `called from` lines: the tests never compared them.) |

## What the VM does (probed before each construct)

### Variadic `*xs`, keyword `**kw`, spread, omit
* `*xs` is a TUPLE at run time (`typeof` "tuple"), empty `()` when no extra argument is given; `*xs` can be followed only by `**kw` (`Parameter cannot follow *args`).
  Extra positional arguments (also from a `*list` / `*tuple` spread, which may be mixed with plain ones) go into it in order. `f(xs=[1])` raises `Unknown keyword argument 'xs' for 'f'`.
* `**kw` is a fresh dict; the keywords that name no parameter are inserted in the order written, a `**d` in the iteration order of `d` (VM source `vm_ops.cpp`: `dict->items[key] = val`).
  So the printed order is the order of the VM's hash container: native uses the same `unordered_map` with the same hash and the same insertion sequence (`ys::kw_add`), checked by `s10_kwargs*` and the fuzzer (`t("a", zeta=1, alpha=2, ...)` prints `{"g" : 9, "e" : 7, ...}` natively too).
  A repeated keyword raises `Argument 'p' given twice`, a keyword that is also given by position raises `Argument 'label' given twice (by position and by keyword)`; `**{"label": 1}` BINDS the parameter `label`.
* `omit` in a positional place takes the default; `name=omit` too.
* Native: a variadic parameter is a `std::vector<T>` the body may only iterate, index and take `length` of (a pre-scan, `variadicGuard`, refuses every other use: printing it would show a list, not a tuple).
  A `*list` spread is native only as the only extra argument and only into int / float / bool lists; `**{literal}` is native only when every key is a string literal that names no parameter and repeats no keyword (the keys must be known to see that).
  A named argument for the variadic or kwargs parameter itself, `name=omit`, a `**variable`, and a `**dict` spread into a function with no `**kw` fall back. Element types: int, float, bool, str (never bigint / enum).

### `and` / `or` as values, `&` / `|`
* `x and y` is `y` when `x` is truthy, else `x`; `x or y` the other way round. `a & b` and `a | b` on ints are the same (logical, not bit) operators; `&&`, `||`, `^^` are the bit operators (and the set operators).
* Native: `({ T t = x; truthy(t) ? y : t; })`, `y` evaluated only when needed. Mixed `int` / `float` gives `ys::Num`. Objects of two classes (a union) and `int | bool` do not fit a kind: fallback.

### Sets and lists
* `set + set` and `set || set` union (copy of the left, then the right's elements inserted), `-` difference, `&&` intersection, `^^` symmetric difference, each built by the loops of `EvaluateConstBinary` (so the hash order matches);
  `< <= > >=` are proper subset / subset / proper superset / superset (`setOrder`). The checker refused `&&` and `^^` on sets although the VM accepts them: fixed.
* `list < list` is `lessSeq`: element by element (`a < b`, then `b < a`, else go on), then the length; `<=` is `!(b < a)`, `>=` is `!(a < b)`, `>` is `b < a`. Native `ys::lseq` for lists of int / float / bool of the same kind.
* `tuple + tuple` is a new tuple (`std::tuple_cat`).

### `__to_bool__`, `__lacks__`, `__put__`, `__clone__`, `__copy__`
* An `if` / `while` / `!` / `and` / `or` / `?:` / `bool()` on an object calls `__to_bool__` once per test; `==` between objects does NOT call it. Natively an object's truth value is `o != nullptr && o->to_bool()` when its class (or an ancestor) defines it; defined only in a subclass: fallback.
* `x is not in obj` calls `__lacks__` when the class has one (it is not `!__has__`).
* `obj[i] = v` calls `__put__(i, v)`; `$obj` (also a `$` parameter and each element of `$list`) calls `__clone__` and uses its result. NOT emitted.
* `__copy__` runs when a value is shallow-copied and something else still holds the object (`v.ref.use_count() == 1` skips the call): reference-count dependent, not matchable.

### Destruction order of objects with `__destruct__` (probe `d1`, `d2`, `d3` of this stage)
| event | what the VM does |
|---|---|
| function returns normally (end or `return`, also from inside a block or a loop) | the locals of the whole frame are destroyed in DECLARATION order (slot order), the returned object survives |
| block end (`if`, loop body, `try` body), `break` out of a block | the locals of that block, in REVERSE order; a loop body per iteration |
| exception caught in the same function | the locals of the `try` block (reverse) before the `catch` body runs; the outer ones stay |
| exception unwinds through a frame to a `catch` | reverse order (53 before 52) |
| uncaught error / `exit(n)` | all live objects, FORWARD (main's first), before the error text / at the exit |
| reassignment `a = R(11)` | the new object is built first, then the old one is destroyed (`open 11, close 10`) |
| expression statement `R(20)` | destroyed at once (`open 20, close 20, after temp`) |
| temporary in the middle of an expression `R(21).id` | destroyed after `.id` is read and BEFORE the enclosing call runs (`open 21, close 21, 21`) |
| `xs.pop()` result dropped | destroyed at once; the list's remaining elements when the list dies |
| `b := a` then `a` reassigned | the object lives until its last holder (the frame end) |
| program end | main's locals forward (`close 91, close 100, close 101`) |

The C++ order (locals in reverse at every scope end, temporaries at the end of the full expression, unwinding in reverse also for an uncaught error) matches only part of this, so only one shape is native:
exactly ONE class with `__destruct__`, never inherited, ONE object in the whole program, created by a `let x := C(...)` that is a top-level statement of `main`, never reassigned / aliased / passed / returned (`x` only as the receiver of a field or method),
no `exit`, no lambda, no imports of strict modules, and a constructor and destructor that call nothing but `println` / `print` and do not use `self` as a value. Then the whole program is one event (frame end of `main`, also when an error escapes: one object has no order).
`checkDestructors` refuses everything else with `__destruct__ outside the one matched shape: <reason>`.

### Static fields (`let obj.count`) of `ok_classes_typed` (not emitted)
`obj.count` inside a method names the field of the CLASS OF THE OBJECT, created lazily as a copy of the parent's current value on first use: with `Shape.count == 1`, `Rect()` (whose constructor calls Shape's `obj.count += 1`, then `+= 100`) leaves `Rect.count == 102`,
`Shape.count` stays 1; `a.bump()` and `r.bump()` then change `Shape.count` and `Rect.count` separately. Not modelled: static fields stay a fallback.

## Coverage
