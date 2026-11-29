# Transpiler round 8 (`tp8/objects`): speed of object code

Start: commit 38670e7. The VM was not changed. Times are best of 3 to 5 runs of `scripts/transpile_bench.sh` (VM s / native -O3 s).

## Profile (perf, -O3 binaries, before any change)

`method_calls` (1,000,000 calls of `c.add(i % 3)`, 0.18 s): no single hot spot. `__y_invoke` 15%, `Value` copy constructor 13% and
`shared_ptr` release 11% (the reference counts are atomic), `y_user_main` 13%, three `unordered_map<string>` lookups per call
(`fields.count` for the hidden-method check, `fields.find` in `__y_get_prop` and `__y_set_prop`, plus `methods.find` per MRO class
and `fieldFlags` / `fieldSpecs` per MRO class in the write) about 9%, `malloc` / `free` 6%, `dynamic_cast` 2%, `__y_field_ok` 1.6%.
Per call: two vectors (the argument list, then the argument list with self and class inserted at the front), up to 8 `Value` copies.

`n_queens` (0.30 s): `yf_is_safe` itself 11%, `__YLoop::next` 9% (+ constructor, `Value::Range`, `__y_range`, vectors: about 20% for the
loop machinery of `for r in 0..row`), refcount traffic 8%, `malloc` / `free` 9%, `__y_get_site` 6.8% (the site missed on every call
because each call makes a new Env), `Value::strictEquals` 5.3% (out of line), `Env::get` and the by-name `abs` call about 6%, the list
copy that a call by value makes (`shallowCopy`, `Value::List`, list dispose) about 8%.

## Changes kept

| # | change | before | after |
|---|---|---:|---:|
| 1 | per-site class cache in `__YOp` (class pointer, calling class, `g_classEpoch`) for `__y_get_prop`, `__y_set_prop`, `__y_invoke`: access and flag checks and the method lookup are done once per class; the hidden-by-a-field check (`fields.count`) stays per call | method_calls 0.18 | 0.13 |
| 2 | `__y_invoke_fast` takes a braced argument list (`initializer_list` overload: no argument vector), builds the single `self, obj, args` vector with `reserve`, moves the receiver into it | 0.13 | 0.12 (the vector part alone is within noise; kept because it removes allocations and is part of the same path) |
| 3 | method bodies take `self` and `obj` as `const Value &` (they are only read), `__y_rd` has a const overload; a read `o.f` of a local passes the local in place (`__y_cv`), a write `self.f = v` / `self.f += v` keeps the receiver by reference | 0.12 | 0.09 |
| 4 | a function whose only use of its Env is name lookup through `__y_get_site` starts those lookups in `y_transpile_globals` and gets no Env (the site used to miss on every call because every call had a new Env) | n_queens 0.30 | 0.27 |
| 5 | `===` of two ints inline; `let x = y` through `__y_sc` (the core `shallowCopy` only for values with storage and objects); `__y_call` takes the callee by reference | 0.27 | 0.25 |
| 6 | `__YLoop` steps a single plain range itself (same arithmetic as its RANGE branch) | 0.25 | 0.23 |
| 7 | a lambda call opens its Env on the lambda's base Env, not on the Env of the call that is running | `r8_lambda_deep` (9,000 levels) 0.76 s | 0.03 s (-O3) |

Item 7 changes one visibility: an inner call of a recursive lambda no longer finds the local variables of the outer call (it did
by accident of the shared Env; the VM never allowed it, test `r8_lambda_deep` has a probe). Nested functions that share `_nenv` still see
their siblings.

Final bench (VM / native, before in brackets): method_calls 0.21 / 0.09 (0.18); n_queens 0.33 / 0.23 (0.30); nested_loops 0.46 / 0.14 (0.17);
the other eleven programs are unchanged within noise (see the table in the report); nothing is slower.

## Target check

method_calls: half of native (0.09 of 0.18): met. n_queens: 0.23 of 0.30, not met (half would be 0.15).

## Tried / not done

- A slot index for fields instead of the hash: not done. `InstanceObject::fields` is the VM's `unordered_map`; a slot layout needs a VM change
  (a vector of values per class layout). The three remaining hash lookups per call are about 8% of method_calls. VM change that would help:
  `InstanceObject` with a per-class slot vector and the `attrCache` handing out indexes.
- Direct (devirtualised) call of the method body at compile time: not done. The class cache gives the same effect at run time (one pointer
  compare per call) and keeps overriding, access rules, the frame count and error positions exactly as before, since the call still
  goes through `__y_invoke_fast` with the VM's own parameter checks. A compile-time version would need the receiver's exact class,
  which is rarely provable (`let c = Counter()` is, but only while `c` is never rebound).
- Copy elision for by-value list parameters (`is_safe(queens, ...)` copies the list on every call, about 8% of n_queens): needs a proof that
  the callee does not mutate or keep the parameter and that nothing it calls can touch the caller's list (a user may rebind `abs` to a
  function that does). Not attempted.
- Untyped locals as native ints: still dropped for the reasons in `transpiler-log-review.md` (C3).

## Findings (not changed)

- A call of a lambda through a variable counts two native frames (`__y_call` adds `viaValue`, the lambda body adds its own `__YFrame`), so native stops at
  10,000 levels where the VM allows 20,000 (the test uses 9,000). Not fixed: changing frame counts risks `ch08/limit`.

## Final runs

Corpus (`example programs` + book `ch*`, -O0): pass 3,744, runtime_diff 0, by_nature 5 (the same five), module 30, all error classes 0 after the fix below;
six programs of the reference run are absent from this worktree (`example programs/{Matrix,assembeler,class_test,interpolation,okey101,tseting_matrix}`).
The run found one regression, `ch12/y06` (`__y_cv` was defined before the scalar `__y_val` overloads, so a native `long long` receiver did not
compile); fixed by moving `__y_cv`, rechecked: pass. `tests`: pass 285 (282 + the three r8 tests), vm_skip 1. `tests/run.sh`: 217 passed, 0 failed.
`transpile_opt_check.sh`: 97 same, 1 skipped (compile-error test).

## Tests

`tests/transpile/r8_objects` (a site seeing a base and a subclass in turn, default / keyword / typed parameters through one site, private and
protected access from outside, a field that hides a method, a field deleted then read and written, a field added later, typed / union / const
fields written through one site, a private field from outside), `r8_lambda_deep`, `r8_loops_globals` (`a..b`, `a...b`, steps, empty ranges,
`skip`, float bounds, a global rebound while a function that reads it keeps running). `.expected` from the VM; native agrees.

## Not verified

- Only Linux, GCC. Timings on a machine with other load running.
- The cache assumes every change of a class bumps `g_classEpoch` (the VM relies on the same rule for its own `attrCache`).
