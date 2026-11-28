# Transpiler round 6 (`tp6/tests`)

Start: commit 7d09877. The VM is the reference; the VM was not changed.

## Part A: the VM regression tests (`tests/*.ymm`) against native

At 7d09877 the checker reported 16 `runtime_diff`, 1 `unsupported` (`bugfix_lang_spread_comp`) and 1 `cpp_error`
(`typed_collections`) on that folder. All 18 now pass. Each cause has a cut-down program `tests/transpile/r6_*.ymm`.

| test | cause | fix | repro |
|---|---|---|---|
| bugfix3_runtime_toplevel | assigning to a class name was accepted | `__y_assign` raises NameError "Cannot reassign class" for a global class | r6_class_reassign |
| bugfix4_front_nested_func | a function defined in a block was gone after the block | the definition is also set in the enclosing function's own Env (`_topenv`) | r6_nested_func_global |
| bugfix4_values_dup_kwarg | `f(x = 1, x = 2)` gave the "by position and by keyword" message | `__y_bad_kw` has a third state: repeated keyword | (the test) |
| bugfix5_front_misc | float // float above 2**63 wrapped; slice bounds of float / string type accepted | `float // float` is `long long` only when stored into a typed int, else a Value (BigInt); `__y_slice` checks its parts like OP_BUILD_SLICE | r6_return_int_overflow |
| bugfix5_objects_dunders | `__traverse__` returning an int gave another message | the for-each stream checks the result type like OP_TO_STREAM | (the test) |
| bugfix5_values_refs | `f(b = omit)` passed the Omit marker as a value | a keyword whose value is `omit` counts as not given | r6_omit_keyword |
| bugfix6_a_numbers | int against float above 2**53 compared as doubles | mixed `long long` / `double` comparisons go through `__y_lt` ... `__y_gte`, exact beyond 2**53 | r6_int_float_compare |
| bugfix6_b_fields, bugfix7_typed_int | `x++` / `x--` on a native int wrapped; on a typed Env variable it was not type-checked; `x += 1` on an object did not use `__increment__` | native int `++` / `--` are overflow checked (same error text rules as stores), typed Env `++` goes through `__y_typed`, `x += 1` / `x -= 1` with the literal 1 are compiled as `++` / `--` (the VM's OP_INCDEC), `i-- - --i` is sequenced, an untyped int that starts within 2**62 of the limit is not kept native | r6_typed_int_refs, r6_incdec_forms |
| bugfix6_b_import | `import Abs from Os` passed because `Abs` was already bound | the VM's scratch-scope check (`__y_import_scratch`) | r6_import_bound_name |
| bugfix_lang_dictref_incdec | see above (`c -= 1`, `i-- - --i`, `++big` at INT64_MAX) | see above | r6_incdec_forms |
| bugfix_runtime_destructors_crash | locals were destroyed while the uncaught error unwound | with no open try the scopes are kept alive (`__y_zombie_envs`) and die at the end, oldest first | r6_destruct_uncaught |
| bugfix_runtime_int_limits | an overflow in `return` of an `-> int()` function had the store message | the return position uses the "Return type mismatch" text | r6_return_int_overflow |
| bugfix_values_numbers | BigInt / int rounded twice; BigInt * float used a different algorithm than OP_MUL | `__y_div` leaves BigInts to the VM's exact quotient; BigInt * float runs OP_MUL itself | r6_bigint_float |
| stdlib_string_methods | a const variable's methods ran as if it were not const | a const receiver keeps its flag (`__y_const`) | r6_const_receiver |
| vm_super | error `line` / `col` were 0 | see "Error positions" | r6_error_positions |
| bugfix_lang_spread_comp (unsupported) | `o.f(*xs, **d)` | method calls build the argument list with the spread markers | r6_method_spread |
| typed_collections (cpp_error) | `let f: float() = 1` is an Env variable, but expressions read it as a native int | a typed let that is not exactly the declared type is `Value` in the type fixpoint | r6_typed_float_int_init |

### Error positions

The VM stamps an error with the position of the instruction that raised it; the native helpers raise errors at 0:0.
Only a program that reads `.line` or `.col` can see the difference (the uncaught-error `-->` line is not compared).
So: the driver looks for `.line` / `.col` in the source text (`CppTranspiler::posTracking`; `YMM_TP_POS=1` forces it).
Only then are operators, calls and assignments wrapped by `__Y_AT` / `__Y_AT_STMT` (defined in the generated file),
and the innermost wrapper fills in a position that is still 0. Other programs are emitted without wrappers: the
text of repeated statements must stay identical (the first version put the line number into every `println(1)` and
`ch01/p5/l3` stopped compiling in time). With `YMM_TP_POS=1` over `tests/`: 276 of 277 pass, the other reads stdin.
Not covered: `let` statements, errors raised by method calls without a position of their own, an overflow inside a
nested operator of a store into a typed int (it gets the store's position, as in the VM).

## Part B: `ch08/limit`

Native now matches (19,996 / 19,996). Two changes, about 6 lines: `__y_call` of a `FUNCTION` value takes one frame
(`__YFrame`), and a lambda body takes one (the VM has a frame for a lambda). Test: r6_depth_via_value.

## Part C: expected output for `tests/transpile`

`tests/transpile/<name>.expected` for the 88 programs (the 2 helper modules have none), in the text format of
`tests/run.sh` (output and error report together, then `rc=N`, normalised). `tests/transpile/run.sh [ymm]` builds each
program natively at -O0 through the checker's build cache and compares; `--update` rewrites the files from the VM. The
checker got `--expected` and `--write-expected`; the emit + compile step was moved into `build_native` and is shared
by both modes. Native output is compared after dropping what it cannot print (warnings, quoted source lines, the `-->`
line, `= help:` and `called from` lines, the VM's closing "Program finished" line).
`tests/run.sh` still runs the VM-comparing check of this folder, not the new script.

## Left, and VM findings

- Native recursion through function values deeper than about 500 levels fails with "Maximum recursion depth exceeded
  (500 nested native-to-VM calls)": every call of a function value re-enters `VM::run`, which refuses at 500. The VM
  itself runs such a recursion to 20,000. (`f(f, n - 1)` style code.) Fixing it needs a direct entry into a native
  function body that still does the VM's argument binding. Not done.
- The VM gives nested functions dynamic scope: `define function k()` inside `main` can be called from another
  function that `main` calls, while `main` runs (`other()` printing `k()`), and it is gone after `main` returns.
  Native keeps `k` visible in the enclosing function (and to nested siblings), not to other functions. Not changed.
- VM inconsistency (not changed): `int == float` above 2**53 is inexact (`9007199254740993 == 9007199254740992.0` is
  true) while `<`, `>` are exact (`>` is also true). BigInt * float has its own algorithm in `vm.cpp` OP_MUL that is
  not the one `EvaluateConstBinary` uses for the other operators; native now calls OP_MUL for that case.
- Language fact noted while testing: methods mutate by default, so `let const k = "x"; k.upper()` is a ConstError
  (`k.upper(false)` is fine).

## Not verified

- The position wrappers were only exercised by `tests/` (with and without `YMM_TP_POS=1`); no corpus program reads `.line` / `.col`.
- `ch08/limit` is matched in the two tests above; other programs that probe the depth were not looked for.

## Final counts

- `tests` (VM regression tests): pass 277, vm_skip 1 (reads stdin), everything else 0 (was 16 runtime_diff, 1 unsupported, 1 cpp_error).
- Corpus (`example programs` and book `ch*`, 3,840 programs in this worktree): pass 3,745, vm_skip 90, by_nature 5,
  runtime_diff 0, all error classes 0. `ch08/limit` passes. No program that passed in `build/round5.json` left `pass`
  except `ch13/random_range` and `ch13/u1` (random output, now in the by-nature table) and six files of `example programs`
  that this worktree does not have.
- `tests/run.sh`: 217 passed, 0 failed. `tests/transpile/run.sh`: 88 pass.
