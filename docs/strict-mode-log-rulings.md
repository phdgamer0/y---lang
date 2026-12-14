# Strict native and the rulings of 2026-12-14

Branch `strict/rulings` (from `cf32946`). Goal: let the strict native backend (`ymm -t` on `#mode=strict`) build the programs it still refused
because of the rulings of 2026-12-14 (`docs/vm-rulings-2026-12-14.md`), printing exactly what the VM prints.
Native count in `strict_examples/MANIFEST.tsv`: 2018 -> 2070 of 2299 strict rows (+53 from areas 1, 2, 3, 5 and 6, minus 1 that area 4 had to refuse).

## What became native

| area | programs | how |
|---|---:|---|
| 1. `input` | 31 | `input(prompt)` and `input(prompt, type)` go through the VM's own built-in (`ys::call_func`): prompt without newline, flush, `EOFError` at end of input, `ValueError` for a bad conversion. Same code, so same behaviour. |
| 2. `__destruct__` | 14 | see below |
| 3. `__copy__` | 5 | see below |
| 5. `System.Args` | 2 | `ys::run_main` sets `g_scriptArgs = {"ymm", <script>, argv[1..]}`; the VM's own `System.Args` then answers `[script, words...]`. The script is the file name the program was transpiled from (`<stem>.ymm`), the same string `main(*args)` already got as its first argument. A native executable has no script of its own, so this is the sound mapping; a program run by the VM through another path (`ymm dir/x.ymm`) lists that path, the native program the bare file name. |
| 4. dead references | 0 new, 43 repaired | see "Dead references" |
| 6. static field written through an instance | 1 (+ 2 tests) | `a.f = v`, `a.f += v`, `self.f = v` write the slot of the nearest class (run-time class upward) that has one: `ys_sthr_<f>` / `sthr_<C>_<f>`. A static string through an instance is native only for `=` of a literal; a static field and an instance field of one name is refused. |

Not in the count but fixed on the way: `fwdRelease` (S22) released the locals of a frame in declaration order. Since ruling 2 the VM destroys them
newest first, so the old native code was wrong for any frame with two objects; it is gone (`tests/strict/native/s22_destructors.expected` was
the VM's old order and is updated to the VM's current one).

### Destructors

The objects are `shared_ptr`s, so ownership moves with the object exactly like the VM's reference count: a local dies at its scope end (newest first), a
returned object in the caller, a reassigned one at the assignment, a list's elements front to back. What C++ does differently is handled in the runtime:

- **Survivors** (`exit`, end of the program, an uncaught error): every object of a class with `__destruct__` is registered in creation order (`ys::DReg`).
  `ys::run_exit_destructors` is the VM's `runExitDestructors`: newest first, an object held in a field of another survivor right after its holder,
  rounds for objects made by destructors. `exit_program` and the `_Free` guard of `y_top` call it; an object destroyed by the sweep is silent afterwards (`ddead`).
- **Uncaught error**: the VM does not unwind frame by frame then, it sweeps (probed: a list local dies c2, c1, c0 on an uncaught error and c0, c1, c2 on a caught one).
  With destructors in the file every `try` registers its catch types (`ys::TryReg`) and every throw site (`ythrow`) sweeps first when no active try takes the error.
  A destructor runs under a `TryReg` of its own (its errors are shown as warnings, not uncaught).
- **Fields** that hold objects with a destructor are released newest first after the destructor (`ys::release_kids`, the VM's `InstanceObject` destructor).
- A destructor runs from the C++ destructor: `shared_from_this()` would throw there, so `__destruct__` never takes a keep-alive.

Refused (`__destruct__ outside the matched shapes: ...`), each because the VM does something C++ cannot match cheaply:

- a class in a hierarchy with a destructor (derived or inherited): `super().__destruct__()` chains and virtual dispatch from a C++ destructor;
- `self` used as a value in a class with a destructor (the object could be resurrected, or `shared_from_this` would throw);
- objects that can refer to each other in a cycle (the VM frees them with its collector at a moment of its own: `ch14/gc/cycle*`, `ch02/destruct2`);
- `try ... finally` anywhere in the file (order of the finally block against the locals of the frame, not probed);
- a destructor that can fail, in a file with a `catch` of `Error` / a warning type / a bare catch (the VM hands the failure to the catch at its next safe point);
- a class with two or more fields that hold objects with a destructor inside containers (the VM clears those fields in hash order);
- a temporary object in the middle of an expression (`println(Res("t").n)`, `f(g(Res()))`, in a condition): the VM destroys it as soon as nothing holds it, C++ at the end of the statement.
  Native positions: the whole value of a `let` / assignment / `return` / expression statement, elements of a list literal there, the arguments (not `println`) and the receiver of such a call (probed with
  several temporaries: params die newest first, the receiver last, in both);
- a function that assigns to a parameter that can hold such an object (the caller's temporary still owns the object in C++, in the VM the parameter is the only owner);
- lambdas, calls of `main`, imports of strict modules, as before.

### `__copy__`

`ys::hk_held(x)` (source is a variable, a field or an element: always a new copy) and `ys::hk_fresh(x)` (result of a call: copied only when `use_count() > 1`, the VM's
"something else holds it" test) are applied by `ex()` to the marked expressions of `checkHooks`. Sites: `let`, `=` to a variable, by-value arguments of user functions
and methods, the loop variable of `for x in list_variable`. A constructor parameter always copies, also a fresh argument (probed: `Holder(Pt(9))` prints `copy of 9`), so those arguments use `hk_held`.
No hook for list literals, returns, `self`. The guard of the VM (binding the receiver inside its own hook is no new copy) is in `hk_held`.

Refused: `__ref__` (any class with it: 3 programs and every program with `@` of a hooked object), a hooked object stored into a field, an element or by `append` / `insert` / `extend`,
`*args`, `@` / `$` parameters, lambdas, comprehensions over hooked objects, a class with the hook that inherits or is inherited, `self` bound by a `let` or argument, `x++` on a hooked object, `__clone__`
combined with a not yet supported site.

### Dead references (area 4)

Not new programs: 43 programs the manifest already counted as native printed `NoType` (or dropped a write) for a dead reference, which is the VM's behaviour from before ruling 4;
the VM now raises `ReferenceError`. They were native but wrong (`strict_native_all` showed 44 runtime differences at `cf32946`, which the previous log did not list). Now:

- `ERef` / `DRef` (`let q = @l[i]` / `@d[k]` of a list or dict the function shrinks, reorders or rebinds): a read, a write, `typeof` and `println` of a dead one raise `ReferenceError`
  ("the reference is dead: ..."); `println` builds the whole line first, so nothing of it is printed (as the VM).
- `l = new_list` and `l += x` kill the references into the old list (`LDetach::commit` bumps the old counter; it used to keep the old list alive for them).
- Refused now (native would write where the VM raises): `return @p[i]` of a by-value list parameter (the VM hands back a reference into the callee's own copy, dead at once), and a reference
  into a `let const` list whose list the function changes (the VM raises `ConstError` at the write).
- Tests whose `.expected` held the old `NoType` text were regenerated (`s20_ref_dict_dies`, `s20_ref_list_dies`, `s20_was_s16_ref_dies`, `s24_ref_loop_dies`, `s24_return_elem`);
  `s25_return_plain_elem` moved to `tests/strict/refused`; `r14_dead_references` covers the cases with `catch ReferenceError`.

## What stays refused, by reason (strict rows with native = no)

- dead references (area 4): the shapes of S23/S24 (`reference into this list that the function changes`, 11 rows, `reference of this type`, ...) are unchanged: native would need the VM's weak
  list-element references to raise `ReferenceError`; the C++ `T &` into a vector element would read freed memory. Nothing was lifted.
- `__ref__`, `$` copies of const collections (3 programs, `const_listcopy` and the like), static fields of list type (2 programs): see owner questions.
- the rest of the 281 rows (`library argument`, `reference variable that is assigned a reference again`, ...) were not part of this stage.

## Checks (release build, branch `strict/rulings`, VM unchanged so `tests/run.sh`, the transpile suite and the corpus are not affected: `scripts/checks_for_change.sh cf32946` selects the strict checks)

| check | result |
|---|---|
| `tests/strict/run.sh` | 197 passed, 0 failed (4 refused-shape tests that are native now were moved to `tests/strict/native`, `s25_return_plain_elem` went the other way) |
| `tests/strict/native/run.sh` | all programs pass (687 programs, 18 of them `r14_*`, new) |
| `scripts/strict_examples_check.py --all` | `ALL 3870 2299 2070 1039 41 20 471`, 0 verification failures |
| `scripts/strict_native_all.py` | 2057 programs: 2020 pass, 0 runtime differences, 35 not compared (31 read stdin, 2 non-deterministic, 2 VM timeouts), 1 by nature; 1 `compiler timeout` (`ch01/p5/l3`, 4000 `println` lines, load dependent, passes alone) |
| quick fuzz (5 modes x 60) | 300 pass, 0 differences |
| destructor fuzz (`scripts/` not added; generator kept out of the repo): seeds 1 to 5 and 11, 12, about 2000 programs, 1500 native | 0 differences. Programs the analysis refuses are dropped |
| the 31 programs that read stdin, 4 stdin files each (empty, values, blank lines, CRLF) | 124 of 124 equal to the VM (`transpile_check` skips programs that read stdin) |
| ASan + UBSan (`scripts/strict_sanitize.py`) on `r14_*`, `s22_destruct*`, `h13_destruct*` and 40 fuzz programs | clean |

## Bugs found

- `fwdRelease` (S22): native destroyed the locals of a frame in declaration order, the VM has destroyed them newest first since ruling 2. `tests/strict/native/s22_destructors.expected` held the old VM order.
  Fixed (removed); expected file updated to the VM's current output.
- At `cf32946` 44 programs of the manifest counted as native printed `NoType` for dead references while the VM raises `ReferenceError` (area 4 above); the previous log's "0 differences" did not cover them.
- No VM change was needed in this stage. Book and examples are untouched.

## Owner questions

1. `__ref__` hook natively: `let r = @t` with a hook that returns another object makes `r` a new object, and `r.a = 9` then no longer reaches `t`. The native reference machinery (variables bound by reference,
   `eref`) assumes `r` aliases `t`; supporting the hook means deciding what `@t` means for a hook that returns a different object when `r` is later reassigned. Left refused.
2. Constructor arguments: the VM runs `__copy__` on a fresh object passed to a constructor (`Holder(Pt(9))` copies) but not on a fresh object passed to a function or method. This looks accidental
   (an extra holder on the VM stack during `new`). Native mirrors it; if it is a bug, both change together.
3. `System.Args` of a native program: the script is the file name at transpile time. Should a native program instead list its own executable path (what the old native backend does)?
