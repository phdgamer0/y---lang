# Strict mode, stage S22

Branch `strict/s22` from `74afc8f`.

## Verdicts

| item | verdict | native count after |
|---|---|---|
| 1. range element type follows bounds and step | DONE: `range[int]` / `range[float]` in the checker; native takes `list / sum / min / max / .min() / .max()` of float ranges; `refused/s21_float_range_list` is now `native/s22_float_range_list` | 1,611 -> 1,614 (g01_range_syntax, g06_range_min_max, range_builder) |
| 2. FileStream natively | DONE for `Open`, `IsOpen`, `Write`, `Clear`, `Read`, `ReadLines`, `Close`, handles as parameters / results / locals, `typeof`, a file as the subject of `Regex`; PARTLY overall: `SafeOpen` (its `file | None` / `file | str` result) and `f.Write([list])` stay refused | 1,614 -> 1,625 (11 programs) |
| 3. destructor shapes | PARTLY: two new shapes (below), 5 programs; the others stay refused with the same reasons | 1,625 -> 1,630 |

Final manifest row: `ALL 3870 2299 1630 1039 41 20 471` (start `3870 2299 1611 1039 41 20 471`).

## 1. Range element type

`TK::Range` may now carry an element type: `tRangeOf(int | float)` has one argument; the plain `tRange()` (a declared `range` parameter or variable) has none. `a..b..s`, `a...b..s` and the built-in `range(...)`
give `range[float]` when any bound or step is a float, `range[int]` when all are int / bool / bigint, and the plain `range` when a bound is not known (a union). `strictIterElem`
of `range[T]` is `T`; of the plain `range` it is `int | float` (the checker no longer claims `int`). Any range is assignable to a plain `range`; a `range[int]` is not assignable to `range[float]`.
`range.min()` / `range.max()` now return `int | float` (the VM gives floats for a float range). `.step()` stays `int`: the VM truncates the step (`0.25` prints `0`).
Native (`rangeKnown` in the emitter): a range whose static type has an element type is accepted as an argument of `list / min / max / sum` and as the receiver of `.min() / .max() / .step()`;
the plain `range` of a declared parameter is still refused (`refused/s22_declared_range_list`). Float ranges as a `for` collection stay refused (`range loop variable type`, `ch07/p05`, `ch07/range_edges`; both were refused before for another reason).
`tests/strict/types_classes.types` changed by one line (`call range[int]`).

## 2. FileStream

The `file` handle is the VM's own `FileObject` held as a `ys::V` (kind `K::RG`, shared with range values): every method goes through `ys::call_method`, `Open` through the boxed library call, so the
texts (`Cannot find or open file: ...`, `Cannot perform operation on closed file`, the error classes and codes) and the stream behaviour are the VM's code. The checker now also accepts the annotation `file`
(`ValueType::FILE` -> the opaque class), which a parameter or result needs.
Lifetime: the VM closes the stream when the last reference goes (`~FileObject`); native releases the `V` at the C++ scope end. Every `Write` flushes and every `Read` seeks to the start,
so no other handle can observe the difference between the two release points; reading a closed file raises the same `FileClosedError` because it is the same object. Tested by a function that writes through a local handle and returns
(`scoped`), a second handle on the same file, `Write(..., true)`, `Clear`, closing twice, use after close, a missing file.
Refused: `SafeOpen` (result `file | None` / `file | str`: `refused/s22_safeopen_union`), `f.Write` of a list (`fs_truncate`).

## 3. Destructors (VM probes first)

Probe (`build/tmp/dt/p1.ymm`): objects in an `if` or loop body are destroyed in reverse order at the end of the block (`free 2, free 1`); the locals of a function frame in declaration order
(`free 40, free 41`); an uncaught error destroys forward (`ch01/p7/b06`). The C++ scope end is reverse in all cases.

* **Several objects (fail-free programs).** Every construction must be a `let` of a plain function (sites checked one by one: not recursive, receiver-only, name declared once), and the whole program must be unable to fail:
  no throw / try / return / while / switch, loops only over literal ranges, operators only `+ - * === !== < > <= >=`, calls only of `println print string length`, user functions and the class, method calls only of user methods.
  Then the only events are block ends (C++ order = VM order) and frame ends. A frame with two or more objects at its top level releases them forward by hand at its end (`fwdRelease`: `reset()` in declaration order);
  nested blocks and other frames keep the C++ scope end. Programs: `ch10/dtor2`, `ch14/life`, `ch01/p7/b74`.
* **`exit(<int literal>)` with one live object.** The exit must be a top-level statement of the function that holds the one object, after its `let`: the object is alive there, the VM runs its destructor before leaving, and native
  releases it just before `ys::exit_program` (`exitSite`). Programs: `ch01/p6/x1`, `ch01/p6/x2g`. An exit in a branch or in another function stays refused (`refused/s22_destructor_exit_in_branch`).
* Left refused, by count: constructions in lists / aliases / reassignment (about 10: `list[Res]`, `@l[0]`, `_a = Res("b")`, `delete l[1]`), reference cycles (GC timing, 3), programs that can fail with two objects
  (`b06`, uncaught: forward unwinding, 2), globals (`dtor4`), constructors / destructors with other calls or statements (6), `try / finally`, a derived class, two classes.

## Tests added

native: `s22_float_range`, `s22_float_range_list` (moved from refused), `s22_filestream`, `s22_destructors`, `s22_destructor_exit`.
refused: `s22_declared_range_list`, `s22_safeopen_union`, `s22_destructor_two_then_throw`, `s22_destructor_exit_in_branch`; `s19_library_import` now imports `Vector` (FileStream is native).
`scripts/strict_fuzz.py --s22` (class `GQ`: float / int ranges with list, sum, min, max, `is in`; FileStream sessions in a scratch folder with errors caught; destructor programs with objects in frames, blocks, loops and calls).

## Checks (release build of the final tree, `-j 4`, one heavy check at a time; `scripts/checks_for_change.sh origin/feature-transpiler`)

| check | result |
|---|---|
| `tests/strict/run.sh` | 186 passed, 0 failed (start 183: +3 refused tests net: -1 moved to native, +4 new) |
| `tests/strict/native/run.sh` | all programs pass (5 new tests) |
| `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1630 1039 41 20 471`, 3870 rows checked, 0 verification failures |
| `strict_manifest_native.py -j 4` | 39 rows changed (19 became native), 0 problems |
| `strict_native_all.py -j 4` | only the 2 programs whose VM output is not deterministic |
| corpus | not triggered (no VM, compiler or old-transpiler file changed) |
| `checks_for_change.sh` fuzz (plain, classes, errors, dicts, tuples, 60 each) | all pass |

### Fuzz, VM against native, seed 4242, 130 asked, `strict_fuzz.py <mode> --ymm`, then `transpile_check.py --strict`

| mode | kept | differences |
|---|---|---|
| plain | 122 | 0 |
| classes / errors / dicts / tuples | 130 each | 0 |
| s8 | 130 | 0 |
| s9 | 128 | 0 |
| s10 | 130 | 0 |
| s11 | 128 | 0 |
| s12 / s13 | 130 each | 0 |
| s15 | 71 | 0 |
| s16 | 130 | 0 |
| s17 | 121 | 0 |
| s18 / s19 | 130 each | 0 |
| s20 | 129 | 0 |
| s21 | 130 | 0 |
| **s22** | 129 | 0 |

### Benchmarks

`scripts/strict_bench.py` was NOT run. This stage changed the checker and the emitter only (no `strict_rt.hpp` / `strict_rt.cpp` change), so I emitted the C++ of all 58 benchmark programs
(`tests/transpile/bench/strict/*.ymm` and `tests/transpile/bench/*.ymm`) with a build of the base `74afc8f` and with the final tree: 58 programs, 0 differ byte for byte. An identical C++ file is an identical binary, so no
benchmark moved; no timing was taken.

## VM bugs met

None. Checker hole fixed (item 1). Note for the next stage: `range.step()` of a float range returns an int in the VM (`0.25` -> `0`), typed `int` here as before.

## Not verified

* The destructor shapes were compared with the VM on the five newly native book programs, the three new tests and the `--s22` fuzz (about 85 destructor programs of 1-4 functions); not tried: objects with fields of other classes, methods that print and call other methods
  (the fail-free rule admits user method calls, the fuzz only calls `show()`), several classes (still refused), deep recursion among functions without objects.
* The fail-free rule is a syntactic list (no division, index, library call, throw, return, while, switch, try); it was not checked against the VM on a program that fails from a cause the list misses (for example an out-of-memory or a stack overflow).
* FileStream: files opened for reading by a native handle that is never closed (left to the destructor at exit), a path outside the scratch folder, binary data, very large files, a directory as the path, permissions errors on `Write`. The `Os.MkDir / Make / RmDir` helpers in the fuzz are the boxed library calls.
* The handle's lifetime was compared only through observable file contents (writes flush); a program that depends on the OS-level close time (a lock, a second process) was not tried.
* `range[float]` with a `bigint` bound, `range` stored in a list or dict, a float range passed to a function expecting `range[int]` (checker accepts any range for a plain `range` parameter; native refuses its elements).
* `strict_bench.py` timing (see above); ASan / UBSan.

## Commits

`git log 74afc8f..strict/s22`.

