# Transpiler review round (branch tp5/review)

Base: `e9e3fc7` (feature-transpiler). Acting on `docs/transpiler-review.md`. Regression programs: `tests/transpile/rev_*.ymm`
(they compare with the live VM through `scripts/transpile_check.py`). Measure with `build/cmp.sh`-style one-offs or the checker.

## Part A: correctness

| # | Item | Result | Test |
|---|---|---|---|
| 1 | declared types leaked by name between functions, blocks, loop variables | fixed | `rev_specs`, `rev_specs2` |
| 2 | named arguments evaluated in parameter order | fixed | `rev_named_order` |
| 3 | parameter names emitted raw | fixed | `rev_names`, `rev_names_main` |
| 4 | `//@envr` text marker and other text passes | fixed | `rev_hostile_text` |
| 5 | `__y_method_call` leaks `ValueExpr` nodes | fixed | (no output change; the nodes are on the stack, nothing to free) |
| 6 | exceptions through native frames | one difference found and fixed (destructor order while unwinding) | `rev_exceptions` |
| 7 | -O3 against -O0 | no difference in 151 programs (72 of `tests/transpile`, 79 examples and benchmarks) | `scripts/transpile_opt_check.sh` |

### A1 declared types per scope

`g_varSpecs`, `g_specOwner`, `g_lockedLets` are gone. The declared type of a binding is `NativeVar::si`, stored in the same
scope stack (`nativeScopes`) as the binding, so it ends with its block and a plain binding of the same name (parameter,
untyped `let`, loop variable, catch variable, lambda parameter, nested function, import) hides it; `topSpecs` holds
bindings made outside every block; `findSpec` answers with the innermost one and falls back to `topSpecs` (the VM does
enforce the type of a global assigned from a function: `rev_specs2`). `shadowWithEnv` and `bindPlain` reset the
entry. A `let x = y` that uses `x` on the right does not shadow before the value is emitted.

Verdict on every name-keyed or file-level `g_*` of `src/transpiler.cpp` (the 19 of the review are these plus the
local temporaries `g_int g_float g_bool g_str g_val g_arg g_view g_stack`, which are text fragments inside emitted strings,
not statics):

| global | verdict |
|---|---|
| `g_varSpecs`, `g_specOwner`, `g_lockedLets` | leaked between functions / scopes: replaced by per-binding `SpecInfo` |
| `g_globalNames` | reset in `prePass`; per program, correct |
| `g_fnNames` | reset in `prePass` and per `analyzeFunction`, saved around methods; per function, correct |
| `g_funcKey` | keyed by AST pointers: leaked into a second program of one process (pointer reuse); now cleared in `prePass` |
| `g_curFuncName` | set per function, never cleared: now cleared in `prePass` |
| `g_openSwitches`, `g_switchCounter` | balanced push / pop; now reset in `prePass` (deterministic output for a second run) |
| `g_ckName` | set and cleared around one store; now also reset in `prePass` |
| `g_loopInit` | constant marker object, fine |

`-t` runs once per process and the REPL does not transpile, so a second program in one process cannot happen today;
the resets make it safe.

### A2 named-argument order

The direct call of a user function passes one C++ argument per parameter. When two arguments have effects they are put into
temporaries; the temporaries are now evaluated in the order of the source (each piece records the source index of the
first argument it holds; defaults come last) and passed in parameter order. The text splitter that cut `argsStr` at
top-level commas is gone. Calls through `__y_call`, methods, constructors and spreads build a braced list, which C++
evaluates left to right (test cases for all of them).

### A3 names

Parameters of top-level functions are `a_<name>` (as method parameters already were); the C++ name of an overload is
`yfo<n>_<name>` (a user function `foo__ov1` used to collide with the second `foo`). Function names are `yf_`, locals
`y_<name>_<n>`, methods `m_<Class>_<name>_<n>`; classes, fields and methods are strings in the VM's object model, loop and
catch variables are Env names or mangled locals, lambda parameters are strings. Error messages, keyword calls and
reflection use the y-- name. Checked with 30 C++ keywords and runtime names in `rev_names`.

### A4 text that user code can reach

- Block restorers: the `//@envr<N>` suffix is replaced by a prefix `\x01<N>\x01` at the very start of the line. `cppStr` escapes every
  control byte, so no literal can produce it. The three line filters (two function bodies, `finalize`) only look at
  byte 0 of a line instead of searching for `"EnvRestorer "` anywhere.
- `wrapReturn` searched the text of a return for `throw OwnershipError`, `return _retVal;` and `return `: a string literal
  could contain them. The return emitter now records its shape in `lastRetKind`.
- A nested function's definition patched its lambda text with `code.replace(code.find("[current_env = __y_fresh_env()]"), ...)`:
  a default value could contain the text. The lambda now reads `pendingLambdaEnv` (and captures `pendingLambdaName`) when it starts.
- `argsStr.find("__y_missing_arg<")` replaced by choosing the helper name first.
- `cppStr` now escapes `?` (a trigraph such as `??/` is active under `-std=c++17`) and every byte >= 0x7f as octal.
- The remaining searches (`funcDef.find("current_env->set")`, `body.find("current_env")`, `globalDecls.find(...)`) can
  only make the output more conservative (keep an Env), never wrong.

### A5 `__y_method_call`

The nodes live on the stack (`std::optional<ValueExpr>[4]`, a vector above 4 arguments); nothing to free when the method
throws. One allocation per call (the argument pointer vector) remains: `MethodCallExpr` takes a vector.

### A6 exceptions

`rev_exceptions` covers `map`, `select`, `reject`, `reduce`, `partition`, `find`, `times`, a constructor that throws after
making an object, `__destruct__` during unwinding, a destructor that throws, `finally` with `return`, `break`,
`continue`, `finally` overriding a thrown error. Only the unwinding order differed: the VM pops slots top-down while an
error unwinds, so the newest local object dies first; `__y_release_env` always released oldest first (the right order for
a normal return). `EnvRestorer` and `__YEnvReg` now compare `std::uncaught_exceptions()` with its value at construction
and release newest first when an error is unwinding. A warning printed by a failing destructor shows `<input>` and no
excerpt natively (documented as a known difference; the checker does not compare stderr warnings).

### A7 -O3 against -O0

`scripts/transpile_opt_check.sh` compiles every program at both levels and compares output and exit status:
72 programs of `tests/transpile` (one is a compile-error test) and 79 of `example programs/` plus the benchmarks: all identical.

## Part B: cleanup

Deleted: `generateConstants`, `constantsBlock`, the constant pool block of every emitted file (`const_N` lines),
`__y_get_field`, `__y_env_ptr`, `__y_list_ref`, `__y_pos_count` (grep: nothing used them; `serializeValue` stays, the
import code uses it). `docs/transpiler-status.md` rewritten. `-t` writes `transpiled.cpp` and takes `transpiled_bin`
from the CMake runtime output directory (`YLANG_RUNTIME_DIR`, defined from `CMAKE_RUNTIME_OUTPUT_DIRECTORY`; CMake
uses the same variable for the target) instead of the string `build/release`.

## Part C: speed

Machine idle, best single run of `scripts/transpile_bench.sh` (VM seconds / native -O3 seconds; native is the generated
program, library built Release). "Before" is the tree after A and B.

| program | VM before | native before | VM after | native after |
|---|---:|---:|---:|---:|
| sieve, 2,000,000, list of bools (`prime_sieve`) | 0.45 | 0.46 | 0.46 | 0.23 |
| n_queens 1..10 (`bench/n_queens`) | 0.32 | 0.37 | 0.33 | 0.29 |
| 1,000,000 method calls | 0.21 | 0.17 | 0.22 | 0.17 |
| untyped loop, 10,000,000 steps | 0.29 | 0.08 | 0.28 | 0.08 |
| untyped `fib(32)` | 0.32 | 0.11 | 0.32 | 0.11 |
| dict, 200,000 entries | 0.39 | 0.22 | 0.41 | 0.18 |

Per change (measured after each build):

| change | kept | effect |
|---|---|---|
| C1 per-site cache for Env reads and built-in callee lookups (`__y_get_site`) | yes | n_queens 0.37 -> 0.30, dict 0.22 -> 0.19, sieve 0.46 -> 0.45 |
| C2 range loops with bounds of unknown type (`__YRangeLoop`) | yes | sieve 0.45 -> 0.37 (`for k in range(2, n + 1)`); nested untyped loops keep the variable out of the Env |
| C3 untyped int locals as native `long long` | no, design below | - |
| C4 list / dict index read and write fast paths | yes | sieve 0.37 -> 0.23 (VM 0.46: native is now twice as fast), dict 0.19 -> 0.18 |

### C1

`__y_get_site(__y_site<__COUNTER__>(), current_env, "name")` replaces `__y_get(current_env, "name")` for every variable
read that stays in the Env and for the callee of every call that is not a user function. The site keeps `Var*`, the Env the
lookup started in and `g_envShape` (bumped by any Env that gains or loses a name or dies; the VM's `OP_GET_GLOBAL` slots use
the same guard); a hit reads the value from the `Var` (const and lock flags as `Env::get` does), a miss walks the Env chain once.
Aliases, references and unbound names take the old path, so errors are the old errors. No static analysis of shadowing is
needed, which is why it is exact for locals, parameters, imports, `g_globalNames`, a later assignment and `delete`
(`rev_speed_builtins`, `rev_speed_rebind`).

### C2

When the bounds of `for i in range(...)` are not all native ints, the loop variable used to go to the Env and the range was
built by a call by name. Now (variable not assigned in the body, not reached by name) the variable is a boxed C++ local, the
arguments are evaluated once, in order, into `Value`s, and `__YRangeLoop` runs on `long long` when all are `INT` and the
`range` found by name is the built-in captured at program start (`__y_range_builtin`); otherwise it calls whatever `range`
is and walks the result with the old `__YLoop` (floats, BigInt, a step of any kind, a rebound `range`, errors). `skip` moves
the same index as before. Test: `rev_speed_builtins`.

### C3 untyped int locals as native (not done: design and blocking cases)

Goal: `let i = 0; ... i += 1` as `long long` with the VM's promotion to BigInt on overflow and a fallback when a non-int is
stored. Today an untyped local is native only if the analysis proves that no store can overflow; otherwise it is a boxed
`Value` whose int paths are already inlined (`__y_add(Value, long long)` and friends are a type test and a checked add).
A design that is exact: a `__YInt` local `{ long long i; Value *boxed; }` where `boxed != nullptr` means "this variable
holds something else now" (a BigInt after an overflow, a float, a string); every operation is
`boxed ? generic(Value) : checked-int-op(i), on overflow box the exact BigInt result`. Reads in a `Value` context give
`Value::Int(i)` or `*boxed`. This is exact because the slow path is the existing generic helper on the same values.
What blocks it in this round:

1. Every place that takes a boxed local (`__y_rd(x)`, `__y_assign_local`, `__y_iadd_to`, references `@x`, loop variables,
   the type-lock and const flags kept on the `Value`, `__y_release_env`, `delete`, closures-by-name through the Env) needs
   a `__YInt` overload or a decision "this declaration is not eligible": about 60 emission sites in `transpileStmt` /
   `transpileExpr` and the `LocalDecl` kinds in `analyzeFunction`.
2. Locals that are returned, passed as arguments, stored in containers or captured by `@` must be boxed again at each of
   those points (a copy per use), which can lose against the present `Value` local when the variable is mostly passed around.
3. The type analysis would have to prove "never a float / string" only to avoid the `boxed` test, not for correctness; the
   gain is therefore the removal of the `Value` construction and destruction per operation, which I did not measure;
   the review's 2-4 times is an estimate for fully native locals, which the overflow rule forbids.
A change this size needs its own round; nothing was done that could change a result on overflow.

### C4

`__y_get_index` answers a present int / string key of a plain dict in one lookup (a module, a missing key and every error
take the general path, which raises the VM's errors); `__y_set_index` stores into an in-range element of a plain list, or
into a dict with an int / string key, without copying base, index and value, calling the type checks only when the
collection has an element spec (`elemSpec`) and the reference-loop check only for a reference value; constants,
references as base, typed collections, out-of-range and non-int indexes take the old code. The emitter reads a boxed
local used as the base of an index in place (no `__y_val` copy) when the index expression has no effects. Test:
`rev_speed_index` (bounds, negative index, const list and dict, typed list and dict, a live `@l[i]` after `clear`,
missing keys, tuples, strings, nested lists).
`append` already had a fast path in `__y_invoke` (plain list, no element spec, not const).

## VM findings (not changed)

- `==` compares truthiness (`i == 1` is true for every non-zero `i`; `===` is the strict comparison), which surprised me
  while writing tests; VM and native agree. Not a bug.
- `delete abs` on a built-in and then calling it raises `NotCallableError: Object is not callable: NoType()` (not a NameError).
  Native behaves the same.
- `ch08/limit` and `ch14/depth4` recursion limits still differ by one level / by the VM's value-stack limit.

## Final corpus run

`transpile_check.py` over `example programs`, `tests/transpile` and `ylang-book-work/examples/ch*` (-O0, after A, B and C):
pass 3,817, runtime_diff 2 (`ch08/limit`, `ch14/depth4`, both failing in the reference run too), vm_skip 90, by_nature 4,
unsupported / cpp_error / native_crash / timeout 0. Compared program by program with `build/round3.json`: no program left `pass`.
The first run after A and B found three regressions that were fixed: `ch01/p5/n_add4000` and `ch01/p6/ops3900` (4,000-term
expressions overflowed the 8 MB stack of the transpiler once its frame grew; it now runs on a 512 MB thread stack) and
`ch01/p7/b06` (an uncaught error: the VM runs the destructors oldest first; newest first now needs an open try block).
`ch13/random_range` is random output: it passes or fails by chance (listed `by_nature`).
`bash tests/run.sh build/release/ymm`: 215 passed, 0 failed. `scripts/transpile_opt_check.sh`: 74 same, 0 differ.
