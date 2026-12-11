# Strict mode, stage S18: the owner's narrowing design (log)

Branch `strict/s18`, base `2c53a6e`. Language-wide (VM, old backend) and strict (checker, new native backend, lint).
Touched: `src/compiler.cpp`, `src/parser.cpp`, `src/stdlib/builtins.cpp`, `include/ylang/ast.hpp`, `parser.hpp`, `type_test.hpp` (new), `src/linter.cpp`, `src/explain*.cpp`,
`src/strict_narrow.cpp` (new), `src/strict_walk.hpp` (new), `src/strict_types.cpp`, `strict_expr.cpp`, `strict_check.cpp`, `strict_internal.hpp`, `src/transpiler/strict_emit.cpp`, `src/transpiler/expressions.cpp`,
`include/ylang/strict_rt.hpp`, `strict_types.hpp`, `transpiler_runtime.hpp` (2 lines), `scripts/strict_fuzz.py` (`--s18`), tests, 3 benchmarks. Not touched: `report.md`, `src/vm*.cpp`, `src/objects.cpp`.

## Verdict per part
| part | verdict |
|---|---|
| 1. `x is int` type tests in both modes | DONE. `is` / `is not` followed by a bare `int float str string bool bigint list dict set tuple vector range` is a type test in the compiler (rewritten to a call of the hidden native `__istype(x, "int")`; `!int` for `is not`), whatever the name means in scope (a user variable `list` changes nothing). `x is None` and `x is Class` (MRO walk) are unchanged, no dunder. `int` matches an int and a BigInt (as `typeof` says "integer"), `bigint` only a BigInt. The old backend emits the same test (`ylang_tt::valueIsType`, `include/ylang/type_test.hpp`). `x is int()` (a call) keeps its old meaning (equality with the value `int()`). |
| 2. `typeof(v) === "integer"` narrows in strict | DONE (`integer float boolean string list dictionary set tuple vector range None`; a user `typeof` is not touched). |
| 3. `as n`, `as const n`, `as @n`, `as @const n`, `as $n` | DONE in both modes, in `if`, `elif`, `while`. The parser desugars the binding into the first statement of the block (`let n = v` / `let const n = v` / `let n = @v` / `let const n = @v` / `let n = $v`, marked `LetStmt::asNarrow`); so the VM gives a copy, a const copy, a reference, a const reference, a deep copy exactly as `let` does. The source must be a name, a field or an element at a name / number / string (no calls); the test must be `v is T`, `typeof(v) === "..."`, `v !== None` or `v is not None`. |
| 4. zero overhead natively | DONE for unions of scalars, optionals and (new) unions of classes. `as n` of a scalar is `long long n = std::get<long long>(v);`, `as @n` is `long long &n = std::get<long long>(v);`, `as @const n` is `const long long &n`, the test is one `std::holds_alternative`; an `as s` of a string or an object handle that is not written, in a block where its source is not assigned, is a `const &` (no copy). Measured: the as-form and the plain-narrowing form of the same loop run the same instructions (162 Mi both). A test that the checker already decided (the `elif v is str` after `v is int` took the other member) is `true`. Not elided: copies of collections (no union member is a collection natively). |
| 5. safety | DONE. See the rules below. |
| 6. unions of classes as `std::variant` | PARTLY. DONE: two or more user classes, none a parent / child of another, with or without None (`ys::sp<C_A>` alternatives, None = `std::monostate`), as variables, parameters, results; stores of an object or of a `C | None`, widening, narrowing by `is Class` (`is Class as c`, `as @c`, plain narrowing to one class or to `C | None`), `is None`, `typeof`. NOT done (refused natively with a reason): members related by inheritance, `is` against a class related to a member, printing / truthiness / `==` / `===` of such a union, `as $c`, a field of such a type, lists / dicts of them, library calls with them. |
| 7. never-changed lint (W0044) | DONE. On by default in both modes. |

## Rules (part 5)
* **Plain narrowing** (`if v is int:` without `as`, also `typeof` tests and `=== None` / `is None`, every branch including the negative one and the rest of a block after `if v is None: return`): applied as before, but when the function is done every name that was narrowed must be a local that has no `@v` taken anywhere in the function (explicit `@v`, `r := @v`, an argument bound to an `@` parameter, `for @x in v`), and not a global or an `@` parameter. Otherwise error `S0035 unsafe-narrowing` at the test, with help "bind the checked value with `as`". The error is raised when the narrowing is applied, not when the narrowed name is used (a narrowed name that the block never reads is refused too).
* **`as n`, `as const n`, `as $n`**: n has the narrowed type; `v` is not narrowed and may change freely.
* **`as @n`, `as @const n`**: refused (`S0036 narrow-alias`) when the source is not a plain local (a field, an element, a global, an `@` parameter), when the same name already has an `as @` in scope, or when the function takes another `@v` of it anywhere (a later `r := @v` too). While the reference is in scope, in the block: assigning `v` a value that is not assignable to the narrowed type, a multiple assignment or `delete` of `v`, `@v` anywhere except as an argument, an argument `v` / `@v` bound to an `@` parameter whose type is not assignable to the narrowed type (or a call the checker cannot see into) are refused.
* The VM stays as it was: `is` has no dunder; a reference into a variable whose alternative changes is the VM's business there (the checker is what makes narrowing safe).

## Lint W0044 `never-changed`
A local, global, parameter, loop variable or `as` binding that is read and never written (no `x = ..`, `x[i] = ..`, `x.f = ..`, `x++`, `delete x`, no `@x`, no method that is not on the probed read-only list, `swap(x, ..)`), and whose value does not flow to code that could write it (argument of a call to user code, value of a `let` / assignment / `return` / `throw`, element of a list / dict / set / tuple, a lambda). The flow rule is needed because a const name makes the VM refuse writes to the *object*: probed, `let const c = Counter()  bump(c)` raises ConstError inside `bump`. The read-only method list was probed on const receivers (the string methods `upper lower strip replace title ... reverse` and list `sort reverse append pop ...` all change their receiver in y--). Fixes (`ymm fix`): `let const x`, `const x` in the parameter list, `for const v` / `for @const v` (single loop variable), `as const n` / `as @const n`. No fix for `x := v` (the `let` is not in the source) or for a multiple `let`. Not reported: names starting with `_`, `let r = @x`, `as $n`, `@` and `$` parameters, variadic parameters, never-read variables (W0001 covers them), `let` without a value.
Code W0044 (`ymm explain W0044`); two new strict codes S0035, S0036.
**Corpus**: 1,461 of the 3,743 book programs get it (2,924 warnings in all) and 46 of the 125 example programs (fixed in this branch, see below).
Validation of the rule: `ymm fix` was applied to a random 1,000 programs of the corpus and the program run again: no ConstError, and no output change that comes from a const (the differences came from the other fixes of `ymm fix`, e.g. `==` to `===`). One real difference was found, not caused by the lint: **`let const z = 0.0  println(z * -1)` prints `0.0`, `let z` prints `-0.0`** (a constant name makes the compiler fold the product; the VM folding loses the sign of zero). A VM finding for the folding work, not changed here.

## Programs and tests whose output changed
* Corpus (VM output): **`ch07/w03.ymm`** (`x is int, x is string, x is float, "s" is string, [1] is list, [1] is not list`: the VM printed `false false false false false false true`, now `true false false false true true false`; the second value, `x is int()`, is a call and keeps its old meaning). A search for `is <type name>` over the book examples, the example programs, `strict_examples/`, `tests/` found no other program that uses it (the owner expected three: not found; `ch07/w01` uses `x is int()` calls, which keep their meaning, and `ch02/ambig` has the words in strings).
* `tests/strict/native/none_nn1..5` moved to `tests/strict/bad_s18_none_nn1..5`: each narrows `x` with `if x is not None:` and then calls `clear(@x)`; the new rule refuses them (they tested that a narrowed name cleared through `@x` raises at run time).
* The 46 `example programs/*.ymm` and 31 `tests/strict/ok_*`, `ported/*` programs were changed by `ymm fix` (`const` added) because the example check and the strict suite want an empty stderr / an unchanged output; their expected files are unchanged. `tests/run.sh` (fix test) and `tests/strict/run.sh` (fix test) expect the const forms now. Expected files of `tests/*.ymm` (115 files) were regenerated; the only removed lines are the "N warnings" counts and two "could not compile ... (1 error)" summaries. The expected files of `tests/strict/native` and `tests/transpile` (which compare without warnings) were left alone.
* Found and fixed on the way: the old backend failed to compile a `const` parameter with a collection type (`__y_check_param(Value &)` got a `const Value &`): overload added in `transpiler_runtime.hpp` (2 lines; the other branch edits that file). Applying the lint's fix to `example programs/functions_overloads_typed.ymm` exposed it.

## Checks (final binary)
Start values in brackets. Run by `scripts/checks_for_change.sh origin/feature-transpiler` (all checks) on the final commit, machine load average 8-30 (shared):
| check | result |
|---|---|
| `tests/run.sh` [242 passed] | **244 passed, 0 failed** (+2 new tests). The first run inside the script said 243 / 1: three native-timeouts of the embedded native check under load; run alone: 244 / 0 |
| `tests/transpile/run.sh` [176 + 11] | **178 + 11** (+2 new: `s18_is_type`, `s18_as_binding`, both through the old backend) |
| `tests/strict/run.sh` [159] | **178 passed, 0 failed** (+9 `bad_s18_*`, +5 moved `bad_s18_none_nn*`, +4 `refused/s18_*`, `ok_s18_narrow`) |
| `tests/strict/native/run.sh` | all programs pass, each asserted `strict-native: yes` (3 new: `s18_union_as`, `s18_narrow_forms`, `s18_class_union`; 5 `none_nn*` moved out) |
| `strict_examples_check.py -j 4 --all` [`ALL 3870 2226 1493 1016 124 20 484`] | `ALL 3870 2226 1493 1016 124 20 484`, 0 verification failures (no strict program became refused by the new safety rules) |
| `strict_native_all.py -j 4` | all pass except the 2 programs whose VM output is not deterministic (`ch01/p7/b78`) |
| corpus (`transpile_check.py`, `build/corpus.json`) [`{'pass': 3749, 'vm_skip': 88, 'module': 30, 'runtime_diff': 4, 'by_nature': 5}`] | `{'vm_skip': 88, 'pass': 3743, 'module': 30, 'runtime_diff': 4, 'by_nature': 5}`: the same 4 differences (`ch02/nested_scope`, `ch08/nested_scope`, `ch05/ex/d5`, `ch08/nodefault`), none added; the corpus holds 3,870 programs in my runs (3,876 at the start; the 6 missing are in the `pass` class, none failed). An earlier run found `cpp_error` for `functions_overloads_typed` (the const-parameter bug above, fixed) and `runtime_diff` for `ch14/perf3` (it prints timings) |

## Fuzz (VM against native, seed 4242, 130 asked, `--ymm` drops what the checker or the native backend refuses)
| mode | kept | differences |
|---|---:|---:|
| plain | 122 | 0 |
| `--classes` | 130 | 0 |
| `--errors` | 130 | 0 |
| `--dicts` | 130 | 0 |
| `--tuples` | 130 | 0 |
| `--s8` | 130 | 0 |
| `--s9` | 128 | 0 |
| `--s10` | 130 | 0 |
| `--s11` | 128 | 0 |
| `--s12` | 130 | 0 |
| `--s13` | 130 | 0 |
| `--s15` | 71 | 0 |
| `--s16` | 130 | 0 |
| `--s17` | 121 | 0 |
| **`--s18`** | 130 | 0 |
| total | **1,870** | **0** differences, 0 crashes, 0 C++ errors |
`--s18` (class `GW`): unions of 2-3 scalars with and without None, `is T`, `is string`, `typeof`, `=== None` / `is None` tests in if / elif chains with plain, copy, const, `@` and `@const` forms, a `while ... as k`, plain narrowing of a stable local, a union of two classes with `is A as a` / `as @b` / `is not None as keep`. It found two bugs on its first runs: the checker's `elif x is None` after the other members were narrowed away (the emitter had no tag test for a narrowed-to-None name) and `as @n` after an earlier test (the reference was bound to the narrowed temporary instead of the variable). A second run, seed 7, 300 programs: 300 pass.

## Benchmarks (instructions:u, new backend, `strict_bench.py --runs 1 --no-vm --no-old --no-o0`)
| program | instructions | note |
|---|---:|---|
| narrow_as_copy (`if v is int as n` / `elif v is str as s`, 4M iterations x 2 calls) | 162 Mi | the same loop written with plain narrowing (`if v is int: return v % 7`): 162 Mi; the hand-written C++ with the same tests: 121 Mi (the difference is the checked arithmetic, not the narrowing) |
| narrow_ref (`as @r` written through, `as @const k`) | 159 Mi | |
| narrow_class_union (`Ring | Box`, `is Ring as c`) | 288 Mi | |
| union_pass / union_list / union_dict / errors (unchanged programs) | 188 / 318 / 1,210 / 4,421 Mi | S17: 188 / 318 / 1,210 / 4,423 |

## Not verified or not done
* The bench against a clean build of the base for every program was not repeated (only the five unions programs, as above, equal to S17's numbers).
* `as` bindings on fields / elements in the native backend: copies of a field are supported (`as n` of `self.f` is not exercised natively), references refused. Class unions as fields, in lists and dicts, printed or compared: refused natively.
* A narrowed name is refused when it is *narrowed* with `@x` taken, even if the narrowed type is never used (the owner asked for the error on the test).
* The lint works without types, so a name passed to a user function never gets the warning even when the callee only reads it (fewer warnings, never a wrong one found in the 1,000 programs). Methods of user classes named like a read-only built-in count as writes.
* The VS Code grammar and the book were not updated for `as`.
* The two parts of the corpus summary that are not mine: `runtime_diff` also lists `ch14/perf3` (timing text, differs by run).

## Commits
`git log 2c53a6e..strict/s18`.
