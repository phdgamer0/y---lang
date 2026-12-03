# Strict mode, stage S13: log (refusal list of the converted programs; stage PARTLY done)

Branch `strict/s13`, base `435df8b`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `scripts/strict_fuzz.py` (`--s13`),
tests `tests/strict/native/h13_*`. Nothing of the old backend, `vm*.cpp`, `compiler.cpp` was touched.

## Verdict per item
| item | verdict |
|---|---|
| 1 general `__destruct__` | PARTLY: one class, one construction that is a `let` in any block of a non-recursive plain function, no try/finally in the file. The 4 converted programs stay refused (reasons below). |
| 2 jumps inside try/finally | DONE (return / break / continue, nested, also through catch and else; a jump inside the finally block itself is refused). |
| 3 static fields | DONE for int / float / bool / str fields with a constant initialiser. |
| 4 `for a, b in xs, ys` | DONE (lists of int / float / bool / str / lists / objects, and strings). |
| 5 comprehension that can overflow | NOT changed, refusal kept (reasons below). |
| 6 single refusals | DONE: `xs[i]++` as a value (also `x++`), `is in` over a tuple of scalars, `isConst` / `isLocked`. NOT done: `__copy__`, string method on a const variable, `dict[str, dict[str, str]]`, call in a top-level initialiser, dict loop variable in a list, `@x` as a value, nested function statement. |
| 7 `YS_ATOMIC_RC` | DONE as a marker symbol (see section 7). |

## 2. try / finally with jumps
VM rules measured (probe `f1`): a `return` value is computed before the finally block runs; the finally block can change the variables but not the value already returned;
break / continue inside try run the finally block first; nested try/finally run inner first; a `return` in a catch body also runs the finally block; `else` + finally ok.
Native: `{ int _jN = 0; RT _rvN; [bool _ok;] try { try { body (a jump: `_rvN = v; _jN = 1; goto _finN;`) } catch ... [else] _finN: ; } catch (...) { fin; throw; }
{ fin } if (_jN == 1) <return _rvN, or the jump goes on to the next outer finally> ... }`. A jump that leaves several finally blocks passes through each, innermost first.
Refused: a jump inside a finally block (also in a nested try inside it), a return of a bigint result or from an override group with a wide result inside such a try.

## 3. Static fields
Measured (probe `sf1`): `obj` is the class of the run-time object; a read walks up the class chain at the time of the read; `Class.f = v` and `obj.f = v` / `+=` write the own slot of the named / run-time
class; an assignment through an instance (`a.count = 77`) makes an instance attribute and does not touch the slot (refused natively); the overflow message names the written class (`'Sub.v'`).
**Strings (found by the fuzzer, seed 2)**: a slot's string starts as the program's constant; the first `+=` makes a new string, later `+=` append in place. A class with no slot of its own
takes a COPY of the result, and when the owner's string is no longer the constant the append changes the owner's string too (probe `m4`, test `h13_static_str`). Native keeps a `lit` flag per slot.
An assignment of a non-literal string to a static field is refused (is it the constant or a new string?); `*=` etc. on a string static is refused.
Native: per class and visible field `inline ys::SSlot<T> ss_C_f`, `sget_C_f()`, `sset_C_f()`, virtual `ys_sget_f` / `ys_sset_f` for `obj`.

## 4. `for a, b in xs, ys`
The lengths of all collections are tested at every step (probe `m1`: a body that appends to / pops from one of them changes the number of rounds). Native: one index, `i < a.size() && i < b.size()`, the
variables are copies of the current elements. A collection that is a variable the body reassigns, a string the body changes, `skip` inside, a comprehension, a bigint element are refused.

## 5. The comprehension `[n * n for n in xs]` with `:=`
Kept as a refusal. The checker types `int * int` as `int`; the VM keeps a BigInt element in an untyped list, so `squares` is a `list[int]` statically and a list with a BigInt in it at run time. A proof of no overflow needs a bound on `xs` (the emitter already proves it for literal lists and ranges). The
other answer, element type bigint, needs the checker to type the comprehension `list[bigint]` and every later use to follow: not attempted, it would change the checker's typing for programs that pass today.

## 6. Singles
* `x++` / `++xs[i]` as a value: the target is read twice, so only pure targets (names, literals, `+ -`, indexes of those). Errors (index out of range, bigint stored into a list[int]) equal the VM's including position (test `h13_inc_value`).
* `x is in (a, b, c)`: an element of the SAME type with an equal value (`2.0 is in (1, 2)` is false, `true is in (1, 2)` false); scalars only; the empty tuple literal is not native (`h13_is_in_tuple`).
* `isConst(x)` / `isLocked(x)` (probe `m3`): isConst is `let const`; isLocked is `:=` (also with const) or a parameter; a loop variable is neither. Answered at compile time when the name is bound exactly once in the file (not with lambdas / comprehensions in the file).

## 1. Destructors
VM rules: table in `strict-mode-log-s10.md`. New measured facts (probe `d1`): a `let` in a loop body / `if` block is destroyed at the end of the block, also by `continue` / `break` / `return`; after a caught error the object of the `try`'s frame lives on; `return r.n` computes the value first.
Native shape: ONE class with `__destruct__` (not inherited), ONE construction, a `let` statement in a plain function (any block), the function not reachable from itself in the call graph (names; every method of a name; every magic method from everywhere), the object used only as a receiver, no `exit`, no lambda,
no strict imports, constructor and destructor only print, NO try with finally anywhere (the order of finally against the destruction of a local was not measured). With one object alive at a time the VM's orders (frame end forward, block end reverse, unwinding reverse, uncaught error forward) are all the same single event.
The 4 converted programs: `last_field_ref_block` (needs `@b.v` reference expression), `last_field_ref_dtor` (object in a list, `l[0] = Box(3)`), `tail_gc_calls` / `tail_gc_many` (cycles collected by the VM's garbage collector at an unpredictable time: cannot be matched) stay refused;
`r6_destruct_uncaught` (global object + local object, call in a top-level initialiser) too: several live objects need the real order table.

## 7. `YS_ATOMIC_RC`
`include/ylang/strict_rt.hpp` makes every translation unit refer to one marker symbol whose NAME says what is wrong, and `src/strict_rt.cpp` (the library) defines the one that matches its own policy. A program built with `-DYS_ATOMIC_RC` against a library built without it now has this line in the linker output:
`undefined reference to 'ys_rc_ERROR_program_built_WITH_YS_ATOMIC_RC_but_libylang_core_built_WITHOUT_it__build_both_the_same_way'` (and the opposite name for the other mismatch).
LIMIT: the linker still lists the `ys::throw_obj(...)` references after it (6 in the test, 48 over all programs): they are the same fault and cannot be removed from the output by the header; the first line to read is the one with `ys_rc_ERROR`.
To build everything with the macro: configure the library with the macro in its compile flags (`cmake -S . -B build_cmake -DCMAKE_CXX_FLAGS=-DYS_ATOMIC_RC`), rebuild `libylang_core.so`, and compile the generated C++ with `-DYS_ATOMIC_RC` too. Both sides must agree; a program built without the macro against such a library fails with the other marker name. (The CMake line was not run: I did not rebuild the library with the macro.)

## Refusal list of the converted programs (`scripts/to_strict.py --check "example programs" tests/transpile`, 44 programs that pass the checker with the VM's output)
Before (reproduced at the start): 26 native, 18 refused: `__destruct__` 4, return/break/continue inside try/finally 2, for over several collections 2 (`control_flow_loops`, `_b`), 1 each: `__copy__`, string method on a const variable, call in a top-level initialiser, statement kind (nested function), dict loop variable put in a list, `@x` as a value, `dict[str, dict[str, str]]`, `isConst`, `xs[i]++` as a value, `is in` with a tuple.
After: 31 native, 13 refused: `__destruct__` outside the shape 3 (`last_field_ref_dtor`, `tail_gc_calls`, `tail_gc_many`), reference expression 2 (`last_field_ref_block` now gets past its destructor, `references_and_copies`), nested function statement 2 (`r6_nested_func_global`, `rev_hostile_text`, which got past its finally), 1 each: `__copy__`, string method on a const variable, call in a top-level initialiser (`r6_destruct_uncaught`), dict loop variable put in a list, `dict[str, dict[str, str]]`, `is in` (the program also uses `(,)`, `<>` and a tuple of lists: still refused).
Converter table, of 219: pass checker 49, same output on the VM 44 (start 49 / 44), native 31, native equal to the VM 30 (start 26 / 25; the one difference is `r9_depth_search_by_name`, which prints the VM's stack depth: different by nature). 9 converted programs newly kept as `tests/strict/native/h13_*` (the other newly native ones already exist there as `h12_*`).

## Differences from the VM found (all fixed)
1. Static string field `+=` (fuzz seed 2, 5 programs): see section 3 (in-place append with the program's constant).
2. `xs[i]++` / `x++` on a list element: the VM's text for a bad index is `List index out of bounds`, the old native `++` statement (which became `+= 1`) said `List index out of range`. Found by the test suite (`h13_inc_value`), fixed with `ys::inc_check` for the statement and the value form (`h13_incmsg`). This difference existed before S13 for `xs[7]++` as a statement (the old emitter turned it into `+=`).
3. `return out` inside try/finally where `out` is a list: the VM returns the very list, so a change made by the finally block shows in the result (`[0, 1, 2, 99]`); native copies. Found by `h13_try_finally_types`; now such a return (a variable, element or field that is not a number, bool or object) is refused.
4. My own test runs: `transpile_check.py --write-expected` writes the VM's output and does not compare the native one: three of my first tests said "pass" under it and failed under `--expected`. All the numbers below come from compare runs.

## Bugs of the VM / old backend met (not fixed)
* VM, static string fields: `K1.t += "?"` can change the string of the PARENT class `K0` (the parent's string is appended in place once it is no longer the constant): `define class K0: { #public: let obj.t: str = "b" #protected: #private: }`, `define class K1: inherits K0: { #public: #protected: #private: }`, `K0.t += "!"` then `K1.t += "?"` prints `K0.t` = `b!?`. Matched natively, not fixed. (The same effect for a class that has read its parent's slot only: not probed further.)
* VM, `==` compares truthiness (known, W0018 warns).
* Old backend: the S12 bugs (`references_and_copies`, `last_field_ref_block`) were not touched.

## Results (final binary, built after the last code change `strict native: return of a shared list/string inside try with finally is refused ...` and the converted-test commit that only added tests)
* `bash tests/run.sh build/release/ymm`: first run (before the `++` message fix) 230 passed, 1 failed (`h13_inc_value`, fixed). Not re-run in full after the fixes: `bash tests/strict/native/run.sh build/release/ymm` (538 `.ymm` files, 28 of them `h13_*`) passed completely on the final binary: "all programs pass", each asserted `strict-native: yes`. `tests/strict/run.sh` (125 tests, includes the native folder) was part of the first full run (124 passed, 1 failed = the same program) and not repeated alone.
* Fuzz, VM against native (`scripts/strict_fuzz.py`, seed 131, 130 programs asked, `--ymm` drops what the checker or the native backend refuses): plain 124, `--classes` 130, `--errors` 130, `--dicts` 130, `--tuples` 130, `--s8` 130, `--s9` 130, `--s10` 130, `--s11` 124, `--s12` 130, `--s13` 130 (static fields, try/finally jumps, multi-collection for, `++` values, `is in` tuples, one-object destructors): 1,448 programs, 0 differences. Before that, seeds 1 to 4 of `--s13` on earlier builds found the static-string difference (section 3) and nothing else.
* `-O0` against `-O3` over all native files (`scripts/transpile_opt_check.sh`, JOBS=4): 538 same, 0 not.
* Sanitizers (`YS_LEAKS=1 scripts/strict_sanitize.py`, all native files): clean 537, 1 report (`obj_mutual`, the known reference cycle).
* Coverage (`--strict-report` of `tests/strict/ported/*.ymm ok_*.ymm types_*.ymm`): 31 of 34 native (start 30). Not native: `ok_dynamic_pragma`, `ok_import_from_dynamic` (dynamic by design), `ok_collections` (the overflowing comprehension, item 5).
* Instruction table (`scripts/strict_bench.py --runs 1 --no-vm --no-old --no-o0`, before = a build of `435df8b` with its own copy of the script and headers, after = this branch): 28 programs, 26 equal within 1 Mi, `errors` 4425 -> 4419 Mi (-0.13%), `bigint_fact` 162.04 -> 166.00 Mi (+2.44%, WORSE than 1%). The cause is not in the generated program: its C++ is byte-identical to the base build's, and the base headers with this branch's library give the same 166.0 Mi, the base headers with the base library 162.0 Mi; `perf` puts the difference in `libylang_core.so` (`BigIntObject::karatsubaMul`, `bigIntToString`: code I did not change, in a library that is 100 KB bigger because `strict_emit.cpp` is part of it). I did not find why a library with the same `objects.cpp` runs 4 Mi more instructions; a clean rebuild of both was not tried.
* `ymm --emit-cpp` of the 249 non-strict `.ymm` files of `example programs` and `tests/transpile`: exit status and C++ text identical to a build of `435df8b` (`build/s13/emitcmp.py`, 249 same, 0 different).

## NOT verified or not done
* Item 5 (overflowing comprehension): refusal kept. Items of 6 not reached: `__copy__`, string method on a const variable (needs a probe of which string methods mutate), `dict[str, dict[str, str]]`, call in a top-level initialiser, dict loop variable put in a list, `@x` as a value, nested function statement.
* Item 1: only the single-object shape; several live objects, objects in lists / fields, cycles, `finally` in a file with a destructor, destructors in methods, `exit`, are refused. No test of the order of a finally block against a local's destruction (not measured).
* `YS_ATOMIC_RC`: the marker was checked with one program (link fails with the named symbol when the macro differs, links and runs when it agrees at -O0, -O2); a full build of the library with the macro was not made, and the 48 reference errors are still printed after the marker line.
* `tests/run.sh` was run in full once (before the last fixes); after them I ran the native folder and the other proofs only.
* The fuzz generator `--s13` covers: scalar returns through finally, str / int / float statics, one destructor site; it does not cover returns of lists through finally, `skip`, a `finally` that changes a variable that is returned (only the one hand test), classes with several constructions.
* The `++` value form is only for pure targets; `xs[f()]++` is refused.
* Static fields: initialisers must be constant `+ - *` expressions of literals; `bool` statics are covered by one test only; reading a static through an instance expression after an instance attribute was set is impossible natively (the assignment is refused), but was not tried on the VM beyond `sf1`.
