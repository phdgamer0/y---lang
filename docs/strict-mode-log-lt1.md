# Strict mode, long-tail batch 1 (LT1)

Branch `strict/lt1` from `0045b4a` (`feature-transpiler`). Task: take the small refusal reasons of the strict native backend, each one only where the native output can match the VM exactly.
Every shape was probed on the VM first (probe programs are not kept); the tests under `tests/strict/native/lt1_*` compare native with the VM.

Native count: 1,869 -> 1,933 of 2,299 strict examples (+64). `strict_examples_check.py --all` row: `ALL 3870 2299 1933 1039 41 20 471`, 0 verification failures.

## What is native now (programs gained per reason)

| reason at the base | gained | what was done |
|---|---:|---|
| swap of this argument | 5 | `swap(a, b)` with an argument that is not `@`: the VM's `TypeError: swap requires references. use swap(@a, @b)`, when both arguments are variables or literals (no effect can come first) |
| for over several collections of this type | 5 | a range (`0..n`, `range(n)`, `a...b..s`) among the collections of `for i, x in range(n), xs`: counted (`ys::range_count`), never built; bounds checked as a range loop does |
| parameter type KeyError | 5 | built-in error types (not Warnings) are kind `ER` (a `ys::Error`) as parameters, fields and variables; `.message .code .line .col` and printing work on any such value; fields compare by type, message, code and position (probed) |
| variable type IndexError | 3 | same (`let e : IndexError = IndexError("m")`; a hand-made error has line 0 until it is thrown, `throw e` sets the position of the throw, a caught one keeps its own) |
| throw of a value | 3 | `ValueError("m", 42)` as a value and in `throw`; `throw saved` of an error variable |
| value returned from a None function | 4 | `return None` / `return println(..)` in a None function (the call is evaluated, the function ends); a constructor ignores a literal it returns |
| built-in function repr | 4 | `repr` of an int, float, bool, str or flat list, through the VM's own function |
| default value that is not a constant | 4 | a default that reads earlier parameters or globals (`b: int = a + 1`, `x: int = base * 2`): the expression is rebuilt over the call's own arguments / the global name; only pure trees of ints, floats, bools, strs |
| return/break/continue inside a finally block | 4 | the jump is emitted inside the `catch (...)` handler and the normal path: a C++ `return` in a handler swallows the error, as the VM's does |
| a const variable passed with @ | 3 | a copy of the callee (`_c<mask>`) whose parameter is a `const T &` marked const reference: reads work, a write raises `ConstError: Cannot assign to const reference` where it runs |
| throw of a Warning that no catch takes | 3 | `throw w` of an instance of a user Warning class: `ys::warn_obj` (a handler of an active try takes it, else it is shown and the next statement runs) |
| a name declared twice in one scope | 7 | a plain scalar local declared again in its scope (a parameter, another `let`) is a new variable; the new type may differ, the initialiser reads the old one |
| ** with a run-time exponent | 2 | `int ** int` whose exponent is not a literal: the checker types it `int | float`; the VM's operator through `ys::nbin(POW)` (negative exponent gives a float, overflow a BigInt) |
| resize / reserve | 2 | `resize` of a typed list of scalars (own checks in the VM's order, `ys::list_resize`) or of a string (the VM's method through `mcall`) when no `catch` of the program can take the DeprecationWarning; the warning goes to stderr as the VM prints it |
| for-initialiser | 2 | `for a = 1, b = 2 if ...` (assignments to existing variables) |
| name 'Point' / name 'Math' | 4 | a class (or the Math module) as a value in `typeof(...)` (`"class"`) and a user class in `println` (`<class 'Point'>`) |
| compound assignment on an object without __plus_eq__ | 2 | `b += k` is `b = b.__plus__(k)` for a local variable of the class when the result is the same class |
| exit with a status of this type | 1 | an int expression that cannot leave 64 bits |
| `is` on this type | 1 | a value that is not an object is never `is` an instance of a user class |

Total 64 (two programs moved reason: `b19b_resize_catch` keeps its refusal with a new text, `prec4` now stops at `ok &= false`, a compound `&=` on a bool).

## Still refused, and why (from the task's list)

* **expression kind (8)**: `vector` literals (`<x, y>`), out of scope (`vector[int]`).
* **parameter type `<error>` (7)**: overloads with `int()` / `object()` / `string()` as parameter types (`ovl*`): the checker's type is an error type, dispatch by run-time type is not modelled.
* **field of type `<error>` (2)**: `proj/stage2.ymm`, a module whose field is typed from an import the emitter does not know.
* **`is` on this type (6 left)**: `a is b` of lists (sharing identity), `x is int()` (compares with `0`), identity of reference variables.
* **tuple variable types containing lists (about 12)**: a tuple element that is a list is shared, not copied (`$t` deep copies); needs a shared cell in `std::tuple`: not started.
* **tuple literal `()` (3)**: an empty tuple has no C++ kind (`kindOf` refuses `tuple[]`); not started.
* **resize with a catch of Warning (1), reserve (3)**: `reserve` depends on the VM's vector capacity, which a native list does not have; the catch case needs the VM's warning to be caught as an exception from `mcall`.
* **name declared by the file and a module (4+2+...)**: module globals share one C++ scope with the file's; renaming is needed.
* **list sort on list of lists / strings (4)**: the VM keeps the element objects (identity); not touched.
* **assignment to an unknown name (4)**: `greet = shout` rebinds a function: not modelled.
* **++/-- as a value (4)**: `c++` on objects with `__increment__`; the result depends on the method returning self or a new object.
* **`$` parameter holding objects (4)**: needs `__clone__` hooks per call.
* **static field PI and the 12 other `let X` class fields (13)**: the class-level `let X` (no `obj.` prefix) has instance-shadowing rules (`a.shared = 50` makes an instance attribute, `Counted.count` is a slot per subclass) that are not modelled.
* **spread argument (3)**, **magic `__ref__` (3) / `__inspect__` (3) / `__delete__` (2)**, **loop over the lists of a dict (3)**, **for over this type (3)** (a range held in a variable), **const list copied (3)**, **switch on this type (2)**, **slice assignment (2)**, **operator on a dict (2)** (`===` of sets / dicts), **exit status type (1 left)** (lambda parameter, bound unknown), **`__clone__` not returning own class (2)**, **`$` copy of a dict of lists (2)**: not started in this batch (each needs its own VM probing).
* Out of scope and untouched: `input`, library-call typing, fixed-width types, `__copy__`, `__destruct__` shapes, `vector[int]`, reference-lifetime cases.

## Decisions (agent)

* Only `ER` for built-in non-Warning error types. A Warning held in a variable stays refused.
* `feq` of two `Error`s (a field of an object compared with `===`) compares type, message, code, line and column: probed on the VM (same message at another line is different; two hand-made errors with the same message and code are equal).
* A finally block that holds a jump but no call, with a call in the try part, stays refused (VM quirk below).
* The `resize` warning is the VM's own line on stderr (`DeprecationWarning: ...`, colour on a terminal), written by `ys::warn_plain` and by the VM through `mcall` for strings.
* `scripts/transpile_check.py` `expected_view` now drops the plain `DeprecationWarning:` / `RuntimeWarning:` lines: the check reads stdout and stderr of a native program one after the other, so a stderr line in the middle of the VM's output could not match. The warning text was compared by hand against the VM.

## VM bugs / quirks met (not fixed)

* A call that the VM folds at compile time can lose the output of the function: `define function d() -> str: { try: { println("t") throw KeyError, "x" } finally do: { return "d" } }` called as `println(d())` prints only `d` (the `println("t")` is missing); with a `println` in the finally block it is not folded and the output is complete. Seen with `b()` / `d()` of a no-argument function whose finally block holds only a `return` of a constant. The native backend refuses that shape when the try part has a call.
* `Warning`s from `resize` are printed by `printWarning` as a plain `DeprecationWarning: ...` line, the Warning of `throw Warning` goes through the diagnostic renderer (`warning[E0063 ...]`): two formats for one kind of event.
* `exit(2 ** 70 + n)`: the checker refuses (`no signature of 'exit' takes (bigint)`), so the native `.v` of an overflow-free expression is the only case reached.

## Tests

native (new): `lt1_redecl`, `lt1_resize`, `lt1_finally_jump`, `lt1_default_expr`, `lt1_swap_noref`, `lt1_multi_range`, `lt1_class_value`, `lt1_const_ref_arg`, `lt1_pow_dyn`, `lt1_is_class`, `lt1_error_value`, `lt1_error_field`, `lt1_repr`, `lt1_for_assign_init`, `lt1_exit_expr`, `lt1_compound_binary`, `lt1_warning_obj`, `lt1_return_none`, `lt1_moved_h15_ref_param_const` (moved from `refused/`). `refused/h15_resize_warning.reason` has the new text.

## Checks

Release build of the final tree, `-j 4`, one heavy check at a time. `scripts/checks_for_change.sh 0045b4a` chose the strict suites, the native-all run and the quick fuzz (no VM, checker or old-transpiler file changed; `include/ylang/ast.hpp` was first touched and put back so the VM corpus is not needed).

| check | result |
|---|---|
| `tests/strict/run.sh` | 193 passed, 0 failed (two refused-programs moved to native: `h15_ref_param_const`, `s16_warning_class`; `h15_resize_warning` has a new reason text) |
| `tests/strict/native/run.sh` | all programs pass (18 new `lt1_*` tests + 2 moved) |
| `strict_manifest_native.py -j 4` | 66 rows changed, 64 became native, 0 problems |
| `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1933 1039 41 20 471`, 3870 rows checked, 0 verification failures |
| `strict_native_all.py -j 4` | all native programs equal the VM except `ch14/depth3` (its output has a run-dependent number) and 2 programs whose VM output is not deterministic |
| quick fuzz, plain / classes / errors / dicts / tuples / `--s24` / `--s25`, 60 each, seed 4242 | 420 pass, 0 differences. No fuzz mode was added: the generators do not produce the LT1 shapes, the `lt1_*` tests are the coverage |
| ASan + UBSan (`scripts/strict_sanitize.py`, leaks off) on `tests/strict/native` | clean 639 |
| C++ of `tests/transpile/bench/strict/*.ymm` (39), base build `0045b4a` against this build | 0 files differ: `strict_bench.py` not needed |
| `tests/run.sh`, `tests/transpile/run.sh`, corpus | not run: nothing in the VM, compiler or old transpiler changed |

## Not verified

* The `DeprecationWarning` stderr line of `resize` is not compared by the check scripts (stdout only); compared by hand.
* `feq` of error fields beyond the probed cases (message, code, line).
* A module (imported file) with a `catch Warning` is scanned (the scan covers the whole program), but the resize check is by name over all catches.
