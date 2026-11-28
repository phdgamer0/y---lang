# Transpiler review (2026-11-28, after round 4)

Read-only review by an independent agent of `src/transpiler.cpp` (T), `include/ylang/transpiler_runtime.hpp` (R),
the driver in `src/yrun.cpp` and the checker. Line numbers are for commit `e9e3fc7`. Timings were taken while a
corpus check was running, so absolute numbers are noisy.

## 1. Correctness risks the corpus does not catch

Reproduced (VM and native differ):

- `g_varSpecs`, `g_specOwner`, `g_lockedLets` (T:138) are keyed by variable name and never cleared per function or
  scope. `let x: int = 5` in one function makes `x = "hello"` in another function (untyped parameter, untyped
  `let`, loop variable) emit a typed store (T:2686-2739): native raises `TypeError: expected int(), got string()`,
  the VM prints `hello`.
- Named arguments are evaluated in parameter order, not source order: `add(y=a(), x=b())` runs `b()` first natively.
- Parameter names are emitted raw: a parameter named `new`, `long`, `current_env` or `__y_frame` is a g++ error.
  Locals are mangled (`y_name_N`), parameters are not.
- The `//@envr` text pass (T:3977) matches the marker anywhere on a line: `println("a //@envr0 b")` crashes
  `ymm --emit-cpp`.
- `__y_method_call` (R:1467-1474) allocates a `ValueExpr` per argument per built-in method call and frees them only
  when the call does not throw. It is also an allocation per call in hot loops.
- Native binaries never print compile-time warnings; the checker does not compare them.

Checked, no difference: dict and set literal order, the cycle collector with a destructor after 400,000
allocations, the recursion limit through functions and methods, reference parameters, integer overflow to BigInt.

## 2. Dead code and stale documentation

- The constant pool is dead: `generateConstants` (T:1054-1067), `constantsBlock` (T:3928), the fallback at T:103.
  Every program carries `const_N` lines that nothing reads.
- Unused runtime helpers: `__y_env_ptr` (R:546), `__y_get_field` (R:197), `__y_list_ref` (R:1237),
  `__y_pos_count` (R:562).
- `docs/transpiler-status.md` is out of date: runtime header size, every `T:`/`Y:` line number, "dict/set literals
  use unordered_map", "too few arguments gets 0", "leaks fake AST nodes".
- `-t` hard-codes `srcDir/"build/release/transpiled.cpp"` even when the build directory differs.

## 3. Speed of the generated code (VM s / native -O3 s)

| program | VM | native | what dominates natively |
|---|---:|---:|---|
| typed loop, 30,000,000 steps | 1.54 | 0.06 | native `long long` |
| untyped loop, 10,000,000 steps | 0.51 | 0.15 | boxed `Value`, overflow checks |
| `fib(35)` typed | 2.24 | 0.16 | `__YFrame` per call; the sum goes through `Value` |
| `fib(32)` untyped | 0.42 | 0.14 | all `Value`, a lambda per `+` |
| string build | 0.09 | 0.09 | runtime library |
| dict, 200,000 entries | 0.80 | 0.46 | hashing and `Value` copies |
| list append and sum | 0.60 | 0.15 | |
| 1,000,000 method calls | 0.35 | 0.25 | `__y_invoke`, `__y_set_prop`, hashing |
| comprehension | 0.11 | 0.08 | |
| sieve, 2,000,000 | 0.80 | 0.89 | slower than the VM: reference count copies, `__y_set_index` |
| n_queens 1..10 | 0.66 | 0.61 | about 18% in Env lookups by name |

Hand-written C++ for `fib(35)` plus the sieve: 0.008 s, so 20 to 100 times faster than the generated code there.

Where locals live (2,312 locals in 131 examples and 66 tests): 12% native, 73% boxed `Value`, 9% in the Env by
string lookup.

Causes: (1) an untyped int stays boxed whenever any store could overflow; (2) `range(2, n + 1)` with an untyped `n`
moves the loop variable to the Env (T:998-1015) and builds the range through a call by name; (3) every built-in
call (`println`, `length`, `abs`) looks its name up in the Env.

Changes that would buy the most (reviewer's estimates, not measured): cache built-in lookups (1.3 to 1.5 times on
call-heavy code); untyped int locals native with a fallback on overflow, and native range bounds (2 to 4 times on
loops); fast paths for list/dict index and `append` (1.5 to 2 times on the sieve).

## 4. Compile time and size

Emitted C++ is 59 lines for fib and 156 for n_queens, and preprocesses to 176,000 lines because the header pulls in
the whole VM. -O0 with the precompiled header: 2.7 to 4.0 s; without: about 5.4 s; -O3: 5 to 9 s. The precompiled
header is about 180 MB. Executable: 220 to 310 KB plus `libylang_core.so` (4.1 MB).

## 5. Structure and tests

`transpileStmt` is 1,193 lines and `transpileExpr` 844, each one switch. 19 name-keyed globals, 19 forks on
`programHasDelete`, 27 lines over 200 columns. Overdue: split into analysis, expressions, statements, classes and
finalize; replace text post-processing with structured output.

`tests/transpile/*.ymm` (66 files) has no `.expected` files: it compares with the live VM, so it cannot catch a VM
bug. The checker runs at -O0 only and compares stdout, exit status and the error header; not warnings, positions,
the source excerpt, the call stack, or -O3 behaviour.

## 6. What is left

Corpus and correctness: scope `g_varSpecs` per function and block (S); named-argument order (S); mangle parameter
names (S); structural `//@envr` marker (S); recursion-limit mismatch `ch08/limit`, `ch14/depth4` (M).

Real users of `ymm -t`: a standalone build without the source tree (L); a build directory per program instead of
the shared `transpiled.cpp` (M); warnings and error positions in native programs (M); relocatable paths (S).

Nice to have: the three speed changes (L); delete the dead code (S); refresh the docs (S); expected-output tests (M).

Not checked by the review: exceptions crossing native frames in callbacks, `-t` end to end, destructors during
unwinding, -O3 against -O0 behaviour, Windows.
