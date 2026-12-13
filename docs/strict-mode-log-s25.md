# Strict mode, stage S25

Branch `strict/s25` from `6d12e36` (`feature-transpiler`). Task: make the strict native backend take more of the strict programs it refused. The owner was asleep; the decisions below were taken by the agent inside the stage rules
and are listed in "Decisions". Every shape was probed on the VM first (probe programs are not kept; the tests and `strict_fuzz.py --s25` compare native with the VM).

Native count: 1,811 -> 1,869 of 2,299 strict examples (+58). Manifest row `ALL 3870 2299 1869 ...`.

## What is native now

1. **`skip` with a computed or negative count** (`skip step - 1`, `skip -3`, `skip n * 2`). The VM's loop counter is one number: `skip n` adds `n` to it with saturation (a wrapped counter never ends the loop), and a counter
   below 0 restarts at the first element. List / string / set / dict / tuple loops use `ys::skip_idx(ii, n)`, range loops `ys::skip_rng(ii, a, step, n)`, loops over several collections now accept `skip` too. A count that is a
   bigint raises `ValueError: skip amount is too large (it must fit a 64-bit int)` (new sink `S_SKIP`). A literal count of 2^30 or more in a range loop takes the checked path too (`ii += step * n` overflowed).
2. **Calls in top-level initialisers of the main file** (`let g := compute()`, `let origin : Point = Point(0)`, `let t := make_table()`). The top level runs in order in the VM: the call, and everything it reaches by name
   (every function of that name, every constructor of a class, every magic method) must be defined on an earlier line and every global it names must be declared on an earlier line, else the VM raises `NameError` and
   the program stays refused (`c2`). Built-in and `Math` calls are allowed; method calls, calls through values and calls in modules stay refused.
3. **`s[i] = "c"` on a string variable** (`ys::str_set`): index first, then the value, then the checks (`IndexError: String assignment index out of range`, `ValueError: String element assignment needs a
   one-character string (strings keep their length)`; the check is on bytes, so `"é"` fails). Negative indexes count from the end. Only a plain variable (not a field, not a `let const`).
   **`t[i] = v` on a tuple**: index and value are evaluated, then `MutationError: Tuple object does not support item assignment`.
4. **`is`**: `a is b` of two objects is identity (`ys::same_obj`; refused when both sides have effects); `x is int` / `is float` / `is string` / `is list` ... for a value of a known exact static type
   (a literal, or a variable; an int only for a typed variable, because an inferred one can hold a BigInt) is a constant (probed: `int` is not `bool`, not `bigint`; a class instance is none of the type names).
   A caught error is tested against an error class (`e is IndexError`, `e is not KeyError`, user classes that inherit an error) with `ys::Error::is`; `e.__class_name__` and `Cls.__class_name__` work.
5. **Functions defined in a function body** (no capture list): hoisted to plain functions. The define must be a direct statement of the body and every call of it must be inside that body after the define (probed:
   another function's call of the name is `NameError`, and so is a call before the define); a nested function used as a value stays refused. Nested functions of nested functions work.
6. **`import * from Math` / `import PI from Math`**: the constants `PI E PHI G G_EARTH EPSILON_0 PLANCK_H` by name.
7. **Functions returning a reference** (two more shapes): `return @p[i]` where `p` is a by-value list parameter (the element of the callee's own copy: returned as a value; probed `r = 5` does not change the caller's list),
   and `return @g[i]` where `g` is a global list of ints / floats that no code of the whole program ever resizes, reassigns, aliases or passes on (every mention is an index, `length` / `print` / `println` or a
   non-mutating method, no lambda, no module): the C++ function returns `T &` into the list, `let s : int = slot(1)` makes `s` an alias (probed: the VM binds the reference even for a `-> int` function).
8. **Int comprehension that can overflow (D81 b)**, in the three places where the VM's behaviour is fixed by the statement: `let a : list[int] = [x * k for x in l]` and `return [...]` raise
   `TypeError: Type mismatch for 'a': expected list()[int()], got list()[bigint(), int()]` (element types in order of first appearance; the return text says `for the return value of 'f'`) when an element outgrows 64 bits,
   and `println([x * k for x in l])` shows the BigInts. The list is built as `std::vector<ys::I>` only when the element expression can overflow (the old C++ is unchanged for every comprehension that was native).

## Still refused, and why

* **`__copy__` (10 programs)**: probed, not implemented. The hook runs at `let b : T = x`, `let a, b := x, y`, `b = x` (an assignment to a variable) and `let e := f()` when the object is shared (refcount > 1: `let a = Pt(1)`
  and `let m = make()` with a fresh result do not run it, `give(a)` that returns its parameter does), and NOT for a call argument, a `for` variable, a field store, a constructor argument, list literals / `append` / `l[0] = x`,
  `@x` or `$x`. It needs the VM's sharing test at every binding site; a wrong guess changes output, so it stays refused.
* **`vector[int]` (11 programs)**: needs a vector kind in the emitter (`<x, y>` literals print as `<..>`, share on `let v2 := v1`, `$`, `dot` / `cross` / `magnitude`, ...): not started.
* **`__destruct__` outside the matched shape (31; 12 were in scope)**: the remaining shapes (objects in lists, globals, loops that break, derived classes, `try`/`finally`) are VM reference-count timing; no common safe extension found.
* **References**: `let q := @l[2]; l.pop(); q + 1` (arithmetic on a dead reference), a reference that pins the old list when the list is reassigned (`l = [100, 200]` leaves `first` on the old element: the VM's
  reference holds the list object, the native counter model does not), `top() -> @int()` / `view() -> @list` into an object field (needs a weak owner and a field counter). 15 of the 19 targets stay refused.
* **Overflowing int comprehension** in any other place (inferred `let`, argument, `for`, `sum(...)`, dict / set comprehension, nested in an expression): refused as before.
* `is` on lists (`a is b` of lists: sharing identity), `is int()` (a call), `typeof(Math)`, `typeof(Point)`, `skip` with a count in a position the checker types as a list (`skip` without a count takes the NEXT LINE as
  its count: VM quirk, see below), the NameError variants of nested functions and top-level calls.
* Unchanged on purpose: `input` (D81), library typing, fixed-width types.

## Decisions (agent, owner asleep)

* A nested function whose name is called outside its function stays refused instead of compiling the NameError (the two `nested_scope` programs).
* `skip` count that is a bigint: `ValueError` with the VM's text (not refused).
* Top-level call rule is by name and line order (conservative: a shadowing local with the name of a global makes the call refuse).
* Frozen global list for `return @g[i]` demands whole-program innocence; one `g.append(x)` anywhere makes every such function refuse.

## VM bugs / quirks met (not fixed)

* `skip` with no count: the parser takes the NEXT statement as the count expression (`strict_examples/book/ch15/p7/d/c05.ymm`: `skip` then `out.append(i)` gives `TypeError: skip amount must be an int, got list()`).
* `x is int()` compares the value with `int()` (= 0): `3 is int()` is false. Not an error, but likely not what the book means.
* None else; `==` is truthiness (known).

## Tests

native: `s25_skip_computed`, `s25_top_call`, `s25_top_call_err`, `s25_str_tuple_assign`, `s25_str_tuple_assign2`, `s25_is_types`, `s25_nested_func`, `s25_math_const`, `s25_error_is_name`,
`s25_return_plain_elem`, `s25_return_global_elem`, `s25_comp_overflow`. `scripts/strict_fuzz.py --s25` (class `GH`).

## Checks

Release build of the final tree, `-j 4`, one heavy check at a time. `scripts/checks_for_change.sh 6d12e36` chose the strict suites only (no VM, checker, compiler or old-transpiler file changed).

Per-reason gains (programs that were refused with that reason at the base and are native now; 63 manifest rows changed, 58 became native): statement kind (nested functions) 9, skip with a computed count 9 (+2 `skip outside a
range/list loop`), element assignment on this type 9, call in a top-level initialiser 8 of 9, `is` against this operand 7, `is` on this type 2, comprehension with an int expression that can overflow 6 of 7, function
returning a reference 4 of 8, error attribute `.__class_name__` 5, name `PI` 2.

| check | result |
|---|---|
| `tests/strict/run.sh` | 195 passed, 0 failed (the first run found `closure_capture`: the nested-function scan raised the capture-list refusal with a shorter text; fixed) |
| `tests/strict/native/run.sh` | all programs pass (12 new tests) |
| `strict_manifest_native.py -j 4` | 63 rows changed, 58 became native, 0 problems |
| `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1869 1039 41 20 471`, 3870 rows checked, 0 verification failures |
| `strict_native_all.py -j 4` (in `checks_for_change.sh`) | passes; only the 2 programs whose VM output is not deterministic are left out |
| quick fuzz (plain, classes, errors, dicts, tuples, 60 each, seed 4242) | 300 pass, 0 differences |
| `strict_fuzz.py --s25`, seeds 4242 / 4243 / 4244, 130 asked each | 390 / 390 kept (all native), all pass, 0 differences (seed 4243 found the `skip 9223372036854775807` overflow in a range loop at first: fixed, now covered) |
| `strict_fuzz.py --s24`, seed 4242, 130 | 130 kept, all pass, 0 differences |
| `strict_fuzz.py --s23`, seed 4242, 130 asked | 115 kept, 115 pass, 0 differences |
| ASan + UBSan (`scripts/strict_sanitize.py`, leaks off) | 620 native tests + 130 `--s25` programs: clean 750 |
| C++ of `tests/transpile/bench/strict/*.ymm` (39 programs) from `--emit-cpp`, base build `6d12e36` against this build | 0 files differ: `strict_bench.py` not needed |
| `tests/run.sh`, `tests/transpile/run.sh`, corpus | not run: nothing in the VM, compiler or old transpiler changed |

## Not verified

* The top-level call rule is by name: a program where two functions of one name exist (overloads) and only one is defined late is refused, never accepted wrongly, but the other direction (a missed NameError path) was only probed with the book programs.
* `return @g[i]` through a `-> @int()` function that also has a plain `return` of another shape is refused (`other`); only functions whose every return is `@g[i]` are matched.
* Error positions of the new errors are the index / count expression; the harness compares the header line only.
