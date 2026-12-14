# Strict native and the rulings of 2026-12-14

Branch `strict/rulings` (from `cf32946`). Goal: let the strict native backend (`ymm -t` on `#mode=strict`) build the programs it still refused
because of the rulings of 2026-12-14 (`docs/vm-rulings-2026-12-14.md`), printing exactly what the VM prints.
Native count in `strict_examples/MANIFEST.tsv`: 2018 -> 2071 of 2299 strict rows.

## What became native

| area | programs | how |
|---|---:|---|
| 1. `input` | 31 | `input(prompt)` and `input(prompt, type)` go through the VM's own built-in (`ys::call_func`): prompt without newline, flush, `EOFError` at end of input, `ValueError` for a bad conversion. Same code, so same behaviour. |
| 2. `__destruct__` | 14 | see below |
| 3. `__copy__` | 5 | see below |
| 5. `System.Args` | 2 | `ys::run_main` sets `g_scriptArgs = {"ymm", <script>, argv[1..]}`; the VM's own `System.Args` then answers `[script, words...]`. The script is the file name the program was transpiled from (`<stem>.ymm`), the same string `main(*args)` already got as its first argument. A native executable has no script of its own, so this is the sound mapping; a program run by the VM through another path (`ymm dir/x.ymm`) lists that path, the native program the bare file name. |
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

## What stays refused, by reason (strict rows with native = no)

- dead references (area 4): the shapes of S23/S24 (`reference into this list that the function changes`, 11 rows, `reference of this type`, ...) are unchanged: native would need the VM's weak
  list-element references to raise `ReferenceError`; the C++ `T &` into a vector element would read freed memory. Nothing was lifted.
- `__ref__`, `$` copies of const collections (3 programs, `const_listcopy` and the like), static fields of list type (2 programs): see owner questions.
- the rest of the 281 rows (`library argument`, `reference variable that is assigned a reference again`, ...) were not part of this stage.

## Checks

(see the end of the file)

## Bugs found

- `fwdRelease` (S22): native destroyed the locals of a frame in declaration order, the VM has destroyed them newest first since ruling 2. `tests/strict/native/s22_destructors.expected` held the old VM order.
  Fixed (removed); expected file updated to the VM's current output.
- No VM change was needed in this stage. Book and examples are untouched.

## Owner questions

1. `__ref__` hook natively: `let r = @t` with a hook that returns another object makes `r` a new object, and `r.a = 9` then no longer reaches `t`. The native reference machinery (variables bound by reference,
   `eref`) assumes `r` aliases `t`; supporting the hook means deciding what `@t` means for a hook that returns a different object when `r` is later reassigned. Left refused.
2. Constructor arguments: the VM runs `__copy__` on a fresh object passed to a constructor (`Holder(Pt(9))` copies) but not on a fresh object passed to a function or method. This looks accidental
   (an extra holder on the VM stack during `new`). Native mirrors it; if it is a bug, both change together.
3. `System.Args` of a native program: the script is the file name at transpile time. Should a native program instead list its own executable path (what the old native backend does)?
