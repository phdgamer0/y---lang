# Transpiler round 3, package "tail" (branch tp3/tail)

Scope: what was left after round 2 (runtime_diff 92, cpp_error 13, timeout 1). Test programs: `tests/transpile/tail_*.ymm`
(checked against the VM by `scripts/transpile_check.py --strict`).

## What was chosen

- Defaults. A default that is not a literal runs in the callee's scope (it may use earlier parameters): a call that omits such a
  parameter goes through the FunctionObject (the VM's binder). The default thunk receives the earlier parameters (`prior`, the
  VM's own `executeDefault` convention) and builds a scope with them (`__y_dflt_env`). Literal defaults stay direct calls.
- Typed varargs / kwargs: every element is checked and widened at entry (`__y_check_pack`). A typed `list()[int()]` parameter
  first gets the base-type check, then the spec check (the VM's order and messages). Class-typed parameters keep the class name.
- Typed `@x: int` parameter: the argument variable's type is checked (`__y_env_int_ref(env, name, param)`), also for `@l[i]`
  (`__y_ref_int`).
- `let r = @x` where x has a declared type: r keeps it and names x in type errors (`g_specOwner`, `inheritRefSpec`).
- A typed `let x: int = v` is NOT locked at run time (only `:=` locks); the VM checks typed variables at their assignments
  (CHECK_TYPE). Compound stores into `:=` ints report the lock message, `=` stores the type mismatch (`g_lockedLets`).
- `@d[k]` / `@v[i]` / `@l[i]` all go through `__y_index_ref` (list, vector, dict, with the VM's errors).
- `-> @T` functions return a REFERENCE Value (C++ return type `Value`, `__y_ref_of`); the caller's `let` binds to that place.
  The old code aliased the first `@` argument variable, which was wrong for `return b` and `return l[0]`.
- Return values convert through the declared type's constructor like OP_RETURN (`int`, `float`, `bool`, `string`).
- Unary minus on a non-number raises `Unsupported operand type for unary -: T()`; index errors carry line and column;
  string literals may contain NUL (`std::string(ptr, n)`); `is in` knows vectors; `isLocked`/`isConst` of native locals are
  known at compile time; `xs[i]++` runs its VM op with REF parameters (the binder copied the list before); equal string
  literals under `is` are one constant; a const string rejects `s[0] = x`.
- Functions are not hoisted: a top-level function is registered where its definition stands, and a top-level statement that
  calls a function defined later goes through the variable and raises the VM's NameError (`topCode`, `topDefined`).
- A call to a function without a result has the value None (`(f(...), Value::None())`).
- y-- has no closures: a lambda captures a fresh Env under the globals (`__y_fresh_env`), nested functions of one function
  share one Env (`_nenv`) so they see each other (also later ones) and nothing else.
- A keyword that names a parameter already filled by position is an error also when the function has `**kwargs`.
- `import A, B from M` with a missing member raises InvalidImportError (`__y_check_imports`).
- Recursion depth: tried starting `__y_depth` at 1 (fixes `ch08/limit`, breaks `ch14/depth3`): the VM's frame count differs for calls through a function value, so no constant fits both; left at 0.
- Spread calls up to 255 arguments.
- Multi-let with declared defaults (`let a: int(7), b: str("s")`).
- Compile time: a run of 200 statements that became the same C++ text is compiled as a counted loop. `ch01/p5/l3` (100,000
  `println(1)`): 3 s at -O0 (was about 10 minutes). Floor: distinct statements cost about 2.5 ms each at -O0
  (20,000 distinct `println(i)` = 48 s, 5,000 = 13 s); `-fno-var-tracking` and friends change nothing (the time is in register
  allocation and code generation of each call expression, linear thanks to the 200-statement lambdas).
- Cycles of objects (`ch14/gc/cycle2`, `ch10/dtor3`, `ch02/destruct2`): the VM's collector cannot be used (it does not see C++
  locals and temporaries). `__y_gc_cycles` does trial deletion on the reference counts of instances: an instance that holds
  more references than the instances in the heap hold of it is held from outside and is live, with everything it reaches;
  what no outside reference reaches is garbage: destructors run oldest first, then the fields are cut. It runs only in
  programs with a `__destruct__`, at constructor calls (`__y_call_vm`) and at loop iterations (`__y_gc_poll`, emitted only
  when `programHasDelete`), after 50,000 allocations (threshold doubles with the number of live instances). Cycles through
  lists or dicts are not followed (their references count as outside ones, which is safe: such a cycle is simply not collected).
  `__y_release_env` no longer walks the whole object list for a class or function local (every constructor call did: quadratic).

## Cannot match (by nature)

- `ch13/system_args`, `ch13/h1`: print the script path / `Os.args`, which differ between the VM run and the native binary.
- `ch13/scope_c`: loads a module by a relative path from the directory the program is run from (the checker sandbox).
- `ch14/depth4`: the VM's value stack limit ("Value stack exhausted") has no native counterpart (the native stack is 1 GB).
- `ch13/u1`: VM output is not deterministic (random).
- `ch01/p6/.ymm`, `ch01/p6/many_let`: the VM itself fails to compile them; the transpiler gives the same error, the checker
  files them as runtime_diff because the VM has no header.

## Left

- `ch08/limit` (19996 vs 19997 frames, see above), `ch08/overloaddefault` (overload with a defaulted parameter), `ch13/random_range`, `ch13/ffi_lists`.

- `ch05/p6/c02`, `c19`: destructor timing when a reference to a field (`@b.v`, `@l[0].v`) keeps an object alive.
- `ch05/p5/b05`, `ch05/p4/c16`, `ch07/p7/h14`, `ch05/ex/d5`: `for @x in l` while the loop body changes `l`.
- `ch05/p6/b12`: a method call through a `let const r = @l` reference does not raise ConstError.
- `ch05/p5/c11`: a write through `@x[0]` of a `list[int]` to a plain `@a` parameter is not type-checked.
- `ch10/copy3`: a loop variable over a list of objects runs `__copy__` (a parameter-binding copy of the op receiver).

## VM findings (not changed)

- A typed `let x: int = 1` is not locked at run time, but a `let` of a global does not lock either, so `isLocked(x)` is false
  while `x = "s"` is rejected by CHECK_TYPE: two mechanisms for the same rule.
- `OP_INC_INDEX` result for a non-int/float element is "Increment/Decrement requires numeric property" (property wording for an index).
- The VM's `gc_collect` marks only VM stacks, globals and frames: an `activeVMs`-less host frees everything (as noted in the classes log).
