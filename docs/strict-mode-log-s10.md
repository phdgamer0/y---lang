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

**27 of the 31 strict programs are native** (S9: 25; the S9 count of 31 excludes the two dynamic files and my new `tests/strict/ok_variadic_use`, a checker test that is not native because it returns a string element of a variadic).
The target of 29 was NOT reached. New native: `ok_functions`, `ok_modules`. First blocker of the 4 still on the old backend (`scratch/cov.sh`, `--emit-cpp --strict-report`):

| program | first blocker | what is behind it |
|---|---|---|
| `ok_operators` | `variable type int \| bool` (`let c2: int \| bool = flag or a`) | nothing else in the file is refused (every other line of the table is native: probed one line at a time) |
| `ok_classes_typed` | static field `obj.count` (`let obj.count`, `let const obj.SIDES`, `Shape.count`) | the destructor is native when it is the only object; here it is (one `Resource` in `main`), so after static fields the rest is unprobed |
| `stack_and_queue` | magic method `__traverse__` | `list[int \| str]` fields (no kind for `int \| str`), `dict[str, list[str]]` parameters |
| `ok_collections` | `dict[str, list[int]]` | then `list[int \| str]`, and an unknown number of method / function calls after it |

## Results (final binary, run after the last code change `Random, Time, Os imports ...`)

* `bash tests/run.sh build/release/ymm`: 229 passed, 0 failed.
* `bash tests/strict/run.sh build/release/ymm`: 125 passed, 0 failed (123 + 2 new: `bad_variadic_mutate`, `ok_variadic_use`). It includes the native folder.
* `bash tests/strict/native/run.sh build/release/ymm`: all programs pass, each asserted to report `strict-native: yes`. 421 `.ymm` files (S9: 366); **54 new programs** with an `.expected` file:
  9 hand-written (`s10_variadic`, `s10_variadic_use`, `s10_kwargs`, `s10_kwargs_spread`, `s10_operators`, `s10_destruct_one`, `s10_magic_bool`, `s10_module_error` (+ helper `mod_s10_err`), `s10_stdlib`) and 45 `fuzzs_11_*` kept from the fuzzer.
  One of the runs of this folder (the first, machine busy) reported 1 `timeout`; the two runs after it passed 421 of 421 (a load flake of the build, not a difference).
* Fuzz (`scripts/strict_fuzz.py --s10`, VM against native through `scripts/transpile_check.py --strict --native`, all programs on the new backend, 0 differences): seeds 2 to 5 = 4 x 260 = **1,040 programs** (0 dropped), plus seed 1 (40) and the 45 kept ones (seed 11) on earlier binaries.
  The `--s10` programs mix variadic / keyword calls (spread, omit, named, `**{literal}`, keyword order), tuple `+`, set operators and inclusion on `set[int]` / `set[str]`, list ordering, `and` / `or` operands, and classes with `__to_bool__` (also overridden in a subclass), `__has__`, `__lacks__`.
  Regression, older generators on the final binary, seed 71: `--s9` 99 (1 refused by the checker), `--s8` 100, `--classes` 100, `--errors` 100, `--dicts` 100, `--tuples` 100, plain 98 (2 refused): all equal to the VM.
* `-O0` against `-O3` (`scripts/transpile_opt_check.sh`), ALL 421 native test files in 4 chunks: 109 + 106 + 105 + 101 = 421 same, 0 different.
* Sanitizers (`YS_LEAKS=1 scripts/strict_sanitize.py`), ALL 421 files: clean 420, 1 report: `obj_mutual` (a reference cycle, by decision, older test).
* `ymm --emit-cpp` of the 242 non-strict programs of `example programs` and `tests/transpile`: byte-identical (exit status and C++ text) to a build of 3162cae (`scratch/emitcmp.py`, 242 same, 0 different; the 27 strict ones skipped). I did not touch the old backend files.

### Speed (`scripts/strict_bench.py --runs 3`, machine shared, wall times noisy; instructions in millions)

| program | VM | old backend | new backend | hand C++ | new / hand |
|---|---|---|---|---|---|
| variadic_calls (2M calls of `total(i, 1, 2, 3)` and 2M of `weighted(i, a=1, b=2)`) | 3.883s 43180Mi | 3.476s 36667Mi | 0.246s 2586Mi | 0.175s 1746Mi | 1.40x time, 1.48x ins |

Compile time of the generated C++: new backend 0.58s at -O0 / 0.65s at -O3, old backend 4.29s / 7.10s. There is no benchmark for dict-of-lists (not native) and none for a destructor-heavy program: the only native destructor shape is a single object, so a destructor-heavy program stays on the old backend.

## Bugs found
1. (checker, FIXED) a variadic parameter `*xs: int` was typed `list[int]` but is a tuple at run time: `xs.append(1)` passed the checker and raised `append() not supported on this type`. Now `tuple[int, ...]`; unpacking a variadic, a constant index, iteration, `length` are still accepted, `+` with another tuple and slicing are refused (no static length).
2. (checker, FIXED) `set && set` and `set ^^ set` (intersection, symmetric difference, accepted by the VM) were refused as "bit operations need ints".
3. (old backend, NOT touched) as in S9: a `cached` function returning `None` runs its body on every call.
4. (native, FIXED during the work) the first draft of `s10_variadic` used `str.join` that does not exist; the checker found it, but `scratch/chk.sh` printed "pass" for a program both sides refuse. Every new test is now also asserted to say `strict-native: yes`.
5. (VM quirk, matched) `x == y` between two objects never calls `__to_bool__`, and `a == z` of an object with `n = 0` against one with `n = 1` prints `true`.

## What I did NOT do / did NOT verify
* Item 3 (dict values that are lists, dicts in fields / lists / results, `list | None`, bigint fields / methods / lambdas): not started. The S9 note on a dict returned from a function still stands: the folding rule of the compiler was not found, the fallback stays.
* Item 4: `__traverse__`, `__put__`, `__clone__` (measured: `obj[i] = v` calls `__put__`; `$obj`, a `$` parameter and each element of `$list` call `__clone__`), `__copy__` are not emitted.
* Item 5: only the single-object destructor shape is native. Nothing else was measured beyond the table above (objects in dict values, in fields, closures, recursion, `finally`, `switch`, a destructor that raises or that revives `self` were not probed).
* A native uncaught error still prints no source excerpt, no `in f()` and no `called from` lines (older limitation; the tests compare the header line and the `-->` position). Only the file name in the header was fixed. A module in another directory is named by its file name, as `yrun.cpp` names files; a path that differs from the importer's directory was not probed.
* `**dict` spread of a non-literal, `*tuple` spread, a spread mixed with plain extra arguments, `*xs` used as a whole (print, `to_list`, pass on): fall back, were not run natively.
* `import Random` calls are nondeterministic by nature: only properties that hold on every run (length, range, single-element choice) are compared; seeded sequences were not compared (the signature table has no `Seed`).
* The sanitizers do not instrument the VM library (so the library bridge itself was not checked).
* One timeout was seen in one native test run under load (see above); it did not repeat in two further runs.
