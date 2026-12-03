# Strict mode, stage S15: correctness of the native backend (log)

Branch `strict/s15`, base `1e65fad`. Files touched: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, the checker (`src/strict_types.cpp`, `strict_expr.cpp`, `strict_calls.cpp`, `strict_sigs.cpp`, `strict_internal.hpp`),
`scripts/strict_fuzz.py` (`--s15`), `scripts/strict_examples_run.py` (`--status`), new `scripts/strict_manifest_native.py` and `scripts/strict_native_all.py`, tests `tests/strict/native/h15_*`, `tests/strict/refused/`, `tests/strict/*h15*`,
`strict_examples/`. Not touched: `src/vm*.cpp`, `src/compiler.cpp`, `src/transpiler/` other than `strict_emit.cpp`, `report.md`.
Principle used throughout: the VM is the specification; a shape that could not be made equal is refused (`--strict-report` names the reason, the old backend takes it), never emitted wrong.

## Verdict per item
| item | verdict |
|---|---|
| 1. the 24 groups of `native_diffs/` | DONE: 25 minimal programs: 10 fixed natively, 15 refused, 0 left (table below). Rerun of native against VM over all native manifest programs: see "Results". |
| 2. why the fuzzers missed them; `--s15` | DONE: `scripts/strict_fuzz.py --s15` (reference loops, throw of Warnings / values, const and plain `@` arguments, `$` of aliased and nested lists, shadowing initialisers, evaluation order, error texts, destructor errors). |
| 3. checker findings | F1: VM bug, not changed (below). F2, F3, F5, F6: DONE. F4: VM, untouched. Signatures: PARTLY (list below). |
| 4. breadth | PARTLY: `exit`, throw of a built-in error value (`throw ValueError("m")`), reference loop over a local list of scalars. NOT done: reference expressions (`let r := @x`), `main` with parameters, `input`, `range` as a value or a variable type. |
| 5. converter on the `failed` programs | DONE: 531 failed -> 502 (+29 strict). |

## The 25 programs of native_diffs (24 groups)
| group | programs | result | cause / what was done |
|---|---|---|---|
| n01 `for k, @v in d` | 7 | refused | every reference loop that is not "one local list of int / float / bool the body never mentions" is refused (test `refused/h15_dict_ref_loop`) |
| n02 `let factor: int = factor * 2` | 1 | fixed | a name that hides an outer one gets its own C++ name (`v_factor_s7`); the initialiser reads the outer variable (`h15_shadow_init`) |
| n03 private member of an Enum class | 1 | refused | enum with a private / protected member (the VM hides it from `names()`/`count()` and refuses access) |
| n04 override with another default | 1 | refused | a method call that uses a default when another class has a method of that name with another default |
| n05 `println(c.tick().n, c.tick().n)` | 1 | fixed | println keeps a scalar argument by value (`auto`, not `auto&&`); strings stay shared (the VM prints a string a later argument changed in place: `fuzz_regress`) (`h15_eval_order`) |
| n06 `inherits` a class written later | 1 | refused | the VM refuses it; native refuses the file |
| n07 protected constructor from outside | 1 | refused | a private / protected constructor called from outside the class (or a subclass for protected) |
| n08 `throw Warning` | 12 | refused unless caught | the VM shows a Warning and goes on, unless a `catch` waits. Native: a Warning (or a class inheriting it) may only be thrown inside the body of a try of the same function with a matching catch; else refused. In a file that throws Warnings a rethrow of a caught error is refused unless an enclosing try catches `Error`. |
| n09 error inside `__destruct__` (crash) | 2 | fixed | the destructor call is wrapped: the error is shown as the VM's Warning (`__destruct__ of C failed: ...`) and execution goes on; a destructor that can fail (division, modulo, index) in a file with a `catch` of Error / Warning is refused (`h15_dtor_error`) |
| n10 range with a bigint bound | 4 | fixed | `OverflowError` (was `ValueError`) for a bound beyond 2**53 in `range_check` and `range_list` (`h15_range_bigint`). The error position of an uncaught one is the `for` (VM: the range): stderr only |
| n11 `bump(@k)` on `let const` | 3 | refused | a const name passed with `@`. **The old backend also gets it wrong** (prints 3, the VM raises ConstError): VM / old backend bug list below |
| n12 recursive `__display__` (crash) | 1 | fixed | nested conversions to text are counted like `instanceText` (limit 100): the VM's RecursionError (`h15_display_recursion`) |
| n13 `$n` of a self-referencing object (crash) | 1 | fixed | the crash was `===` (deep compare of a cycle), not the copy: `oeq` now keeps the pair being compared like the VM's `EqGuard` (`h15_copy_cycle`) |
| n14 `$y` of `[x, x]` | 2 | fixed | `ys::deep` carries a memo of the cells met: the copy holds ONE new list twice (`h15_copy_sharing`) |
| n15 `$c` of a list of lists of lists | 1 | fixed | the shared_ptr overload of `deep` did not see the vector overload (declared later): shallow at depth 3. Forward declaration + the memo (`h15_copy_nested`) |
| n16 `d["k"].upper()` | 1 | refused | a string method on a dict value |
| n17 plain call to an `@` parameter of a method | 2 | refused | with a plain argument the VM copies a scalar / string and shares a list / dict by in-place changes but not by assignment (measured). Native: refused, except a container argument when the method never assigns the parameter, and a reference parameter handed on |
| n18 `pairs.flatten()` | 1 | refused | flatten changes the receiver in place AND its type (the checker's `list[list[int]]` is then wrong) |
| n19 `typeof(@s)` | 1 | refused | an `@` argument at a call is accepted natively only for an `@` parameter of the callee (also a `$` argument to an `@` parameter) |
| n20 `println(e)` of an error without text | 2 | fixed | an empty message prints the type alone (user error classes, built-in ones) (`h15_error_display_empty`) |
| n21 locked int overflow message | 1 | fixed | `let i: int := v` is typed AND locked: a failed store says "Cannot change type of locked variable..." (`h15_locked_overflow`) |
| n22 `l.resize(1)` Warning | 1 | refused | `resize` and `reserve` raise Warnings in the VM |
| n23 function value before its `define` | 1 | refused | a top-level `let` that uses a function defined later in the file |
| n24 `import Sqrt from Math` + `define function Sqrt` | 1 | refused | a library name defined by the file |
| n25 `let d = l` of a const list, `d[0].append(2)` | 1 | refused | a const list / dict of lists, strings or objects copied (assignment, argument, result, element of a list literal) |
Tests: native ones `tests/strict/native/h15_*` (12 files with the exit / throw and reference-loop tests, each asserted native); refused ones `tests/strict/refused/h15_*.ymm` with the reason in `.reason` (checked by `tests/strict/run.sh`).

## Checker findings (item 3)
| finding | result |
|---|---|
| F1 `-> bigint` returning a small int: `g(15) === 15` false | **The VM is the wrong side** (a function result typed `bigint` keeps a BigInt that is not `===` to the equal int, while `let b: bigint = 5` is normalised; same output without the pragma, native equals the VM). Not changed; minimal program `strict_examples/checker_findings/f1_bigint_return_identity.ymm`. A converted untyped program that gets `-> bigint` can change meaning (the converter should not type a result `bigint` when the original compares it with `===`: not done). |
| F2 `keep.append(@inner)` on `list[int]` | DONE: S0017 type-mismatch (`bad_h15_ref_append`) for the methods of list / set / dict |
| F3 `let rs: list[int] = [@a]` | DONE: S0017 when a list type is expected; a list literal without expected type (`for @v in [@l[0]] do`) is still accepted (the VM accepts it; found by the manifest rerun: `ch05/p5/b44`) (`bad_h15_ref_in_list`) |
| F4 typed parameter at an `@` argument | VM behaviour, untouched. Native: an `@` argument to a parameter that is not an `@` parameter is refused (also stops `typeof(@s)`, n19) |
| F5 dead code after `return` gives S0025 | DONE: a body leaves when ANY statement of it always leaves (return / throw / exit / if-else that all leave; `while true` and `try` only as the last statement). Test inline in `tests/strict/run.sh` (a warning on stderr makes it unfit for the `ok_` test, whose .ymc run prints no warnings) |
| F6 `input("p> ", x)` refused by arity | DONE: `input(any, bool) -> bool`, `(any, int) -> int`, `(any, float) -> float`, `(any, any) -> str` (the VM converts by the TYPE of the second argument). NOTE: `input()` at end of input returns None in the VM, the signature says `str`: a program that reads stdin to EOF gets the VM's TypeError at the `let` (the checker cannot see it). `ok_h15_sigs` |
| signatures | added: `seq.scan(f, init)`, `dict.sorted_by_value(bool)`, `str.truncate(int, str)`, `str.ascii()`, `num.to_string(int)`, `Math.Abs(bigint)`. NOT added (not probed far enough): `range.reverse` (the VM returns the range unchanged?), `list.sort` with 3 arguments, `str.chars(1)`, `tuple.sorted`, `int.base`, `list.get(i, default)` (a row exists; the failing programs need a look). |
| new, found by the manifest rerun | `float.clamp(lo, hi)` with int bounds returns the int bound in the VM (`3`), the checker says `float`: native refuses (`float_formatting` of set A). The checker row `num.clamp(self, self) -> self` is unsound for a float receiver with int bounds; not changed. |

## Breadth (item 4)
Done: `exit(n)` (output flushed, no finally block runs, status 0..255 else the VM's ValueError text; `_exit`; a file with a `__destruct__` stays refused), `throw ValueError("m")` of a built-in error with 0 or 1 string argument (error position = the throw, probed), `for @v in xs` over ONE local list of int / float / bool that the body never mentions and the function never reassigns or passes by `@` (the variable is a C++ reference to the element; an int store that grows into a BigInt says the list's TypeError: `Cannot put bigint() into list()[int()]`).
NOT done: reference expressions (270 programs: `let r: int = @x`, `@l[1]`, `return @x`, tuples of references), `main` with parameters (53), `input` (32; the VM returns None at end of input and converts by the type of a second argument), `range` as a value or a variable type (25), reference loops over dicts / sets / strings / lists the body mentions (46 + 13), `exit` in a file with destructors.
Native count of the strict programs: start 1,313 of 2,185; end **1,347 of 2,214** (measured once at the end, not after each item). New refusals of this stage cost programs (e.g. 15 `@` arguments to non-`@` parameters, 14 Warning throws, the `@` method-argument rule) and the converter rerun added 29 strict ones.

## Item 5: converter on the `failed` programs
`scripts/strict_examples_run.py --status failed -j 4`: 527 programs tried (the manifest said 531 failed; 4 are decided by `OVERRIDES.tsv`), **29 became strict**: failed 531 -> 502, strict 2,185 -> 2,214. 

## Results (final binary, built after the last code change `float.clamp ... println copies strings ...`)
* `bash tests/run.sh build/release/ymm`: **232 passed, 0 failed** (start 232).
* `bash tests/strict/run.sh build/release/ymm`: **144 passed, 0 failed** (start 125: +15 refused programs, +dead-code check, +2 `bad_h15_*`, +1 `ok_h15_sigs`).
* `bash tests/strict/native/run.sh build/release/ymm`: all pass (550 `.ymm` files, 12 of them `h15_*`), each asserted `strict-native: yes`.
* `scripts/strict_examples_check.py -j 4 --all`: **3870 rows checked, 0 verification failures**.
```
set         total   strict   native  dynamic-by-purpose  library     skip   failed
A              67       22       17                  12       17        0       16
ch01          519      306      214                 189        1        1       22
ch02          116       66       47                  35        0        0       15
ch03          190      129      111                  52        0        0        9
ch04          126       40       33                  64        0        0       22
ch05          770      491       93                 208        0        1       70
ch06          183       86       49                  25        5        0       67
ch07          448      332      273                  84        0        6       26
ch08          124       62       41                  27        0        0       35
ch09           99       40       14                  31        0        0       28
ch10          155       87       29                  22        3        1       42
ch11           54       39       36                  11        0        0        4
ch11p3        103       68       55                  21        0        0       14
ch11x          89       63       49                  15        0        0       11
ch12          241      114       93                  98        3        4       22
ch13          289       92       67                  42       89        2       64
ch14          126       68       51                  33        6        5       14
ch15          171      109       75                  41        0        0       21
ALL          3870     2214     1347                1010      124       20      502
```
* Native against the VM over every native manifest program (`scripts/strict_native_all.py`, -O0, from staged copies): 1,347 native rows = 10 modules (not counted) + **1,337 programs: 1,332 pass, 1 cpp_error, 2 vm_skip, 1 runtime_diff, 1 by_nature, 0 native crashes**. The 5 that are not "pass": `ch01/p5/l3` compiler timeout (same as S14, retried alone, same); `ch01/p7/b78` and one program of ch02 the VM does not print the same twice; `ch14/depth3` prints the VM's recursion depth (different by nature, listed with `ch14/depth4`, which the script's BY_NATURE list already knows); none is a wrong native program. S14: 1,248 pass, 48 differ, 4 crash.
* Fuzz, VM against native, every mode of `scripts/strict_fuzz.py`, seed 4242, 130 programs asked (`--ymm` drops what is refused): plain 122, `--classes` 130, `--errors` 130, `--dicts` 130, `--tuples` 130, `--s8` 130, `--s9` 128, `--s10` 130, `--s11` 128, `--s12` 130, `--s13` 130, `--s15` 65 = **1,483 programs, 0 differences, 0 crashes**. (`--s15` drops half of its programs on purpose: they use shapes that are now refused.) During the work: `--s15` seed 777 found 9 differences (`println(c.tick().s, c.tick().s)`: a string argument kept by reference showed the later `+=`), fixed; seeds 5 and 6 of `--s15`: 125 programs, 0 differences.
* `-O0` against `-O3` over `tests/strict/native` (`scripts/transpile_opt_check.sh`, JOBS=3): **550 same, 0 not**.
* `YS_LEAKS=1 scripts/strict_sanitize.py` over `tests/strict/native`: clean 548, 2 reports, both leaks of a reference cycle (`shared_ptr` cycle, the VM has a collector): `obj_mutual` (known) and the new `h15_copy_cycle` (`n.next = n`).
* Instruction table (`scripts/strict_bench.py --runs 1 --no-vm --no-old --no-o0`, before = a build of `1e65fad` with its own headers, after = this branch): 28 programs, **0 worse than 1%**: `errors` 4419.18 -> 4424.38 Mi (+0.12%), `string_list` 272.28 -> 273.00 (+0.27%), `bigint_fact` 166.00 -> 162.04 (-2.38%), all others within +0.01%.
  `bigint_fact` S13 question: it **reproduces and goes both ways**. A CLEAN rebuild of `1e65fad` (source from `git archive`, own build folder) gives 166.00 Mi again, the same as the base build I made at the start, and this branch gives 162.04 Mi with the same generated program. So the number belongs to the library binary (`libylang_core.so`: `BigIntObject::karatsubaMul`, code that no stage touched; the library of this branch contains different strict_rt / strict_emit code), is stable per build and not noise. WHY the same `objects.cpp` costs 4 Mi more or less instructions in one library than in the other was not found (code layout / alignment is the suspect; not proven).
* `ymm --emit-cpp` text and exit status of the non-strict `.ymm` files of `example programs` and `tests/transpile` against a build of `1e65fad`: **266 same, 0 different** (29 strict files skipped).

## Bugs of the VM / old backend met (not fixed)
* VM, F1: `define function f(x: int) -> bigint: { return x }` then `f(5) === 5` is false (`let b: bigint = 5` gives `b === 5` true).
* VM, `float.clamp`: `let pi: float = 3.14  println(pi.clamp(0, 3))` prints `3` (an int).
* VM, `flatten()`: `let p: list[list[int]] = [[1, 2], [3]]  let r: list[int] = p.flatten()` changes `p` itself to `[1, 2, 3]` (no `!` in the checker's row, and the receiver's type changes).
* VM, in-place string methods on a dict value: `d["k"].upper()` changes the stored string; the same on a list element behaves differently from a field (`obj.s.upper()`): no consistent rule, so native refuses all but the variable and list-element cases.
* VM, `@` arguments: a plain argument to an `@` parameter is a reference for a plain function call, a copy for a method call (a list or dict is shared by in-place changes but not by an assignment). Measured with `build/s15/p/a1.ymm` shapes; the owner should decide whether this is wanted.
* VM, `copy()` / `+` / slicing of a const list of lists do NOT mark the inner lists const, a plain assignment / argument / result does (n25).
* VM, `input()` returns None at end of input although the value is a string for every other use.
* VM, `throw Warning` is shown and execution goes on unless a `catch` waits; the check (`warningCaught`) looks at the handlers of all frames at run time, so a static emitter cannot tell.
* VM, `exit(n)` in a function with a live object that has `__destruct__`: the destructor runs, a `finally` block does not.
* VM, `range.reverse()` prints `[0..5)` (the range back unchanged?): one line probe, not followed up.
* Old backend, n11: `bump(@k)` with `let const k` prints the changed or unchanged value instead of the VM's ConstError (it printed 2; the VM raises `Cannot assign to const reference`).
* Old backend, errors in `__destruct__`, `resize` Warnings, `throw Warning`: the refused programs go to the old backend; for the refused groups other than n11 (n01 n03 n04 n06 n07 n08 n16 n17 n18 n19 n22 n23 n24 n25) the old backend printed what the VM prints (stdout and exit status; stderr only differs in detail lines); I did not compare it over all other refused programs.

## NOT verified or not done
* Items of breadth not reached: reference expressions (270 programs), `main` with parameters (53), `input` (32), `range` as a value (25), more reference-loop shapes. The count 1,347 comes from one run at the end; I did not measure it after each item.
* F1: the converter still types a result `bigint` where the original returned a small int and compared with `===`; the VM bug is not fixed (not allowed).
* Signatures `range.reverse`, `list.sort` with 3 arguments, `str.chars(1)`, `tuple.sorted`, `int.base` were not added.
* The refusals are conservative and by NAME in places (`let const` names of the whole file for the const-copy and const-`@` rules; the destructor "can fail" test looks for division, modulo and indexing only; a user function that fails inside a destructor through a call is not possible because the destructor may only call println / print). Programs that would have been right now go to the old backend (the manifest shows the loss: 15 `@` argument refusals, 14 Warning throws).
* Warning handling: `throw` of a Warning is native only when a `catch` of the same try body matches. A rethrow of a caught Warning in a file that throws Warnings is refused unless a try catches `Error`. Warnings raised by library methods other than `resize` / `reserve` (none found in `src/methods.cpp`) and by `vm.cpp` paths were not audited.
* `ys::oeq` now guards cycles only for objects (the VM's guard also covers lists and dicts holding themselves; a typed list cannot hold itself).
* The N-argument `println` change copies scalars and (mostly) strings; a list or object argument is still held by reference (the VM prints the shared object, so a later argument that changes it shows).
* `for @v in xs` writes through a reference into a vector; the 66 reference-loop programs were not individually compared apart from the manifest run (those that are native pass).
* The old backend was not compared over all refused programs, only over the groups of `native_diffs`.
* Disk: the root disk dropped to 7.7 GB free during the long runs; staged copies were deleted after each run. No build output was committed.
