# Applications on the strict native backend

Branch `apps/native-refusals` (from 4151252e). Measured with `ymm --emit-cpp --strict-report src/main.ymm -o /dev/null` inside each
`apps/<name>`; times from `apps/run.sh <app>` (VM against native, the biggest case). The libraries of the machine (`~/.yenv`, read only)
were used through `YENV_HOME`, because the worktree has no `build/yenv-home`.

| app | strict native now | VM | native | remaining reason |
|---|---|---|---|---|
| sudoku, sweeper, wordle | yes (unchanged, outputs equal) | | | |
| cavern | yes | 0.01 s | 0.00 s | |
| chess | yes | 5.20 s (case 3) | 0.05 s | |
| glimmer | yes | 17.2 s (case 2) | 0.24 s | |
| twenty48 | yes | 0.54 s | 0.02 s | |
| snake | yes | 0.03 s | 0.00 s | |
| topview | yes | 0.04 s | 0.01 s | |
| ledger | no | | | `bigint in a method signature` (decimal.ymm 7:7): a class whose constructor and methods take and return `bigint` (the strict emitter has bigint only in plain functions) |
| logmill | no | | | `parameter type Channel[tuple[int, list[str]]]` (mill.ymm 37:1): a channel whose item is a tuple that holds a list |
| ydb | no | | | `parameter type list[tuple[Expr, Expr]]` (expr.ymm / engine.ymm 150:7): a list of tuples of objects as a parameter |
| calc | no | | | `static field of this type or without a type` (main.ymm 73:7): a class-level `let UNARY: dict[str, function[(float) -> float]]` with lambdas; static fields are literals of scalar kind or flat lists only |
| bourse | no | | | `reference of this type` (main.ymm 23:10): `let bank := @self.bank`, a reference to an object field (fieldAlias takes scalar and list fields only). `get_or_insert` of the refusal that started it is done |
| tarn | no | | | `field of type dict[str, Obj \| int \| float \| bool \| str \| None]` (machine.ymm 195:43): a dict whose values are a union with objects. The `is Cell` (Cell inherits Obj) and `list.last()` obstacles are done |

Every "no" still builds with the older backend (`ymm -t` prints a note with the reason, file, line and column; the file name was wrong when
the refusal was in a module, fixed).

## What was changed (one commit each, newest last)

1. `--strict-report` names the file of a refusal (`at 102:39 (file scene.ymm)`); `tests/strict/run.sh` strips it.
2. Loops over objects out of const containers (cavern, ledger, logmill, topview, ydb were refused by it): `tameBody` / `loopCarries` in
   strict_emit_analysis.cpp accept a loop that only reads through its variable (strings, calls that only read, inner loops, methods that only
   read `self`), and `enumerate`, dict values, several collections and method results carry the const mark (`ys::ctag`). A constructor field
   taken from a const source keeps the mark (before: native ran on where the VM raised ConstError; found with cavern). The checker gives each
   variable of a loop over several collections its own const-ness (`for x, y in ys, xs` marked `x` const).
   Tests: `const_loop_shapes`, `const_ctor_field_obj`.
3. A call of an imported function is analysed as a call of a function of the file; hooks (`__x__`) count as run by a call only when it can
   reach an object of a related class (chess). Tests: `fstring_hook_numeric_call`, `imported_fn_index_order` (+ `mod_index_helper`).
4. In a program with `spawn`, a function with no loop, no blocking call and no unknown call cannot hand over to another task, so it does not
   count as writing everything (glimmer's scene reader); `super()` in a constructor of an error class is not an unknown call. Test `spawn_tick_call_effects`.
   The danger case (the f-string whose later part runs a hook that changes the string in place) stays refused: a test in the native folder cannot hold it.
5. twenty48: a conditional of lists put in a list; a default value that calls a function with only its own work and literal arguments
   (`onlyOwnWork`); a `tuple | None` name narrowed to the tuple; a program with a name like `spawn_tile` got task ticks without the task header
   (compile error): the word `spawn` is matched as a word, and the header is included whenever ticks are emitted. Test `list_ternary_default_call`.
6. snake: `let a, b = list` of numbers, bools or strings (count checked at run time, the VM's message); `set.remove` of a missing tuple did not
   compile (`skey_str` of a tuple). Tests `unpack_list_values`, `set_tuple_remove_missing`.
7. bourse: `get_or_insert` on a dict of objects. Test `dict_get_or_insert_obj`.
8. tarn: `v is C` when the union holds a base or a derived class of C; `first()` / `last()` / `is_empty()` on a list of a union (`is_empty`
   did not compile on a list of a union with objects). Test `is_subclass_of_union_member`.
9. topview: `sorted_by` / `sort_by` on a list of objects with a tuple of ints, floats, strings as key. The VM orders such keys element by element
   (probed: `(-cpu, pid)` breaks ties by pid), as `std::tuple` does. Test `sorted_by_tuple_key_objects`.

## Checks

* `python3 scripts/rule_table.py -j 5` after each group: 2,837 cells, strict native 2568/2568, new failures 0 (last run before commit 9 and
  the `-t` note; those two touch only `sorted_by` with a tuple key and a message).
* Subsets of tests/strict/native by name (const, loop, alias, f-string, hook, spawn, task, union, tuple, list, set, unpack, ...): all pass;
  `cyc_list_cycle` differs by nature (no cycle collector in native, listed in scripts/transpile_check.py; it fails with the main checkout's binary too).
* `python3 scripts/strict_sanitize.py` on every new test: clean.
* `apps/run.sh` for sudoku sweeper wordle cavern chess (all equal) and glimmer twenty48 snake topview (all equal, every case: stdout, stderr, exit status).
* Instruction counts of generated code (`strict_bench.py --no-vm --no-old --no-o0`) for object_tree, linked_list, method_calls, particles,
  collatz: identical with the main checkout's binary and this one.

## Not checked

* The whole suites (disk: do not), clang / MSVC compile of the new C++ (only `clang++ -fsyntax-only` of strict_rt.hpp), `apps/run.sh` with
  WORKERS > 1, the Windows and macOS builds.
* A test where `onlyOwnWork` is wrong (a default that calls a function with output): it is refused by the structural check, no test for each case.

## For the owner

* cavern case 1 ends in a ConstError on the VM since the 27 Dec const ruling (`self.here.things.pop(i)` on an object out of a const list); native now
  does the same. The app code was not changed. Does the app need `@`/non-const there?
* `zip(xs, ys)` as a function over const containers is still refused ("const list copied"); the multi-collection form `for a, b in xs, ys` is native.
* The reason texts for ledger, logmill, ydb, calc, bourse, tarn are each a feature (bigint in classes, tuple-with-list channel items,
  tuple-of-object lists as parameters, static fields with dict-of-function values, references to object fields, dicts of object unions), not a missing check.
