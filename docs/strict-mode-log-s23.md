# Strict mode, stage S23

Branch `strict/s23` from `635b9f9`. Task: make the native backend take the strict programs it refused because of references, and `main` with parameters.

Native count: 1,630 -> 1,775 of 2,299 strict examples (+145). Manifest row `ALL 3870 2299 1775 ...` (see the checks below).

## Gains per refusal reason (programs that were refused with that reason at the base, now native / were refused)

| reason at the base | now native |
|---|---|
| main with parameters | 24 / 26 (the two left use `System.Args`) |
| for with a reference variable | 28 / 33 |
| reference expression | 23 / 33 |
| reference into this list | 13 / 16 |
| reference variable that is assigned a reference again | 12 / 15 |
| reference to or of a const variable | 11 / 11 |
| function returning a reference | 9 / 25 |
| reference argument that is not a variable | 9 / 12 |
| reference to this variable | 6 / 8 |
| a name of a reference declared more than once | 6 / 6 |
| reference expression at the top level | 2 / 3 |
| reference loop over a list that the body mentions | 0 / 13 |
| reference into a list that the function changes, passes on or reassigns | 0 / 7 |
| an @ argument to a parameter that is not a reference parameter | 0 / 6 |

Some of the gains come from other reasons whose program was blocked by one of these first (total +145).

## What is native now

VM probes: `build/tmp/p/*.ymm` (not kept; every shape below was compared with the VM by `scripts/transpile_check.py --native` on the manifest programs and by `strict_fuzz.py --s23`).

1. **`main` with parameters.** The VM runs `ymm script words...`. `main(*args: str)` gets the script name and each word (a tuple), `main(args)` ONE list of the words; the other parameters take their defaults
   (`*rest` and `**kw` are empty). The native program passes the script name it was built from (`script.ymm`) and its own `argv`. A first parameter that a list does not fit (`int`, `str`, `bool`, `dict`, `tuple`) is a
   `TypeError` at the call (`Type mismatch for 'a': expected int(), got list()`, at the `define` position), a list whose elements are not strings with words on the command line the same error with `list()[string()]`;
   a later parameter without a default is a `MissingArgumentError`. A variadic parameter may now be printed (`println(args)`, `typeof(args)` = `tuple`): `ys::tuple_fix` turns the list text into the tuple text.
   Runtime: `ys::g_argc / g_argv / main_words / has_words / tuple_fix / raise_v`.
2. **References the VM refuses when the statement runs**: `for @c in <str | range | set>` (TypeError `Cannot loop by reference over a string(): its items are not stored places`), `for @k in <dict>` (OwnershipError
   `Cannot loop over the keys of a dictionary by reference`), `x = @x` of a plain variable (RuntimeError `A reference cannot refer to the place it is stored in`), `let r := @s[i]` of a string and `@t[i]` of a tuple
   (OwnershipError), `let t := (@a, 2)` (OwnershipError `Cannot take a reference into a tuple`). The code after the raise stays compiled, with the declared names given a default value.
3. **`@l[i]` of a local list of ints / floats and `@o.f` of a scalar field as an argument of a reference parameter.** A C++ reference that lives for the call, built in argument order (an index error is raised where the VM raises it).
   Safe because the callee can reach that list only through another name: the whole function must not mention `@l` or pass `l` to a reference parameter, and `l` is a `let` local (not a parameter, global, alias). A plain argument of a
   method to an `@` scalar parameter, and any value that is not a place (`f()` with a default, `f(3)`), is a copy: the callee changes a temporary.
4. **`let r = @x` variables.** More shapes: reseating `r = @y` (a new C++ reference from there on; only in the block where `r` was declared, otherwise refused), redeclared names (`let x` / `x := 2` after `let r = @x`: a new variable, `r` stays
   on the old one), references to globals (also at the top level of the file: `let alias = @counter` becomes `static T &alias = counter`), to bigint variables, to variables that are held in a list, to a reference to an element, to
   an object field (`let r = @obj.f`: the reference holds the object, so `obj = ...` leaves `r` on the old object; refused when the program has a destructor), `let a, b := @l[0], @l[1]`, `$@x`, and `@a` as an operand (`@a + 1`, `-@a`).
5. **Elements of lists of lists / strings (`let r = @l[0]`) and `for @row in rows` over lists of lists, strings, objects.** The reference is the slot of the list (`std::shared_ptr<T> &`): `r = [0]` replaces the element, a later `l[0] = ...` shows through `r`.
   A reference loop also runs over literal lists (`for @a, @b in [1, 2], [3, 4]`). A row of an outer reference loop can be the collection of an inner one when the inner body cannot resize anything (`quietBody`).
6. **Const references.** `let r = @k` of a `let const` variable (exactly one binding of that name): reads are plain, `r = v` raises `ConstError: Cannot assign to const reference`, an in-place method raises
   `Cannot call mutating method 'append' on const object`, `isConst(r)` is true. The uses of a const list / string reference are limited to index, length / println / print / typeof / isConst and methods.
7. **Functions that return a reference parameter** (`return @a`, `return a` in a `-> @int()` function): the C++ function returns `T &`, `let r = f(@x)` makes `r` an alias of `x` (refused when the call needs temporaries),
   `$f(@x)` and any other use read the value. `return <local>` raises `OwnershipError: Cannot return a reference to a local variable` when it runs.

## Still refused, and why

* **Reference loop over a list the body mentions (13)**: the VM's loop is live over the list and its element references die or move when the body resizes it; it would need the generation counters of S20 inside loops.
* **Function returning a reference into a list element, global element or field (15)**: the caller's variable becomes a reference to an element of a list that the caller can shrink later (dead reference reads NoType, `b35`); the
  caller-side analysis of S20 refuses any user call in the function, and the C++ reference would dangle.
* **Reference into a list that the function changes, passes on or reassigns (7 + 3)**: same reason (S20 counters cover scalar lists without user calls).
* **An `@` argument to a non-reference parameter (7)**: the VM binds the parameter to the caller's variable, the native parameter is a C++ value; a copy-in copy-out would differ when the callee throws or aliases.
* **Reference expressions left (11)**: slices (`@l[1..3]` is a TypeError "List index must be an integer"), `@l[0][0]`, `x[0] = @x[0]` (TypeError text of the element type), `a = @a` of a reference parameter, `r = @b.v` (an assignment that makes a variable a reference),
  `r = @y` inside a branch (the binding would depend on the path), a reference stored in a list.
* References into a const list element (`let r = @l[0]` of a const `l`; the write raises ConstError), `for @v in <tuple>` and bigint lists, a dict entry reference of another type, `System.Args` in `main`, a function value with a reference parameter.

## Tests

native: `s23_main_variadic`, `s23_main_list`, `s23_main_ref`, `s23_main_ints`, `s23_main_type_error`, `s23_main_missing`, `s23_ref_errors`, `s23_ref_args`, `s23_ref_slot`, `s23_ref_loops`, `s23_ref_alias` (reseat, redeclare, global,
bigint), `s23_ref_expr`, `s23_ref_field`, `s23_ref_const`, `s23_ref_return`; five refused programs became native (`s23_moved_*`).
refused: `s23_slot_ref_list_grows` (a reference into a list of lists that grows: the dead-reference case, refused with its reason), `s23_reseat_in_branch`.
`scripts/strict_fuzz.py --s23` (class `GK`): blocks of aliases with writes / reseat / redeclare, element and field arguments (also out of range), reference loops over lists of lists, strings, objects and literals, const
references, functions returning a reference, the refused reference errors, dead references of a shrinking list, and `main` with a parameter.

## Checks

Release build of the final tree, `-j 4`, one heavy check at a time.

| check | result |
|---|---|
| `tests/run.sh` | 260 passed (the strict-mode part counts the strict suite as one test) |
| `tests/transpile/run.sh` | 191 + 11 pass |
| `tests/strict/run.sh` | 186 passed, 0 failed (start 191: +2 refused tests, -7 moved to native) |
| `tests/strict/native/run.sh` | all programs pass (15 new tests and 7 moved ones) |
| `strict_manifest_native.py -j 4` | 169 rows changed, 145 became native, 0 problems |
| `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1775 1039 41 20 471`, 3870 rows checked, 0 verification failures |
| `strict_native_all.py -j 4` | 1,775 staged; all equal the VM except the 2 programs whose VM output is not deterministic, `ch14/depth3` (VM 19997 / native 19996: the same difference with the base build `635b9f9` in this environment) and `ch01/p5/l3` (a 100,003-line program: the C++ compile passes the 120 s limit on a loaded machine) |
| quick fuzz (plain, classes, errors, dicts, tuples, 60 each, seed 4242) | 300 pass, 0 differences |
| `strict_fuzz.py --s23`, seed 4242, 130 asked | 115 kept, 115 pass, 0 differences |
| `--s15 / --s16 / --s20 / --s23`, seed 4243, 130 asked | 98 / 130 / 129 / 112 kept, all pass, 0 differences |
| corpus (`example programs` + book examples; nothing in the VM or the old transpiler changed) | 3,747 pass, 0 differences (88 vm_skip, 5 by_nature) |

## VM bugs met

None.

## Not verified

* A reference to an object field is held through a copy of the object handle: the destructor timing of an object that a reference keeps alive is not compared (refused when any class has `__destruct__`).
* The evaluation order of an index error against an effect of another argument in the same call (`f(@l[9], g())`) follows the argument order but was probed only with pure arguments.
* `main(*args)` was compared with the VM run without words only (the harness gives none); the words path (`argv`) is not compared.
* Benchmarks were not run (`strict_bench.py`); the emitted C++ of the benchmark programs was not diffed against the base.
