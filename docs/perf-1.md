# Perf 1 (D151)

Branch `strict/perf1` from `feature-transpiler` (`9dd7d9a1`, 2026-12-19). Owner-approved perf round: profile first, fix the top items, typed native comprehensions, constant literals, VM fast paths, readable `--emit-cpp`.

## 1. Profile (the numbers behind the work)

Tools: `perf record -e cpu-cycles:u` (no call graphs: the kernel here refuses `--call-graph`), `perf stat -e instructions:u` through `scripts/strict_bench.py`. All 41 programs of `tests/transpile/bench/strict` were run under `perf record` on the VM; the table adds the samples of all programs (so a long program weighs more). Release build, this machine.

### VM, all bench programs together

| share | symbol | what it is |
|---:|---|---|
| 38.1% | `VM::run` | the dispatch loop itself |
| 5.1% | `std::vector<Value>::push_back` | the operand stack: an out-of-line call per push (the copy constructor of `Value` is not small) |
| 4.7% | `VM::callValue` | calls that are not the inline plain-call path (variadic, methods, closures) |
| 3.6% | `fitAlt` | the type check of a value against a `TypeSpec` (typed list stores, typed arguments) |
| 3.1% | `shared_ptr::_M_release` | reference counting |
| 2.3% + 2.0% | `malloc` / `free` | lists, strings, frames |
| 2.2% | `LazyPos::operator int` | line / column fetched for a slow-path helper that was called with positions (`EvaluateConstBinaryAt`) |
| 1.3% + 1.2% | `ListRefObject::checkStore`, `get_ptr` | `@` references to list elements |

Per program (VM, top symbols besides `VM::run`):

* `collatz` (3.4 s): `EvaluateConstBinary` 8.7%, `push_back` 7.5%, `LazyPos` 3.2%. The cause: `OP_FLOOR_DIV` had no int fast path (`OP_MOD` has one), so every `n // 2` went through `EvaluateConstBinaryAt` with a dunder lookup first.
* `float_kernel` (6.7 s): `fitAlt` 12.6%, `StackRefObject::get_ptr` 6%, `attachElements` 4.9%, `fitSpec` 3%. Part of it is the check of a `list[float]` argument on every call (the VM appears to re-validate all 1,000,000 elements of `a` and `b` at each of the 40 calls: two O(n) passes, `fit` then `attach`; read from `enforceType`, not measured with a call graph), part is `fitAlt` copying the value (`Value x = v`) before it looks at it.
* `refs_elem_plain` (3.4 s): `ListRefObject::get_ptr` 17%, `checkStore` 11%.
* `linked_list`, `narrow_as_copy`, `variadic_calls`: `callValue` 9-11%, `malloc`/`free` 8-14% (argument vectors, frames), hash lookups of field names 5%.

### Native, strict backend

`scripts/strict_bench.py` (best of 3, native vs the hand-written C++ beside each program), before this round: geometric mean of time native / hand = 0.931, of instructions 0.835 (34 programs with a hand version). The backend is already at hand-C++ level for loops, calls, objects and strings; the programs above 1.1x are all in the 10-20 ms range where one cache miss shows: `dict_count` 1.47x (19 ms), `matrix_nested` 1.15x time / 2.10x instructions (the checked `at(...)` of a list of lists against the hand version's unchecked index), `collatz` 1.15x (checked `% //` arithmetic). The measurable native hot spots were therefore not in the loops but in the constructs that still went through the boxed `ys::I` path: int comprehensions (item 2).

## 2. Changes, with timings

Every timing is the wall time on this machine, best of 3 for native, one run for the VM, same binary except for the change.

| # | change | program | before | after |
|---|---|---|---:|---:|
| 1a | VM: int fast path in `OP_FLOOR_DIV` (same result as `EvaluateConstBinary`, divisor 0 and -1 still take the slow path) | `collatz` (VM) | 3.43 s | 2.42 s |
| 1b | VM: `fitAlt` answers a plain value (no reference, no fixed-width, no class name, no element types) without copying it | `float_kernel` (VM) | 6.72 s | 6.24 s |
| 2 | native: int comprehension `[x * 2 for x in xs]` fills a reserved `std::vector<ys::i64>` with the checked arithmetic of a typed `int * int`; the first overflow throws `ys::CompOvf` and the same loops run again with BigInts (the old code) so the VM's error text `expected list()[int()], got list()[bigint(), int()]` is kept | 100 x `[x * 2 for x in xs]`, 1M elements | 0.97 s | 0.22 s |
| 2b | native: `reserve` for comprehensions without a filter over one list variable or one `a..b` range (also list-of-list results) | included in 2 | | |
| 3a | VM: `OP_BUILD_LIST_CONST hi lo`: a list literal of ints / floats / bools (2 or more elements) is built from one constant of the chunk | 3M x `let a = [1, 2, 3, 4, 5, 6, 7, 8]` | 0.57 s | 0.36 s |
| 3b | VM: same, a function with a local `let const primes = [8 ints]` called 20M times | `cl.ymm` | 11.2 s | 9.4 s |
| 3c | native: `list + list` reserves `a.size() + b.size()` once (it copied `a` and then reallocated) | | | |
| 3d | native: function-local `static const` for `let const xs = [constants]` | 20M calls of a function with a local 8-int list | 0.18 s | 0.21 s (slower: not done) |

Not done, with the reason:

* Frozen constants for the VM (`let const xs = [constants]` read without a copy): the claim in the D149 notes that `OP_CONSTANT` of a list deep-copies is true only for a list the compiler folded into one constant. An ordinary literal compiles to one push per element and `OP_BUILD_LIST`, which is what 3a replaces; sharing one list object between evaluations would need a proof that the binding never escapes or mutates, which a single-pass compiler cannot give (the callee of an argument may be defined later or in another module). 3a keeps every evaluation a new list and removes the per-element dispatch instead.
* Native `static const` locals (3d): GCC already removes the allocation of a function-local constant list when the list is only read, and the guard variable of a function-local static costs more than that. Measured, so not emitted. `list_cat`, `list_mul` and `list_rep_c` now all reserve their exact size (`extend` is already one `insert` of a forward range).
* VM constant folding (item 4): already complete. `tryExtractConstant` folds arithmetic, comparison, `and` / `or`, string and list concatenation of literals; a bigint result is a constant (`9223372036854775807 + 1` is `BIG 9223372036854775808`), `10 // 0` is left in the code and raises at run time, and `YMM_NO_FOLD=1` switches it off (`scripts/fold_check.py`). `x + 2 * 3` folds the `2 * 3`. Nothing to add.
* VM superinstructions (item 4): the quickening pass (`quickenChunk`: `OP_Q_LL_BIN`, `OP_Q_LK_BIN`, `OP_Q_LL_CMPJ`, `OP_Q_LK_CMPJ`, `OP_Q_CMPJ`, `FAST_IADD`...) already fuses load-local + load-const + binary op and compare + jump. The profile shows no remaining pair above the noise except the operand-stack `push_back` (5%), which is the representation of `Value` and not an opcode pair. Not changed.
* Typed fast path for `append` on typed lists: the profile of `list_build_sum` / `float_kernel` shows `fitAlt` at 3-12%, which 1b reduces; the typed-list check itself (`checkWrite` + `attachSpec`) stays, because a typed list can be written by paths that do not know the element type.
* Re-validation of a typed collection argument on every call (`float_kernel`: two O(n) passes per call): a "validated" flag on the list would remove it but every in-place builtin would have to clear it; left for an owner decision, it is the biggest remaining item in the VM numbers.
* Set and dict comprehensions: already typed (`ys::Set<T>` / map `insert`), no change.

## 3. Native emit style (item 5)

* (Superseded by D225 in report.md: the names are the y-- names, in `namespace prog`, in `-t` and `--emit-cpp` alike.) `--emit-cpp` only (the text `-t` compiles is unchanged, so the binary is the same): `v_count` is written `count_` (when no other name of the file is `count_`), `long long` is written `ys::i64`, and the lines are indented by brace depth. A sample before / after is in the report. `scripts/transpile_check.py` builds from `--emit-cpp`, so the whole native suite compiles the pretty text.
* `std::int64_t`: not used. On LP64 Linux it is `long`, a different type from the `long long` of `ys::i64`, `Value::iVal` and every overload of the runtime; making the two the same would touch the VM bridge. `ys::i64` is `long long` everywhere, which is what `std::int64_t` is on Windows and macOS.
* A `namespace yrt = ys;` alias was not added: it would only rename the prefix and every test that greps `ys::` would change.
* `clang-format` is not called (no new dependency, and its output depends on the version); the built-in indenter is deterministic.
* C++ standard: stays `-std=c++17` (`src/yrun.cpp`, `CMAKE_CXX_STANDARD 17`, `msvc.yml` `-std:c++17`). The CI toolchains are g++ from `ubuntu-latest` / `ubuntu-24.04-arm` / Fedora, Apple clang on `macos-latest`, MSVC on `windows-latest`, MSYS2 g++; users compile the emitted file with whatever `c++` they have. No C++20/23 feature was found that measures better or reads cleaner than the C++17 form (`constexpr`/`consteval` are not needed: `ys::modc<N>` and `ys::mulc<N>` are templates already and GCC folds them), so no feature-test macros were added.

## 4. Benchmarks

Geometric mean of native / hand C++ time over the 34 programs that have a hand version (`scripts/strict_bench.py --no-old --no-o0 --runs 3`):

| | time | instructions |
|---|---:|---:|
| before (`9dd7d9a1`) | 0.931 | 0.835 |
| after (machine loaded by another build: the small programs are 10-30 ms) | 0.952 | 0.835 |

The instruction counts are identical before and after (no native loop code changed); the time difference is noise of 10-30 ms programs on a loaded machine. The native gain of this round is in the constructs the bench does not contain (`comp_typed_fast`: 4.5x). (The task text said about 1.12; that figure is not what this script prints for the new backend on this machine; the number above is the script's.)

VM, same runs (one run each, the machine was loaded, +-10%): `collatz` 3.43 s -> 2.65 s, `linked_list` 3.25 -> 2.95, `while_loop` 1.25 -> 1.05, `narrow_as_copy` 3.97 -> 3.47, `lambda_apply` 2.28 -> 2.05, `cached_sq` 0.70 -> 0.64; `tuple_step` 2.89 -> 4.13 in that run and 2.76 / 2.88 / 2.82 when run again alone (noise). Geometric mean of VM time after / before over the 41 programs: 1.006 in the loaded run (the gains are in `//` and typed stores only).

## 5. Emitted C++ before / after (`[x * 2 for x in xs]`, `xs: list[int]`)

Before:

```cpp
std::vector<long long> v_ys = [&]() __attribute__((always_inline)) { std::vector<ys::I> _t1;
{
    for (size_t _t2 = 0; _t2 < v_xs.size(); ++_t2) {
        long long v_x = v_xs[_t2];
        _t1.push_back(ys::mul(ys::mk(v_x), ys::mk(2LL)));
    }
} return ys::comp_li(std::move(_t1), "Type mismatch for 'ys': ", 4, 4); }();
```

After (`--emit-cpp`):

```cpp
std::vector<ys::i64> ys_ = [&]() __attribute__((always_inline)) { std::vector<ys::i64> _t4;
    _t4.reserve(xs_.size());
    try {
        {
            for (size_t _t5 = 0; _t5 < xs_.size(); ++_t5) {
                ys::i64 x_ = xs_[_t5];
                _t4.push_back(/* checked x * 2: __builtin_mul_overflow, on overflow ys::ovf_bin2 -> sink S_COMP throws ys::CompOvf */);
            }
        }
    } catch (const ys::CompOvf &) {
        std::vector<ys::I> _t1;          // the old BigInt pass, unchanged
        ...
        return ys::comp_li(std::move(_t1), "Type mismatch for 'ys': ", 4, 4);
    } return _t4; }();
```

## 6. Tests

* VM: `tests/list_literal_const` (new opcode, also run as `.ymc` / `.yb` by `tests/run.sh`; equal with `YMM_NO_FOLD=1`).
* Strict native: `comp_typed_fast` (typed pass, overflow in the first / middle / last element, filter, function return, `sum` of a comprehension), `const_lit_local`.
* Final checks on the merged binary: `scripts/checks_for_change.sh feature-transpiler` all six lanes rc 0 (native 2,459 programs, fuzz 5 x 60, corpus), `tests/run.sh` 340 passed 0 failed, `tests/strict/run.sh` 236 passed 0 failed, `strict_examples_check.py --all` 3,866 rows 0 verification failures (strict 2,504 / native 2,459 as before), `strict_sanitize.py` over `tests/strict/native` clean 991, `strict_bench.py` above.
