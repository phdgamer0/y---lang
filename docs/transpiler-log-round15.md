# Transpiler round 15: the 68 generator differences of round 14 (dynamic backend)

Branch `tp15/diffs`, from `8eae7d6`. Programs: `gen.py --seed 101..105 --count 300` (default flags), as in round 14: 1,423 pass, 68
`runtime_diff`, 8 `vm_skip`, 1 `timeout` (reproduced exactly). Reductions used `scripts/hunt/red.sh` (see "Tooling"). The 69 programs that
did not pass (68 + the native timeout) went through the checker after every fix; the table gives, per cause, how many programs it made pass.

Progression (programs still failing of the 69): 69, 56, 50, 52 (the VM return change exposed native leaks that the VM had hidden), 51, 33, 21, 14, 13. Final: 12 `runtime_diff` + 1 `timeout` = 13 of 1,500, under the target of 15.

## What the 42 "VM raises `Cannot assign to const variable` in a loop" really were

Round 14 read them as a `let const` in a loop body failing on the second iteration. That is not what happens: a plain `for` / `while` with
`let const` inside runs. In every one of them the raise was an assignment to a **parameter whose argument was const (or a number with a flag)**:
the VM's binder keeps the const / lock flag of a number passed by value (`hunt-transpiler.md` bug 10), and the generator nearly always writes
to some parameter (`a++`, `b, a = a, b`, `a %= 3`). Round 14's "loop" was the generator's habit of putting the call in a loop. Six causes; the VM was wrong in two.

## Causes

| # | cause | failing programs after its fix | at fault | state |
|---|---|---:|---|---|
| 1 | a typed scalar parameter (`a: int`) is a C++ `long long`: it cannot carry the const flag or the lock of the argument, so a store to it never raised `Cannot assign to const variable` / the lock text | 69 -> 56 | native | fixed: `prepass.cpp` `demoteWrittenParams` / `paramUses`: a typed scalar parameter that the body stores to (assignment, `++`, aliased) or passes on by name to a parameter that is stored to (fixed point over all functions and methods) stays a `Value` bound in the Env, locked. Test `r15_constparam` |
| 2 | a const string / collection passed by value: the VM binder copies it (`shallowCopy`) and the copy is not const; native passed the const flag (`flagArg` for compile-time consts) | 56 -> 50 | native | fixed: `__y_flagged_const`. Test `r15_constargs` |
| 3 | `return k` of a `let const k` (or a locked `:=` local, a const parameter, an element of a const list) hands the flag of the local to the caller, so `w(mk())` could not assign its parameter while `let x = mk()` could | 50 -> 51 (VM), 33 -> 21 (native) | **VM** and native | fixed in the VM (`vm.cpp` OP_RETURN: a function that is not `-> const` returns a plain int / float / bool / BigInt) and in native (`__y_plain` at `return <variable | element | field | ?: | call>`; native leaked it only for non-literal const locals). Containers stay const: the object is shared. Tests `tests/return_const_local`, `r15_return_const` |
| 4 | a `$p` parameter (deep copy) holding a number stayed const / locked because the argument was: `deepCopy` returns a number as it is. `let d = $c; d++` works, `f($c)` with `b++` in `f` raised | 51 -> 33 | **VM** | fixed in the VM (`vm_ops.cpp` `applyMode`). Tests `tests/deep_param_const`, `r15_deep_param` |
| 5 | native read the identifier `None` from the global, which carries the const flags; the VM's `None` literal has none. The runtime hid that with a `none` exception in `__y_assign_param` / `__y_bind`, which also hid a real const `None` (an element of a tuple passed as an argument: tuple elements are const) | 21 -> 21 (found through a reduction; its test passes) | native | fixed: the free name `None` is `Value::None()`, the exceptions are gone. Test `r15_none_const` |
| 6 | `__y_shallow` cleared the flags of a BigInt / function argument, `shallowCopy` (the VM) does it only for strings and collections; `let x = n` of a const number kept the flag in native, OP_SHALLOW_COPY clears it | 21 -> 14 -> 13 | native | fixed in `__y_shallow`, `__y_sc`. Tests `r15_bigint_const`, `r15_let_copy` |

Also: an arithmetic argument of a typed scalar parameter that is now a `Value` is still computed natively with the parameter's name in the overflow
error (`Type mismatch for 'b': expected int(), got bigint()`, `expressions.cpp` `formatArg0`).
(The column is the number of the 69 still failing after the commit of that cause; most programs had two causes, so the steps do not add up per cause.)

## What is left (13 programs)

Programs are named `g<seed>_<n>`; `gen.py --seed <seed> --count 300` makes them again.

| programs | symptom | explanation | at fault |
|---|---|---|---|
| g102_00246 | VM raises `Cannot assign to const variable`, native goes on | a const argument reaches a written parameter somewhere in a 130-line reduction (`tests/transpile_todo/r15_const_arg_unknown_trigger.ymm`, still differs); the call was not found: every shape tried by hand matches (tuples, loops over literal tuples, `finally`, builtins that return their argument, named arguments, defaults) | not known |
| g102_00023 | VM `Division by zero`, native `Modulo by zero` | `a // k > max(0 % k, -1 % 7)`: two pure operands that both raise; C++ leaves the order open | native, the known rule |
| g105_00261 | VM `Type mismatch for 'b': expected int(), got bigint()`, native `Cannot change type of locked variable ...` | an overflowing argument expression of a typed `b: int` parameter in a nested call; the text comes from the inner native add | native, not minimised |
| g103_00073 | native `Type mismatch for 'i128'`, VM goes on | `let i: int = b` (typed local fed from a parameter holding a BigInt) in a loop | not minimised |
| g102_00191, g104_00102 | native `__destruct__ of CN failed: AttributeError ... no attribute 'n'` where the VM prints the normal text | a destructor running on a half built object; the order of destruction differs | native, destructor timing (known) |
| g105_00192 | `~C14 8` against `~C14 16` | destructor timing (known class, `gc_cycle_destructor_timing`) | native |
| g102_00196 | VM `Value stack exhausted: too many live values`, native `Maximum recursion depth exceeded (20000 nested calls)` | the limit is reached through the value stack in the VM and through the call count in native (`depth_probe.py`) | by nature |
| g101_00232, g103_00179, g105_00014, g103_00186 | the handler that takes an error differs (or one destructor warning) | `try ... finally` with a `throw` / `return` in the `finally` block, together with recursion; not minimised (a reduction step is a native compile) | native, not minimised |
| g103_00232 | native timeout (VM 5 s) | the VM needs 5 s; the native build is slower on this program under load (deep recursion with try / catch in every frame) | by nature |

## VM changes

Two, each a case where a flag of a variable leaked into a value; `tests/run.sh`: 231 passed (229 + 2 new `.ymm` tests, only their own `.expected` added).
1. OP_RETURN (`vm.cpp`): a number (int, float, bool, BigInt) returned from a function that is not `-> const` has no const / lock flag.
2. `applyMode` (`vm_ops.cpp`): a number copied for a `$` parameter has no const / lock flag.
Not changed, and a candidate for a later look: a const number passed by value keeps its flag in the callee (`f(c)` with `a++` in `f` raises) while `let x = c` clears it;
`hunt-transpiler.md` bug 10 calls it the VM's rule and native follows it.

## Cost

Instructions of the native `-O3` benchmarks (`perf stat -e instructions:u`, millions, `8eae7d6` against this branch; script `scratch`-local, same method as round 14):

| program | before | after | change |
|---|---:|---:|---:|
| b_recobj | 2050 | 1792 | -12.6% |
| h_treerec | 1475 | 1327 | -10.0% |
| loop_sum_untyped | 1005 | 945 | -6.0% |
| fib_untyped | 1224 | 1238 | +1.1% |
| n_queens | 2492 | 2521 | +1.2% |
| every other program (22) | | | within 0.3% |

(The three gains are side effects of the typed-parameter and `let` copy changes; they were not looked for.) The two rises come from `__y_plain` at `return n` / `return count`
(one 16-bit flag load and a branch per return of a variable): it is the price of the VM's rule 3 and was not removed.

## Tooling (scripts/hunt)

- `differs.sh`: `grep -a` (a program that prints one lone UTF-8 byte made `grep -v` answer "binary file matches" and every candidate looked like a difference);
  rejects a candidate with an undefined name or a native run that does not end; `NATNOT` (a pattern the native output must not match).
- `red.sh` takes the VM pattern as its 3rd argument (the environment variable `VMPAT` was overwritten by an empty default); `NATPAT` / `NATNOT` come from the environment.
- Finding the trigger: add `+ "@" + string(errN.line)` to the printed messages of a generated program; the line of the first differing line is the statement that raised in the VM.

## Round 14 leftovers

Not done (no measured gain; the time went to the causes above): a C++ `switch` for int / enum cases, `//` `**` `<<` and float arithmetic on the native path,
`self.f = self.f + v` in place, string literals built once.

## Checks (final binary)

`tests/run.sh` 231 passed, 0 failed; `tests/strict/run.sh` 123 passed; `tests/transpile/run.sh` 151 + 11 pass; corpus (`example programs` and book `ch*`, 3,870 programs): pass 3,745, vm_skip 90, module 30, by_nature 5, nothing else (the task text expected 3,750 / 91: the folder has 3,870 programs now and no program fails); `tests` folder: only `nested_function_scope`, `enum_local_type`, `gc_cycle_destructor_timing` and the new `transpile_todo/r15_const_arg_unknown_trigger` differ; `transpile_opt_check.sh`: 152 same, 1 skipped (`rt_references`).
Not run: sanitizers, Clang, the generator `--order` mode, the generator on new seeds after the fixes.
