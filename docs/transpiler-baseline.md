# Transpiler baseline

Measured with `scripts/transpile_check.py` against `ymm --emit-cpp` (see `docs/transpiler-status.md`
for the architecture and the exact compile command). The VM is the reference.

Re-run:

    cmake --build build_cmake --parallel 6
    python3 scripts/transpile_check.py --ymm build/release/ymm -j 10 --json results.json --md report.md \
        "example programs" ../ylang-book-work/examples/ch*

Scratch files (emitted C++, precompiled header, cached binaries, about 1.5 GB) live in
`build/transpile_check/`; unchanged generated C++ is not recompiled. Each program runs in a throw-away
copy of its folder, stdin from /dev/null, 10 s limit.

Run time on 12 cores, `-j 10`: cold cache 716 s (3,800 programs; about 2,500 C++ compilations at
-O0 with a precompiled header, about 1.6 s each), warm cache 237 s (VM runs, emission and native runs
only). The 13 programs of `tests/transpile/` take a few seconds warm.

## Totals

Example programs plus the book (`ch01`..`ch15` with sub-folders: 3,798 `.ymm` files, 28 of them helper
modules and not counted):

| class | programs |
|---|---:|
| pass | 2,259 |
| unsupported | 690 |
| cpp_error | 58 |
| runtime_diff | 707 |
| native_crash | 22 |
| timeout | 11 |
| vm_skip | 88 |
| **counted** | **3,835** |

Of the passes, 424 are programs that are meant to fail at compile time and fail with the same
diagnostic from `--emit-cpp`; 1,835 really ran natively with the VM's output. `vm_skip` is: reads stdin
(46+1), VM timeout (12), library not installed or `~ needs:` (7+11), VM output not deterministic (11).
Timeouts are native-only (the VM finished in under 0.1 s): `ch05/p5/a0*.ymm` (element references
followed by `pop()`), `ch08/fibcached.ymm`, `ch08/fibint.ymm`, `ch15/p7/d/c28.ymm`.
Counts move by a few between runs: programs that depend on timing or load (the 10 s limit) can flip.

## Work packages, by number of failing programs

A program is assigned to the first matching package, so every counted failure appears once (1,488
programs in total; `vm_skip` is not a failure). For `unsupported` the count is what turning the
construct on can at best unlock: the program may then show a runtime difference.

| programs | package | example |
|---:|---|---|


Notes:

1. classes: 519 programs, about 470 of them contain only that construct. The largest block by far; also
   15 of the 22 unsupported example programs.
2. output differs (other): 243 programs, not grouped yet. Samples show reference semantics (`@x`, ref
   parameters: `ch05/p6/a61`, `ch05/p7/b58`), dicts printed in another order (`ch05/t01`: the runtime
   literals use `unordered_map`), function values printed as `<native function>` instead of
   `<function shout>` (`ch02/late10`), late binding of functions (`ch02/late6`), `cached` lambdas
   (`ch08/cachedlambda`), booleans from bit operators (`ch13/flags`). Needs a triage pass.
3. VM refuses or fails before any output, native runs (89): the VM rejects the program statically
   (`Cannot put string() into list()[int()]`, locked variable type) or fails at the first line; the
   transpiled code does not.
4. imports (86): `import "x.ymm"` and libraries the driver does not call built in.
5. operand errors / untyped values (86): the runtime throws `ValueError: Unsupported operand types` where
   the VM has a `TypeError` or a result (`list * int`, tuple compare, bit operators, `NoType` from
   inference).
6. error type/message differs (69): `TypeError` vs `ValueError`, `AttributeError` text
   (`no field 'length' on []` vs `list() has no attribute 'length'`), missing argument:
   the generated call fills in `0`/`""`/`NoType` instead of raising `MissingArgumentError` (T:1167).
7. const / locked variables (64): `ConstError` wording and type, mutating methods on const objects.
8. delete (55 alone, 89 with other constructs): `delete d["a"]`, `delete x`.
9. static NameError only in transpile (54): `--emit-cpp` compiles with `isCompileOnly`, which resolves
   names statically; the VM resolves them while running (`ch01/scope1.ymm`, `ch07/for_scope.ymm`). A
   driver fix, in `src/yrun.cpp`.
10. native prints nothing or fails early (37); native crashes and hangs (33: 10 SIGSEGV, 8 SIGABRT from
    a bounds assertion in `std::vector::operator[]` (`ch05/p4/a14.ymm`), 4 exit 255, 11 timeouts).
11. cpp: reference binding to rvalues (31: `Value&` parameters or `ref` arguments bound to a temporary,
    `ch01/p5/t7.ymm`); cpp: other (15: too few arguments at a call, `expected ';'`, conversions);
    cpp: overloads (12: two functions with one name, `ch02/ambig.ymm`).
12. references / ownership (27), exit status differs (21), recursion error text (17: VM says
    `Maximum recursion depth exceeded (20000 nested calls)...`, native `Stack Overflow Maximum call stack
    size exceeded.`).
13. spread / call on expression / other expressions (19), multi-clause comprehensions (11).

## Prioritised list

Independent work packages, with the programs each one moves out of its failing class:

| # | package | programs | notes |
|---:|---|---:|---|
| 1 | classes: `define class`, instances, methods, inheritance, magic methods, static fields, destructors | 519 (470 alone) | needs a class model in the emitter; the runtime already has `ClassObject`, `Value::Instance`, `__y_call` for classes |
| 2 | triage of "output differs (other)": references, dict order, function printing, late binding | 243 | split into sub-packages once grouped |
| 3 | static and run-time checks the VM raises before output | 89 | share one checker between back ends |
| 4 | non-built-in imports (files, libraries not in the module table) | 86 | independent |
| 5 | operand/type inference: no `ValueError: Unsupported operand` where the VM works | 86 | runtime header, `exprType` |
| 6 | error types and messages, `MissingArgumentError` | 69 | mostly the runtime header |
| 7 | const / locked variable semantics | 64 | emitter and runtime |
| 8 | `delete` | 55 | small |
| 9 | driver: transpile must not use the stricter compile-only name check | 54 | small, `src/yrun.cpp` |
| 10 | native crashes, hangs, element references (`@x`, `pop` with a live reference) | 33 + 27 | memory safety of references |
| 11 | C++ errors: reference binding, overloads, default arguments | 58 | emitter |
| 12 | uncaught error format, `exit` status, recursion limit message | 21 + 17 | small |
| 13 | spread, call on an expression, multi-clause comprehensions | 30 | small |

Excluded from every number: `vm_skip` (88) and helper modules.

## Reports

### Example programs

programs counted: 66 (modules not counted: 1), wall time 2s

| class | programs |
|---|---:|
| pass | 14 |
| unsupported | 22 |
| cpp_error | 5 |
| runtime_diff | 13 |
| native_crash | 0 |
| timeout | 0 |
| vm_skip | 12 |

| folder | pass | unsupported | cpp_error | runtime_diff | native_crash | timeout | vm_skip |
|---|---:|---:|---:|---:|---:|---:|---:|
| example programs | 14 | 22 | 5 | 13 | 0 | 0 | 12 |

### unsupported (programs containing the construct / programs blocked by it alone): top 6 of 6 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 15 | 14 | class definition | example programs/bank_account_simulation.ymm |
| 2 | 2 | a call on an expression (call a named function instead) | example programs/cached_functions_and_lambdas.ymm |
| 2 | 1 | delete | example programs/destructors_lifetime.ymm |
| 2 | 2 | this expression | example programs/functions_defaults_keywords.ymm |
| 1 | 1 | a comprehension with more than one `for` / `if` | example programs/comprehensions.ymm |
| 1 | 1 | import of 'X' (only built-in modules) | example programs/modules_multifile.ymm |

### cpp_error (first compiler error): top 1 of 1 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 5 | 5 | error: cannot bind non-const lvalue reference of type 'X' to an rvalue of type 'X' | example programs/game_of_life.ymm |

### runtime_diff: top 11 of 11 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 2 | 2 | native raised ValueError: Unsupported operand types for *: list() and int() | example programs/lists_and_slices.ymm |
| 2 | 2 | native raised ValueError: Unsupported operand types for *: NoType and NoType | example programs/number_methods.ymm |
| 1 | 1 | native raised AttributeError: no field 'X' on <class 'X'> | example programs/math_module.ymm |
| 1 | 1 | output differs: vm='false true false' native='false true N' | example programs/numbers_and_bigint.ymm |
| 1 | 1 | native raised ValueError: Unsupported operand types for >=: NoType and int() | example programs/random_module.ymm |
| 1 | 1 | native raised AttributeError: NoType() has no method 'X' | example programs/string_methods_query.ymm |
| 1 | 1 | output differs: vm='two' native='i= N  i= N  i= N  ' | example programs/switch_and_skip.ymm |
| 1 | 1 | native raised ValueError: Unsupported operand types for +: NoType and int() | example programs/text_table_formatter.ymm |
| 1 | 1 | native raised ValueError: Unsupported operand types for <: tuple() and tuple() | example programs/tuples_and_sets.ymm |
| 1 | 1 | native raised ConstError: Cannot change type of locked variable | example programs/variables_locks_const.ymm |
| 1 | 1 | native raised TypeError: Object is not subscriptable | example programs/word_frequency.ymm |

### vm_skip: top 2 of 2 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 11 | 11 | needs a library that is not installed | example programs/analog_clock.ymm |
| 1 | 1 | reads stdin | example programs/wordle.ymm |


### Book

programs counted: 3769 (modules not counted: 28), wall time 237s

| class | programs |
|---|---:|
| pass | 2245 |
| unsupported | 668 |
| cpp_error | 53 |
| runtime_diff | 694 |
| native_crash | 22 |
| timeout | 11 |
| vm_skip | 76 |

| folder | pass | unsupported | cpp_error | runtime_diff | native_crash | timeout | vm_skip |
|---|---:|---:|---:|---:|---:|---:|---:|
| ch01 | 402 | 19 | 7 | 43 | 4 | 0 | 42 |
| ch02 | 70 | 16 | 4 | 23 | 0 | 0 | 1 |
| ch03 | 141 | 6 | 1 | 42 | 0 | 0 | 0 |
| ch04 | 51 | 19 | 7 | 49 | 0 | 0 | 0 |
| ch05 | 423 | 102 | 10 | 212 | 13 | 8 | 2 |
| ch06 | 104 | 12 | 5 | 60 | 2 | 0 | 0 |
| ch07 | 341 | 21 | 1 | 77 | 2 | 0 | 6 |
| ch08 | 61 | 8 | 15 | 38 | 0 | 2 | 0 |
| ch09 | 5 | 93 | 0 | 1 | 0 | 0 | 0 |
| ch10 | 2 | 149 | 1 | 2 | 0 | 0 | 1 |
| ch11 | 39 | 8 | 0 | 7 | 0 | 0 | 0 |
| ch11p3 | 64 | 26 | 0 | 13 | 0 | 0 | 0 |
| ch11x | 60 | 19 | 0 | 10 | 0 | 0 | 0 |
| ch12 | 165 | 37 | 0 | 27 | 0 | 0 | 4 |
| ch13 | 148 | 63 | 0 | 39 | 1 | 0 | 16 |
| ch14 | 59 | 45 | 1 | 18 | 0 | 0 | 3 |
| ch15 | 110 | 25 | 1 | 33 | 0 | 1 | 1 |

### unsupported (programs containing the construct / programs blocked by it alone): top 6 of 6 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 504 | 468 | class definition | book:ch01/p6/x1.ymm |
| 88 | 54 | delete | book:ch01/p7/b69.ymm |
| 87 | 85 | import of 'X' (only built-in modules) | book:ch01/imp_main.ymm |
| 10 | 10 | a comprehension with more than one `for` / `if` | book:ch06/k02_comp_two_for.ymm |
| 9 | 9 | this expression | book:ch08/nospread.ymm |
| 6 | 6 | a call on an expression (call a named function instead) | book:ch03/post3b.ymm |

### cpp_error (first compiler error): top 11 of 11 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 22 | 22 | error: cannot bind non-const lvalue reference of type 'X' to an rvalue of type 'X' | book:ch01/p5/t7.ymm |
| 11 | 11 | error: redefinition of 'X' | book:ch02/ambig.ymm |
| 6 | 6 | error: too few arguments to function 'X' | book:ch01/args2.ymm |
| 5 | 5 | error: expected 'X' before 'X' | book:ch01/order.ymm |
| 3 | 3 | error: invalid initialization of non-const reference of type 'X' from an rvalue of type 'X' | book:ch05/r03.ymm |
| 1 | 1 | c++: fatal error: Killed signal terminated program ccNplus | book:ch01/p5/l3.ymm |
| 1 | 1 | error: cannot convert 'X' to 'X' | book:ch02/typedmain.ymm |
| 1 | 1 | error: binding reference of type 'X' to 'X' discards qualifiers | book:ch04/const_list.ymm |
| 1 | 1 | error: invalid use of void expression | book:ch08/nothing.ymm |
| 1 | 1 | error: no matching function for call to 'X' | book:ch08/typeddefault.ymm |
| 1 | 1 | error: reference to 'X' is ambiguous | book:ch14/safe.ymm |

### runtime_diff: top 40 of 324 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 28 | 28 | output differs: vm='' native='N' | book:ch01/p6/c2.ymm |
| 21 | 21 | exit status vm=1 native=0 | book:ch01/p4/i2.ymm |
| 21 | 21 | output differs: vm='N' native='N' | book:ch03/assign7.ymm |
| 17 | 17 | native raised NameError: Undefined variable 'X' | book:ch01/p4/h5.ymm |
| 13 | 13 | native raised AttributeError: no field 'X' on <class 'X'> | book:ch04/conv_special.ymm |
| 13 | 13 | native raised TypeError: Only list elements can be referenced | book:ch05/p04.ymm |
| 12 | 12 | error type vm=OwnershipError native=TypeError | book:ch05/p07.ymm |
| 12 | 12 | output differs: vm='N N' native='N N' | book:ch05/ex/loop_dict_ref.ymm |
| 11 | 11 | native raised ConstError: Cannot change type of locked variable | book:ch02/bigs.ymm |
| 11 | 11 | error type vm=TypeError native=ConstError | book:ch02/failfast1.ymm |
| 11 | 11 | output differs: vm='[N, N, N]' native='[N, N, N]' | book:ch05/t04.ymm |
| 10 | 10 | error type vm=TypeError native=ValueError | book:ch01/p4/f5.ymm |
| 9 | 9 | error message differs (ConstError) | book:ch02/cerr2.ymm |
| 9 | 9 | native raised ValueError: Unsupported operand types for this operator: int() and int() | book:ch03/bit1.ymm |
| 9 | 9 | native raised ValueError: Unsupported operand types for >: NoType and int() | book:ch06/b25_access.ymm |
| 8 | 8 | output differs: vm='' native='N.N' | book:ch02/q9.ymm |
| 8 | 8 | native raised ConstError: Cannot call mutating method 'X' on const object | book:ch04/const_listcopy.ymm |
| 8 | 8 | output differs: vm='{"a" : N, "b" : N}' native='{"b" : N, "a" : N}' | book:ch05/t01.ymm |
| 7 | 7 | error message differs (RecursionError) | book:ch01/p4/h6.ymm |
| 7 | 7 | error message differs (AttributeError) | book:ch01/p5/t1.ymm |
| 7 | 7 | error type vm=ConstError native=RuntimeError | book:ch05/q04.ymm |
| 6 | 6 | transpile failed:  | book:ch01/p7/b63.ymm |
| 6 | 6 | native raised RecursionError: Maximum nesting depth exceeded (N nested containers). Does a container hold itself, or is the nesting far too deep? | book:ch05/p6/d09.ymm |
| 5 | 5 | output differs: vm='N' native='' | book:ch01/rt.ymm |
| 5 | 5 | native raised RuntimeError: Cannot reassign a constant variable 'X' | book:ch04/const_basic.ymm |
| 5 | 5 | output differs: vm='NoType' native='N' | book:ch05/w03.ymm |
| 5 | 5 | output differs: vm='' native='["s"]' | book:ch05/p5/b50.ymm |
| 5 | 5 | transpile failed: NameError: Undefined variable 'i' | book:ch07/for_scope.ymm |
| 4 | 4 | native raised ValueError: Unsupported operand types for *: list() and int() | book:ch03/arith10.ymm |
| 4 | 4 | native raised ValueError: Unsupported operand types for <: tuple() and tuple() | book:ch03/cmp5.ymm |
| 4 | 4 | output differs: vm='[N, N] [N, N]' native='[N, N] [N, N]' | book:ch05/t06.ymm |
| 4 | 4 | error message differs (TypeError) | book:ch05/p5/c09.ymm |
| 4 | 4 | output differs: vm='' native='[N, N]' | book:ch05/p6/a03.ymm |
| 4 | 4 | native raised ValueError: Unsupported operand types for *: NoType and int() | book:ch06/b12_reverse.ymm |
| 4 | 4 | output differs: vm='one' native='' | book:ch07/c05.ymm |
| 4 | 4 | output differs: vm='ValueError: changed' native='ValueError: negative: -N' | book:ch11p3/ex027.ymm |
| 3 | 3 | output differs: vm='true' native='N' | book:ch01/p6/e4.ymm |
| 3 | 3 | transpile failed: NameError: Undefined variable 'c' | book:ch01/p6/fx1.ymm |
| 3 | 3 | native raised ValueError: Unsupported operand types for this operator: list() and list() | book:ch03/is1.ymm |
| 3 | 3 | output differs: vm='' native='None' | book:ch03/post2.ymm |

### native_crash: top 3 of 3 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 10 | 10 | signal/exit -11 | book:ch05/ex/ref_self_store.ymm |
| 8 | 8 | signal/exit -6 | book:ch05/p4/a14.ymm |
| 4 | 4 | signal/exit 255 | book:ch01/p5/g7.ymm |

### vm_skip: top 4 of 4 reasons

| programs | alone | reason | example |
|---:|---:|---|---|
| 46 | 46 | reads stdin | book:ch01/blank.ymm |
| 12 | 12 | VM timeout | book:ch07/endless.ymm |
| 11 | 11 | VM output not deterministic | book:ch01/p6/x3.ymm |
| 7 | 7 | library not installed | book:ch13/a6.ymm |

