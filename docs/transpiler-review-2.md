# Transpiler review 2 (independent, commit 23ca555)

Method: about 70 probe programs (capture, class caches, Env-free functions, read-only parameters, typed bindings, integers, strings, driver),
each run in the VM and natively with `scripts/transpile_check.py`; 30 of them also through `scripts/transpile_opt_check.sh` (-O0 against -O3:
30 same, 0 different) and 23 through ASan+UBSan (-O1, generated code and header; no report). No source was changed. Minimal programs for the
bugs are in `tests/transpile/todo/`. Note: the checker counts a program that fails to compile in both VM and native as `pass`; my probes
were checked by hand for compile errors.

## 1. Reproduced bugs (most serious first)

### B1. Read-only parameter: an element's operator method can write the caller's list (silent wrong result)
- Program: `tests/transpile/todo/ro_param_dunder_alias.ymm`. VM `5 99 / 5 98 / 5 97`, native `99 99 / 98 98 / 97 97`.
- Cause: `RoWalk` (`src/transpiler/prepass.cpp:266`) accepts BINARY, TERNARY, `if`/`while` conditions, `length(p[i])`. All of these run user code when
  `p[i]` is an object: `__plus__` (and any binary dunder, `__less__`, `__equals__`...), `__to_bool__` in a condition, `__count__` for `length`,
  `__at__` for `p[i][j]`. The call site (`src/transpiler/expressions.cpp:228`) passes the caller's list without a copy and `__y_shallow_ro`
  (`include/ylang/transpiler_runtime.hpp:1573`) only checks that `abs`/`length` were not rebound. If that dunder writes the caller's list (through a
  global, a field, the argument itself), the callee sees the change; the VM's copy would not show it.
- Only the three dunder paths above were confirmed. A destructor cannot be triggered by the callee's own assignments while the caller's list still holds the object.
- Severity: wrong result silently. Needs an element with operator methods that mutate shared state: rare, but the "only reads" claim is false.
- Fix idea (not done): refuse `ro` when the body has any BINARY / condition / `length` / index whose operand could be an INSTANCE, or check at run time that
  the list holds no INSTANCE (a scan per call costs about as much as the copy it saves).

### B2. `x++` on an untyped local initialised from another int variable at INT64_MAX raises instead of growing into a BigInt (wrong error)
- Program: `tests/transpile/todo/incdec_copy_of_int_max.ymm`: `let M = 9223372036854775807  let a = M  a++`. VM `9223372036854775808`; native dies with
  `TypeError: Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)`.
- Cause: `src/transpiler/analysis.cpp:~695-702`. `x++` on an untyped int is "treated as non-overflowing (2^63 steps)" and stays `long long`; the one
  exception checks only `d.init->type == NUMBER && |val| >= 4e18`. An init that is another native variable (or any expression of native type) is not checked.
  Also `let b = a` after `a` holds a literal at the limit (`v2` probe: `b++` in a loop gives the same error).
- Severity: crash with the wrong error (a correct program dies). Needs a value within 2^63 of the limit; realistic only for overflow demos and hash code.
- Same family: the 2^63-step assumption is false for a variable that starts from any computed value near the limit (`let x = 4611686018427387904 + 4611686018427387900` was
  handled, because the type became Value; checked in `v4`).

### B3. `+=`, `*=` on a `let c: int` that lives in the Env skip the type lock (silent wrong result)
- Program: `tests/transpile/todo/typed_int_compound_assign_overflow.ymm`. VM `Type mismatch for 'c': expected int(), got bigint()`; native prints `9223372036854775812`.
- Cause: when a typed int is also used with `c++` and starts at a literal >= 4e18, the declaration is demoted to a Value in the Env (`analysis.cpp:701`). The
  statement `c += 5` is then emitted as `__y_assign(current_env, "c", __y_iadd(__y_get(current_env,"c"), 5))` with no `__y_typed(...)` (the `++` statement does have it),
  so the BigInt is stored. `c = c + 5` (probe r2) and `c += 5` without `c++` (q10) are correct. Probes r1, r3 (`*=`), r6 (function, `+=` twice) all differ.
- Severity: wrong result silently (a program that relies on the TypeError, or one that then prints a BigInt where the VM stopped).

### B4. Default value that writes through a `@` parameter is lost (silent wrong result)
- Program: `tests/transpile/todo/ref_param_default_uses_ref.ymm`: `define function f(@x, y = g(@x))`, `g` adds 10 to `@x`; `f(@a)` with `a = 1` and body `x = x + 1`.
  VM `0 12`, native `0 2` (also with the recursion `y = f(@x, 0) if x > 0 else 5`: VM `0 3`, native `0 2`; and without a function value).
- Cause (not traced to the line): a default that mentions an `@` parameter is evaluated in a way that does not alias the caller's variable; see the default
  handling in `src/transpiler/expressions.cpp` around the `pieces` loop (~line 240-330) and `cppParam` in `classes.cpp`.
- Severity: wrong result silently. Rare construct.

### B5. `ymm -t` with several runs at once builds the wrong executable (silent wrong binary)
- `tests/transpile/todo/driver_concurrent_t.sh`: three `ymm -t` runs started together on three different programs; all three executables print the output of
  one program ("prog 3" three times). Cause: `src/yrun.cpp:596-605`: every run writes `<build>/release/transpiled.cpp`, builds the one `transpiled_bin` target, then copies it
  (no lock, no per-program name). Also a second run can overwrite `transpiled.cpp` while the first is compiling. The installed layout (`c++` directly into the output name) is
  not affected (checked: three correct binaries).
- Severity: silent wrong result of a build tool; only for parallel builds (make -j, test scripts) in the source-tree mode.

### B6. `ymm -t` builds a shell command from the source path (command injection, installed layout)
- `tests/transpile/todo/driver_path_injection.sh`: a file named `$(touch PWNED).ymm` runs `touch PWNED`; a path with `"` makes the command fail.
  `src/yrun.cpp:~580-586` quotes with plain `"` and calls `system()`. The source-tree mode has no path in its command (only the build dir), so a path with spaces, `'` and `"`
  works there (checked).
- Severity: security, low (the user runs the tool on their own file names; matters for build servers that compile untrusted names).

### B7. A read of a deleted variable returns `NoType` natively and `None` in the VM (cosmetic / wrong output)
- `tests/transpile/todo/deleted_local_read.ymm`: `let loc = 1  delete loc  return loc`; VM prints `None`, native prints `NoType`. The VM's OP_RETURN converts NOTYPE to None;
  a native function returns the NOTYPE as is (the conversion `__y_finish_return` only exists on the call-through-value path).
- Severity: cosmetic, only programs that read deleted variables.

### B8. Destructor timing of unreachable cycles differs (cosmetic / nondeterministic)
- `tests/transpile/todo/gc_cycle_destructor_timing.ymm`: after 120,000 two-object cycles, the VM has run 199,858 destructors, native 149,610. The collector has a different schedule
  (`__y_gc_threshold = 50000` and `__y_gc_seen`). Programs that count destructor runs of cycles are not reproducible between VM and native. Acceptable by nature, but not listed in BY_NATURE.

### B9. Smaller driver findings
- `ymm -t file.ymm -o name` ignores `-o`: output goes next to the source (`name.cpp` and the stem). `--emit-cpp -o` does honour it.
- `ymm -t` on a source in a read-only directory prints `Internal C++ Error: filesystem error: cannot copy file: Permission denied [build/release/transpiled_bin] [...]` after a
  "Successfully transpiled" line; it leaves the .cpp it had written, exit code not checked here.
- Native uncaught-error output on stderr has no source line, caret or `in main()` trace (VM prints them); stdout and exit code are equal (checked `exit(7)`, error, assert, throw, `input()` at EOF).

## 2. Suspected, not reproduced
- Capture assumes the first call of the target inside the instruction's run is the intended one. Default values that call the same function, the same class, `+` on the same class, a
  cached function (`cap1`-`cap4`, `d1`, `d5`, `d6`) all gave correct results, so something filters nested calls (the default chunks run in a nested run, or `cap->hit` is set
  by the outer call first). I did not read why; B4 is a different cause (aliasing), not capture. Not proven safe.
- `__YOp` class caches key on the class pointer plus `g_classEpoch`. If a class object could be freed and another allocated at the same address with the same epoch the cache would hit wrongly. I could not
  create or free a class at run time (top-level only), so not reachable today.
- `__y_shallow_ro` compares a global's `value.ref` with the saved built-in: a program that rebinds `abs`/`length` through a local `let abs = ...` in an inner scope was not tested beyond the final probe line of `r1`.
- `RoWalk` also allows `p[i]` as `return p[0]` when `p[0]` is a list: the result aliases the caller's inner list; equal to the VM only because the VM's copy is shallow (owner's rule). If a future change deep-copies, this breaks.

## 3. Checked and found correct
- Capture: wrong types, too many / missing / duplicate keyword arguments in try/catch repeated 5 times then a correct call (state restored); `finally` with return and with `return` inside; exceptions through 4 captured levels; destructors running during a call;
  function value replaced while it runs; overloads at one site (typed, untyped, mixed, keyword); `__traverse__` callbacks and raising mid-iteration; cached function that throws; `@` parameter with plain value (error) and reference; `__call__`; constructors and `__plus__` with defaults calling the same class/function.
- Class caches: one site with 4 classes; method replaced on instance and on class at run time; a field shadowing a method then deleted; inherited method overridden after instances exist (`B.f = ...` does not change `A` instances, as the VM); `#private`/`#protected` from inside and outside the class at the same site; const object; typed, locked and const fields written through one site; BigInt growth of a typed field; `__at__`/`__put__`/`__count__`/`__equals__`/`__to_bool__`.
- Env-free functions: global defined after the function, global rebound, global deleted during the call, shadowing by a caller's local, nested function and lambda reading a global, import inside a function, local rebinding an imported module name, `delete` of a local and re-`let`.
- Typed bindings per scope (nested blocks, loops, comprehension, catch variable, switch-free shadowing, typed global shadowed by untyped local and the reverse, typed parameter shadowed by `let`); parameter names `int`, `auto`, `double`, `long`, `template`, `namespace`, `static`, `register`, `y_a_1`, `current_env`, `tmp`, `_tv`, `__op1`, `_a`; variables named `Value`, `Env`, `std`; named arguments evaluated in source order with side effects; defaults using earlier parameters.
- Integers: overflow in `+ - * ** << ~`, `abs`, `-`, `/ -1`, `% -1`, `1 << 64`, `-1 >> 70`, negative shift error, `/ 0`, `% 0`, float mixing at 2^63, range bounds above 2^53 (error), float step, negative step, loop variable and bound modified in the body, typed counters near the limit (`c = c + 5`, `*=` with no `++`), 30! and 2^70 loops, list/dict element `+=` at the limit.
- Strings: embedded quotes, backslashes, `??=` trigraph text, NUL, `\x`, `\u`, 4-byte UTF-8, `*/` and `/*`, `%s %d %%`, braces in f-strings and nested quotes in f-string expressions, text like `__YMARK__ @@ %%LINE%% #line`, a 200,000-character string.
- `-O0` against `-O3`: 30 programs equal. ASan/UBSan: 23 programs, no report.
- Driver: paths with spaces, `'`, `"`; names `1abc`, `class`, `int`, `while`, `main`; exit codes (`exit(7)`, error, assert, throw); stdout/stderr flush order with `print` without newline then crash; `input()` at EOF; stale `.cpp` is replaced; installed layout, three parallel runs.

## 4. Speed

`scripts/transpile_bench.sh` (VM s, native -O3 s, ratio = native/VM, below 1 is faster):

| program | vm | native | native/vm |
|---|---:|---:|---:|
| comprehension | 0.07 | 0.07 | 1.03 |
| dict_insert_lookup | 0.39 | 0.18 | 0.47 |
| fib_typed | 1.30 | 0.11 | 0.09 |
| fib_untyped | 0.31 | 0.11 | 0.35 |
| float_loop | 0.21 | 0.01 | 0.06 |
| list_build_sum | 0.33 | 0.10 | 0.30 |
| loop_sum_untyped | 0.27 | 0.07 | 0.27 |
| loop_sum | 0.93 | 0.03 | 0.04 |
| method_calls | 0.21 | 0.10 | 0.47 |
| nested_loops | 0.42 | 0.14 | 0.34 |
| n_queens | 0.33 | 0.23 | 0.69 |
| prime_sieve | 0.46 | 0.22 | 0.49 |
| string_build | 0.06 | 0.03 | 0.55 |
| while_loop | 0.94 | 0.02 | 0.02 |

My new programs (`build/probe/bench`, same ratio; outputs equal in the checker):

| program | what | vm | native | native/vm | speed-up |
|---|---|---:|---:|---:|---:|
| b_trycatch | 300,000 try/catch/finally, a third throw | 0.20 | 0.63 | 3.12 | 0.32x (SLOWER) |
| b_recobj | build and count a binary tree of objects, depth 14, 10 times | 0.32 | 0.59 | 1.88 | 0.54x (SLOWER) |
| b_listops | comprehensions, sorted, sum, max, `list.map(lambda)` on 200,000 | 0.20 | 0.24 | 1.23 | 0.83x (SLOWER) |
| b_strings | string methods on 20,000 words x 20, dict counts, string `+=` | 0.52 | 0.50 | 0.96 | 1.04x |
| b_untyped | collatz on untyped ints, 60,000 starts | 0.72 | 0.57 | 0.79 | 1.27x |
| b_objlist | 1,000 objects, 2,000 `step()` calls each (fields read/written) | 0.91 | 0.49 | 0.54 | 1.9x |
| b_dictlists | dict of lists, 200,000 appends | 0.17 | 0.10 | 0.58 | 1.7x |

Not clearly faster (under 1.3x): b_trycatch, b_recobj, b_listops, b_strings, b_untyped, comprehension (1.03 ratio), n_queens (1.45x), string_build (1.8x).
Profiles (`perf`):
- b_trycatch: 15% in `_Unwind_Find_FDE` and `__gxx_personality_v0`: C++ exception unwinding (a VM throw is cheap, a C++ throw about 2 microseconds a frame). Each `throw` crosses at least the try block and the helper.
- b_recobj: `VM::run` 11.6% plus `Sp_counted_base::_M_release` 16%, `Value` copy 9%, `vector<Value>::push_back/resize` 7.5%: every `N(...)` goes through a VM constructor instruction (`__y_enter_direct`, argument vector, frame), and `n === None` calls `__y_find_dunder` (1.4%). Constructors are not native.
- b_listops: `VM::run` 7.8%, malloc/free 13%, `quickenChunk` 4% (the lambda given to `map` is run by the VM per element), sort comparisons through `lessValue`.
- b_strings: shared_ptr refcount 10.5%, `__y_method_call` + `extDispatch` + `Resolve_methods` 14% (string methods are resolved by name per call), string `==`.

## 5. Code quality
- (L) The capture mechanism (`__y_capture` global pointer, trampoline, `__y_enter_direct`, the finish-return chunk built with `new Chunk()` per call that needs a return conversion; I did not check whether `FunctionObject` frees it, if not it leaks one Chunk per such call, see `__y_finish_return`, `include/ylang/transpiler_runtime.hpp:~1925`) depends on VM internals (`singleArgCache`, `cache`, `StackRefObject`). Any VM change to binding breaks it silently; the tests only cover what the corpus uses. Size L to replace with a VM API "bind arguments and return the frame without running".
- (M) `RoWalk` and the type inference (`analysis.cpp` `exprType` fixpoint) are separate whitelists of "what is safe" with ad-hoc exceptions (`4e18` literal, the 2^63-step assumption, `abs`/`length` not rebound). B1, B2, B3 are all holes in such exceptions. A whitelist whose rules say "this cannot run user code" must be derived from one place (a pure/effect predicate on Expr), not repeated. Size M.
- (S) `-t` driver: per-run work directory instead of shared `transpiled.cpp`; no `system()` string with user paths (use `execvp`/`posix_spawn`); honour `-o`. Size S.
- (S) The shared Env-resident typed variable assignment is emitted in several places (`__y_assign` after `__y_iadd`, `__y_typed` only in some): one helper `assign_typed(name, value)` would remove B3. Size S.
- (M) Ordinary object-heavy code is slower than the VM (b_recobj) because constructors and operators cross into the VM. A native constructor path (allocate instance, run body, no VM instruction) would be the next 2x. Exceptions (b_trycatch) need a non-throwing path for `throw` caught in the same function.
- Static state: `__y_capture`, `__y_depth`, `__y_live_envs`, `__y_zombie_envs`, `__y_gc_*` are `inline` globals; fine for a single program run, but `-t` transpiling twice in one process was already handled in the prepass (`g_*` cleared).

## 6. Not checked
- Round 7/9 capture with a function value replaced while it runs inside a constructor (`__construct__`) and with generator-like `__traverse__` combined with `finally` returning a value: tested only singly.
- `__YOp` caches with two classes of the same name from two modules (the module probes need multi-file setup; not written).
- Native range loops with bounds that overflow int64 and `step` modified by the body beyond the cases listed in section 3.
- Programs with `import` of user modules through `-t` (corpus covers it; I did not attack it).
- Memory use and leaks over long runs (only the one-Chunk leak found by reading); no valgrind/leak check (ASan ran with `detect_leaks=0`).
- UBSan was run at -O1 only on the 23 probes; the whole corpus was not re-run under sanitizers.
- stdin handling beyond `input()` at EOF; very long (>1 MB) string literals in generated C++; `ymm -t` with a stale `transpiled_bin` after a failed C++ compile (the failure path returns before the copy, so no stale copy was seen).
- The effect of `perf` on `-O0` builds; all speed numbers are `-O3`.
