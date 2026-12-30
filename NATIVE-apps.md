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
| logmill | yes | 0.39 s (case 9) | 0.04 s | all 12 cases equal with WORKERS="1 4" |
| ydb | yes (builds) | | | the VM fails first: see "For the owner"; `apps/run.sh ydb` differs in 4 of 5 cases because of it |
| calc | no | | | `static field of this type or without a type` (main.ymm 73:7): a class-level `let UNARY: dict[str, function[(float) -> float]]` with lambdas; static fields are literals of scalar kind or flat lists only |
| bourse | no | | | `reference of this type` (main.ymm 23:10): `let bank := @self.bank`, a reference to an object field (fieldAlias takes scalar and list fields only). `get_or_insert` of the refusal that started it is done |
| tarn | yes | 8.5 s (case 4) | 0.14 s | `apps/run.sh tarn`: all 19 cases equal. `scripts/app_bench.py tarn`: 2.4x to 4.0x of hand C++ in time (the hand time varies between 0.22 and 0.37 s on this machine), 4.0x in instructions, 36 / 23 MB |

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

10. Round 2, ydb / logmill / tarn (one commit and one test each; the list is in `git log f9cecdc7..`): lists of tuples that hold objects, dicts of
   tuples, dicts of lists of rows or objects, conditionals that give lists of rows or objects, `cols[n - 1].item` chains, a local list appended
   as its last use, `int | float` into a scalar union (tests `tuple_obj_list_param`, `tuple_obj_index_const`, `dict_tuple_values`,
   `comprehension_into_json`, `dict_of_row_lists`, `cond_row_union`, `const_index_expr`, `dict_of_object_lists`, `cond_object_list`,
   `append_dead_local_list`, `number_into_union`).
11. Const model: a method called on a const object that a subclass overrides with one that writes raises the VM's ConstError (`ys::wmo`,
   `gConstOverrideCls`); a const loop variable is a writer only when the body calls such a method on it; an object narrowed out of a const name
   (`is T as v`) keeps the mark; a const list stored whole into a field the program only reads (`fieldNeverMutated`). Tests
   `const_override_writer`, `same_name_other_class`, `const_row_field_read_only`, `narrow_const_write`, `narrow_override_writer`.
12. logmill: a channel of `tuple[int, list[str]]` (the receiver has its own copy; the sender keeps its list), an in-place string method on the
   result of an imported function, an int out of a typed tuple goes into a tuple without an overflow check, a list that is used for the last
   time in a literal is not shared. Test `channel_tuple_with_list` (also on `winskip`).
13. tarn: a dict whose values are `Obj | int | float | bool | str | None`, `v is Sub as x` with `v` typed as the base, `any` / `all` / `none` over a
   list of such values, a class called `Obj` (the runtime's injected class name hid it: now spelled `Obj_`), a global dict indexed by a list
   element, a variant holding a handle read out of a const object is a const view, `floor` / `ceil` / `trunc` of a float in the C++ range (the
   rest is the VM's method). Tests `dict_union_with_objects`, `float_floor_ceil`.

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

* TSan: `tests/native_rt/stress.sh tsan` does not link on this machine (it fails the same way on the existing `detached_basic`), so logmill and `channel_tuple_with_list` ran without it (plain runs with 1 and 4 workers are equal).

* The whole suites (disk: do not), clang / MSVC compile of the new C++ (only `clang++ -fsyntax-only` of strict_rt.hpp), `apps/run.sh` with
  WORKERS > 1, the Windows and macOS builds.
* A test where `onlyOwnWork` is wrong (a default that calls a function with output): it is refused by the structural check, no test for each case.

## For the owner

* cavern case 1 ends in a ConstError on the VM since the 27 Dec const ruling (`self.here.things.pop(i)` on an object out of a const list); native now
  does the same. The app code was not changed. Does the app need `@`/non-const there?
* `zip(xs, ys)` as a function over const containers is still refused ("const list copied"); the multi-collection form `for a, b in xs, ys` is native.
* The reason texts for ledger, logmill, ydb, calc, bourse, tarn are each a feature (bigint in classes, tuple-with-list channel items,
  tuple-of-object lists as parameters, static fields with dict-of-function values, references to object fields, dicts of object unions), not a missing check.

* ydb: at this commit the VM itself stops in `create_table` (engine.ymm 74:33): `for const col in c.columns do: { if col.fallback is Expr as f: { f.bind(Scope()) } }`
  raises `ConstError: Cannot modify a const value`, because `f` is now a const view (27 Dec const-through-loops ruling) and `Column.bind` writes `self.slot`.
  The app was last edited on 26 Dec. Native builds and runs the program, but does not stop there (the VM names the call site and says "Cannot modify a
  const value"; native raises a later ConstError or none), so `apps/run.sh ydb` differs. Either the app needs `@`/non-const there, or the owner decides
  how a method call through a narrowed const view is worded and where it is raised; I did not change the checker for it.
* Two silent differences that were there before and are not from this round: a const `list` parameter stored by `self.values = values` stays const on the VM
  (a later `row.values.append(x)` raises ConstError), native appends without an error (lists of int and of union rows); and a list mutation through a
  `Cp` cell field has no const check. Probes: `/tmp/b_ovf/t/crf2.ymm`, `crf_int.ymm` (not committed).
* tarn speed is not within 1.2x: every element of a `list[Obj | int | ...]` is a heap cell (`ys::Cp<variant>`), so each push mallocs and each read copies
  the variant (strings included); `random(n)` calls the Random library object, which goes through the VM bridge. A flat list of variants would change
  the sharing rule of lists (`[t]` shares t), which is the owner's.

## Recursion depth: native against the VM

Native programs raise `RecursionError` at the VM's call depth (20,000 levels) for functions, methods, constructors, operators with a hook and `__copy__`. Known differences, all accepted:

* A call whose arguments are all constants is worked out by the VM at compile time and not counted there; native counts it. The same holds for `__plus_eq__`, a function given by name to a
  built-in method, and field initialisers: native raises one level earlier.
* Recursion that runs through the callback of a built-in (`xs.map(f)` where `f` maps again) stops on the VM after 500 nested runs with the text "500 nested native-to-VM calls"; native goes on to
  20,000 levels.
* The report of an uncaught `RecursionError` names the file but no line in native programs.

`YMM_TEST_DEPTH=N` (N of at least 2) sets a small limit in both, for tests: `YMM_TEST_DEPTH=5 python3 scripts/transpile_check.py --ymm build/release/ymm --strict FILES`.
