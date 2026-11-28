# Transpiler work package: classes and objects (branch tp/classes)

Reference: the VM. Measured with `scripts/transpile_check.py` on the 567 programs of `example programs/` and
`ylang-book-work/examples/ch01..ch15` that contain `define class`.

## Numbers

| | before | after |
|---|---:|---:|
| programs with a class, pass | 25 | 493 |
| unsupported (class definition / delete) | 524 | 10 (all other constructs: spread, imports, call on an expression) |
| runtime_diff | 3 | 34 |
| cpp_error | 0 | 16 |
| vm_skip (not counted) | 10 | 12 |

Example programs only (66 files): pass 14 -> 24 on the way (see the end of the log for the last figure).
`ymm --emit-cpp` of the baseline binary gave 690 unsupported programs in the whole corpus, 519 of them for classes
(docs/transpiler-baseline.md); the first full run of this branch had 337 class programs passing, the last 493.
`bash tests/run.sh build/release/ymm` ends with 0 failed at every commit; `tests/transpile/` got
`classes_basic`, `classes_magic` and `classes_destructors`.

## Decisions

1. **Reuse the VM's object model, do not emit C++ classes.** Alternatives: (a) C++ structs per class with virtual
   methods; (b) the class definition compiled to bytecode and run on the VM, bodies as bytecode. (a) would have to
   re-implement access rules, const / lock rules, enum members, magic-method dispatch for every operator, `super`,
   reflection, destructor tracking and the built-ins that look at `InstanceObject`; every one of those is hundreds of lines
   in `vm.cpp` and any difference shows as a wrong program. (b) is not transpilation (the method bodies would run in the
   interpreter). Chosen: `ClassObject` / `InstanceObject` from libylang_core, method bodies as native C++. Verified by
   the class corpus (567 programs against the VM).
2. **Methods are `FunctionObject`s with a trampoline chunk.** The VM's `callValue` then binds parameters (named args,
   defaults, `*a`, `**k`, types, `$`, `@`), and `OP_RETURN` converts and checks the result and makes a constructor
   return `self`. A plain `NativeFunction` would have needed a second binder at run time. Cost: one VM frame per call
   unless the fast path applies (decision 5).
3. **Every object operation is one VM instruction run by a static `__YOp` per site, bound to the owner class.**
   Private / protected checks read `frame->function->owner`, so the instruction runs inside a tiny `FunctionObject`
   whose `owner` is the class of the method that contains the site (`nullptr` outside classes and inside lambdas, as
   in the VM, where a lambda has no owner). Alternative: copy `OP_GET_PROPERTY` ... into the runtime header. Rejected
   as in 1. Verified with access tests (`classes_basic`, ch10, ch09).
4. **A pool of VMs for those ops.** Backtrack: the first design ran every op on one VM. A nested `run()` on a VM with frames
   returns into the outer frame's code at `OP_RETURN` (`frames.pop_back(); frame = &frames.back()`), so the VM must
   be fresh; the VM itself uses a new `VM` for every native-to-VM call. A lease from a pool gives the same isolation
   without a 3 MB stack allocation per call. The pool VMs are never the outermost VM, so the cycle collector (which
   `breakCycles()` everything unreachable from the VM's roots, and C++ locals are not roots) never runs.
5. **Fast paths.** Property read, plain property write and method call with an exact positional fit are done in C++
   with the VM's checks (`__y_field_ok`, `__y_member_ok`, lock/const flags, `fieldFlags`, `fieldSpecs`). They matter for
   speed (300,000 method calls: VM 0.27 s, transpiled at -O3 0.08 s, before the fast path an op per access was slower
   than the VM) and for depth: every VM-routed method call nests one `VM::run`, which refuses to go beyond 500
   (`RecursionError ... 500 nested native-to-VM calls`); the fast path does not nest, and counts 20,000 calls to raise the VM's own
   message. Anything else (keywords, defaults, typed or `$`/`@` parameters that do not fit exactly, access errors, constants,
   dunders, `super()`) still goes to the VM instruction, so errors are the VM's.
6. **Calls are one argument list.** Backtrack: arguments first went to the op's function as separate parameters; a
   keyword pack (`PAIRED`) among them was bound by name by the binder of the op's own function ("Unknown keyword
   argument 'size' for '<OP_CALL>'"). Now `OP_INVOKE` / `OP_CALL` ops take `[receiver, list]` / `[list, callee]` and
   use `OP_SPREAD_EXPAND` (which patches the argument count of the following call), exactly as `f(*xs)` compiles.
7. **`EvaluateConstBinary` becomes `__y_binop` through a macro** in the runtime header (and the comparison helpers get
   `Value` overloads): every operator helper of the header, and every `EvaluateConstBinary(...)` the transpiler emits,
   sends an object operand to the VM's instruction without editing each helper. Chosen over editing 60 helpers because
   other work packages edit the same lines.
8. **Objects with destructors.** C++ locals die in reverse order and the VM pops its slots oldest first. If the program has a
   `__destruct__` or `delete`, all locals are `Env` entries (instead of C++ `Value`s), each call / block releases its
   locals oldest first (by the age of the heap objects: the GC list is newest first), `delete` scrubs the other references
   from the Envs of the running calls (`__y_live_envs`) and from the VM's roots, a failing destructor under `catch Warning`
   works through a stand-in `CallFrame` with an `OP_CATCH` list per C++ `try` (what `warningCaught` reads), and
   `runExitDestructors()` runs at the end and on an uncaught error. Limit: unreachable cycles are never collected during the run.
9. **Typed `let` and parameters with a type the C++ locals do not carry** (`object()`, `list()[int()]`, a class name)
   are checked with the VM's `enforceType` right after the store / on entry; later assignments to such a variable
   are checked too; `-> Point` is checked at `return`.

## Backtracks and things found on the way

- The baseline run in `docs/transpiler-baseline.md` could not be repeated for the "before" column: editing
  `transpiler_runtime.hpp` while the checker ran changed its header hash and produced 2,343 spurious cpp_errors. The
  "before" figures above are the 25 passing programs of that run among the class programs (emission was not affected),
  and the baseline document.
- `x and y` / `x or y` returned a bool in transpiled code (the VM returns the operand): fixed, because object operands
  (`a and b` on `__to_bool__` objects) printed `true`.
- `a == b` on objects returns whatever `__equals__` returns, so the comparison helpers now return `Value`s (`__y_veq` ...).
- `x++` as an expression on an object: the postfix value is a deep copy taken before the in-place dunder; the tuple
  that `OP_BUILD_TUPLE` makes marks its elements const, which had to be undone.
- C++ leaves the order of call arguments open; `d[k] = v` evaluated `v` before `k` (enum8: `Color.value(name)` after
  `name.lower()` had changed the string). Index stores now evaluate base, index, value in order.
- Typed ternary arguments (`gcd(-n if n < 0 else n, d)`) failed to compile for plain functions too (`emitNative` had no
  TERNARY case): fixed, 13 class programs of ch14 depended on it.
- Parameter names that are C++ keywords (`short`) are mangled (`a_short`).

## Still failing (class programs), and why

- spread `*xs` / `**d` in calls, calls on expressions, imports of `.ymm` files and libraries (10 programs): other packages.
- top-level function overloads (`redefinition of`, `call of overloaded ... is ambiguous`, 13 programs): other package.
- reference parameters (`f(x)` for `@p`, `@xs[i]`, element references), `const` containers (`const` dict from reflection, `d[k] = v` on a
  const dict): other packages (references, const).
- objects in a cycle (`ch10/dtor3`, `ch02/destruct2`, `ch14/gc/*`): see decision 4.
- switch with `skip` (`state_machine`), function values in `map` (lambdas receive the VM's `(line, col)` as
  `(_pos_count, _kw_count)`: `classes_inheritance_super`, `number_methods`): other packages.
- `ref3` (`@h` where `__ref__` returns the object itself, then `reset(@h)`): the write-through rule of `OP_REF_LOCAL` is not reproduced.

## Things found wrong in the VM (not changed)

- `OP_RETURN` of the main frame of a nested `run()` on a VM that has frames continues in the caller's frame; only fresh
  VMs can be used for nested runs (works as designed today because every caller uses a fresh VM).
- `gc_collect` runs only in the outermost VM and frees whatever is unreachable from its roots: a host that keeps `Value`s in
  C++ variables cannot use it (the transpiler avoids it).
