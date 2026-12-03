# Strict mode, stage S11: log (unions of scalars, dict values that are lists, __traverse__, __put__, speed; stage PARTLY done)

Branch `strict/s11`, base `d9e6264`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `scripts/strict_fuzz.py` (`--s11`),
`scripts/strict_bench.py` (`--no-old`, `--no-o0`), tests `tests/strict/native/s11_*`, `fuzzu_11_*`, `h11_*`, benchmark `tests/transpile/bench/strict/dict_lists`,
`tests/transpile/bench/strict_fallback/destruct_heavy`. The old backend, `vm*.cpp`, `compiler.cpp` and the checker were not touched.

## State of the work items

| item | state |
|---|---|
| 1 unions of scalars | DONE for what the checker allows. New kind `U` = `ys::Un` (a wrapper of the VM's own value `ys::V`): variables, parameters, results, fields, `list[int \| str]` elements, `and` / `or` yielding a union, `===` `!==` `==` `<` ..., `typeof`, `string()`, truthiness, printing. The checker has NO narrowing (`is int`) for scalars and refuses arithmetic that mixes the members it cannot type; native also refuses arithmetic on a union (a result that leaves 64 bits is stored with a per-place error text that was not probed) and a union with `None` or `bigint`. `ok_operators` is native. |
| 2 dict values that are lists | PARTLY. `dict[K, list[int]]`, `list[float]`, `list[bool]`, `list[str]`: native (value held as a shared cell). NOT: dicts in fields / lists / function results (a function result that is a dict stays refused; the folding rule was read, see below, but the result-sharing rules were not probed), `list \| None`, bigint fields / methods / lambdas (not started). `ok_collections` stays on the old backend (first blocker `set method union`, then a comprehension whose int expression can overflow). |
| 3 magic methods | `__traverse__` DONE for the shape `return self.<list field>` (for-in over the object: the VM walks that very list live); `__put__` DONE (plain `obj[i] = v`; a compound `obj[i] += v` falls back); `__clone__` NOT started (what a nested object's `__clone__` does inside `$` was not measured). |
| 4 static fields, general destructors | NOT started. `ok_classes_typed` stays on the old backend (first blocker: static field `obj.count`). |
| 5 speed | DONE for the two programs named, see below. |
| 6 hardening | DONE as a measurement, 10 converted programs kept; see below. |

## What the VM does (measured with probes before each construct)

### Unions of scalars
* A store of a bigint-sized value into an `int | str` place raises `Type mismatch for 't': expected int()|string(), got bigint()` (checker refuses `bigint` and `bool` into it statically). Because the wording depends on the place, native does not do arithmetic on a union.
* `typeof(x)` of a union value is the typeof of the member it holds; `x === y` is type-and-value; printing is the member's. All done by the VM's own value, so nothing is re-implemented.

### Dict values that are lists (probe `dl1`, `dl2`)
* Passing a dict to a function copies the dict shallowly: `d[k] = ...` and new keys in the callee are not seen by the caller, `d[k].append(x)` IS seen (the lists are shared).
* `let l: list[int] = d[k]`, `l = d[k]`, an argument `f(d[k])` and a result `ident(d[k])` copy the list; `[d[k]]` and `d[k2] = l` share it. Native: the value of `d[k]` is the place `*cell`; it is stored only from a fresh literal / comprehension (`d[k] = [1]`), a share is refused. `for x in d[k]` keeps the cell and walks it live. `get`, `values`, `items`, `$d`, comprehensions into such a dict and loops with two variables are refused.
* A missing key raises the same error as for other dicts.

### `__traverse__`, `__put__`
* `for x in obj` calls `__traverse__` once per loop and walks the returned list live (an `append` in the body is seen). `obj[i] = v` evaluates the object, the index, then the value, then calls `__put__(i, v)`; `obj[i] += v` calls `__at__` then `__put__`.

### `xs.pop(i)` on a list of strings
* Errors come from the VM's own `pop` (`pop index out of bounds`, `pop from empty list`); native calls it on the failing path only. The result is a copy, as for `pop()`.

### Constant folding of a dict-returning call (read in `src/compiler.cpp`, `tryExtractConstant`)
A `CALL` is folded at compile time when its callee is a top-level function already compiled (`knownGlobals`, not a placeholder) and EVERY argument is itself extractable: number / string / bool literal, list / tuple / vector of those, an operator expression of those, a `let const` variable with a known value, or a nested foldable call. The folded value is emitted as a constant, so a dict result comes back with its keys re-inserted. Zero arguments qualify. A method call never folds. NOT used in the emitter: function results of dict type are still refused; the rule is recorded here for the next stage.

## Speed (instructions in millions, `perf stat -e instructions:u`, one run; the table comes from `scripts/strict_bench.py --no-old --no-o0`)
Measured cause (`perf record` / `objdump`): the time of `object_tree` and `linked_list` is the reference counting, not the algorithm. Every call of a method did `auto _keep = shared_from_this()` (a `weak_ptr::lock`: a locked compare-and-swap loop that libstdc++ does even single-threaded, plus the release),
every `Tree | None` local was a `shared_ptr` copy (an atomic add and an atomic subtract behind a thread check), and the generated program ran its body on a second thread (a big stack), so libstdc++'s "single threaded" fast path was off.
Fixes: (1) the body now runs on a 1 GB stack of its own in the main thread through `makecontext` / `swapcontext` (no thread is created, `__libc_single_threaded` stays true; the old `pthread` path remains as a fallback);
(2) objects use `std::__shared_ptr<T, _S_single>` (alias `ys::sp`, libstdc++ only; `-DYS_ATOMIC_RC` or another standard library keep `std::shared_ptr`): list / string cells keep `std::shared_ptr` (changing them made `dict_str_count` 1.25% worse through allocator alignment noise, so they were left alone);
(3) `_keep` is dropped for a method whose name is only ever called on a receiver that something else holds for the call: a local variable that is never passed as `@name`, `self`, a super call (whole-program check `computeKeepOpt`; off when strict modules are imported, never for `__dunder__` methods).

| program | new before | new after | hand C++ | after / hand |
|---|---|---|---|---|
| object_tree | 219 | 142 | 58 | 2.45x |
| linked_list | 714 | 606 | 205 | 2.96x |

No other benchmark got worse by more than 0.0% (the full table is in the final report of the stage; method_calls 118 to 100, list_tuples 229 to 219, particles 52 to 48, string_list 292 to 272 got better as a side effect). `fib`, `prime_sieve`, `string_build` are above 3x (they were before; not targets).

## Hardening (`scratch11/harden2.py`, not kept in the repo)
207 dynamic programs (`example programs/*.ymm`, `tests/transpile/*.ymm`) converted with `scripts/to_strict.py`: ALL 207 fail the checker as converted (the converter invents no types: 131 `missing-return-type`, 28 `untyped-parameter`, 15 library without strict signatures ...).
With one more mechanical step (`-> None` on every function that returns no value): 14 pass the checker, 11 of those go native, 3 stay on the old backend (`isConst`, an `expression kind`, `is in` with a tuple), 193 fail the checker (92 missing return type, 39 untyped parameter, 15 library, 8 cannot infer `[]`, 8 untyped field, ...).
Of the first 40 programs in directory order none passes the checker. The 11 native ones, VM against native: 9 equal, 2 DIFFERENT, both fixed:
1. `let const k := "const"; k.pad_left(9)`: the VM raises `Cannot call mutating method 'pad_left' on const object` (most string methods work in place); native ran it. Now a string method on a `let const` name that is not a `false`-copy call falls back.
2. a reference parameter `@a: int` that overflows (`a++` on `9223372036854775807`): the VM words the error as for a locked variable (`Cannot change type of locked variable ...`); native said `Type mismatch for 'a'`. Now stores into a reference parameter use the locked wording.
Kept as tests: 10 programs `tests/strict/native/h11_*` (not 20: only 10 of the converted programs are native and equal; the const one falls back).

## Coverage
See the final report. First blockers of the programs still on the old backend: `ok_classes_typed` (static field `obj.count`), `ok_collections` (`set method union`, then a comprehension whose int expression can overflow). `ok_operators` and `stack_and_queue` (ported) are native now.

## What I did NOT do / verify
* Static fields (per-class lazy copies), general destructors, `__clone__`, `list | None`, dicts in fields / lists / results, bigint fields / methods / lambdas.
* A union of scalars with arithmetic, with `None`, or with `bigint`; `find` and other library results of type `int | str | None`.
* The numbers in "Results" below are in the final report; see it for the exact commands.
