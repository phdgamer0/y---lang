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

### Checker errors after the last conversion (219 programs, 170 fail the checker; `to_strict.py --check`)
```
  219  total
   49  pass checker
   44  same output on the VM
    0  converter crash
checker errors by kind (all errors, all failing files):
     285  S0004 untyped-parameter
     264  S0005 missing-return-type
     139  S0017 type-mismatch
      96  S0023 cannot-infer-type
      89  S0027 no-signature
      45  S0019 bad-call
      45  S0007 bare-collection-type
      32  S0020 no-such-member
      19  S0026 const-write
      19  S0022 operator-type
      16  S0028 overload-resolution
      15  S0031 unsupported-in-strict
      13  S0009 undeclared-field-assignment
      12  S0011 delete-variable
      12  S0024 possibly-none
      11  S0032 bad-subscript
       8  S0021 access-violation
       6  S0001 untyped-declaration
       2  S0033 not-callable
       2  S0006 notype-written
       2  S0010 method-assignment
       2  S0012 delete-field
       1  S0002 untyped-field
       1  S0013 cpp-compile
       1  S0025 missing-return-value
first error of each failing file:
      40  S0005 missing-return-type
      28  S0004 untyped-parameter
      24  S0027 no-signature
      21  S0017 type-mismatch
       7  S0019 bad-call
       7  (other: syntax or compile)
       5  S0032 bad-subscript
       5  S0026 const-write
       5  S0023 cannot-infer-type
       4  S0031 unsupported-in-strict
       3  S0011 delete-variable
       3  S0022 operator-type
       2  S0021 access-violation
       2  S0028 overload-resolution
       2  S0020 no-such-member
       2  S0007 bare-collection-type
       2  S0024 possibly-none
```
(The `S0018 unknown-name` count, 446 errors, is mostly the `cannot find the module` and library names of programs that import files and is left out of the first-error list when it is not the first error.)

## 2. Hardening: the 44 converted programs, native against the VM

26 of the 44 go native (`--strict-report`); 21 are kept as `tests/strict/native/h12_*` (the 5 others: 4 are the same program under the same name in the two folders, and `r9_depth_search_by_name`, which probes the VM's stack depth and prints a number that differs by nature). VM against native: 1 difference found and fixed:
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

## 4. The two fallback paths of S11 (all 504 programs of `tests/strict/native` + 6 modules, final binary)
* `YS_THREAD_MAIN=1` at run time (main on a thread instead of the `makecontext` stack): 504 pass, 0 differences (a first run had one native timeout, `fuzzerr_fe196`, on a loaded machine; alone and in a full re-run it passes).
* `-DYS_ATOMIC_RC` at compile time (`YMM_CHECK_CXXFLAGS=-DYS_ATOMIC_RC scripts/transpile_check.py ...`): FOUND A PROBLEM first. The library `libylang_core.so` is built without the macro, so its `ys::throw_obj(const sp<ErrObj> &, ...)` takes a `__shared_ptr<..., _S_single>` and a program built with the macro (`std::shared_ptr`) fails to link (48 undefined references, 24 programs: every program that throws an instance of an Error class). The macro has to be given to the library build too. The check script now compiles `src/strict_rt.cpp` again with the macro and links it before the library; with that, 504 pass, 0 differences. Nothing else in the program/library pair was exercised (the rest of the library is built without the macro: a mixed build, not a build of everything with it).

## Bugs found
* Old backend (not touched): a `#mode=strict` file on the old backend where an `@` reference expression is passed as a value: `let ref: list[int] = @original` with `swap_values(@x, @y)` (`example programs/references_and_copies.ymm` converted) fails to compile its C++ (`invalid initialization of non-const reference ... from an rvalue of type 'Value'`).
* Old backend: `tests/transpile/last_field_ref_block.ymm` converted (typed `let r: int = 0` then `r = @b.v`) raises on the old backend `TypeError: Cannot change type of locked variable: it holds int(), got reference()`; the VM keeps `r` as a reference and prints `d 1` at the end.
* Not a bug, a surprise (measured, `scratch` probe `set_ops`): on two set variables the VM gives `a | b` = `a`, `a & b` = `b`, `a ^ b` = `false` (they act on the truthiness of the operands, as `or` / `and` / xor); `a + b` is the union and `a - b` the difference. `a.union(b)` etc. are the real set algebra. The emitter already did the same (S9/S10 tests); nothing changed.

## What I did NOT do / verify
See the final report.

## Results (final binary: HEAD `strict native: set.copy() copies the hash table`; the last code change; everything below ran after it)
* `bash tests/run.sh build/release/ymm`: 231 passed, 0 failed (it runs `tests/strict/run.sh`, which runs `tests/strict/native/run.sh`). `bash tests/strict/run.sh`: 125 passed, 0 failed (the new programs are in `native/`, so the count is unchanged). `bash tests/strict/native/run.sh`: all programs pass, each asserted `strict-native: yes`: 510 `.ymm` files (S11: 487), 504 programs + 6 modules, new with an `.expected` file: 23 (`h12_*`: 21 converted programs, `h12_set_methods`, `h12_variadic_use`).
* Fuzz, seed 72, VM against native, all on the new backend (`scripts/strict_fuzz.py`, `--ymm` drops what is refused): plain 125, `--classes` 130, `--errors` 130, `--dicts` 130, `--tuples` 130, `--s8` 130, `--s9` 129, `--s10` 130, `--s11` 120, `--s12` (new: set methods) 130: 1,284 programs, 0 differences. Seed 71 before the last fix (`.copy()` order; the fuzz then printed only sorted lists after a copy): same modes, 1,277 programs, 0 differences. The fuzz generator of `--s12` was changed after seed 71 to print the copy itself (that is how the `.copy()` order bug was found: by `h12_set_methods`, not by the fuzz).
* `-O0` against `-O3` (`scripts/transpile_opt_check.sh`, 4 chunks): all 510 files of `tests/strict/native` in 132 + 132 + 122 + 124, 510 same, 0 different.
* Sanitizers (`YS_LEAKS=1 scripts/strict_sanitize.py`), all 510 files: clean 509, 1 report (`obj_mutual`, a reference cycle, by decision as in S10).
* `ymm --emit-cpp` of the 249 non-strict `.ymm` files of `example programs` and `tests/transpile` (subfolders included, `bench` included): exit status and C++ text identical to a build of `6a424bb` (`scratch/emitcmp.py`, 249 same, 0 different).
* Instruction table (`scripts/strict_bench.py --runs 1 --no-vm --no-old --no-o0`, before = a build of `6a424bb` with its own copy of the script and headers, after = this branch): 28 programs, 27 identical to the million, `errors` 4410 -> 4425 Mi (+0.34%); none worse than 1%. The `.expected` of the benchmarks were not compared by this script (it prints the output, `output same` shows None).
