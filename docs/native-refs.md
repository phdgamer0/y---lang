# Native references (branch `strict/refs`, from `f4be561`, 2026-12-15)

## What the VM does (read, not guessed)

`include/ylang/objects.hpp`: a reference is a `RefObject`. `ListRefObject` = weak list + index + the list's `elements.gen` (bumped by every removal / reorder / clear);
`DictRefObject` = weak dict + key + `gen`; `PropRefObject` = instance + field + delete count; `StackRefObject` = stack life + slot + generation (a closure that outlives the variable moves it into a heap cell).
`get_ptr_safe()` of a dead one throws ReferenceError. Appending does not bump the list generation, a rebind of the list variable makes the old list die.
`OP_IS` dereferences both sides, needs the same value type, then compares the heap object (`ref`) or, for scalars, `strictEquals` (`1 is 1.0` false, `true is 1` false).

## The native object already existed

Native lists are plain `std::vector` locals; sharing by name is a C++ reference. The container + index + generation object is `ys::ERef` / `ys::DRef` over `ys::LCore`
(`strict_rt.hpp`: pointer to the local vector, `own` = the old list after a rebind, `g` = generation). The emitter (`listBumps`) emits `++counter` after each statement that the VM
would bump, and `LDetach` kills the references on a rebind. Lists are not heap cells, so making every list a shared cell would tax every list access; the rule "~0 cost" says no.
So this work did not add a second reference object: it removed the use-site limits of the existing one and of the plain C++ reference path.

## Changes (all in `src/transpiler/strict_emit.cpp`, plus `ys::same_addr` in `strict_rt.hpp`)

1. Any plain read of a reference variable that can die (`q + 1`, `if q > 0`, `f(q)`, `typeof(q)`) emits `q.val()`: ReferenceError with the VM's text when dead.
   `erefCheck` now refuses only a mention inside `@q`, `$q` or a lambda, and a mention in a statement that bumps the counter (unchanged: the VM's order inside one statement is not matched).
2. `let w = @l` (a reference to the whole list) makes `w` another name of `l` for the counter analysis (`aliasN`): `w.append(4)`, `l = [..]`, `w is l` count as uses of `l`.
3. Element reference (plain C++ reference path): a `for @v in l` loop, `$l`, and `==`, `===`, `is` operands are no longer "other uses" of `l`; a call of user code is allowed unless
   `l` came in by reference or the function has a nested function (user code cannot reach a local list otherwise).
4. `is` / `is not`: two list variables compare the address of the C++ vector (`@` makes a C++ reference, `let b = a` and `$a` make another vector, as in the VM);
   a list literal is never identical to anything; two scalars of the same type compare values, different types are `false`, `None is None` is `true`.
5. Same-address `is` and the new reads do not change the C++ emitted for any program that was already native: the C++ of all 3,116 strict programs (corpus, `tests/strict/native`, benches)
   was emitted with the base binary and this one and compared: 0 differences among the programs native in the base. So the native bench cost is exactly 0 (same code).

## Rows

`strict_manifest_native.py -j 4`: native 2,121 of 2,306 (was 2,106), +15, 0 problems. By first reason (rows before -> now):
reference into a list that the function changes... 11 -> 2 (`s23`-like `k07`, `c16`-class remain: see below); `is` on this type 6 -> 1 (`clone1`, also needs `__copy__`);
the rest of the reasons are unchanged (see "still refused").

## Still refused (needs more than the use-site rules)

* function returning a reference (5): `return @self.field`, `return @g`, `return @l[0]` of a by-value parameter (the VM result is dead at once: every use raises, even `println(f(l))`).
  Needs a returned reference object that keeps the owner alive (`ys::PRef`: shared owner + pointer) and a dead-on-return marker; not started.
* reference variable assigned a reference again (3), reference to a variable of a nested scope (`a46`, `k09`, `d10`): a C++ reference cannot be re-seated; needs the `ERef`-style variable for plain aliases.
* reference into `list[Box]` / `list[str]` elements that die, dict entries of list values (`@d["k"]`), a field of an element (`@l[0].v`), `@@x`, reference loops whose body changes the list (`c16`, `b43`), `for @x` over bigint lists.
* `@const` list element writes (`f03`, `b11`), `let r: bigint = @x`.

## Tests

`tests/strict/native/ref_obj_shapes.ymm` (dead reads in arithmetic / argument / condition, whole-list alias, iteration then element ref, user call, identity, nested list),
`ref_obj_stress.ymm` (reference then 10,000 appends, pop, clear, append 10,000 more, replace the list), `ref_dead_arith.ymm`, `ref_in_call_fn.ymm` (moved from `tests/strict/refused`: now native).
ASan + UBSan (`scripts/strict_sanitize.py`) on those and all 15 unlocked rows: clean (22 programs).
