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
