# Strict mode, stage S3: log

Branch `strict/s3`, base `de90567`. Design: `docs/strict-mode-design.md`; stages S1 and S2: `docs/strict-mode-log-s1.md`, `docs/strict-mode-log-s2.md`.
This stage adds the first native backend for strict files: `ymm --emit-cpp` and `ymm -t` emit unboxed C++ from the static types S2 records
when the whole file is inside a supported subset; every other file goes through the old backend exactly as before. The VM is the reference:
a native strict program prints what the VM prints, with the same exit status and the same error header.

## Files

| file | content |
|---|---|
| `src/transpiler/strict_emit.cpp`, `include/ylang/strict_emit.hpp` | the emitter: `strictEmitCpp(program, script, cpp, why)`; returns false and says why (first unsupported construct, with position) |
| `include/ylang/strict_rt.hpp` | the run-time header the generated code includes: plain C++ (`<vector> <string> <cmath>`...), inline fast paths, declarations of the slow paths. **No VM header.** |
| `src/strict_rt.cpp` | the slow paths, in `libylang_core.so`: BigInt arithmetic through the VM's own operators, number formatting, errors, the boxed bridge to the VM's methods and functions, the uncaught-error report |
| `src/yrun.cpp` | the hook: for a strict file `--emit-cpp` / `-t` call `strictEmitCpp` first (about 12 lines); `--strict-report` (or `YMM_STRICT_REPORT=1`) prints `strict-native: yes` or `strict-native: no: <why>` on stderr; `YMM_STRICT_OLD=1` forces the old backend |
| `tests/strict/native/` | 60+ programs inside the subset, `.expected` from the VM, `run.sh` (each must report `strict-native: yes`, then VM output against native output through `scripts/transpile_check.py`) |
| `tests/transpile/bench/strict/` | strict versions of the benchmarks and a hand-written C++ version of each |
| `scripts/strict_fuzz.py`, `scripts/strict_bench.py`, `scripts/strict_sanitize.py` | the generator, the speed table, the sanitizer run |

`scripts/transpile_check.py` got one change: it batches the new backend's output like the old one's (it only looked for the old include line and `main` signature).
The generated `main` has the old signature so nothing else changed; the checker still compiles with `-O0 -std=c++17` and links `libylang_core.so`.

## Driver

Decision per FILE: the file is strict (pragma, S1 and S2 accepted it) and `strictEmitCpp` accepts every construct, or the old backend runs untouched.
A non-strict file never reaches the new code (`pragma.strict` is the only entry): its C++ is byte-identical (checked, below).

## Representation

| y-- type | C++ | notes |
|---|---|---|
| `int` | `long long` | every int *expression* that can leave 64 bits is a `ys::I` (below) |
| `float` | `double` | |
| `bool` | `bool` | `list[bool]` is `std::vector<unsigned char>` (not the bit-packed `vector<bool>`) |
| `str` | `std::string` (a value) | see "Strings and the sharing rule" |
| `list[int]`, `list[float]`, `list[bool]` | `std::vector<long long>`, `<double>`, `<unsigned char>` | a value; `@` parameters are C++ references |
| `None` | `void` | `-> None` functions |

### Lists, parameters and aliasing: the VM evidence

Probed on the VM (`let` and `:=` both copy; a plain parameter is a copy; `@` is a reference; methods work in place):

```
let a: list[int] = [1, 2, 3]; let b := a; b.append(4)     a = [1, 2, 3]   b = [1, 2, 3, 4]
let c := $a                                                same: a copy
push(a, 10)   (define function push(xs: list[int], v: int))    a unchanged
pushr(a, 11)  (define function pushr(@xs: ...))                a changed
repl(a)       (@xs: xs = [7, 7])                               a = [7, 7]
repl2(a)      (xs: xs = [8, 8])                                a unchanged
let d := a; a = [5, 6]                                          d keeps the old list
```

So a list of scalars is a *value* everywhere except through `@`: `std::vector` with copy construction does exactly that. A parameter that the function never
changes (no assignment, no method call on it, no `@` pass, no loop over it that assigns) is `const std::vector<T> &`: no copy and no observable difference; otherwise it is
taken by value. A global list passed to a function is passed by reference only when the callee does not mutate it. `for x in xs` is live (it re-reads the
length at every step, as the VM does: appending inside the loop extends it); a loop over a list that the body reassigns or passes by `@` falls back.

### Strings and the sharing rule

Strings are *mutable objects* in this VM: `s.upper()` (no flag) changes `s` in place, `s.upper(false)` returns a copy, and `[s]` shares `s` (a later `s.lower(true)` shows in the
list). `let t := s` and a parameter copy. The simple sound choice for this stage: `str` is a plain `std::string` value; an in-place method on a variable is a call
that writes the new value back (`ys::mcall(variable, ...)`); a method on anything that is not a variable works on a temporary, like the VM's literal case.
Sharing is observable only through a *list of strings* (or a dict, a class field), none of which is in the subset, so no cell is needed yet. `list[str]` stays a fallback
until the representation question is answered (design R9/R10): S2's signature table marks `!` on `list` methods but not on `str.upper(bool?)`, `str.replace`, `str.strip`... although
they mutate by default; the next stage needs that mark.

## The int overflow design

The VM grows an int into a BigInt on `+ - * ** <<`, `abs`, `int(float)`, unary minus and `INT64_MIN // -1` and raises a TypeError only when a BigInt reaches a *typed* store
(`let x: int`, a typed parameter, a return, a list element). Intermediate BigInts are legal: `(a * b) // c` works when the product overflows and the quotient fits;
`println(a * b)` prints the BigInt; `a * b > c` compares it.

**Design (exactly equivalent, chosen over the flag-and-recompute scheme):** an int expression that can overflow is evaluated with `ys::I { long long v; Big *b; }` values.
`b` is null while the value fits 64 bits. The fast operations are inline (`__builtin_add_overflow`, ...) and take the slow path in `libylang_core.so` when an operand is boxed
or the operation overflows: the slow path evaluates *that one operation* with the VM's own `EvaluateConstBinary` on `Value`s (so the results, including `//` and `%` of a BigInt,
shifts, `**`, are the VM's) and returns an `I` again: a result that fits 64 bits comes back unboxed (`(x * 4) // 8` is an ordinary int again). The consumer decides what
happens to a boxed value: a typed store calls `ys::to_int(value, sink, name, line, col)` which raises the VM's TypeError (five different texts: locked variable, typed
variable, parameter, return, list element); a comparison, `/`, `float()`, an f-string, `println` handle it exactly (`slow_cmp`, `divi`, `slow_tof`, `fmt_i`).
Why not "native flag + recompute through the boxed runtime": evaluation order and side effects. With values flowing through the expression the errors (division by zero, index, an
earlier overflow in a typed store) happen in the order the VM raises them, and nothing is evaluated twice. The fast path costs one predictable branch per operation (the compiler
removes the test of `b` where both operands are known unboxed: after inlining, `add(mk(a), mk(b))` is an `add` with an overflow branch).
Proof sketch: every operation of `I` is either the plain 64-bit result (when no overflow, same as the VM's `OP_ADD` etc. on two ints) or the VM's operator on the same two values; the
conversions at the consumers raise the texts the VM raises (probed, table below). The differential tests and the fuzzer (below) check the rest.

The messages (probed on the VM; `S_*` in `strict_rt.hpp`):

| store | text |
|---|---|
| `x := e`-declared variable, assignment, `+=`, `++` while it holds a small int | `Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)` |
| `let x: int`, assignment to it, a typed parameter | `Type mismatch for 'x': expected int(), got bigint()` |
| `return` from `-> int` | `Return type mismatch in 'f': expected int(), got bigint()` |
| list element, `append` | `Cannot put bigint() into list()[int()]` |
| a BigInt as list index | `List index out of range` (assignment: `List assignment index out of range`) |
| a range bound beyond 2**53 | `range bound is too large (limit 2**53)` |

**`:=` variables.** `let k := x * 2` stores the BigInt: the VM locks the variable to "integer", a later small int is accepted, and a BigInt is refused only while the variable
holds a small int (probed: Int<-Int ok, Int<-Big error, Big<-Int ok, Big<-Big ok). An inferred int whose initialiser *cannot* overflow (literal, `length`, a call, a range-loop
variable, arithmetic whose bound stays under 2**62: `mag()` in the emitter) is a plain `long long`; one that can is held as a `ys::I` and assigned through `ys::assign_locked`.
Leak: the box of such a variable is not freed when its scope ends (sanitizers run with leak detection off); every box that an operation consumes is freed.

**Where the VM is not plain arithmetic** (found by the fuzzer, all handled): `BigInt * float` is the VM's mixed operator (`ys::mixd`, not a double conversion);
the compiler folds literal-only expressions and keeps ONE constant for `0.0` and `-0.0` per function (so `0.0 * -1` prints `0.0` when a `0.0` constant exists before it in the function):
the emitter folds literal-only subtrees with `EvaluateConstBinary` and gives every zero literal the sign of the first zero constant of the function (`floatLit`);
an untyped list literal can hold BigInts (a list literal with an int expression that can overflow falls back).

## Frames and recursion

`depth` is a global counter that starts at 1 (the VM counts the frame of the script: measured, the VM allows one frame fewer than a counter starting at 0). Every function with a
user call takes a `ys::Frame` guard (`++depth`, RecursionError with the VM's message at 20000, `--depth` in the destructor so a caught error restores it); a function without user calls only
checks the limit. The program runs on a 1 GB stack thread like the old backend.

## Supported constructs

Functions (typed parameters and results, defaults that are literals, named arguments in source order of evaluation, overloads resolved by S2, recursion, `@` parameters on variables of the
same type); `let`/`:=` of the scalar and `list[int|float|bool]` types, multi-let of plain names, top-level `let` without calls, assignment and every compound operator on variables and list
elements, tuple-free multi-assignment (`a, b = b, a`), `if/elif/else`, `while`, `do ... while`, C-style `for let i := ... if ... then ...`, `for` over `range(...)`, `a..b`, `a...b` (step,
negative step, inclusive end), over a `list[scalar]` and over a string, `break`, `continue`, `skip n` (literal), `return`, `try/catch/else/finally` (built-in error types, `finally` without jumps inside),
`throw Type, msg`, rethrow of a caught error, `assert`, `println`/`print`, f-strings with format specs (through the VM's `__format__`), operators on `int float bool str` and lists (`+ - * / // % **` (literal
exponent), shifts, `&& || ^^ !!`, comparisons, `== !=` (truthiness), `=== !==`, `and or xor nand nor nxor !`, `is in`), ternary, string indexing and range slices, list indexing, `length`, `int float bool string`
conversions, `Math.*` and any other library function or method that has a signature and uses supported argument and result types, through the boxed bridge: every `str` method and every `list[scalar]` method
that S2 types (`ys::mcall`: the receiver is boxed as a VM value, the VM's own `Resolve_methods` runs, the receiver is read back). Natively inlined: arithmetic, comparison, indexing, `length`, `append`, string concatenation, `range` loops.
(The bridge costs a boxing per call; it is for correctness of the long tail, not for hot loops: `append`, `length` and indexing are native.)

Not in the subset (the whole file falls back, with the reason printed by `--strict-report`): classes, dicts, sets, tuples, lists of strings or lists of lists, unions and `T | None`, function values and lambdas,
user-module imports and any library but `Math`, destructors, `bigint`-typed values, `cached`, `switch`, comprehensions, slices of lists, `**` with a run-time exponent, named arguments to built-ins, `main` with parameters,
a `:=` float variable assigned an int, a bool as an index, `skip` with a computed count, a list literal whose elements can overflow, top-level statements other than `let`/`define`/`import Math`, an in-place mutated
or reassigned list/string while it is iterated.

## Speed (`scripts/strict_bench.py`, `tests/transpile/bench/strict/`)

Best of 5, `-O3`, instructions from `perf stat -e instructions:u` (Mi = million). **The machine was loaded (load average 20 to 100, one rotational disk) while this was
measured: take the instruction counts as the reliable column, wall times as indicative.** "old" = the same strict source forced through the old backend (`YMM_STRICT_OLD=1`).
The output of every column was compared with the VM's output (same).

| program | VM | old backend | new backend | hand C++ | new / hand |
|---|---|---|---|---|---|
| loop_sum (30M steps) | 1.637s 12072Mi | 0.048s 515Mi | 0.052s 574Mi | 0.053s 424Mi | 0.98x time, 1.35x ins |
| while_loop (20M) | 1.848s 12326Mi | 0.024s 159Mi | 0.024s 164Mi | 0.024s 184Mi | 0.98x, 0.89x |
| float_loop (10M) | 0.329s 2982Mi | 0.028s 25Mi | 0.028s 24Mi | 0.028s 24Mi | 0.99x, 1.00x |
| nested_loops (9M) | 0.571s 4776Mi | 0.166s 1156Mi | 0.019s 73Mi | 0.017s 67Mi | 1.12x, 1.08x |
| fib(35) | 2.163s 17212Mi | 0.150s 1513Mi | 0.083s 691Mi | 0.036s 221Mi | **2.27x**, 3.13x |
| collatz (300k) | 4.317s 35591Mi | 0.094s 397Mi | 0.095s 437Mi | 0.058s 164Mi | 1.64x, 2.66x |
| prime_sieve (900k, `list[bool]`) | 0.692s 2621Mi | 0.414s 3029Mi | 0.014s 47Mi | 0.011s 15Mi | 1.35x, 3.15x |
| list_build_sum (1M `list[int]`) | 0.642s 4157Mi | 0.842s 5003Mi | 0.032s 35Mi | 0.022s 16Mi | 1.42x, 2.16x |
| float_kernel (1M `list[float]` x20) | 9.483s 71675Mi | 11.607s 68435Mi | 0.171s 454Mi | 0.175s 192Mi | 0.98x, 2.36x |
| string_build (200k `+=`, index) | 0.074s 777Mi | 4.036s 997Mi | 0.013s 57Mi | 0.014s 18Mi | 0.93x, 3.15x |

(prime_sieve and string_build were re-measured after fixing two things the first run showed: `[true] * 2000001` is refused by the VM (list repetition limit 1,000,000), so the sieve is 900,000;
`s += x` was emitted as `s = s + x`, a copy of the string per step (1.7 s), now in place.)

Target (within 2x of hand C++ on the numeric kernels): met on the loops, nested loops, sieve, float kernel, list build and string build; **not met on `fib` (2.27x time, 3.1x instructions)**; `collatz` is
1.6x time / 2.7x instructions. Why: every `+ - *` has an overflow branch and a `to_int` check at the store (a few extra instructions, never-taken branches); `fib` also has the frame guard (`++depth`, limit test,
`--depth` in a destructor) and the argument conversion `to_int(sub(n, 1), S_PARAM)`. Not profiled further. The old backend on the same strict source is 1x to 300x slower than the new one on list and string programs
(it boxes through `Value`), and about equal on pure scalar loops (its typed-local fast path already was native).

### Compile time of the generated C++ (one program, seconds, loaded machine)

| program | old -O0 | new -O0 | old -O3 | new -O3 |
|---|---|---|---|---|
| collatz | 7.68 | 0.90 | 11.37 | 0.88 |
| fib | 7.04 | 0.80 | 11.69 | 0.63 |
| float_kernel | 9.00 | 0.81 | 17.86 | 1.02 |
| float_loop | 10.04 | 0.79 | 11.84 | 0.77 |
| list_build_sum | 8.81 | 1.59 | 13.69 | 1.04 |
| loop_sum | 18.41 | 0.72 | 11.79 | 0.76 |
| nested_loops | 29.70 | 3.24 | 15.02 | 0.77 |
| prime_sieve | 42.78 | 1.40 | 17.71 | 1.57 |
| string_build | 48.31 | 5.97 | 20.44 | 2.56 |
| while_loop | 27.74 | 2.24 | 18.41 | 1.81 |

The old column is inflated by I/O wait and, in the first rows, the first build of the precompiled runtime header; the design document's unloaded figure for the old backend is 2.7 to 4.0 s at -O0. The new
backend includes only `strict_rt.hpp` (a few hundred lines): a small program compiles in about 0.8 s including the link (measured alone).

## Tests and proofs

- `tests/strict/native/`: 63 programs, each reports `strict-native: yes` (the runner asserts it) and passes the differential check (VM against native, `scripts/transpile_check.py --expected --strict`). They cover every
  operator on the scalar types with the overflow edges (INT64_MAX + 1 in an intermediate, in a typed store, in `+=`, `++`, a loop counter, `*`, `**`, unary minus of INT64_MIN, `//` and `%` with negatives and zero, shifts),
  float edges (NaN, inf, -0.0, 0.1 + 0.2, 1e21, 1e-7), int/float mixing beyond 2**53, string indexing (negative, out of range), slices, unicode (bytes), the methods through the bridge, list aliasing in every form (`let`, `$`,
  parameters with and without `@`, globals, live loops), defaults and named arguments (with evaluation order), recursion to the limit and past it, errors in nested calls caught at each level, uncaught errors (exit status
  and header), `finally`, nested `break`/`continue`, `skip`, f-strings with specs, conversions, `:=` ints that grow into BigInts. `tests/run.sh`: 218 passed, 0 failed (the native folder runs inside the counted strict item; `STRICT_NATIVE=0` skips it).
- Fuzzing (`scripts/strict_fuzz.py`, seeded: typed functions, loops, edge values, string and list operations, a checkpoint per `try`): about 2,000 programs through the checker in batches (seeds 2-4, 10-12, 20-29, 40-45,
  50-51; about 8% of the generated programs are dropped before the run: the checker refuses them or the emitter falls back, mostly a list literal with an overflowing element). Differences found and fixed (each is a test or a rule in the emitter):
  1. a reference into a temporary list (`xs.sorted()[-2]`) dangled: `at()` on an rvalue returns a value;
  2. `BigInt * float`: the VM's run-time `OP_MUL` sums decimal chunks (a different rounding from `EvaluateConstBinary`): the instruction itself is run (`vmMul`);
  3. `-x` for floats is `0 - x` in the VM (`-(0.0)` is `0.0`) and the C++ compiler turns `0.0 - x` into `-x`: `ys::fneg` with an asm barrier;
  4. `nand` / `nor` evaluate both operands (C++ `&&` / `||` short-circuited);
  5. one constant for `0.0` / `-0.0` per function (`floatLit`) and VM constant folding of literal-only expressions (`foldConst`);
  6. named arguments are evaluated in the order written, not in parameter order;
  7. `float // float` can be a BigInt of any size (the range bound `mag()` assumed int operands);
  8. a string variable is read by the VM when the operator runs, after the other operand's in-place method (operand order in `seq`);
  9. element assignment, `range()` and slices have their own messages ("List assignment index out of range", "range() step must not be zero", the range-object rules for `a..b..c`);
  10. an untyped list literal can hold BigInts in the VM: such a literal falls back.
  **Known remaining difference (not fixed):** `BigInt * float` whose product leaves the double range: the VM's `OP_MUL` returns an exact BigInt (a 100-digit integer is printed), the native code has a float (`-inf`).
  Seen once in 2,000 (a 1.5e22 literal times an overflowed int); fixing it needs a dynamic result type.
- `-O0` against `-O3` (`scripts/transpile_opt_check.sh`) on the 63 native tests and the 10 benchmarks: 73 same, 0 different. AddressSanitizer + UBSan (`scripts/strict_sanitize.py`, leak detection off): 191 generated programs and the 63 tests, 0 reports.
- No regression: `ymm --emit-cpp` of the 389 non-strict programs of `example programs`, `tests/*.ymm` and `tests/transpile/*.ymm` is byte-identical between `de90567` and this branch. `scripts/transpile_check.py` over `tests` (466
  programs) and `example programs` (67): no program changed class against a baseline binary built from `de90567` (`example programs`: 54 pass / 12 vm_skip / 1 module both times); in `tests` only new native programs moved
  (through the old backend: cpp_error or runtime_diff on 6 of them; through the new one: pass).

## Coverage of the existing strict programs (`--strict-report`)

Native: `ok_header`, `ported/n_queens` (2 of 29). Fallbacks, the plan for the next stage:

| program | first construct outside the subset |
|---|---|
| ok_basic | function result `int \| None` |
| ok_classes, ok_classes_typed, ok_operators, ported/bank_account_simulation, classes_inheritance_super, errors_custom_classes, magic_methods_operators | classes |
| ok_collections, ported/word_frequency | `list[str]` |
| ok_functions, ok_lambda | function values, lambdas |
| ok_imports, ok_imports_typed | import of a user module |
| ok_modules | `import Random` (only `Math` is accepted) |
| ported/base_conversion, memoized_fibonacci_bigint | `bigint` results |
| ported/matrix_multiplication | `list[list[bigint]]` |
| ported/game_of_life | `list[list[int]]` |
| ported/rpn_calculator, stack_and_queue | `list[str]`, unions |
| ported/binary_search | expression kind at 44:20 (a method on a list literal / `list(0..1000)`) |
| ported/caesar_cipher | expression kind at 13:11 (a comprehension) |
| ported/prime_sieve | comprehension `[n for n in ... if ...]` |
| ported/sorting_algorithms | slice of a list (`xs[0..mid]`) |

`ok_dynamic_pragma` and `ok_import_from_dynamic` are not strict files. Order of value for S4: `list[str]` and lists of lists (7 programs), classes (7), comprehensions and list slices (3), `bigint` (3), `T | None`, lambdas, user imports.

## Where the design document and the S2 results were wrong or insufficient

1. Strings are mutable objects with in-place default methods (`s.upper()` changes `s`), and `str` methods are not marked `!` in S2's signature table (`list` methods are). The sharing rule (R9/R10) matters as soon as a string is in a list: S2 must mark them.
2. Lists and strings are values: `let b := a`, parameters and `:=` copy; `@` shares. The design assumed handle types for lists.
3. R11 ("overflow is an error"): untyped intermediates grow, a typed store raises, `x := e` keeps the BigInt (the variable stays "integer"); S2 types `x * y` and `let k := x * y` as `int` although the run-time value can be a BigInt. S2 should flag "may be a BigInt" (this stage recomputes it, `mag()`).
4. S2 accepts an int assigned to a `:=` float variable; the VM raises at run time. `and`/`or` of two non-bool operands yields an operand (value-position use is not supported here).
5. The AST: a named argument's key is a `StringExpr`; `i++` is `ExprStmt(IncDecExpr)` in a for-step but `AssignStmt(+=)` elsewhere; the VM compiler folds literal-only expressions and propagates known locals (not reproduced: only signed zeros would show).
6. `[0..-1]` on a list is empty (an empty range index selects nothing) while on a string `[-3..-1]` works: slices are the range object's rules. List slices fall back.
7. The recursion limit counts the script's own frame (`depth` starts at 1).
8. The old backend fails on strict programs it should handle (6 of the new tests); the class-typed-method-result bug from the S2 log is untouched (no classes in this subset).

## Changes in files that another agent is editing (for the merge)

`src/transpiler/*.cpp` and `include/ylang/transpiler_runtime.hpp`: no line changed. The only hook is in `src/yrun.cpp` (the driver): an `#include`, the `--strict-report` flag, and about 12 lines in the `if (transpileToCpp)` block
(try `strictEmitCpp` first for a strict file; skip `prePass` / the unsupported check / `finalize` when it succeeded). New files: `src/transpiler/strict_emit.cpp` (added to `CMakeLists.txt` with `src/strict_rt.cpp`).

## Not verified

- Programs the fuzzer cannot reach: lists of floats and bools beyond the ten native tests, user overloads with defaults, `try/finally` with jumps (falls back), very deep expression nesting at compile time.
- Behaviour when stdout is a closed pipe; programs that read stdin (`input` is not in the subset).
- Error positions: stores and the common errors carry the operator's line and column; some library errors carry 0:0 (only the header and the exit status are compared).
- `BigInt * float` out of double range; the leak of the box of an overflowed `:=` variable; the old backend's behaviour on the programs that now go native (compared only for the six cases above).
- Speed was measured on a loaded machine.
