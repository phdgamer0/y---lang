# Transpiler log: runtime behaviour (branch tp/runtime)

Work package: native programs that print something else than the VM, crash or hang
(`runtime_diff`, `native_crash`, `timeout` of `scripts/transpile_check.py`). The VM is the reference.

Baseline (3,835 counted programs, `-j 5`, measured at the start of this branch):
pass 2,264, runtime_diff 706, native_crash 21, timeout 4 (the baseline document says 11 timeouts; the
number moves with machine load), unsupported 694, cpp_error 58.

## Method

1. Run the checker on everything once, group `runtime_diff` by first differing line / error type.
2. Pick causes by program count. Prefer calling what the VM calls (`EvaluateConstBinary`, `lessValue`,
   `setOrder`, `requireOrderable`, `enforceType`, `checkRefLoop`, `checkElementWrite`, `throwOpError`,
   `OP_GET_PROPERTY` through a one-instruction chunk) over copying VM code; copy only when the VM
   keeps the logic inside `VM::run` (list repetition, `OP_SET_INDEX`, `OP_FOR_ITER`, `storeLocal`).
3. Header changes invalidate every cached compile (the cache key hashes `include/ylang`), so a full run
   costs about 40 minutes at `-j 5` on a shared machine. Changes were batched, and verified on the
   affected programs with a throw-away script around `scripts/transpile_check.py` before each full run.
   Full runs use a snapshot copy of the build so that header edits can continue while it runs.

## Decisions

### Native functions get `(args, line, col)`, not `(args, pos_count, kw_count)`
The VM calls `NativeFunctionObject::func(args, line, col)`; built-in methods such as `take_while`
call callbacks through a chunk whose line is 0, so every transpiled lambda saw `_pos_count == 0` and
bound all parameters to NoType (`Unsupported operand types for >: NoType and int()`, about 40
programs). The lambda and the reflection wrapper now count the positional arguments themselves
(`__y_pos_count`: the PAIRED tail is the keyword arguments).

### Operators: the VM's rules, not a constant folder's
`EvaluateConstBinary` throws plain `std::runtime_error`; the VM maps them with `throwOpError`
(OperandTypeError -> TypeError, "zero" -> DivisionByZeroError, ...) and handles `list * int` itself.
`__y_binop` does both; ordering (`<`, `<=`, `>`, `>=`) for anything but int/int and float/float goes
through `requireOrderable` / `setOrder` / `lessValue` (`__y_cmp_slow`; tuples, lists, sets,
mixed int/float, bigint compare exactly instead of through doubles). `xor`, `nxor`, `nand`, `nor`
had no case and fell through to `+`. `is` / `is not` follow `OP_IS`. `~x` follows `OP_BITWISE_NOT`.
Floor division and `%` on native ints and floats were C semantics (`-7 % 2 == -1`); they now floor
like the VM. The overflow of a locked native int raises the VM's TypeError text.

### Dict and set literals iterate in the VM's order
`OP_BUILD_DICT` / `OP_BUILD_SET` insert the last element first into a default-constructed
`unordered_map`; an initializer list in source order iterates differently. `__y_dict_lit` and
`__y_set_lit` replay the VM's insertion order (last entry first, the last of equal keys wins).

### Warnings
`throw Warning, ...` that no `try` catches prints a diagnostic and execution continues after the
throw (VM dispatch loop). Each transpiled `try` pushes its catch types on a runtime stack
(`__YTryScope`); `__y_raise` consults it. Alternative considered: inspecting C++ frames, not possible.

### Recursion
The VM stops at 20,000 nested calls with a fixed message. `__YFrame` counts calls and throws that
error; the program runs on a 1 GB reserved stack (pthread) so 20,000 native frames fit. The byte
based `__y_stack_check` stays as a second guard.

### For-each, references
The old loop snapshotted the collection length, ignored `@v` and iterated dicts in a different
order than the VM. `__YLoop` mirrors `OP_TO_STREAM` / `OP_UNPACK_DICT[_REF]` / `OP_FOR_ITER`
(live length, `@v` makes `ListRefObject` / `VectorRefObject` / `DictRefObject`, copies for plain
variables, const masks). `@d[k]`, `@v[i]` go through `__y_ref_index` (`OP_REF_INDEX`). `r = @y`
rebinds with the `checkRefLoop` test. A call `f(x)` to a function whose parameter is `@a` binds a
reference (the VM does this even without `@` at the call site); plain parameters bind a shallow copy,
`$` parameters a deep copy, as `applyMode` does.

### Const, locked and typed variables
`__y_store_val` is `storeLocal` of the VM (const, locked, reference targets, messages). `let x: T`
uses `parseTypeSpecText` + `enforceType` (declared defaults `int(5)`, `list(1, 2)`, lock for a plain
type); assignments to a typed variable are checked against the same spec. Typed parameters use the
VM's fit rules (`__y_arg_int` etc.; a whole float fits `int()`). A missing argument raises
`MissingArgumentError` instead of passing 0 / "" / NoType. Global const reassignment names the
variable in the message, a local one does not (as the VM).

### Switch is a loop, `and` / `or` give operands, compound logical assignment
The VM compiles `switch` as a loop (the target is evaluated again after a case body, `break` leaves, `continue`
continues the loop around it); the transpiler ran the matching case once. It now emits `for (;;)` and leaves
through a flag for `continue`. `a and b` / `a or b` return the deciding operand (`0 or 5` is `5`), not a bool; the
native inference keeps bool only for bool/bool. `&=`, `|=`, `^=` are logical (`x = x and v`), `%=`, `//=`, `**=`,
`&&=`, `||=`, `^^=`, `<<=`, `>>=` had no case and assigned the right-hand side.

### Evaluation order
GCC evaluates function arguments and operands right to left. An operator whose two operands both call user code
(`fib(n - 1) + fib(n - 2)`) is built from two temporaries evaluated in source order (`needsOrder`). `xor`-family
operands go through a braced `std::array`, which is ordered, and are not short-circuited (as the VM).
Not done: user function calls with several call arguments (`f(g(), h())`) still evaluate in the compiler's order.

### `cached` functions
They were not memoized (exponential `fib`: four timeouts, and the wrong call counts). The definition becomes
`<name>__impl` and `<name>` is a wrapper with a `static unordered_map<vector<Value>, Value>` keyed by the final
arguments; an error leaves nothing cached (as `OP_RETURN`).

### Strict stores into native ints
`__y_to_int(Value)` used `asInt()`, which turned `"s"` into 0 when a typed `@x: int` parameter was assigned a
string. It now raises the VM's locked-type TypeError (`... via reference` for `long long&` parameters).
Tuple literals refuse reference elements (OwnershipError).

### Field reads
`__y_get_field` keeps the fast path for instance fields and sends everything else (module constants
such as `Math.PI`, dict keys, the AttributeError texts of lists, numbers, functions) to a one-instruction
chunk running `OP_GET_PROPERTY` on a private VM.

## Numbers (full run, 3,835 counted programs, same machine, `-j 5`)

| class | baseline | after round 1 | after round 2 | final |
|---|---:|---:|---:|---:|
| pass | 2,264 | 2,389 | 2,802 | 2,824 |
| runtime_diff | 706 | 576 | 207 | 187 |
| native_crash | 21 | 10 | 5 | 4 |
| timeout | 4 | 16 (reference loops) | 4 | 0 |
| cpp_error | 58 | 58 | 37 | 37 |

536 programs of the three classes of this package now pass; regressions against the baseline: one
(`ch05/p4/g04.ymm`, `swap(@a, @b)` on two `let x: int = ...` variables: the VM does not lock a bare
`int` annotation the way `int()` is locked, the transpiler does). `cpp_error` fell by 21 as a side effect
(const element writes no longer bind a const Value to `Value&`). The numbers of the intermediate rounds
were taken before the last batches of fixes listed above.

## Not done / found wrong

- The 187 remaining `runtime_diff` programs: 17 use a function as a value (`println(main)`,
  `typeof(f)`, see below), about 30 are transpile-time NameErrors from the driver (`ch07/for_scope.ymm`, imports:
  other packages), the rest are single behaviours: typed collections written through references
  (`let x: list[int]` then `@x = ["s"]`), `%`-formatting of `String` escapes (`\x00` in strings: C strings in
  `Value::String(const char*)` cut at NUL), return types of collection specs, dead references after `pop`
  (`ch05/ex/dead_*`: the VM invalidates references to removed elements, the transpiled lists do not tell),
  `import X from Math` followed by a function of the same name.
- Function values print as `<native function>` and `typeof` gives `native function` (the VM:
  `<function name>`, `function`): `NativeFunctionObject` has no name; fixing it needs a field in the VM.
- `main` and other functions used as values (`println(main)`) are not in the global env.
- A top-level call of a function defined later in the file runs natively; the VM raises NameError
  (`ch14/lints2.ymm`).
- Warnings raised by built-in methods (not by `throw`) still use the VM's own `warningCaught`, which
  does not see transpiled `try` blocks.
