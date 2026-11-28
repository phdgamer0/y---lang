# VM speed-up: calls and fused instructions

Measured on a loaded machine: user seconds, best of 3-5, old and new binary back to back.
User time is noisy; the instruction counts (`perf stat -e instructions:u`, millions) are stable.

## Results (base cad6c38 -> vm/super)

| benchmark (tests/bench) | base s | new s | base Mi | new Mi |
|---|---|---|---|---|
| general_fib (fib(32)) | 1.13-1.39 | 0.47-0.58 | 8892 | 3968-4053 |
| loop_typed (20M, `let total: int`) | 1.32-1.53 | 0.87-1.03 | 10778 | 8006 |
| loop_untyped (20M) | 1.41 | 0.60-0.98 | 9937 | 7586 |
| loop_while (`while i < n`, 20M) | 0.68-1.02 | 0.31-0.50 | 8926 | 4626 |
| loop_nested (4000x4000, if) | 0.80-0.97 | 0.54-0.56 | 7646 | 4782 |
| call_loop (5M calls, 2 args) | 1.06-1.21 | 0.38-0.52 | 7046 | 3926 |
| list_sum (2M append + index sum) | 0.63-1.03 | 0.58-0.66 | 7544 | 7046 |
| str_concat | 0.41 | 0.44 | 235 | 233 |

Steps (fib / call_loop, Mi): inline calls 8892 -> 6090 / 7046 -> 5031; fused instructions plus
cheaper return 6090 -> 3968 / 5031 -> 3926.

## Calls

* `OP_CALL` enters a plain positional call of a function inline (`inlineCall` in `VM::run`): no
  `callValue`, no `Value` copy of the callee (`pop()` moves), the frame is built in place with
  `emplace_back`. "Plain" (no variadic/kwargs/typed-collection/`$` parameter) is decided once per
  function (`FunctionObject::plainCall`). Anything else (named/default/variadic/cached/overload/
  method-from-class) takes the old `callValue` path, so errors and messages are unchanged.
* `OP_RETURN` no longer builds the string `"__construct__"` per return (`FunctionObject::isCtor`).
* Callee lookup by name was already cached per call site (`Chunk::globalCache`, keyed on the env
  shape, so redefine/delete invalidate it). `OP_Q_GETVAR_CALL` reads that cache and skips
  pushing and popping the callee.
* Not changed: `CallFrame` still holds a `Value` and two vectors (about 20% of fib is frame
  setup/teardown); `std::vector<Value>::push_back` is still an out-of-line call.
* `stack.resize(returnSlot)` must stay: it destroys locals oldest first, which `__destruct__`
  order depends on (a pop_back loop broke `bugfix_runtime_destructors`).

## Fused instructions: quickening, not new emitted opcodes

The compiler is unchanged. When a chunk first runs (`VM::run` entry; function chunks are reached
through the constants), `quickenChunk` (vm_ops.cpp) overwrites only the FIRST opcode byte of a
recognised sequence with an `OP_Q_*` opcode. The rest of the sequence stays where it is.
Consequences:

* jumps into the middle of a sequence still work, instruction lengths and the line/column table
  do not change, error positions are those of the original instructions;
* a fused handler reads the original operands; if its fast condition fails (not int/float,
  overflow, mod by 0 or -1, const or locked or reference target, type mismatch, recursion limit,
  GC due, global not cached/not a function) it re-dispatches the original first opcode
  (`Chunk::quickOrig`) with `ip` untouched, so the plain sequence runs and throws exactly as before;
* the fast path makes no change before it knows it succeeds;
* `OP_Q_*` come after `OP_JUMP_IF_NOT_OBJECT` in the enum, so the `.ymc`/`.yb` loaders (which
  reject opcodes above it) can never see them: no format change, no version bump. `saveChunk`
  writes the original opcodes for a chunk that already ran. They have `OpCodeToString` names.
  They never appear in `.yb` text, so `-c -h` output looks as before.
* Computed-goto builds only (GCC/Clang). Elsewhere nothing is quickened.

| fused op | replaces | note |
|---|---|---|
| Q_GET2 | GET_LOCAL a, GET_LOCAL b | |
| Q_LL_BIN / Q_LK_BIN | GET_LOCAL, GET_LOCAL / CONSTANT, BIN | BIN = + - * % < <= > >= === !== on int/int, float/float (% int only) |
| Q_LL_CMPJ / Q_LK_CMPJ | the above compare + POP_JUMP_IF_FALSE | |
| Q_CMPJ | compare + POP_JUMP_IF_FALSE | operands on the stack |
| Q_BIN_SC_SLP / Q_BIN_SC_CT_SLP | + - * , SHALLOW_COPY, [CHECK_TYPE], SET_LOCAL_POP | the store is `x = x op e` |
| Q_SC_SLP / Q_SC_CT_SLP | SHALLOW_COPY, [CHECK_TYPE], SET_LOCAL_POP | scalar into an unlocked-compatible scalar slot |
| Q_POP_LOOP | POP, LOOP | |
| Q_GETVAR_CALL | GET_VAR, CALL | global function, plain call |

`int % int` with both operands in 32 bits uses a 32-bit division (`idiv r64` was 70% of the
time of `i % 7`).

### Dynamic dispatches per loop iteration

| loop | before | after |
|---|---|---|
| `total = total + i % 7` (for) | 10 | 5 |
| `while i < n do: { i = i + 1 }` | 10 | 4 |
| fib(32), total dispatches | 77.5 M | 35.2 M |
| call_loop, total dispatches | 65 M | 35 M |

No fused handler fell back in these benchmarks. Chosen from the static pair count over tests,
example programs and the book examples (4090 files, 250k instructions: GET_VAR+CALL 20.6k,
GET_LOCAL+CONSTANT 6.9k, GET_LOCAL+GET_LOCAL 3.9k, POP+LOOP 1.9k, SHALLOW_COPY+SET_LOCAL_POP 1.7k)
and the dynamic counter (`-DYLANG_OPSTATS`: stderr table of executed opcode pairs at exit; build
into a separate folder with `-DYLANG_LTO=OFF`, note it writes to build/release).

Not done: CALL+POP (the result lands at RETURN), CONSTANT+CONSTANT, LOOP+FOR_ITER (jump target),
`x = x + e` into ARITH_LOCAL at compile time (e may change x), in-place `s = s + "ab"`.

## Found, not fixed

* `s = s + "ab"` in a loop is quadratic (300k iterations: 13 s); `s += "ab"` appends in place.
* (`==` compares truthiness by design; the linter warns. Not a bug.)
