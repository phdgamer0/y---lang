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
| 5 | `__y_method_call` leaks `ValueExpr` nodes | fixed | (no output change; ASan-free by construction) |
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
