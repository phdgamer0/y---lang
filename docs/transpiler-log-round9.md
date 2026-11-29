# Transpiler round 9 (`tp9/depth`): the recursion depth of a native program equals the VM's

Start: commit f4da40c. The VM was not changed. Tool: `scripts/depth_probe.py` (each calling shape is a small program with `go(n)`; main binary-searches the deepest `n`
that does not raise, like `examples/ch08/limit.ymm`, runs it in the VM and natively at -O0, prints both). Two harnesses: `go` called through a function
value (`zfn(mid)`, as `limit.ymm` does) and `go` called by name from `main`. The table shows the first.

## How the VM counts

- 20,000 call frames (`frames.size() >= 20000` when a frame is pushed). Frame 0 is the script itself, `main()` is frame 1. A call through a variable costs
  no more than a call by name. A constructor call, an operator on an object (`+`, `<`, `==`, `[]`, unary `-`, ...) and `__call__` push one frame in the
  instruction's own run.
- 500 nested `VM::run` calls (`thread_local runDepth`, message "500 nested native-to-VM calls"). A run is nested by: bound methods (`let m = obj.f`), in-place
  dunders (`+=` with `__plus_eq__`, `++`), `__has__` / `__lacks__`, `__to_bool__`, `__put__`, `__to_string__` / `__display__` (`string(obj)`, print), a
  destructor, a callback given to a built-in (`map`). Each nested run starts with an empty frame list (`callMethodNested` builds a fresh `VM`), so the 20,000
  count restarts there. A script is run 1, so 499 more fit.

## What was wrong (f4da40c)

1. A native program ran at nested-run depth 0 and the VM script at 1: every shape that stops at 500 stopped one level later natively.
2. `__y_call` added a second `__YFrame` for every call through a value (to make `ch08/limit` match), so a recursion through a variable cost two frames per level
   (9,997 instead of 19,995).
3. A constructor, an operator on an object and `__call__` ran the body inside a nested run: 498 where the VM allows 19,995. Cached functions and functions with an
   `@` parameter were never entered directly: 500 through a value.
4. `+=`, `__has__`, `__to_bool__`, `__put__` ran two nested runs per level (one for the `__YOp` instruction, one the VM opens itself): 249 where the VM stops at 498.

## Changes

| # | change |
|---|---|
| 1 | The extra `__YFrame` of a call through a value is added once, for the outermost such call (a flag), not per level: `ch08/limit` (19,996) and `ch14/depth3` (19,997) keep passing and a recursion through a value costs one frame per level. `__y_depth` still starts at 0 (no frame for the script). |
| 2 | The whole program runs inside one `VM::run` (`__y_call_main`: a chunk that calls the program as a native function), so the VM's own nested-run count starts at 1 as in the VM. Nothing in the program can throw out of it (`__y_main` catches everything). |
| 3 | `__y_enter_direct` (the capture of the VM's bound arguments, round 7) also serves: constructors (`__construct__`: the VM returns the object, the body only fills it in), operators on objects (`__y_via_dunder`: only the dunder the instruction will call is a target), `__call__`, cached functions (the VM stored the trampoline's `None` under the argument key when its frame returned: the entry is erased, then the real result stored, an error stores nothing) and functions with an `@` parameter (a plain value given to it is bound by the VM to a stack slot that is gone: the body gets the value). The restore of the capture is a destructor, not a catch / rethrow (a rethrow per level made a 20,000-deep unwind take seconds). |
| 4 | `Class(args)` whose arguments fit the constructor as they are (same test as `__y_invoke_fast`: no keywords, variadics, typed or reference parameters, no default used, public constructor, no field initialisers) makes the instance and calls the body in C++, no VM run at all. |
| 5 | `__y_call_nested` runs a method in one nested run (what `callMethodNested` does); used for `+=` family dunders (`__plus_eq__` ... and its `None` keeps the object rule), `__has__` / `__lacks__`, `__put__`, bound methods called from native code. `__y_obj_truthy` asks `__to_bool__` itself (`tryCastDunder`). One nested run per level, as the VM. It rebases `__y_depth` to 1 for the nested run (the VM's fresh `VM` counts frames from its own main frame). |

The by-value copy of a read-only list parameter is a separate change at the end (n_queens).

## Depth per shape

Deepest `n` that succeeds. VM / native before (f4da40c) / native after. "20000" and "500" name the limit that stopped it.

| shape | VM | before | after |
|---|---:|---:|---:|
| direct call (`go(n-1)`) | 19,996 | 19,996 | 19,996 |
| call through a variable (`let g = f; g(n-1)`) | 19,995 | 9,997 | 19,995 |
| function value passed as argument (`h(n-1, h)`) | 19,995 | 9,997 | 19,995 |
| lambda through a global | 19,995 | 9,997 | 19,995 |
| lambda with typed and default parameters | 19,995 | 9,997 | 19,995 |
| nested function | 19,995 | 9,997 | 19,995 |
| method on self | 19,995 | 19,995 | 19,995 |
| method with default / named arguments | 19,995 | 19,995 | 19,995 |
| method through a bound method (`let m = self.walk`) | 499 (500) | 500 | 499 |
| method stored in a variable outside, called once | 19,998 | 19,995 | 19,998 |
| overloaded function | 19,995 | 19,995 | 19,995 |
| typed, default, variadic parameters | 19,995 | 19,995 | 19,995 |
| function with an `@` parameter, by name | 19,995 | 19,995 | 19,995 |
| `@` parameter through a variable | 19,995 | 500 | 19,995 |
| `@` parameter, lambda | 19,995 | 499 | 19,995 |
| `@` parameter, method | 19,995 | 499 | 19,995 |
| `cached` function, by name | 19,995 | 19,995 | 19,995 |
| `cached` through a variable | 19,995 | 500 | 19,995 |
| `cached` lambda | 19,995 | 9,997 | 19,995 |
| `cached` method | 19,995 | 499 | 19,995 |
| constructor creating the next object (`C(n-1)`) | 19,995 | 498 | 19,995 |
| constructor with a keyword argument | 19,995 | 498 | 19,995 |
| constructor through a method (`self.make(n-1)`) | 9,997 | 498 | 9,997 |
| `+` (`__plus__`) | 19,995 | 498 | 19,995 |
| `__r_plus__` | 19,995 | 498 | 19,995 |
| `<` (`__less__`), `==` (`__equals__`) | 19,995 | 498 | 19,995 |
| `[]` (`__at__`), unary `-` (`__negative__`) | 19,995 | 499 / 498 | 19,995 |
| `__call__` | 19,995 | 499 | 19,995 |
| `+=` that falls back to `__plus__` | 19,995 | 498 | 19,995 |
| `+=` with `__plus_eq__` | 498 (500) | 249 | 498 |
| `is in` with `__has__` | 498 (500) | 249 | 498 |
| `if obj:` with `__to_bool__` | 498 (500) | 249 | 498 |
| `obj[i] = v` with `__put__` | 498 (500) | 249 | 498 |
| `string(obj)` with `__to_string__` | 498 (500) | 498 | 498 |
| `string(obj)` with `__display__` | 498 (500) | 498 | 498 |
| mutual recursion function / method | 19,995 | 19,995 | 19,995 |
| inside `try` / `catch`, `try` / `finally` | 19,995 | 19,995 | 19,995 |
| through a comprehension | 19,995 | 19,995 | 19,995 |
| callback given to `map` (lambda, function) | 499 (500) | 500 | 499 |
| `x++` with `__increment__` | 498 (500) | 249 | 248 |
| `__destruct__` that makes the next object, `delete` of the first | 498 (500) | 497 | 497 |

The direct harness (the search loop is in `main` and calls `go(mid)` by name): the VM gives 19,997 for the plain function; native gives 19,998, before and after (one level too deep, shapes that
enter the recursion by a plain call by name from a loop in `main`: every row whose entry is a plain call, e.g. direct, methods, constructors, operators, `try`, typed / default / variadic). The rows entered through a value, a bound method or a built-in are equal in both. A model that counts the script frame (native start 1) makes this row
equal and breaks `ch14/depth3` (19,996 against the VM's 19,997): see the VM findings. The by-name rows are therefore not in the tests.

Crashes: none. Every probe also calls `go(60000)`, which ends in the RecursionError in all shapes, and a program with large frames (a dozen locals, `try` /
`catch` / `finally`, a comprehension, a lambda call and a constructor per level, 19,994 deep) runs at -O0 with the VM's depth and no `SIGSEGV`.

## What is left, and why

- `x++` / `x--` on an object with `__increment__` (and `__decrement__`): native 248, VM 498. The VM runs the dunder in one nested run; natively the instruction
  opens a run and the VM opens a second. The three forms (statement, postfix, prefix) go through `OP_INCDEC` with result shapes of their own; not re-implemented.
- `delete obj` of an object with a destructor and a destructor that makes more objects: one level short (497 / 498). `delete` is one VM instruction (`OP_DELETE`) opened by
  a run of its own, and the VM then opens the destructor's run: one nested run more than in the VM, at the root only.
- A frame count that restarts: the VM counts frames from zero inside every nested run (bound method, `__plus_eq__`, destructor, `string(obj)`). Natively `__y_call_nested`
  rebases the count (so the bound-method row matches), but a nested run the VM opens inside a built-in (`string(obj)`, `map`) continues the native count. Both are bounded by the 500 runs
  long before 20,000 frames, so this only shows when 499 nested runs and 19,000 plain frames are mixed.
- A call whose target is not a transpiled function (a function from a `.ymm` module) runs in the VM, as before.
- `length(x)` of a plain list is answered inline whatever the program did to the name `length` (`lenBuiltin`, since round 5): rebinding it by assignment is not seen. `abs` is called by name and sees rebinding.
- A class with body-level `let self.x` and no constructor, a failing constructor argument binding, a private constructor, an error class: the VM opens the run, as before (the error is the VM's).

## Findings in the VM (not changed)

- `VM::run` counts nested runs in a function-local `thread_local`; nothing outside can read it, so a native program had to keep a count of its own or wrap itself in a run (done).
- A nested run (`callMethodNested`, `OP_SET_INDEX` with `__put__`) builds a new `VM` object (stack of 65,000 values, frame list): a recursion of 498 nested runs holds 498 of them.
- `OP_CALL` on a class and the dunder paths (`binaryDunderSlow`, `unaryDunderSlow`) call `callSynced` (same run, 20,000 frames); the in-place dunders, `__has__`, `__put__` and `tryCastDunder` use a nested run (500).
  The two limits differ by 40x for the same kind of recursion (`+` against `+=`); a fix in the VM would be to run the in-place dunders with `callSynced` as well. Left alone.
- A call through a bound method starts a frame list of its own, so `m(n)` gets 3 levels more than `go(n)` (`method_stored_outside`: 19,998 against 19,995).
- The depth of a plain recursion by name depends on the shape of the code that searches for it, by one level, in a way the frame list alone does not explain. The same recursive function, searched by the same
  binary search: 19,997 when the loop is in a function without a native call (`ch14/depth3`; a function `w` called by `main`, also behind two more wrapper functions: 19,997 each time, the wrappers cost nothing),
  19,996 when that function also calls a native (`println`, `abs`, `l.append`), 19,997 for a loop in `main` itself, 19,996 when the same chain is called once with fixed `n`. A wrapper that is not the search costs
  one level (`a1`, `a2`, `a3`: 19,996, 19,995, 19,994). No consistent frame count gives all of these, so native matches the idioms of the corpus (a search loop in a function called by `main`, by name or through a value)
  and not the loop-in-`main` case.

## n_queens: the copy of a by-value list

`is_safe(queens, row, col)` is called with `queens`, a list, by value; the call copied it (`__y_shallow`). Item 6: the transpiler decides per function, per parameter, whether the
body only reads it, and then the call passes the caller's list.

Proof (conservative, `RoWalk` in `prepass.cpp`): the parameter is by value, untyped, not variadic, not const; the body consists only of `let`, assignment to a plain local, `return`,
expression statements, `if` / `while` / `for ... in` over a range, `break` / `continue`, and expressions made of literals, variables, binary operators, `?:`, ranges, `p[i]` (any
depth), and calls of `abs` / `length`. `p` occurs only as the base of an index. Anything else (a method call, a lambda, a nested function, a `try`, a call of another function, `p` passed,
stored, returned, aliased, iterated, written, incremented, sliced, captured) leaves the answer false and the call copies. At the call site (`__y_shallow_ro`): every argument given, each a literal
or a variable (evaluating the others cannot run code); the value is a list or dict (an object's `[]` would run `__at__`); and every built-in the body calls (`abs`, `length`) still is the object the
program had at start (a program that rebinds `abs` to code that writes the list gets the copy; `length` is allowed in the callee for the same reason but see above). Tests: `tests/transpile/r9_ro_param.ymm` (write, nested write, `append`, alias, return, pass on, store,
lambda, nested function, `for x in l`, `++`, `+=`, slice, default argument, another argument that runs code, `abs` rebound to code that writes the list); with the check
in `__y_shallow_ro` removed, that test fails.

Result (best of 3 runs of `scripts/transpile_bench.sh`, and 15 runs of the binary, measured before the last depth change, which does not touch this path): n_queens native 0.227 s -> 0.219 s (3.5%). The expected 8% was not there: a copy of a list of up to nine
elements is cheaper than estimated. Kept, since it is measurable and consistent and the corpus is unchanged.

## Benchmarks (native -O3 s, best of 3 runs of `scripts/transpile_bench.sh`; before = f4da40c)

| program | VM s | native before | native after |
|---|---:|---:|---:|
| comprehension | 0.06 | 0.06 | 0.07 (25 runs of the binary: 0.0595 / 0.0616 min, 0.0632 / 0.0634 median: noise) |
| dict_insert_lookup | 0.37 | 0.19 | 0.18 |
| fib_typed | 1.29 | 0.11 | 0.11 |
| fib_untyped | 0.30 | 0.11 | 0.11 |
| float_loop | 0.21 | 0.01 | 0.01 |
| list_build_sum | 0.32 | 0.10 | 0.10 |
| loop_sum_untyped | 0.27 | 0.08 | 0.07 |
| loop_sum | 0.88 | 0.03 | 0.03 |
| method_calls | 0.21 | 0.10 | 0.10 |
| nested_loops | 0.41 | 0.14 | 0.14 |
| n_queens | 0.32 | 0.23 | 0.22 |
| prime_sieve | 0.45 | 0.23 | 0.23 |
| string_build | 0.06 | 0.04 | 0.03 |
| while_loop | 0.92 | 0.02 | 0.02 |

The runs were made with other processes on the machine; only n_queens (15 runs, see above) is a measured gain, the other differences are within the noise of two-digit timings.

## Tests

`tests/transpile/r9_depth_values`, `_calls`, `_ctor`, `_magic_ops`, `_magic_more`, `_magic_nested`, `_cached`, `_ref`, `_nested_runs`: each shape prints the VM's deepest depth `L`, then the result of a call at `L` and the
RecursionError message of a call at `L+1` (`.expected` from the VM; the native build must give the same text). `r9_depth_semantics` checks results, errors, caches and references of the changed paths
(cached through a value, errors not cached, `@` through a value and with an element, constructors with defaults / keywords / typed / failing / private, operators, in-place dunders, `__has__`,
`__to_bool__`, `__put__`, a const object). Each runs under 2 s natively at -O0 on an idle machine.

## Not verified

- Only Linux, GCC. Timings with other load on the machine (two foreign processes were running at 100%).
- The capture mechanism assumes the first call of the target cell inside the instruction's run is the intended one (a field initialiser that constructs the same class would be captured wrongly; not met).
- Windows build of `__y_call_main` and the 1 GB thread.

## Final runs

`tests/run.sh`: 217 passed, 0 failed. Corpus (`example programs` and the book `ch*`, -O0): pass 3,745, runtime_diff 0, by_nature 5 (`ch13/h1`, `ch13/system_args`, `ch13/random_range`, `ch13/u1`, `ch14/depth4`),
all error classes 0, vm_skip 90. `tests`: pass 297 (285 and the 12 round 9 tests), vm_skip 1. `ch08/limit` 19,996 / 19,996, `ch14/depth3` 19,997 / 19,997, `r6_depth_via_value`, `r7_depth_*`, `r8_lambda_deep` pass.
