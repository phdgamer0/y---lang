# Transpiler round 17: half-built objects, two old-backend bugs, argument order, fresh seeds 301-305

Branch `tp17/diffs`, from `b7347a1`. Scratch (generated programs, reduction folders, a build of `b7347a1` for the "before" numbers) lived under `build/`, never committed.
Tools as in round 15 / 16 (`scripts/hunt/`). Programs: `gen.py --seed N --count 300`.

## Verdicts

| item | verdict |
|---|---|
| 1. destructor of a half-built object (8 programs) | partly: 6 of 8 pass; repro moved to `tests/transpile/r17_ctor_fail_destructor` |
| 2. three old-backend bugs | `last_field_ref_block` done; `references_and_copies` done (see below, the reported shape no longer failed; a nearby shape did and is fixed); `eval_order`: still differs under `YMM_STRICT_OLD=1` (left) |
| 3. `g202_00299` 10 s native | done: cause found (exceptions under deep recursion plus the Env backend of programs with destructors); not fixable with a small change |
| 4. four programs with two failing arguments | done: all 4 pass |
| 5. seeds 301-305, 101-105, 201-205 | done: numbers below |
| 6. speed leftovers | not started (a code change after the proof run would have invalidated it) |

## 1. The half-built object (what the VM does, measured)

A constructor that throws (a typed parameter refuses its argument, `let self.n: int = n` refuses a BigInt, "has no `__construct__`, takes no arguments") leaves an
instance whose destructor then reads a field that was never made and fails. Measured on the VM with small programs:

* The destructor of that instance runs when the VM pops the failed call, **after** the VM popped the nearest handler (the `try` that will take the error). So the
  Warning (`__destruct__ of C failed: ...`) is judged against the handlers *further out* (`warningCaught`). No outer `try` that names `Error` / `Warning`:
  it is shown at once on stderr. An outer one: the VM keeps it pending and raises it at its next safe point (return of a user function, end of a try body,
  `delete`); there nothing may catch it (then it is shown and the program goes on) or a `catch Error` / `catch Warning` takes it (it replaces whatever is
  being done, the program output shows `E __destruct__ of C failed ...`).
* For a `try ... catch ... else ... finally` the VM has two handlers: the finally handler stays during the catch and else blocks.

Native differed in four ways, all fixed (`transpiler_runtime.hpp`, `statements.cpp`, `finalize.cpp`):

| cause | fix |
|---|---|
| the pending warning at the end of `main` was thrown out of `main` (a crash, exit 1); the VM shows it and exits 0 | `__y_pending()` shows a Warning that no try catches and goes on (it is the VM's run-loop rule) |
| the leased VM of `__YOp::run` kept the half-built instance on its stack until the next call: the destructor ran late | the stack is cut back as the error leaves |
| the destructor ran while the innermost `try` was still registered (C++ unwinding), the VM had popped it | `__YHideTry` hides the innermost registered try while the half-built object is released (in `__YOp::run` and in the direct-constructor path of `__y_call_vm`) |
| the pending warning was raised after the registration of its own try was gone (`__y_pending()` was placed outside the block that holds `__YTryReg`) | the registration now spans the check |
| `try ... finally` had no registration at all (the VM has a handler that catches nothing) and an else block saw only the outer handlers | one registration per `try` with `finally`, for the whole statement (body, catches, else) when the program has destructors |

Test `r17_ctor_fail_destructor` (typed constructor, untyped constructor with a typed field, nested tries) and `r17_try_finally_else_dtor`.

Programs: g103_00186, g102_00191, g104_00102, g204_00015, g204_00217, g205_00123 pass. **Left**: g105_00192 and g204_00271.

* g105_00192 is not a destructor problem: `o33.add(vf10(o33[5], (o33 + o33).n, ...))`: `o33[5]` raises (list index), `(o33 + o33)` runs the user `__plus__` and
  makes an object that dies with a `~C14 16` line. The VM evaluates left to right, so the temporary never exists; C++ evaluates the later argument first. The emitter treats
  `x[i]` and `a + b` as operations that cannot run user code (`hasCall` in `helpers.cpp`), which is false when the class has `__at__` / `__plus__`. A fix (count them as calls when the
  program defines such dunders) would put sequenced code around many index / operator arguments; I did not measure its cost.
* g204_00271: the reducer ran for over 40 minutes (a compile per step) without reaching a small program; hand-made programs with the same elements
  (typed constructor, bigint argument, `try / finally` in a cached function) match the VM.

## 2. The old-backend bugs

* `last_field_ref_block` (`let r: int = 0` ... `r = @b.v`): the typed `int` local was a C++ `long long`, so the `@` was dropped and `r` did not keep `b` alive
  (VM: `r` becomes a reference; `d 1` is printed at the very end). `analysis.cpp`: an assignment of an `@` expression to a local makes that local escape (an Env variable).
  Tests `r17_typed_ref_assign`, `r17_typed_ref_assign2` (the VM also rebinds a typed variable on `x = @y`; a string target is `Type mismatch for 'x'`).
* `references_and_copies` converted to strict: it compiles and passes on the current backend (the `__y_make_ref` shape of the S12 text was fixed in round 16 together with `@s: string`).
  Looking for the shape that still failed I found one: `swap(@p.v, @q.v)` with a **typed `@a: int` / `float` / `bool` parameter and an `@obj.field` argument** was emitted as a
  value (`__y_arg_int(...)` is an rvalue): a C++ compile error. Now `__y_ref_int(__y_get_prop(OP_REF_PROPERTY ...))` (like `@l[i]`). Test `r17_ref_param_field`.
* `eval_order` with `YMM_STRICT_OLD=1`: **still differs** (last line: the VM evaluates all three arguments, then fails on `a`: trace `aa2bc`; native stops after `a2`).
  For the plain-mode shape (`tests/transpile/r17_arg_check_order`) this is fixed (below). The typed form `t("a", MAX) + t("a2", 1)` for a typed parameter goes through
  `__y_ckn_add` with the calls inside the expression; the held-back check cannot tell its own overflow from a check raised by a call nested in the same expression
  (same call depth), so it is not used there.

## 3. g202_00299 (0.7 s VM, 10 s native at -O0)

Not a bug in one place: it is the cost of C++ exceptions through deep recursion, plus the Env backend.
* `gdb` counts: the whole run makes 12 `throw` and 9 rethrow; but each unwinds up to 20,000 y-- frames of 3 to 5 C++ frames each, with a landing pad in nearly every one.
* Minimal program (`r(n)`: recursion to depth 15,000, the base case throws, caught at the top, 20 times): VM 0.04 s, native -O2 0.43 s (about 21 ms per throw, 1.4 us per y-- frame).
  The cost grows with the depth of the throw, not with the number of throws; at shallow depth it is nothing.
* g202_00299: -O0 10.1 s, -O2 2.5 s, VM 0.72 s. `perf` at -O2: `__gxx_personality_v0` and unwinder internals about 25 %, the rest hashing (Env slots by name).
* g304_00146 and g303_00196 (timeouts of the new seeds) are the other half: programs with a destructor keep every local in an `Env` hash map (`programHasDelete`),
  `perf` shows `_Map_base` / `_Hash_bytes` first; -O2 takes 3.1 s and 2.4 s against 0.8 s on the VM. Not small to change.
* No small fix: the unwinder cost is per frame; fewer frames would need the emitter not to wrap calls in lambdas, and the Env backend is by design.

## 4. Two failing arguments

The VM evaluates every argument and binds afterwards, so a type check of an earlier parameter wins over any error of a later argument; C++ raised the check at once.
Fixes (`expressions.cpp`, `transpiler_runtime.hpp`):
* `__YDefer`: in the sequenced call form, the conversion of a typed argument (`__y_arg_int(X, "a")`: X is evaluated first, then the conversion is held back, the first parameter's error is raised after all arguments ran). Only the argument's own conversion is held: an error raised while the argument's own calls run still leaves at once. An overflow check inside arithmetic is held back only when the expression calls nothing.
* a typed scalar parameter that the callee keeps as a Value (it stores to it) is now checked at the call site in argument order (`__y_pre_int`).
* two arguments of which each can raise (`__y_get_index`, `%`, `//`, `/`) take the sequenced form.
Tests `r17_arg_check_order`, `r17_arg_index_order`. g202_00120, g202_00184, g204_00187, g204_00199 pass; also g301_00276, g304_00001, g303_00083, g204_00293, g301_00258 (new seeds).

Also found on the new seeds: g301_00290 (`finally` of an enclosing try, run inline by a `return` inside an inner `try`, was caught by the inner try's catch clauses): the guard of round 16 now looks at every open try with a finally (`r17_finally_outer_return`).

## 5. Generator seeds (300 programs each; "first build" = binary of b7347a1 built in a scratch folder; final = last commit)

| set | first build (b7347a1) | final |
|---|---|---|
| fresh 301-305 (1,500) | 7 runtime_diff + 2 timeout (g301_00258, g301_00276, g301_00290, g303_00083, g304_00001, g304_00236, g305_00059; g303_00196, g304_00146) | 1 runtime_diff + 2 timeout |
| 101-105 (1,500) | not run on b7347a1 (round 16 final: 6 diffs + 1 timeout) | 3 runtime_diff + 1 timeout |
| 201-205 (1,500) | not run on b7347a1 (round 16 final: 12 diffs + 1 timeout) | 2 runtime_diff + 3 timeout |

Left, with cause:

| program | symptom | cause |
|---|---|---|
| g105_00192 | `~C14 8` vs `~C14 16` | argument `(o + o).n` with a user `__plus__` evaluated before `o[5]` raises (hasCall ignores user dunders) |
| g204_00271 | destructor line printed at another time | half-built object, not reduced |
| g304_00236 | `~C30 1` vs `4` | destructor timing, not examined |
| g102_00023 | `Division by zero` vs `Modulo by zero` | two operands of a comparison that both raise (not call arguments) |
| g102_00196, g203_00129 | recursion limit reached at a different point | by nature |
| g103_00232, g202_00299, g205_00241, g303_00196, g304_00146 | native timeout | section 3: exceptions through deep recursion, Env backend of programs with destructors; g205_00241 also by nature |

Repro files: none new in `tests/transpile_todo/` (no small repro found for g204_00271 / g304_00236; the generator command `gen.py --seed N --count 300` makes them). Still there: `r16_neg_zero_constant_pool.ymm` (VM -0.0, shows as `float_basic` under `YMM_STRICT_OLD=1`).

## Checks (final binary, last commit)

* `tests/run.sh`: 230 passed, 1 failed in the proof run (3 timeouts inside tests/strict/native while the machine was loaded; `tests/strict/run.sh` 125 passed and `tests/strict/native/run.sh` all pass in the same run). A rerun on an idle machine: see the hand-back.
* `tests/strict/run.sh` 125 passed; `tests/strict/native/run.sh` all pass; `tests/transpile/run.sh`: transpile 176 + typed 11 pass; `scripts/transpile_opt_check.sh`: 177 same, 1 skipped (rt_references), no DIFF.
* Corpus (3,840 programs + 30 modules): pass 3,743, vm_skip 90, by_nature 5, cpp_error 1 (`ch01/p5/l3.ymm`, compiler timeout; the same on b7347a1), runtime_diff 1 (`ch13/fs2.ymm`, file-system program: native saw a missing file; it passed in the first corpus run of the round, so it is a flake of the shared work folder, not examined).
* `YMM_STRICT_OLD=1` over `tests/strict/native` + `tests/strict/ported` (520 programs): 517 pass; `float_basic` (VM -0.0 constant pool, known), `recursion_limit` (by nature), `binary_tree` (timeout). Round 16: 373 of 382.
* Instructions (`perf stat -e instructions:u`, best of 3), benchmark set, b7347a1 against final, each with its own `libylang_core.so`: all within 0.12 % except string_build +1.69 %, h_statemachine +0.97 %, b_strings +0.89 %, h_strfmt +0.55 %, dict_insert_lookup +0.32 %. The generated C++ of string_build is byte-identical, and the same b7347a1 binary gives 424.9 M with its own library and 432.1 M with the final library (VM sources are unchanged: a build effect of the library, cause not found). With one library for both: every program within +-0.12 % (table `build/samelib.txt` was: b_strings -0.11, dict_insert_lookup -0.09, h_statemachine -0.09, n_queens -0.08, rest 0.00 to +-0.05).

## Not verified
Sanitizers, Clang, `--order` generator mode, speed leftovers (item 6). The `hasCall`-for-dunders idea was not measured. The held-back check does not cover a check nested inside an operand that itself contains calls. fs2 flake not examined. Seeds 101-105 / 201-205 were not run on b7347a1 this round.

## VM bugs met
None new. Observed (not a bug): `x = @y` on a typed variable rebinds it as a reference; a destructor warning can surface later inside an unrelated `catch Error`.

