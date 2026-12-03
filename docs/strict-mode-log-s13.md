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

RESULTS_PLACEHOLDER
