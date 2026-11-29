# Transpiler round 13 (`tp13/hunt-fixes`): the findings of `docs/hunt-transpiler.md`

Start: 3b51fd1. Step 0: all 18 repros of `tests/hunt/transpiler/` still differed at 3b51fd1 (17 native-vs-VM, 1 VM parser).
Now: every repro is a passing test `tests/transpile/r13_*.ymm` (+ `.expected` from the VM) and was removed from `tests/hunt/transpiler/`.

## A. Evaluation order
Cause: operands were put into one C++ call (GCC: right to left), variables read lazily; only two operands that both called code were ordered.
Rule (`helpers.cpp`: `trivialOperand`, `seqNeeded`, `hoistValues`): if one operand of a construct can run user code (`hasCall`: call, method
call, `++`/`--`, comprehension with a call) and at least two operands are not trivial (literal, constant, C++ local nothing else reaches), every
non-trivial operand is evaluated first, in source order, by value, into a temporary. Pure built-ins (`length`, `abs`, `min`, `max`, not rebound)
do not count as code. Applied to: binary operators (also in conditions: `transpileCond` no longer bypasses it), direct calls (pieces ordered by
source index, `__y_env_val_ref` read by value), method calls (receiver, then the braced argument list), generic calls (VM order: arguments, then
a callee expression), index, slice, range, dict comprehension (key before value), `x op= f()` (target read first), `a[i()] op= v` and
`o.f op= g()` (base and index evaluated once, element read once), compound assignment to Env variables. Literals, collection literals and f-strings
were already ordered (braced lists). Where nothing can run code the emitted C++ is unchanged: the 18 programs of `tests/transpile/bench` give the
same C++ except the three that use comprehensions (see B).
Not covered (decision): two operands that can only raise (`l[9] + m[8]`: which error wins); user dunders (`__plus__`) that write state read by a
sibling operand; `x += f()` on an `@` reference parameter.
Tests: `r13_order_operators`, `r13_order_calls`, `r13_order_assign`.

## B. Arguments not copied
Cause: three binders copied LIST/SET/TUPLE/DICT only; the VM's binder does `shallowCopy` of anything with storage (also string, vector) and a callback
element of `map`/`select`/... is a `freshConstant` (deep copy of a container) first. Now one helper `__y_bind_copy` in the three binders and
`__y_fresh_const` for the element. By-value arguments are copied after all arguments are evaluated (VM binder order). Comprehensions walk the live
list through `__YLoop` (no copy of the loop variable, as the VM): appended elements are seen, `clear()` ends the loop.
Tests: `r13_args_copy`, `r13_comprehension_live`.

## C. Typed int parameter
`b -= v`, `b *= v`, `b /= v` with a non-static right side: `b = __y_to_int(<VM arithmetic>)` (lock errors, no UB, no integer `/=`).
`__y_to_int(BigInt)` gives the VM's "no growing into a BigInt" text. Stores of another static type into typed natives (`b = 2.5`) raise the lock error
(`__y_lock_float/bool/str`). Intermediates of a checked store are computed in 128 bits (`__y_w_*`), only the outermost operator checks (`__y_wf_*`):
`x = (MAX + c) - c` works. Limit: more than 128 bits of intermediate still raises.
Test: `r13_typed_params`.

## D. Const and lock flags of arguments
`__y_shallow` kept clearing the flags of a scalar; the VM keeps them. Parameters are bound with `__y_bind` (flags of the argument join), stored with
`__y_assign_param` (honours them), call sites pass const / locked variables with `__y_flagged` (also list literal elements). Typed native params record
their lock. Limit: a const argument passed to a typed NATIVE parameter (`f(x: int)`) does not make that parameter const.
Test: `r13_const_lock_args`.

## E. `finally` skipped by a no-unwind jump
The catch and else blocks of a try with `finally` push a blocked entry on `ntTryStack`: calls there unwind normally. Test: `r13_nt_finally` (all positions).

## F. Crash / compile errors
`-1` and other negative literal defaults are plain (direct call); `exprType` and the emitter share `genericUserCall`, so a typed call that goes
through `__y_call` is no longer typed `long long`. A loop body that declares a locked or const `let` (or any `let` in a program with destructors) gets
an `EnvRestorer` per iteration. Test: `r13_defaults_and_loop_lets`.

## G. Destructors
`EnvRestorer` releases newest first (blocks; functions stay oldest first), temporary receivers of `.field` / method calls die at once, the ordered
binary of a program with destructors destroys its operands left first. Programs without destructors emit the same C++. Test: `r13_destructor_order`.

## H. Markers
The no-unwind marker is now `\x04NTCALL\x05`; `\x02` / `\x03` stay the lambda Env markers. Test: `r13_markers`.

## I. Parser
`parseTernary` stops its `else` scan when the bracket that holds the `if` closes. Test: `tests/parser_comprehension_filter_else.ymm`.

## J. Generator programs
`g1_00175` and `g1_00139` pass now. `g1_00098` (a `-> int` function that returns a BigInt: VM raises the return mismatch, native goes on) and
`g2_00115` (error text of an `i97` / `i9` store) still differ and are not minimised.

## Results
See the report of the agent for the corpus counts. Depth probe: unchanged from 3b51fd1 (`magic_incr` 248 of 500 is the same at 3b51fd1).
