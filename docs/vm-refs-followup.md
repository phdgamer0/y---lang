# VM audit follow-up: native references, nested functions, reference holes

Branch `vm/refs-followup`, base `2c53a6e`. Follows `docs/vm-audit-refs-fold.md`.

## 1. Memory safety in native code

Both crashes of the audit (`ref_fuzz` seeds `f2`, `f24`) have one cause: a callee's by-reference parameter was bound as a raw pointer to the
caller's variable (`Var::alias`). `refs.append(@y)` in the callee copied that raw pointer into a list; when the caller's block ended
(`Env::~Env`) the pointer dangled (`valueToString` / `VM::markValue` read freed memory).

Fixes (`include/ylang/transpiler_runtime.hpp`):
- `__y_bind_refparam` keeps the reference object of the argument (it knows when its variable died); for a variable reference it also keeps the
  raw pointer for fast reads. `__y_make_ref` / `__y_arg_val` hand on the reference object, never the raw pointer, when there is one.
- `__y_hooked_ref` (the call site of a `Value&` parameter) passes a reference object for a variable of a scope that can end.
- Cost: a by-reference call of a plain local costs one reference object. Microbenchmark (2M iterations of `inc(@c)` and `swap2(@p, @q)`,
  4M calls, -O2): 1.03 s before, 2.57 s after. Native-typed (`int()` ...) references are not affected.

Proof, ASan + UBSan + detect_stack_use_after_return build of every native program (`build/run_asan_native.sh`; `transpile_check.py` with
`YMM_CHECK_CXXFLAGS=-fsanitize=address,undefined`, which now summarises a report in the result; `YMM_CHECK_TIMEOUT`):

| set | before | after |
|---|---|---|
| `ref_fuzz` seeds 1-300 | 185 reports (175 heap-use-after-free in `valueToString`/`printValue`, 10 in `VM::markValue`), 39 timeouts at 10 s | 0 reports, 0 timeouts, 300 pass |
| `ref_oracle` seeds 1-300 (native) | not run | 0 reports, 300 pass |
| `fold_fuzz` seeds 1-300 (native) | not run | 0 reports, 300 pass |
| `tests/transpile` | not run | 0 reports; 186 pass, 9 `*_depth_*` programs differ only by ASan's stderr line `ASan is ignoring requested __asan_handle_no_return` (deep recursion on the program's own big stack; ASan limitation, no error) |

(The audit saw 2 crashes without ASan; without ASan the base native build crashed on 11 of the 300 programs.)

## 2. Native agreement

Sample: 300 programs of each generator, native (`-O0`, release) against the VM, `transpile_check.py`.

| set | before (base `2c53a6e`) | after |
|---|---|---|
| `ref_fuzz` 1-300 | 46 pass, 243 differ, 11 crash | 300 pass |
| `ref_oracle` 1-300 | 115 pass, 185 differ | 300 pass |
| `fold_fuzz` 1-300 | 300 pass | 300 pass |

Causes found and fixed (all native; each has a test in `tests/transpile/refs2_*`):
- a by-reference parameter held a raw pointer (item 1): references stored by the callee outlived their variable;
- `return @x` of a local in a nested function was not an OwnershipError (`__y_ret_local`, decided at run time, nested functions are not analysed);
- a nested function defined twice with the same parameters in one function is a NameError in the VM, native replaced it (`__y_nested_dup`);
- a reference to a list slot that itself holds a reference: a write through it replaces the slot (VM); native wrote through to the variable
  (`__y_hooked_ref`);
- `o.f = @v` stored the value, not the reference (the op's parameter binder read through it): the reference variant of the op
  (`__YOp::refOp`).

## 3. The four corpus differences

- `ch02/nested_scope`, `ch08/nested_scope`: nested functions are local. Compiler: a function defined inside a function is stored under a hidden global key
  `inner@outer#N` (not typeable), and names that the enclosing functions define resolve to it (`ByteCodeCompiler::nestedAlias`, applied in `emitIdentifier`;
  small and local). It is visible in the function that defines it, in the functions and lambdas nested in it (siblings, recursion, mutual recursion:
  `tests/transpile/r12_nested_siblings`), not outside. `.ymc` / `.yb` behave the same (tests/run.sh compiles each test). Error messages show the plain name.
  Compile-time call folding skips such names.
- `ch08/nodefault`: native returns the type's default (`[]`, `{:}`, ...) for `return`, `return None` and falling off the end of a typed function (`__y_ret_vt`).
- `ch05/ex/d5`: `typeof` of a dead reference is `NoType` (the builtin, so VM and native).

## 4. VM reference holes

- `delete o.f` kills older `@o.f` references: `InstanceObject::fieldDel` counts per field, `PropRefObject` checks it.
- `delete obj` kills `@obj.field` references: `InstanceObject::deleted`.
- top-level `let r = @g` / `r = @h` is a `VarRefObject` (or shares the target's reference) instead of a raw alias, so `delete g; g = 5` does not revive it.
- `$dict` / `$set` keep the original's iteration order (same bucket count, inserted last to first).

## Expected files changed

- `tests/fold_call_results.expected`: `typeof(r[0])` of a dead reference is `NoType` (was `Reference`).
- `tests/transpile/r16_return_none.expected`: `[] [] {:} None {,}` (was `None None None None {,}`, the old folded answer).

New tests: `tests/refs2_*.ymm` (VM: nested local, typeof dead ref, delete field/object, global alias, deep copy order),
`tests/transpile/refs2_*.ymm` (native: parameter reference escapes, nested return local, nested twice, slot reference, nodefault, typeof in list,
nested local, field gets reference). All five VM tests and the nested/typeof ones fail on the base binary.

## Still open

- Two nested functions with the same name and different parameters in one function: the VM makes an overload, native replaces the first.
- Native nested functions inside nested functions see only themselves (VM: the whole chain of enclosing functions).
- The 9 deep-recursion native tests cannot be judged under ASan (see above).
- `ch14/depth3` (prints its own stack depth) stays different by nature.

## Checks (final build, `scripts/checks_for_change.sh origin/feature-transpiler`)

- `tests/run.sh`: 247 passed, 0 failed (242 at the start)
- `tests/transpile/run.sh`: 184 + 11 pass (176 + 11 at the start)
- `tests/strict/run.sh`: 159 passed; `tests/strict/native/run.sh`: all pass
- `strict_examples_check.py --all`: 3 870 rows, 0 verification failures
- `strict_native_all.py`: only 2 programs skipped (VM output not deterministic)
- corpus: `{'pass': 3747, 'vm_skip': 88, 'module': 30, 'by_nature': 5}`, no `runtime_diff` (start: 4)
- corpus with `YMM_NO_FOLD=1`: same, plus `ch14/depth3` (prints its stack depth, by nature)
- audit fuzzers seeds 1-300 on the final VM: `ref_fuzz` (release, `.ymc`, no fold, ASan, ASan `.ymc`): 0 reports, 0 crashes, 0 differences;
  `ref_oracle`: 0 violations; `fold_fuzz` (5 modes): 0 differences
