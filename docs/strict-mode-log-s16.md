# Strict mode, stage S16: more native programs (log)

Branch `strict/s16`, base `cb483b3`. Start: 1,347 native of 2,214 strict (of 3,870 rows). End: **1,485 native of 2,222 strict**.
Files touched: `src/transpiler/strict_emit.cpp`, `src/strict_rt.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_sigs.cpp`, `scripts/to_strict.py`, `scripts/strict_fuzz.py` (`--s16`),
tests `tests/strict/native/s16_*`, `tests/strict/refused/s16_*`, `strict_examples/` (manifest, 8 new strict programs, `checker_findings/f7`).
Not touched: `src/vm*.cpp`, `src/compiler.cpp`, `src/objects.cpp`, `objects.hpp`, `vm.hpp`, `transpiler_runtime.hpp`, the old transpiler, `report.md`.
Principle as before: the VM is the specification; a shape that cannot be made equal is refused (the old backend takes it), never emitted wrong.

## Verdict per item
| item | verdict |
|---|---|
| 1. reference expressions | PARTLY: `let r = @x` of a local variable (+ `let r := @x`, aliases of aliases), `let r = @l[i]` of a local `list[int|float|bool]`, `return @local` (OwnershipError at run time). About 90 of the 270 programs became native. NOT done: references that can die (the VM's NoType rule), `return @param`, `@l[i]` of lists of lists / strings / dicts / tuples / fields / globals, rebinding `r = @y`, references of const variables, tuples and lists of references. |
| 2. main with parameters, input, range, reference loops, exit + destructors | PARTLY: `main(args: list[T])` (27 of the 53; the VM passes the empty list of script arguments). `list(range(a, b, c))` (a few programs). NOT done: `main(*args: str)` (the VM passes the script path: not reproducible natively), `input` (see below), `range` as a value or variable type, the other reference-loop shapes, `exit` in a file with destructors. |
| 3. comprehension overflow gives `list[bigint]`; `__construct__` / `__destruct__` return rules; `let a, b = pair` | NOT DONE for the comprehension (it needs the value-range analysis of the emitter inside the checker, and a changed result type ripples through every consumer; 7 programs). The other three rulings: the checker already accepts them (probed: `__construct__` without `->`, with `-> object`, with `-> C`; `__destruct__` with and without `-> None`; `let a, b = pair`). Converter: `let a, b = pair` is no longer rewritten to `:=` (the VM refuses `:=` for one value), see item 6. |
| 4. signatures | DONE (checker only): `range.reverse() -> range`, `list.sort(bool, bool)` and `(bool, bool, function[(T, T) -> bool])`, `str.chars(int)` / `(int, int)`, `seq.sorted()` / `(bool)` for tuples (and lists), `num.base(int) -> str`. Each probed on the VM. The native backend refuses these methods (it did before), so they add strict programs, not native ones. `strict_sigcheck.py` was not rerun. |
| 5. narrower const / destructor refusals | NOT DONE: the programs behind them are 3 + 3 + 1; the by-name rules protect a propagation of const-ness (arguments, copies) that a per-variable flag would not see. Not worth the risk for 7 programs. |
| 6. converter F1 | DONE: `scripts/to_strict.py` no longer types a result `bigint` when the original has `===` anywhere (the function stays untyped, the program stays `failed`/dynamic). Also done: `let a, b = pair` stays as it is. Rerun on the `failed` rows: failed 502 -> 492, strict 2,214 -> 2,222 (3 of the 8 are native). |
Extra (not in the task list, found by count): `swap(@a, @b)` natively (+7), `throw Warning` decided at run time (+11).

## What was done, with the rules
* **Aliases `let r [: T] = @x`** (`aliasLet`): r is a C++ reference to the local x (`T &v_r = v_x`). Accepted when x is a plain local (a `let` or a by-value / reference parameter, not a loop variable, not global, not boxed / dyn / bigint / union, no range bound) of the same kind and type, no `let const` of either name in the file, neither name declared more than once in the function (the VM's `x := 2` redeclaration keeps the old x for r), and r is never rebound (`r = @y`, found by a scan of the function). Reasons for the refusals are in `--strict-report`.
* **Element references `let r = @l[i]`** (`elemAlias`): r is `T &v_r = ys::at(v_l, i, ...)`. The VM's reference dies when the list shrinks (reads NoType) or is replaced, so natively the list `l` may only appear as `l[...]`, as an argument of `println` / `print` / `length`, or as the receiver of a method that is not in place; the function may not assign, delete, pass `l`, contain a lambda, or call any user function / method (a list that came in by sharing could change under it). A failed int store words its error as the VM does: typed `let r: int = ...` says `Type mismatch for 'r'`, `let r := ...` says `Cannot change type of locked variable via reference: it holds int(), got bigint()` (new sink `S_LOCKREF`; also used for a plain `=` to a reference parameter, which the VM words the same way; `+=` / `++` on a reference parameter keep the old locked-variable wording, probed in `h11_r6_typed_int_refs`).
* **`return @x`** of a local variable or by-value parameter raises the VM's `OwnershipError: Cannot return a reference to a local variable` at the return (catchable; `OwnershipError` added to the catchable built-in names). `return @param` of a reference parameter, `return @global`, `return @l[i]` are refused (see finding f7).
* **`main(args: list[T])`**: called with an empty list. A program started with script arguments would see them on the VM and not natively (not probed).
* **`list(range(a[, b[, c]]))`**: `ys::range_list(..., call=true)` (own text `range() step must not be zero`).
* **`swap(@a, @b)`**: two plain scalar / string / list variables or two elements of a local `list[int|float|bool]` (std::swap; the index error comes from the first bad index like the VM); const names, boxed, dyn, bound-carrying variables refused.
* **`throw Warning, "m"`** (built-in warning types with the `throw T, msg` form): every `try` of a file that throws Warnings registers its catch names for the duration of its body (`ys::TryReg`); the throw checks all active registrations like the VM's `warningCaught` and either raises or shows the warning on stderr (`renderDiagnostic`, same text as the VM) and goes on. User warning classes and `throw Warning("m")` keep the S15 rule (native only when the own try body catches them).

## Native count (start 1,347 of 2,214)
Measured with `strict_manifest_native.py` at these points (not after each item: items 1, 2 and the range call were built together):
| point | native | strict |
|---|---:|---:|
| start | 1,347 | 2,214 |
| after reference aliases, element references, `return @local`, `main(args)`, `list(range)` (items 1 and 2; on their own subsets: 86 of 269 reference programs, 27 of 53 main programs, a few range programs) | 1,464 | 2,214 |
| + `swap` (+7 on its 17-program subset) and run-time Warnings (+11 on its 14-program subset); converter rerun (+8 strict, +3 native) | **1,485** | **2,222** |

## Results
* `bash tests/strict/run.sh build/release/ymm`: **153 passed, 0 failed** (start 144; +10 refused `s16_*`, -1 obsolete `refused/h15_warning_throw` (now native), `bad_no_signature` changed to the tuple method `reversed`, which still has no signature).
* `bash tests/strict/native/run.sh build/release/ymm`: all pass, 558 programs (8 new `s16_*`: `ref_alias`, `ref_call`, `return_ref`, `ref_overflow`, `swap`, `range_list`, `main_args`, `warning`), each asserted `strict-native: yes`.
* `scripts/strict_examples_check.py -j 4 --all`: **3870 rows checked, 0 verification failures**. ALL row:
```
set         total   strict   native  dynamic-by-purpose  library     skip   failed
ALL          3870     2222     1485                1012      124       20      492
```
* `scripts/strict_native_all.py build/strict_native_all -j 4` (native against the VM over every native row): 1,485 native rows = 10 modules + 1,475 programs: **1,470 pass**, 1 cpp_error (`ch01/p5/l3`, compiler timeout, as in S14 / S15), 1 runtime_diff (`ch14/depth3`, prints the VM's recursion depth, by nature, as in S15), 2 vm_skip (`ch01/p7/b78`, VM output not deterministic), 1 by_nature; 0 native crashes.
* Fuzz, VM against native, seed 4242, 130 asked (`--ymm` drops refused programs): plain 122, `--classes` 130, `--errors` 130, `--dicts` 130, `--tuples` 130, `--s8` 130, `--s9` 128, `--s10` 130, `--s11` 128, `--s12` 130, `--s13` 130, `--s15` 71 (the Warning generator now keeps more programs), `--s16` 130 = **1,619 programs, 0 differences, 0 crashes**. The new `--s16` mode (class `GZ` in `scripts/strict_fuzz.py`: aliases with overflow, element references of lists with negative / out-of-range indices, `return @local`, swap, `list(range)`, `main(args)`, Warnings through callers and try blocks) found one bug on its first run (4 of 130): an element reference declared `let e: int = @l[i]` worded an int overflow as the list does; the VM says `Type mismatch for 'e'` (fixed, test `s16_ref_overflow`). Seeds 7 and 8 of `--s16` (100 programs each): 0 differences.
* `scripts/strict_bench.py --runs 1 --no-vm --no-old --no-o0`, before = a clean build of `cb483b3` (own source copy, own library), after = this branch: 28 programs, **0 worse than 1%**; `errors` 4425.18 -> 4415.58 Mi (-0.22%), `bigint_fact` 162.04 -> 162.05, `string_build` 56.92 -> 56.92, all others within +0.01%.
* Not rerun, because the VM, compiler, shared runtime and old transpiler were not touched: the 3.8k transpile corpus and `tests/run.sh`. `scripts/checks_for_change.sh cb483b3 --dry-run` lists exactly the four strict checks above (checker=1, native=1, strict-tests=1; vm=0, old-transpiler=0).

## Findings of the VM (not changed)
* f7 (`strict_examples/checker_findings/f7_return_ref_of_local_element.ymm`): `return @x` of a local raises OwnershipError, `return @l[1]` of a LOCAL list returns the element silently, `return @g` of a global gives a reference the caller writes through. Three rules for one construct.
* `main(*args: str)` receives `(path,)`, the script path; `main(args: list[str])` receives `[]`; `main(args: str)` is a TypeError at the call.
* Errors of a failed int store through a reference differ by operation and by kind of reference: `r = big` on a reference parameter or on `let r := @x` says `...locked variable via reference: it holds int(), got bigint()`; `+=` / `++` on a reference parameter says `Cannot change type of locked variable (an int() stays an int(); ...)`; the same `+=` on `let r := @x` says `via reference` again; typed `let r: int = @x` always says `Type mismatch for 'r'`.
* `let x := input()` at end of input holds None (prints `None`, `typeof` None) although the checker types it `str` (known since S15, F6).
* `l.sort(true, false, lambda)`: the lambda is a "comes before" test `(a, b) -> bool`; a one-parameter key lambda is a TooManyArgumentsError. `range.reverse()` returns the range unchanged (as noted in S15). `str.chars(a, b)` and `n.base(k)` take negative / fractional arguments with their own rules (not modelled: native refuses the methods).

## NOT verified or not done
* The VM's rule for references that die (read NoType, writes dropped) is only matched by refusing every shape where it could matter (about 85 of the remaining reference programs). Nothing was changed in that rule.
* `input` (33 programs): native cannot represent the VM's None at end of input in a variable typed `str`; refused.
* `range` as a value, the `1..4` / `1...5` printing and comparison, vector literals, `__clone__` / `__copy__` hooks (20 programs), the other reference-loop shapes (about 60), destructor shapes (about 30): not started.
* The comprehension ruling (`list[bigint]` for an inferred result that can overflow) is not implemented.
* `main(args: list[T])`: only probed without script arguments.
* Alias analysis is per function and by name; an alias of a variable that a lambda captures by value was not probed (a lambda anywhere in the function refuses element references, not plain aliases).
* The new signatures were not run through `strict_sigcheck.py`.
* Warnings: a user class that inherits `Warning` and `throw Warning("m")` are still refused unless caught by the own try body; library warnings other than `resize` / `reserve` were not audited (as in S15).
* Disk: scratch (`build/s16/*`, `build/strict_native_all`) deleted after use except small files; nothing under `build/` committed.

## Commits (branch `strict/s16`)
See `git log cb483b3..strict/s16`.
