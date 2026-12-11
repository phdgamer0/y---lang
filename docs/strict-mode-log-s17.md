# Strict mode, stage S17: unions as std::variant, inferred unions, S16 leftovers (log)

Branch `strict/s17`, base `5fe38b2`. Start: 1,485 native of 2,222 strict (3,870 rows). End: **1,493 native of 2,226 strict**.
Files touched: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `src/strict_expr.cpp`, `src/strict_types.cpp`, `include/ylang/strict_types.hpp`,
`scripts/strict_fuzz.py` (`--s17`), tests `tests/strict/native/s17_*`, `tests/strict/refused/s17_*`, `tests/strict/ok_s17_infer_union`, 3 benchmarks `tests/transpile/bench/strict/union_*.ymm`, `strict_examples/` (manifest, 4 new strict programs).
Not touched: the VM, compiler, parser, objects, `transpiler_runtime.hpp`, the old transpiler, `report.md`. `is` was not changed.

## Verdict per item
| item | verdict |
|---|---|
| 1. unions as `std::variant` | PARTLY. DONE: every union of int / float / bool / str / None (two or more members, not `T | None` of one scalar, which stays `std::optional`) is one `std::variant` in the checker's fixed member order (`int | str` and `str | int` are one C++ type; None = `std::monostate`); widening (`int | str` into `int | str | None`, `T | None` and `None` into a union) is a generated conversion (`ys::to_un`); narrowing of a union after `=== None` (`ys::un_narrow`); `dict[str, int | float]` and `dict[str, int | str]` natively (`ys::Dict<K, Num>` / `ys::Dict<K, variant>`: stores, reads, literals, loops, printing; dict methods other than `keys` on such a dict are refused); `===` and `==` on unions without boxing (same alternative and value / truthiness of both), printing, truthiness, `and`/`or` yielding a union. NOT done: unions of classes as a variant of handles (they stay refused; without `is` narrowing, S18, such a value can only be stored and passed); hashing of union dict keys / set elements (a union as dict key or set element is still refused); elements held by value in a `list[int | str]` (they are still `std::shared_ptr` cells: `std::vector<std::shared_ptr<std::variant<...>>>`; the cell code is shared with strings, tuples and `int | float`, changing it is a rewrite of all 75 `K::G` sites, not started); `int | float` stays `ys::Num` and not `std::variant<int64_t, double>` on purpose: a `ys::Num` can hold the BigInt an int expression grows into, which the VM then turns into a float at a store, and a plain variant cannot. |
| 2. inferred unions | DONE for the certain case: a list literal or the values of a dict literal without a written type whose elements are only int, float, bool, str or None of several kinds get the union as element / value type (`[1, "a", 2.5]`, `{"a": 1, "b": 2.5}`). The error stays for keys of different types, for lists, tuples, objects and sets among the elements, and for set literals. 4 corpus programs became strict (the others of the 14 mix int and list or tuple, which stays refused). |
| 3. leftovers | PARTLY: `__clone__` DONE (below); `input`: decided, stays refused; comprehension `list[bigint]`: NOT DONE; reference loops, destructor shapes, `range` as a value, `__copy__`: NOT DONE (reasons below). |

## What was done, with the rules
* **Variant types.** `kindOf` gives `K::U` to a union of int, float, bool, str, None (two or more members and not an optional of one scalar). `cppT` writes `std::variant<long long, double, bool, std::string, std::monostate>` for the members present, in the order of the checker (Int, Float, Bool, Str, None). Scalars go in with `std::in_place_type`, so `bool` never becomes an `int`.
* **Order of writing (found by the fuzzer).** The VM stores an int as a float in a union that WRITES `float` before `int` (`let x: float | int = 1` holds 1.0, `int | float` holds 1; `str | float | int` and `float | None | str | int` also give 1.0). The interned union forgets the order. The checker now records that a file wrote a union with float before int (`strictFloatBeforeInt()`), and then every union that has both int and float is refused natively (`kindOf` gives `K::X`). This also protects the old `int | float` (`ys::Num`) code, which had the same latent mistake (fuzzers always wrote `int | float`).
* **Operators.** `===` between unions (or a union and a scalar / None) is `ys::ueq` (visit: same alternative, same value), `==` is `ys::utreq` (truthiness of both, probed against the VM including `-0.0`, empty string, None), every other comparison goes through the VM's `binop` (`ys::ucmp`). Reading a union from a library call (`ys::from<variant>`) uses a tag of the VM's value.
* **Narrowing.** A name narrowed by `x === None` (None removed) is read as the narrower variant type (`ys::un_narrow`).
* **Inferred unions.** `strict_expr.cpp` (list literal, dict literal): when the element types differ and all are simple scalars (or a union of them) the element type is the union; otherwise the old `cannot-infer-type` error. Test `ok_s17_infer_union`; `bad_infer_empty` now uses `[1, [2]]` for the still-refused case.
* **`__clone__` hook natively.** `$x` of a class with `define function __clone__() -> C` (own class, no parameters, class neither derived nor inherited, no `$self` in the hook): the hook's result is the copy, called once per original object (the memo), also for objects reached through fields, lists and the same object twice (probed: `clone hook` printed once for `[a, a]` and for two fields holding `a`). Refused: a hook in a class with a parent or a child, a hook that returns another type or `None` (the VM raises TypeError at `$`), a hook that copies `self`. Tests: `s17_clone_hook`, `s17_clone_hook_list`, `s17_clone_hook_nested`, refused `s17_clone_inherited`, `s17_clone_noreturn`.
* **Latent bug found on the way (not from this stage):** a `$x: C` parameter was passed natively as the caller's own object (the VM copies it; with a hook the hook runs). The 5fe38b2 native backend printed 9 where the VM prints 1. Now a `$` parameter of object / list-of-cells / dict / set / function kind is refused (test `refused/s17_deep_param`); `$` parameters of scalars and flat lists were already correct (by-value).
* **`input` (decided, refused).** The VM's `input()` returns None at the end of input although the checker types it `str`. Typing it `str | None` would make every `let line: str = input()` of the 32 programs (and of user programs) a type error that the VM does not raise until the end of input; leaving `str` and returning an optional natively would need a checked store at every use. Natively: refused (`refused/s17_input_eof`). Revisit with the type test of S18.
* **Comprehension overflow `list[bigint]`: NOT DONE.** The result type of the comprehension is decided in the checker from the element expression, but whether it can leave 64 bits is the emitter's value-range analysis (`safeInt`); moving that into the checker changes the type of an expression that every consumer (`println`, `sum`, indexing, `+` of lists) sees, and the 7 programs also mix it with `let`s that the converter wrote as `list[int]`. Not contained; refusal kept and tested (`refused/s17_comp_overflow`).
* **Not started, with the reason.** Reference loops over dicts / sets / strings / lists that the body mentions (about 60): the VM's rule for references that die (read NoType) is only matched by refusing every shape where it can matter; a loop reference into a collection the body changes needs that rule modelled. Destructors (about 30): the native shape is one object, one event for frame / block / unwind / exit; two constructions or any other shape needs the VM's reference-count timing (docs/strict-mode-log-s10.md), and a wrong order prints different output. `range` as a value or variable type (25): needs a range kind with the VM's printing (`1..4`, float steps, inclusive end), indexing, `is in`, `min` / `max` / `sum` / `length`, comprehension and loop over it, each probed; not started. `__copy__` (9): called on `let b = a` and `b = a` but not on arguments or list elements (probed in `ch05/ex/hook_copy*`), the rule per statement kind was not modelled.

## Native count
| point | native | strict |
|---|---:|---:|
| start (S16 end) | 1,485 | 2,222 |
| after items 1 and 2 (variants, dict of unions, inferred unions; failed rows rerun with `strict_examples_run.py --status failed`) | 1,488 | 2,226 |
| + `__clone__` hooks (+9 programs) and the `$` parameter refusal (-1: `ch05/n/b1`, which the first version of the hook got wrong) | **1,493** | **2,226** |
The unions themselves add few corpus programs (the corpus holds few unions that the old code did not already take as `ys::Un`); their value is the speed below and the programs the fuzzer writes.

## Results
* `bash tests/strict/run.sh build/release/ymm` (includes the refused and the native tests): **159 passed, 0 failed** (S16: 153; +6 refused `s17_*` (clone x2, input, comprehension, deep param) and `ok_s17_infer_union`; `bad_infer_empty` changed).
* `tests/strict/native/run.sh`: all programs pass (6 new `s17_*`: `union_basic`, `union_variant`, `union_eq`, `clone_hook`, `clone_hook_list`, `clone_hook_nested`), each asserted `strict-native: yes`.
* `scripts/strict_examples_check.py -j 4 --all`: **3870 rows checked, 0 verification failures**. ALL row:
```
set         total   strict   native  dynamic-by-purpose  library     skip   failed
ALL          3870     2226     1493                1016      124       20      484
```
* `scripts/strict_native_all.py build/s17/sna -j 4`: run with the build before the `$` parameter refusal (1,494 native rows, 1,478 programs + modules staged): all pass except `ch01/p5/l3` (compiler timeout, as in S14-S16), `ch14/depth3` (prints the VM's recursion depth, by nature), 2 vm_skip (`ch01/p7/b78` and one more, VM output not deterministic), and `ch05/n/b1` (the `$x: Acc` parameter with a hook: found by this run, then refused). NOT rerun after the last change (it only refuses programs; the strict tests, the manifest and the examples check were rerun).
* Fuzz, VM against native, seed 4242, 130 asked (`--ymm` drops refused programs): plain 122, `--classes` 130, `--errors` 130, `--dicts` 130, `--tuples` 130, `--s8` 130, `--s9` 128, `--s10` 130, `--s11` 128, `--s12` 130, `--s13` 130, `--s15` 71, `--s16` 130, **`--s17` 121** = **1,740 programs, 0 differences, 0 crashes** (run on the build before the `$` parameter refusal; that change only refuses programs). The new `--s17` mode (class `GV`: unions written in any member order with and without None, widening, narrowing after `=== None`, `dict[str, int | float | ...]`, lists of unions, inferred union literals, `==` / `===` / `!==` on them) found on its first run the written-order rule (a good part of the programs differed: `1` against `1.0`), now refused; the 9 dropped programs of the final run are the float-before-int unions.
* `scripts/strict_bench.py --runs 1 --no-vm --no-old --no-o0`, before = a clean build of `5fe38b2` (own source copy and library under `build/s17/base`), after = this branch (instructions:u, new backend):
| program | before Mi | after Mi | change |
|---|---:|---:|---:|
| union_pass (`int | str` passed / returned / compared) | 2,414 | 188 | -92.2% |
| union_list (`list[int | str | None]` scanned with `===`) | 3,527 (before: the old backend took it) | 318 | -91.0% |
| union_dict (`dict[str, int | float]`) | 12,116 (before: the old backend took it) | 1,210 | -90.0% |
| errors | 4,417 | 4,423 | +0.14% |
| the other 27 programs | | | +0.00% |
`bigint_fact` 162 -> 162 and `string_build` 57 -> 57. No benchmark is worse than 1%. A first version of the union operators that went through the VM's boxed value was 4% worse on `union_pass` and twice as bad on `union_list`; the direct `ueq` / `utreq` fixed it (found by this table, not by tests).
* Not run: the 3.8k transpile corpus and `tests/run.sh` (no VM, compiler, shared runtime or old transpiler file changed; `scripts/checks_for_change.sh origin/feature-transpiler --dry-run` lists the four strict checks).

## Findings of the VM (not changed)
* A union written with `float` before `int` stores an int as a float (`let x: float | int = 1` is 1.0; `int | float` keeps 1; `bool | float` with `1` gives 1.0). The result depends on the order of writing, which the language otherwise treats as a set. Not a bug in the strict sense, but the interned checker type cannot express it; native refuses (no file added to `checker_findings/`).
* `input()` at end of input: as in S15 / S16 (None for a `str`).

## NOT verified or not done
* Unions of classes, union dict keys and set elements, list elements by value: see item 1.
* `x === None` is the only narrowing that was exercised on unions; `x is None` was not changed.
* `strict_sigcheck.py` and the 3.8k corpus were not run.
* The union `==` rule (truthiness of both) was probed on int, float (0.0, -0.0), bool, str (empty), None; not on NaN.
* A union with a bigint member (`int | bigint`) and unions that hold lists, tuples or objects stay refused.
* Disk: `build/s17/*` scratch (a second full build of the base) deleted at the end; nothing under `build/` committed.

## Commits (branch `strict/s17`)
See `git log 5fe38b2..strict/s17`.
