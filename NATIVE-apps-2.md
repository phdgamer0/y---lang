# Native refusals 2: ledger, calc, bourse

Branch `apps/native-refusals-2` (from f9cecdc7). Each feature: one commit, one test in `tests/strict/native`.

## Apps

| app | strict-native | note |
|---|---|---|
| ledger | yes | all 42 cases equal to the VM |
| calc | yes | all 7 cases equal |
| bourse | yes | all 7 cases equal |

## Features (commit, test, cause)

| feature | test | where |
|---|---|---|
| bigint in classes (fields, ctor, methods, operator methods) as `ys::Num` | bigint_class_members | analysis.cpp prepFn, program.cpp emitClass, expr.cpp GET, stmt.cpp assign |
| variadic params of class type, `to_list()` of a variadic, spread into methods | variadic_objects_method_spread | internal.hpp variadicList, calls.cpp bindCall/methodCall |
| a callee that only reads strings is not an in-place change of its caller's strings | str_twin_call_args | analysis.cpp directWrites |
| comprehension over `enumerate(list of objects)` | comp_enumerate_objects | stmt.cpp forEachBody |
| a returned string element is not shared observably (unless some `f(x).upper()` exists: `strCallMut`) | return_shared_str | stmt.cpp return, program.cpp twinable |
| const mark on a slice | const_slice_marks | analysis.cpp ctagCont |
| dict of dicts of objects | dict_of_dict_objects | types.cpp dictCell |
| `reduce` / `fold` on a list of objects | list_fold_objects | calls.cpp, strict_rt_methods.hpp l_fold_o |
| static field = dict of capture-free lambdas (init in a function: a statement expression cannot sit at namespace scope) | static_dict_lambdas | analysis.cpp lamDict, program.cpp ssi_ |
| `+ - * / // % **`, unary minus, `int()`, `float()` on `int \| bigint \| float` (through the VM's own `ys::binop`); a bigint stored in such a union stays a bigint | union_int_bigint_float_arith | expr.cpp binary, calls.cpp, let.cpp conv |
| `let r := @obj.f` of an object field; closure `<<@r>>` holds the object and the field slot | ref_object_field | let.cpp fieldAlias, calls.cpp lambdaExpr |

Stays refused (checked with `--strict-report`): reference to a field of a program with destructors; reference to a weak/maybe-missing field; assignment to a static dict/list field as a whole; capture of `@r` in a native task body.

Object-field reference semantics probed on the VM first (rebinding the field: r follows the slot; `r = X` stores into the field; `x = Ex()` leaves r on the old object): the test covers all.

## Findings (not mine, not fixed)

- VM/native difference that predates this work: `rest[1].upper()` on an element added by `list.append("lit")` does nothing on the VM, but upper-cases natively. `xs[1].upper()` on literal-list elements works in both. Owner question: which is right? Recommendation: the native one (an in-place string method should change the element).
- Incident: I ran a bare `git stash -q` once by mistake. I restored it at once with `git stash apply <sha>` and dropped that exact entry; nothing was lost, the stash list is empty again.

## Checks

Whole `tests/strict/native/run.sh`: all pass. `rule_table.py -j 3`: 2837 cells, 0 new failures. `strict_sanitize.py` on the 11 new tests: clean. `clang++ -fsyntax-only` on emitter sources and generated calc/bourse/ledger C++: clean. `apps/run.sh` on ledger calc bourse cavern chess glimmer twenty48 snake topview sudoku sweeper wordle: all equal. `app_bench.py bourse`: native 0.34 s vs hand 0.85 s (0.40x time; instructions 3.61x, from native 2890 Mi vs 801 Mi: not looked into); VM bourse #3 9.54 s, native 0.12 s.
