# Strict mode, long-tail batch 2 (LT2)

Branch `strict/lt2` from `3ea4eec` (`feature-transpiler`). Task: take more of the refused strict examples to the native backend, each one only where the native output equals the VM's.
Every shape was probed on the VM first (probe programs are not kept); the tests under `tests/strict/native/lt2_*` compare native with the VM.

Native count: 1,933 -> 1,971 of 2,299 strict examples (+38). `strict_examples_check.py --all` row: `ALL 3870 2299 1971 1039 41 20 471`, 0 verification failures.
Not reached in this batch (time): `vector` (all of it), tuples that hold lists, the `$` / `++` object cases, list sort on lists / strings, the `__ref__` / `__inspect__` / `__delete__` magics. See the last section.

## What is native now (programs gained per reason)

| reason at the base | gained | what was done |
|---|---:|---|
| static field X (13 programs named) | 8 | a class-level `let X : T = v` (no `obj.` prefix) is the same thing as `let obj.X` (probed on 7 programs: same VM output), so the emitter renames it and the S13 static slots apply. `Class.method(...)` (a method called on the class: `obj` is that class) runs the method on a throw-away object of the class when its body uses neither `self` nor a method of `obj`; `obj.__class_name__` in a method |
| assignment to an unknown name (function rebinding) | 4 | `greet = shout` inside a function body: the function is held as a global `ys::Fn` (`gfn_<name>`), every call and every read of the name goes through it, so `show()` that calls `greet()` sees the new binding, and `println(greet)` prints `<function shout>`. Only for a function with plain scalar parameters (no default, reference, variadic), exactly one definition, not `cached`; a top-level assignment stays refused |
| name declared by the file and a module | 4 | the module's variable is renamed inside the module (`count` -> `count__ymod<id>`; declaration, reads, writes) when the file also has `count`; the VM keeps the two apart (probed). Refused when the name is a parameter / loop / catch / comprehension variable or a nested `let` of the module, is called, appears in a lambda, or is imported from the module. Error texts show the written name (`Sink::args` cuts the suffix) |
| for over this type / range loop variable type | 5 | a range held in a variable (`let r := 1...5`, `for x in r`) and a range with a float in it (`range(0, 1, 0.25)`): the VM's own range value (`ys::range_info`), round k has `start + step * k` (the VM's formula; `list(range(1, 2, 0.1))` is a running sum and differs: found while testing), the loop ends at the first value outside the bounds; `skip` as in list loops |
| `is in` on these types / with this key | 3 | a value of another kind than the elements or keys is never found (`3 is in ["a"]`, `1 is in [1.0]`, `true is in [1]`, `1.0 is in {1}`, `1 is in {"a": 1}`: probed); both operands are still evaluated |
| tuple literal / variable of type tuple[] | 3 | the empty tuple `()` is `std::tuple<>`: print, `typeof`, `length`, `===`, `+`, `is in`, `==` / `!=` (truthiness: an empty tuple is falsy), `if ()`. Ordering and a loop over it stay refused |
| slice assignment | 2 | `xs[a..b] = ys`, `xs[a...b] = ys` with literal non-negative bounds on a local list of ints / floats / bools, outside loops: elements [a, b) clamped to the length are replaced (an empty or reversed span inserts at a). Negative bounds, a step and open ends behave differently in the VM (probed: error "Slice assignment does not support a step", `a[0..-1]` inserts) and stay refused |
| switch on this type | 2 | `switch None` and `switch <list of scalars>` |
| parameter type None | 2 | `e: None = None`: a `std::nullptr_t` parameter |
| spread argument | 2 | `f(*xs)` as the only argument, `xs` a list of ints or floats, `f` with plain parameters of that type (no default, no variadic): the length is checked at run time, `MissingArgumentError: Missing required argument 'c'` / `TooManyArgumentsError: Too many arguments: 'f' takes 3 but 4 were given`, both at the position of the call, as the VM's binder |
| operator on a dict | 1 | `{1, 2} === {2, 1}` (sets: same members); `===` of a tuple and a list / set / dict is false |
| set method pop / join | 2 | `s.pop()` (the first element of the table, `EmptyContainerError: pop from empty set`), `s.join(sep)` of a `set[str]`, and `s.clear()` (moved out then cleared, as the VM does: the bucket count starts over, which the printing order of later inserts depends on) |

Total 38. One program (`ch09/ex55`) became native with the static-field change and then differed from the VM; see "Bug found" below: it is refused again with a new reason, counted as not gained.

## Bug found in an earlier stage (fixed by refusing)

`ch09/ex55` has `Shape.area() -> int` overridden by `Circle.area() -> float`. The S8 "wide override" code makes the C++ method return `ys::Num` and the call site through `Shape` narrows it to the declared `int` (`ys::num_I`), which raised `TypeError: internal: a float where an int was expected` when the float came. The program was refused before only because of its static field. Now an override whose result kind (int / float) differs from the ancestor's is refused unless the ancestor is `int | float` (test `tests/strict/refused/lt2_override_float`). No program that was native before changed: the manifest rerun had 0 other rows go back.

## Still refused, and why (from the task's list)

* **`vector[int]` variables (11 + 3), `import of Vector` (4), vector literals (`<1, 2>`, about 8)**: not started. A vector kind needs: the VM's Vector object (`<1, 2>` prints with angle brackets, `+ - *` componentwise, `dot`, `cross`, `magnitude`, indexing, `let v2 := v1` shares, `$v1` copies, `for @e in v` reference loop, comparison by first element?), and the `vector(...)` constructor from the Vector library. About a dozen separate VM rules to probe: not attempted.
* **tuples that hold lists (about 12)**: probed: a list in a tuple is shared with the variable it came from (`a.append(2)` shows in `t`), `$t` copies deeply, and `t[0].append(5)` on a tuple that was not deep-copied raises `ConstError: Cannot call mutating method 'append' on const object` while the same call on a `$` copy works; `let r := @t[1]` raises `OwnershipError: Cannot take reference of this type (tuple() elements cannot be referenced)`. A native tuple of `std::shared_ptr` lists would need a per-tuple "elements are const" flag that `$` clears. Not started. Two other tuple shapes (`tuple[Box, int]`, `tuple[int, list[int], dict[int, int]]`) the same.
* **static fields left (5 programs)**: `ex10` (`a.shared = 50` makes an instance attribute that shadows the class slot, `obj.shared` and `C.shared` do not see it, `self.shared` does: probed, needs a per-object shadow and a decision on copy / `===` of such objects), `ex11` / `ex86` (a list as a static field), `refl1` (a field of type `dict[str, list[str]]`), `ex55` (above).
* **names declared twice** (`let g` twice at top level, 2), `Box` declared twice (not probed), module with a main function / circular imports (the VM ends with a circular-import error and its trace), modules named by two files or not found (the VM stops with ModuleNotFoundError): not started.
* **`++` / `--` as a value on objects (4)**, **`$` parameter holding objects (4)**, **`__clone__` not returning its class (2)**, **`$` copy of a dict of lists (2)**, **const list copy (3)**: they depend on whether `__increment__` / `__clone__` return `self` or a new object and on VM const-marking of inner values: not started.
* **list sort on lists / strings (4)**, **`__ref__` (3), `__inspect__` (3), `__delete__` (2)**: not started.
* **loop over the lists of a dict (3)**: `for k, @v in d` with a list value could use the dict's cell as the loop reference; one of the three programs also has a `dict[str, dict[str, int]]`, one a tuple of lists: not worth a special case now.
* **`p9`** (`u | {9}` on sets): in y-- `|` is the logical `or`, the VM answers `u`; the native `and` / `or` that yields an operand does not take sets.
* Out of scope and untouched: `input`, library-call typing, fixed-width types, `__copy__`, `__destruct__`, reference-lifetime cases, `System.Args`.

## Decisions (agent)

* A class-level `let X` is renamed to `let obj.X` in the AST (the emitter only; the checker has run).
* A call `Class.method(...)` is native only for a method that does not use `self` and does not call another method through `obj`: the VM's `obj` is the class there.
* Rebinding is limited to functions whose parameters are plain scalars, so every call can go through one `ys::Fn` with the same C++ signature.
* A range held in a variable is iterated with the VM's own fields; no list is built, so a huge range costs nothing.
* The `=== / !==` of sets compares the members; `==` / `!=` of sets stays refused (truthiness).

## VM quirks met (not fixed)

* `list(range(1, 2, 0.1))` and `for i in range(1, 2, 0.1)` give different floats for the same range (`1.2000000000000002` against `1.2`): the list accumulates, the loop multiplies.
* Slice assignment: `a[0..-1] = [1]` inserts at 0 (a negative end is not counted from the back there), but `a[-2..5]` counts a negative start from the back.
* The S8 wide override group narrows an `int`-declared ancestor result with no check (see above).
* `1 is in [1.0]`, `true is in [1]`, `1.0 is in {1}` are all false: `is in` tests the kind as well as the value, while `1 == 1.0` is true.

## Tests

native (new): `lt2_static`, `lt2_module_names` (+ helper `mod_lt2_counter`), `lt2_empty_tuple`, `lt2_rebind_fn`, `lt2_spread`, `lt2_range_var`, `lt2_slice_assign`, `lt2_is_in_kinds`, `lt2_set_equal`, `lt2_none_param`, `lt2_switch_types`, `lt2_set_pop_join`. refused (new): `lt2_override_float`.

## Checks

Release build of the final tree, `-j 4`, one heavy check at a time.
`scripts/checks_for_change.sh 3ea4eec` chose the strict suites, native-all and the quick fuzz (no VM, checker or old-transpiler file changed; `include/ylang/strict_rt.hpp` and `src/strict_rt.cpp` are native-backend files).

| check | result |
|---|---|
| `tests/strict/run.sh` | 194 passed, 0 failed |
| `tests/strict/native/run.sh` | all programs pass |
| `strict_manifest_native.py -j 4` | 0 problems; native 1,933 -> 1,971 |
| `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1971 1039 41 20 471`, 3870 rows checked, 0 verification failures |
| `strict_native_all.py -j 4` | every native program equals the VM except 2 whose VM output is not deterministic (an earlier run, before the override refusal, showed `ch09/ex55`, which led to the bug above; `ch01/p5/l3` had a one-off compiler timeout that did not come back) |
| fuzz, seed 4242, 60 each: plain / classes / errors / dicts / tuples / `--s24` / `--s25` | 595 pass (plain 55: the others dropped by the native filter), 0 differences. Also `--s12` (set methods), `--s13` (static fields), `--s22` (float ranges): 180 pass, 0 differences. No mode was added: the generators do not produce the LT2 shapes, the `lt2_*` tests are the coverage |
| ASan + UBSan (`scripts/strict_sanitize.py`, leaks off) on `tests/strict/native` | clean 653 |
| C++ of `tests/transpile/bench/strict/*.ymm` (39), base build `3ea4eec` against this build | 0 files differ: `strict_bench.py` not needed |
| `tests/run.sh`, `tests/transpile/run.sh`, corpus | not run: nothing in the VM, compiler or old transpiler changed |

## Not verified

* A range variable with a start that is not inclusive (the VM's `RangeObject::startInclusive`): the single-variable loop of the VM ignores it, the native loop does the same (read from the VM source, not probed with a program).
* Function rebinding inside a lambda body, a method body of a class and a recursive rebinding (only the plain function-body case is in the test).
* `Class.method()` on a class with a constructor that has side effects: the throw-away object is made without running the constructor; a method that reads a field is refused (it uses `self`), so the object is never looked at except for its class. Not compared with a constructor that has side effects.
