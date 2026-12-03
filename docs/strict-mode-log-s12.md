# Strict mode, stage S12: log (breadth: a converter with types from the VM, hardening of what it makes; stage PARTLY done)

Branch `strict/s12`, base `6a424bb`. Files: `scripts/to_strict.py` (rewritten), `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`,
`scripts/transpile_check.py` (env `YMM_CHECK_CXXFLAGS`), tests `tests/strict/native/h12_*`. The old backend, `vm*.cpp`, `compiler.cpp` and the checker were not touched.

## 1. `scripts/to_strict.py`: types from a traced run of the VM

The old converter added no type. The new one runs the VM as an oracle:
1. A copy of the program is instrumented (text level, a small scanner that masks strings and comments): every parameter at function entry, every
   `return` expression, every `let x = e` and `let self.f = e` (`__tr(key, value)` returns the value and prints the type of what it saw: `int`, `list[int]`,
   `dict[str,list[float]]`, a class name ...), every plain assignment (`x = e`, `a.f = e`: needed for `None` first and a value later), every `append` / `add` / `d[k] = v`
   (element types of an empty `[]` or `{}`).
2. The copy runs on the VM with stdin from `/dev/null`. The observed types are merged per place: equal types, `T | None`, the nearest common base class, `int` with
   `bigint` is `bigint` (the checker converts int to bigint), the holes of `list[?]` are filled from the element observations.
3. Places that were never seen: a function with no `return value` is `-> None`; a function whose returns are all literals gets that type; a parameter gets the type of its
   default. An empty `[]` / `{}` that nothing was put into gets its element type from the VM itself: the converted line is run with `let x: list[T] = []` for a few candidate
   `T` and the first one whose output equals the original's wins (the VM's typed collections raise on a wrong element).
4. Function types: a parameter or result that held a function gets `function[(P) -> R]` from the lambdas / named functions passed or returned (call sites read in the source).
5. `let a, b = ...` becomes `let a, b := ...`; C-style `for let i = ...` becomes `:=`.
A converted program counts only if it passes the checker AND prints on the VM what the original prints (stdout without the timing line, exit status).

`--check DIR...` converts all programs of the folders, runs the checker, compares VM output, prints counts and the checker-error histogram (`TS_ROWS=1` per program, `TS_KEEPFAIL=dir`
keeps the failing conversions, `--keep dir` the good ones as `h12_<name>.ymm`).

### Metric over time (of 219 programs: all top-level programs of `example programs` and `tests/transpile` without a `#mode` line; the task said 207, the folders hold 219 today)
| step | pass checker | same output on the VM | note |
|---|---|---|---|
| start (old converter) | 1 | - | 131 missing return type, 28 untyped parameter |
| types from the traced run | 37 | 34 | |
| lambdas, statement boundaries on one line, VM-probed element types | 46 | 41 | |
| function types, assignment tracing, bare types | 49 | 44 | final |

The goal of 80 was NOT reached. What remains (first checker error of each failing program, final run): see the final report. Most are not mechanical: libraries without strict signatures
(Raylib, FileStream, Regex, Serial, OpenNN ... 21 programs), tests of dynamic behaviour (a name rebound to another type, a deliberate `ConstError`, `delete x`, access violations,
methods used as values, `omit`), functions that are polymorphic (`lookup(items, key)` with a list and a dict) or never return (recursion-limit probes) so that no single type exists.

## 2. Hardening: the 44 converted programs, native against the VM

26 of the 44 go native (`--strict-report`); 21 are kept as `tests/strict/native/h12_*` (the 5 others: duplicates by name, one `by nature` program that probes the VM stack depth,
and 2 whose fallback is the old backend, see "Bugs"). VM against native: 1 difference found and fixed:
* `count(*big)` with a list of more than 255 elements: the VM raises `TooManyArgumentsError: Too many arguments in a call with '*' / '**' (300; the limit is 255)`; native ran it. Now
  `ys::spread_check` raises the same error (`tail_spread_limit`).

### Refusals (`--strict-report`) of the 18 converted programs that stay on the old backend (one reason each unless a count is given)
| programs | reason |
|---|---|
| 4 | `__destruct__` outside the one matched shape (construction not a top-level `let` of main / several constructions) |
| 2 | return / break / continue inside `try` with `finally` |
| 1 each | for over several collections; magic method `__copy__`; string method on a const variable; call in a top-level initialiser; statement kind (nested function); dict loop variable put in a list; reference expression (`@x` as a value); variable type `dict[str, dict[str, str]]`; `isConst`; expression kind (`xs[i]++`); `is in` with a tuple |

## 3. The three programs

| program | state |
|---|---|
| `ok_variadic_use` | DONE, native. A string or list returned from a list (`return xs[0]`) is shared with that list by the VM; it is only visible if the caller keeps the result (variable, list element, receiver of a method, `and` / `or` operand ...). The emitter now refuses only when some call of that name is such a place (whole-program check `computeRisky`; with imports always). `xs.to_list()` of a variadic parameter is allowed. Test `h12_variadic_use`. |
| `ok_collections` | PARTLY. Set methods `union intersection difference symmetric_difference issubset issuperset isdisjoint is_subset is_superset is_disjoint to_list is_empty copy` are native (the VM's own loops and order; `to_list` sorts, as `methods_ext_misc.cpp` does). Test `h12_set_methods`. The next blocker is `[n * n for n in xs]` assigned with `:=`: if it overflows the VM keeps a BigInt in an untyped list (with `: list[int]` it raises a TypeError after building the list); native cannot hold it. |
| `ok_classes_typed` | NOT started (static fields). Rules measured on the VM (probes `p3`, `p4`, kept below) so the next stage can emit them. |

### Static fields (`let obj.f = v` in a class body): what the VM does
* `obj` inside a method is the class of the run-time object (a `Rect` for `Rect()` even inside `Shape`'s constructor).
* A read `obj.f` / `C.f` / `inst.f` goes up the class chain to the first class that holds its own copy, at the time of the read (no snapshot): after `Shape()` (count 1), `Rect.count` is 1; after `a.bump()` (+10 on Shape) `Rect.count` is 11.
* A write (also `+=`) through `obj` creates / updates the copy of the run-time class only: `Sq()` (Sq inherits Rect inherits Shape, Rect without a copy) reads 11 up the chain and stores 12 in `Sq`; Shape and Rect stay 11.
* `let const obj.SIDES` is read the same way and cannot be written.
So per class and field: an optional own slot; a read walks up; a write sets the own slot (virtual `sget_f` / `sset_f` keyed by the run-time class would do).

### `for a, b in xs, ys do:` (several collections)
The VM walks by index and tests the lengths of all collections at EVERY step (a body that appends to one of them changes the count of iterations: `for a, b in xs, xs` with an append in the body runs on), loop variables are the current elements. Not emitted.

## 4. The two fallback paths of S11
RESULTS BELOW (filled in by the final runs).

## Bugs found
* Old backend (not touched): a `#mode=strict` file on the old backend where an `@` reference expression is passed as a value: `let ref: list[int] = @original` with `swap_values(@x, @y)` (`example programs/references_and_copies.ymm` converted) fails to compile its C++ (`invalid initialization of non-const reference ... from an rvalue of type 'Value'`).
* Old backend: `tests/transpile/last_field_ref_block.ymm` converted (typed `let r: int = 0` then `r = @b.v`) raises on the old backend `TypeError: Cannot change type of locked variable: it holds int(), got reference()`; the VM keeps `r` as a reference and prints `d 1` at the end.
* Not a bug, a surprise (measured, `scratch` probe `set_ops`): on two set variables the VM gives `a | b` = `a`, `a & b` = `b`, `a ^ b` = `false` (they act on the truthiness of the operands, as `or` / `and` / xor); `a + b` is the union and `a - b` the difference. `a.union(b)` etc. are the real set algebra. The emitter already did the same (S9/S10 tests); nothing changed.

## What I did NOT do / verify
See the final report.
