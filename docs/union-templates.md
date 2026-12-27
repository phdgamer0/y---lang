# Union parameters: one C++ copy per member type

Status: built (27 December 2026, owner ruling "only where faster"), default in every strict native build. Sections "The research" and below are the study it is based on.

## What is built

In a strict native build (`ymm -t`, `--emit-cpp`) a function with a parameter of a union of plain values (`int`, `float`, `bool`, `str`: `int | float`, `str | int`, `int | float | str`, also through `define type Num = int | float`) is emitted once per member type that a call uses: `f_int(int64_t)`, `f_float(double)`. A call whose argument is a union itself calls a union copy, `f_int_float(const ys::Num &)`, which is the code of before. The VM, `ymm`, `-c`, the warnings and the errors know nothing of it: they see the program as written.

How (`src/strict_union_copies.cpp`, called by `emitUnionCopies` in `src/yrun.cpp`): after the program has passed the check and its diagnostics are printed, the native pass parses it a second time, gives each eligible function a hidden type parameter `__U<position>` with the union as its constraint, and lets the generics (`docs/generics.md`) make the copies. Errors of this second check are never shown: the function the error is about goes back to one version with a variant and the pass runs again (at most 4 times); if that does not end, or the result is outside the native subset, the program is emitted as before. A copy is taken only for an argument whose static type is exactly a member; an `int` for `float | str` takes the union copy, which widens it as the written function does.

What stays one version with a variant:

| form | why |
|---|---|
| unions with a class, `None`, a list, a fixed-width type, `bigint` | 7% (classes) or nothing (`None`) gained in the research; the others were not measured |
| the parameter is assigned, `p += 1`, `p, q = ...`, `if p is int as @n`, `@p` handed out, a closure `<<@p>>`, an argument of a function with an `@` parameter | another member could be stored; in the `float` copy `p = 1` would silently become `1.0` |
| `@p: int \| float` | the caller's variable has the union type |
| a parameter with a default value | a call that leaves it out says nothing about the type |
| methods, nested functions, lambdas | methods are chosen at run time (inheritance); a function inside a function is not at the top level |
| two or more definitions of the name | the overload is chosen between the signatures as written |
| a function used as a value (`let g := f`) | the value has the one written signature |
| `cached` functions | one cache for all calls |
| functions of an imported module | the module is emitted once, for every importer |
| parameters beyond the limit of 12 versions per function (the union copy counts as one: two parameters of two types are 3 x 3 = 9) | size; the parameters are taken from left to right |
| `switch p` with cases of different member types | the copy does not check (`case "a"` for an int) |

`YMM_UNION_COPIES=0` turns the copies off (to compare), `YMM_UNION_STATS=1` says on stderr which functions were copied and why one was not.

Measured (this machine, `ymm -t`, copies off and on; instructions from `perf stat`, best time of 5):

| kernel (40 M calls) | off | on |
|---|---:|---:|
| `int \| float` arithmetic | 3966 M, 213 ms, 48 520 B | 536 M, 37 ms, 44 040 B |
| `str \| int` dispatch | 1121 M, 61 ms, 48 376 B | 331 M, 22 ms, 44 128 B |
| classes, `int \| None` | unchanged | unchanged |

Over the 111 strict programs of the repository that get copies the generated C++ is 0.7% smaller in total (2 225 508 to 2 210 715 bytes; unused union versions disappear); the largest growth is 30% (`num_float.ymm`, 9.5 to 12.4 KB). On 19 of them (16 random and the 4 that grow most, one is both) `ymm -t` takes 0.6% more CPU time (56.0 s to 56.4 s, worst program +9%) and the stripped binaries are 0.4% larger (worst +9%).

Tests: `tests/strict/native/union_copies_*.ymm`, rule `union parameter` of `scripts/rule_table.py`.

# The research

(The prototype `YMM_UNION_MONO`, branch `proto/union-templates`, is not part of the product; "today" below is the state before.)

The idea: emit a function with a `T | V` parameter as a constrained C++ template, and every other function as `template <typename A = int32_t>`, so the type is fixed at compile time and `std::variant` and the run-time checks go away.

## One-page summary

1. **For a union parameter the idea is good, and most of it already exists.** The generics machinery (`docs/generics.md`) already makes one copy per type and already drops the dead `is` branches in each copy. Writing `f[T: int | float](a: T)` by hand gives exactly the wanted C++: `f_int(int64_t)` and `f_float(double)`, no variant, no tag test. The prototype only rewrites the source text of a union parameter into such a type parameter (about 130 lines, `src/strict_union_mono.cpp`). Nothing in the emitter changed.
2. **Option (b), one emitted copy per member type, wins over (a), C++ templates with `if constexpr`.** Reasons: the checker, the narrowing rules and the dead-branch pruning are already done for copies; a C++ template would redo that in the emitter (the `strict_emit_*` files, about 20 000 lines, all read the checker's static types) and every template body would be compiled for each use anyway. The emitted copies are plain functions, so every existing optimisation (overflow proofs, leaf checks, `__x` helpers) still applies.
3. **Gain on the kernels (instructions, `perf stat`, 20 M iterations x 2 calls):**

   | kernel | today | prototype | change |
   |---|---:|---:|---:|
   | `int \| float` arithmetic | 2221 M | 536 M | 4.1x fewer, 3.3x faster |
   | `str \| int` dispatch | 1121 M | 331 M | 3.4x fewer, 3.0x faster |
   | two classes `A \| B` | 646 M | 606 M | 1.07x fewer, 1.13x faster |
   | `int \| None` | 90.8 M | 90.8 M | none (GCC already folds `std::optional`) |

   `int | float` and `str | int` are the real wins (the `int | float` kernel today also runs a boxed `ys::Num` path). Objects and `T | None` gain nothing worth the work.
4. **Plain (non-union) functions gain nothing from templates.** A parameter of type `int` is already `int64_t`. The checks that remain (`leaf_check`/`Frame`, overflow checks `addk`/`mulc`, by-value list copies) are not type dispatch, and a template does not touch them. A template with `A = int32_t` would be *wrong*: y-- `int` is 64 bit with overflow rules. Making all 1000 functions of a program templates cost 0% compile time and 0% size in a synthetic test (23.0 s vs 23.1 s), so it is harmless but useless.
5. **How often it applies.** In the 235 strict files that have a union parameter, the prototype rewrites 113 functions. At the call sites the checker sees, 94 calls pass one exact type and 169 pass a value that is a union at run time. The test corpus is built to exercise unions, so it is biased towards union calls. `strict_examples` (12 exact, 0 union) and `apps` (4 exact, 6 union) are closer to real code. The corpus has very few union parameters in real programs (apps: 3 rewritable functions in 19 files).
6. **Recommendation: build only this, in this order:** (1) keep the prototype idea but do it in the checker, not in text; (2) fix the `int | float` native bug below first; (3) skip classes, `T | None`, templates for plain functions. Size: about 300 lines of C++ and 2 weeks of hardening, for a speedup that applies to a small share of programs.

## Found on the way: a wrong result in today's native code

```
define function g(const a: int | float) -> float: {
   if a is int: { return 5.0 }
   if a is float: { return a + 1.0 }      ~ emitted as `if (false)`
   return 0.0
}
```

`ymm -t` emits `if (false) {...}` for the second test, so `g(2.5)` returns `0.0` in a native build (the VM says `3.5`). In the kernel `numsum` the native program printed `119999997.0`, the VM and the prototype print `189999997.0`. The test `a is float` is statically true after the return, and the `K::NM` (number union) path emits the constant the wrong way round. Needs a separate fix and test. (`is float` first, without the earlier `is int`, is correct.)

## 1. What the emitter does today

Facts from `src/transpiler/strict_emit_types.cpp` (`kindOf`, `cppT`) and from real `--emit-cpp` output.

| source type | C++ parameter | test of `is` |
|---|---|---|
| `int \| float` (`K::NM`) | `const ys::Num &` (a struct with a float flag; ints go through `ys::nbin`, which is bigint aware) | `a.isF` |
| other scalar unions (`str \| int`, flat lists, tuples, bool) (`K::U`) | `const std::variant<int64_t, std::string> &` in the checker's fixed member order; a bigint is `ys::Num` | `std::holds_alternative`, then `std::get` |
| `T \| None` (`K::P`) | `std::optional<T>` by value | `has_value()` |
| unrelated classes, maybe None | `const std::variant<ys::op<A>, ys::op<B>> &` (handles) | `holds_alternative` |
| `int \| bigint`, fixed-width unions, `file \| str` | `ys::Num`, or `ys::V` (the VM's own value) | run time |

At the call the argument is wrapped: `weigh(std::variant<int64_t, std::string>(std::in_place_type<std::string>, s))`. For a `str` that is a copy of the string into the variant; for an object it is a handle copy. `x is int as n` is `holds_alternative` plus a copy (`int64_t n = std::get<...>`) or a reference for a string. The native backend refuses an `as` binding of an `int | float` (`strict-native: no: \`as\` binding of an \`int | float\``), so such a program runs on the old backend or the VM.

Generics (`docs/generics.md`, `docs/generics-design.md`): an instance is made by parsing the generic's tokens again with the type parameters bound (`Parser::instantiate`), named `first_int`, `weigh_str`. In an instance an `is` test on the bound type is decided at compile time: the dead branch is neither checked nor emitted, and the rest of the `if` chain after a true test is dead. A union argument (`f[int | str](7)`) stays an ordinary run-time test.

What remains in an ordinary non-union function (emitted from `f(a: int, xs: list[int], s: str) -> int`):

```cpp
static int64_t f(int64_t a, std::vector<int64_t> xs, const std::string &s) {
    ys::leaf_check();                       // recursion depth guard
    ... ys::mulc<3>(a, _ovf) ... ys::addk<ys::S_TYPED,3,4>(lhs, n, "t") ...   // overflow checks, 64-bit int rules
    for (size_t i = 0; i < xs.size(); ++i) t = ys::addk<...>(t, xs[i], "t");
```

No tag, no variant, no type test. The `std::vector` parameter is a copy because the parameter is not `const`. A template would not remove any of this: the types are already exact, the checks are about overflow and depth, and the copy is a copy rule of the language. A `const` parameter already becomes `const T &`.

## 2. Static type at the call, over the corpus

Method: a scan of the signatures (`scan.py`: top-level split of each parameter type on `|`), and the prototype's own statistics (`YMM_UNION_STATS=1`: one line per generic call in the last checker pass, with the type arguments the checker chose). "Exact" = the type argument is one member type. "Union" = the argument is itself a union at run time, so the union copy is called.

Functions with a union parameter (strict files; methods and nested functions included):

| corpus | strict files | strict functions | with a union parameter | union parameters | `T \| None` only |
|---|---:|---:|---:|---:|---:|
| `tests/strict/native` | 1346 | 7428 | 460 | 608 | 76 |
| `strict_examples` | 2655 | 4337 | 26 | 30 | 2 |
| `apps` | 153 | 1430 | 55 | 66 | 16 |
| `example programs` | 66 | 0 (all dynamic files) | 0 | 0 | 0 |

Prototype run over the files that have such a function (235 files; the prototype rewrites only top-level functions, without default value, without `@`, without assignment of the parameter, without `None`, without `return p` / `switch p`, one definition, never used as a value, at most 8 copies):

| corpus | files | functions rewritten | not rewritten: method or nested | not rewritten: other reason | calls with one exact type | calls with a union value |
|---|---:|---:|---:|---:|---:|---:|
| `tests/strict/native` | 195 | 108 | 117 | 232 | 78 | 163 |
| `strict_examples` | 21 | 2 | 11 | 9 | 12 | 0 |
| `apps` | 19 | 3 | 22 | 26 | 4 | 6 |

Notes. "Other reason" counts each reason per function, so it also counts functions that have a `None` union (the biggest group) or a default value. The calls are the ones the checker sees in the last pass, including calls inside other generic instances. Calls from a method of an unrewritten class are not counted. In `apps` 16 of 19 files stop with an error for reasons that are not the prototype (modules, libraries from other folders; run from the file's folder). One test (`wide_union.ymm`) is refused by `ymm -t` both with and without the prototype.

So the exact-type call is the common case in programs written for people (`strict_examples`, 12 of 12), and the union-valued call is common in tests that exist to test unions. Real apps have few union parameters at all (about 1 function in 25 files).

## 3. The prototype

**Where.** `src/strict_union_mono.cpp` (function `unionMonoRewrite`), called from `src/yrun.cpp` right after `scanPragma` when `YMM_UNION_MONO` is set. It tokenises the source and rewrites `define function f(p: int | float, b: int)` into `define function f[__U0: int | float](p: __U0, b: int)` on the same line. Everything after that is the existing generics: inference of `__U0` from the argument, a copy per type (`f_int`, `f_float`), the union copy `f[int | float]` for a union-valued argument, and the dead-branch pruning. Debug output with `YMM_UNION_STATS=1`; the product limit is `YMM_UNION_MONO_LIMIT` (default 8). Two small hooks print statistics (`strict_generic.cpp`, `strict_types.cpp`).

**Option (a) versus (b).**

| | (a) C++ template + `if constexpr` | (b) one emitted copy per member (chosen) |
|---|---|---|
| checker work | the body is checked once with the union; `x is int as n` still needs a run-time-looking narrowing in the emitter | each copy is checked with the exact type: narrowing, dead branches and the `as` binding of `int | float` just work (the native backend refuses that `as` on a union today) |
| emitter work | every expression emitter must work on a type that is only known after C++ deduction (`ys::Num`, overflow kinds, `K::` kinds all come from the checker's static type) | none |
| unused members | all members compile in every instance unless `if constexpr` guards them (it needs two-phase-safe code) | only live code is emitted |
| virtual methods, function values, recursion | cannot be templates (virtual) | same: keep the union version |
| error messages | C++ template errors | y-- diagnostics (`f[int]`) |

**Cases, as built or found.**

* *Union kept:* a call whose argument is a union at run time (the instance `f[int | float]` exists and is the old code), function values (`let g := f`; skipped), several definitions of one name (skipped), methods and nested functions (skipped in the prototype; virtual methods must stay), recursion (works: inside `f_int` a call with a narrowed `int` calls `f_int`, a union-valued call calls the union copy).
* *Parameter reassigned in the body* (`p = 2.5` for `p: int | float`): skipped. In the `int` copy the store would be a type error. Needs a checker rule (keep the union copy for that function) in the real version.
* *By-reference `@p`:* skipped for the same reason (a write through `@` may store another member).
* *Return depends on the parameter type:* a `-> int | float` function that does `return p` does not check in the copy (`cannot return from 'f[__U0]': found __U0`). The prototype skips `return p` and `switch p`. The real version must make the return type of a copy the declared type.
* *`T | None`:* not done. Today a `T` bound to `int | None` is **not narrowed by `is None`** in a generic (`orz[T: int | None](v: T)`: `v + 1` after `if v is None: return` is S0024; same for `is not None`). The checker limit blocks the prototype (29 of the 72 broken files in the first run were this). A manual overload `define function orz[T: int](v: T)` next to the plain `orz(v: int | None)` works (generic overloads, exact type wins) but gains nothing (see 4).
* *Several union parameters:* the copies multiply (`int | float` x `int | float` = 4, three of them = 8). The prototype takes parameters left to right while the product stays at 8 or less and leaves the rest as unions (20 functions hit the limit in the test corpus, 8 in apps). A limit of 8 copies per function is proposed; a function with more union parameters keeps the later ones as unions.
* *Tasks:* `spawn f(x)` of a rewritten function was not tried; the copy is an ordinary function, so it should work, but it is not tested.
* *Generic functions already written by the user:* no change.

**Check of correctness.** Results in section 6.

## 4. Measurements

Machine: 12 cores, other builds were running, so time is median-of-5 `task-clock` (ms) and the main number is `instructions:u` from `perf stat`. g++ -O3 (the build of `ymm -t`), C++20. Each kernel: 20 M iterations, two calls per iteration (so 40 M calls). Sources: `/tmp/claude-1000/s/410965160970/scratchpad/uni/k/*.ymm` and `.../hand/hand.cpp`.

| kernel | today (instr / ms) | prototype (instr / ms) | hand templates, inlined | hand templates, noinline | hand `std::variant`, inlined | hand `std::variant`, noinline |
|---|---:|---:|---:|---:|---:|---:|
| `int \| float` arithmetic | 2221 M / 225 (wrong result) | 536 M / 69 | 583 M / 67 | 663 M / 84 | 583 M / 73 | 683 M / 85 |
| `str \| int` dispatch | 1121 M / 117 | 331 M / 39 | 383 M / 42 | 463 M / 61 | 1043 M / 109 | 1243 M / 153 |
| objects `A \| B` | 646 M / 68 | 606 M / 60 | 183 M / 20 | 183 M / 21 | 183 M / 20 | 183 M / 21 |
| `int \| None` | 90.8 M / 12.5 | 90.8 M / 12.2 (manual overload) | 143 M / 18.6 | 243 M / 39 | 143 M / 19.4 | 403 M / 63 |

How to read it.

* The emitter's own code carries per-call work that the hand-written C++ does not (`leaf_check`, `Frame`, checked arithmetic), so the emitter columns and the hand columns are not the same program. Compare *today* with *prototype* (same program text, same checks), and compare hand templates with hand variants.
* Hand-written C++ shows what the type dispatch costs when the compiler cannot see through it: `str | int` with a variant is 2.7x the instructions of the template (a string is copied into the variant at each call); with objects the compiler removes everything either way (the handle is trivially cheap and the kernel's arguments are loop invariant); `optional` is cheap because it is one flag.
* The `int | float` gain is mostly not the variant: today's code boxes the number in `ys::Num` and does the bigint-aware add (`ys::nbin`) for the `int` member. The copy per member type uses plain `int64_t` and `double`.
* The objects kernel gains 7%, because the variant of two handles is replaced by one handle, not by nothing.
* A hand `if constexpr` template and a monomorphised copy (the prototype) are the same code; the instruction counts differ only by the emitter's own checks.

**Binary size and compile time (`ymm -t`).**

| program | today | prototype |
|---|---:|---:|
| `numsum` kernel: native binary | 48 320 B | 43 832 B |
| `strint` kernel: native binary | 48 176 B | 43 928 B |
| `objs` kernel: native binary | 64 888 B | 64 888 B |
| `ymm -t` time of each kernel (3 s each) | 3.2 s, 3.3 s, 3.4 s | 3.2 s, 3.1 s, 3.6 s |
| 2 large test programs (`fuzzn_3_12`, `fuzzn_2_7`, 1300 to 1600 lines of C++, machine loaded) | 24.1 s, 25.5 s | 27.5 s, 24.9 s |
| C++ lines of those programs | 1607, 1301 | 1613, 1301 |

The size changes are small because few functions are rewritten and each copy is small. The large-program timing is inside the noise of a loaded machine; the emitted C++ grows by 6 lines. For a program where *many* functions have union parameters the cost is one extra function per member and per function, plus the union copy if a union-valued call exists.

**Cost of making every function a template** (synthetic, 1000 functions, each 3 statements with a loop and a `std::vector`; `template <typename A = int64_t> static auto fN(A a)` called with `fN<>(x)`; g++ -O2, `/usr/bin/time`): plain 22.98 s, 567 640 B; template, deduced 23.09 s, 576 304 B; template with the default argument 22.56 s, 547 640 B. No measurable cost; no gain either. (With deduction from an `int` literal the type is `int`, not `int64_t`, which would silently change the overflow rules: another reason not to do it.)

## 5. Recommendation

| step | what | code | gain | risk |
|---|---|---:|---|---|
| 0 | Fix the native `int \| float` bug (`is float` after `is int` return emitted as `if (false)`) and add the test | small | correctness | none |
| 1 | Union parameters of `int \| float`, scalars and `str` as copies (option b), done in the checker where a generic instance is made, not in text; same eligibility as the prototype; the `K::NM` boxed path stays for union-valued calls | about 300 lines (checker: eligibility, a hidden type parameter, call-site inference; emitter: none) | 3x to 4x fewer instructions on kernels that call a small function with a union parameter in a hot loop; programs with no such function: 0 | the instance count grows (limit 8 per function); error messages must show the user's name, not `__U0`; a union-valued call still uses the old path |
| 2 | Let `is None` narrow a generic `T` bound to `x \| None` | checker, unknown size | unblocks `T \| None` unions (but they gain 0 today) | low value |
| 3 | `as` binding of `int \| float` natively | emitter | a program that today falls back to the old backend stays native | small |
| not worth it | classes `A \| B` (gain 7%), `T \| None` (gain 0%), `template <A = int32_t>` for every function (gain 0%, changes overflow rules), templates inside function bodies (the emitted code has no generic bodies left after monomorphisation) | | | |

What it does not gain: overflow checks, the `leaf_check`/`Frame` guard, copies of by-value lists, calls through function values, virtual methods, any call whose argument is a union at run time. What the user sees: nothing, except speed (and the `as` fix).

Order: 0, then 1, then 3. Stop after 1 if the measurements on a real program (none of the apps has a hot union parameter) do not show a gain; the apps in the corpus do not.

## 6. Verification of the prototype

Native programs built with `YMM_UNION_MONO=1 ymm -t`, run, and compared:

* 9 files of `tests/strict/native` that have an `.expected` without warnings, against the `.expected` file (5 of them differ only by the `Program finished successfully` line, which the file keeps from stderr): 9 of 9 equal.
* 25 more files with a rewritten function, native prototype against the VM (stdout and exit code): 25 of 25 equal.
* The other rewritten files (about 70) were only checked to pass the checker (the fuzz tests keep warning text in their `.expected`, so stdout alone cannot be compared). This is a sample, not the full test suite; the suite was not run.
* The `numsum` kernel: prototype `189999997.0` (equal to the VM); today's native build `119999997.0` (the bug above).

## Files

* `src/strict_union_mono.cpp` (new), `src/yrun.cpp` (+2 lines), `CMakeLists.txt` (+1), `src/strict_generic.cpp` and `src/strict_types.cpp` (one statistics line each, only with `YMM_UNION_STATS`).
* Kernels, scan script and the raw statistics: `/tmp/claude-1000/s/410965160970/scratchpad/uni` (not in the repository; may be cleaned up).
