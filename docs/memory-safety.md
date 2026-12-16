# Memory safety of native builds: audit of 2026-12-15 (branch `safety/audit`, base `206123e`)

Goal: a native program (strict native `strict_emit.cpp` + `strict_rt.hpp` + `strict_rt.cpp`; old native `src/transpiler/*` + `transpiler_runtime.hpp`) prints what the VM prints or raises the VM's error. It must not corrupt memory, read freed memory, or die with a signal. Where a check cannot be made safe the construct is refused natively with a reason (the program then falls back to the old backend, or to the VM).

Method: one targeted y-- program per audit item (scratch folder, not kept except the regression tests named below), run on the VM, on strict native and on old native built with `-fsanitize=address,undefined` (`scripts/strict_sanitize.py` flags), plus the existing suites and fuzzers under the same sanitizers. Output of the VM and native compared line by line.

## Table

| # | item | status | evidence |
|---|---|---|---|
| 1 | escaping `@` captures | safe as-is | `tests/strict/native/mem_closure_escape.ymm` (str / list / dict captures, counters, closure returned from a closure, recursion, param capture, 200 closures made in a loop), `closure_full`, `closure_ref_escape`; a closure over a reference into a list (`let r = @l[1]` then `<<@r>>`) is refused by strict (`reference into a list that the function changes, passes on or reassigns`) and the old backend matches the VM (ReferenceError). ASan+UBSan clean on VM-equal output. |
| 2 | `@` references to list elements / dict values / fields | safe as-is (strict: ints/floats/bools only, the rest refused) | `mem_ref_grow.ymm` (2000 appends then write through the ref, `clear`, write after death), `s20_ref_*`, `r14_dead_references`. Dict / str-list / field / nested-list refs: strict refuses (`reference to a dict entry of this type`, `reference expression`), the old backend answers like the VM. ASan clean. |
| 3 | mutation during `for` | safe as-is | list append / pop / clear / delete / insert, dict insert / delete / clear, set add / discard / clear, nested loops that clear the outer list: VM = native, ASan clean (tests/strict/native `h15_*`, scratch `a3_*`). Loops that reassign the list, set / dict loops with non-int keys: refused with reason. |
| 4 | destructors at scope exit | safe as-is | cycles with `__destruct__` that reads the other object, a destructor that raises, replacement of the last reference, error unwinding: strict refuses cycles with destructors, old native matches the VM and is ASan clean. |
| 5 | deep recursion | fixed (3 gaps) | both backends already count calls (`ys::Frame`, `__YFrame`) and raise the VM's `RecursionError` text; the old backend also checks the real stack; strict native runs on a 1 GB stack. 19,000-deep plain, mutual, method and constructor recursion, `forever()` caught and uncaught, 8,000,000-long object chain destroyed: VM = native (scratch `a5_*`, plus `ymm -t` builds with the default stack limit). Gaps fixed: fixes 6, 7, 8. |
| 6 | boxed VM objects vs the VM garbage collector | safe as-is | strict native never calls `gc_collect` (no entry point in `strict_rt`); `bytes` and big ints are `shared_ptr` boxes. Old native collects cycles only when a class has `__destruct__`; a stress (240000 cyclic objects while native locals hold a list, a 2**200 big int, a closure, a dict of lists, a tuple) is ASan clean. |
| 7 | `--release` | safe as-is | `YS_FX_RELEASE` is only tested by `YS_FX_OVF`, which wraps fixed-width `+ - * neg // ** <<`. Index, key, dead-ref, recursion, division by zero checks stay (scratch `a7_rel.ymm` built with `--release`: IndexError, KeyError, ReferenceError, RecursionError, DivisionByZeroError all raised, int8 127 + 1 wraps to -128). Warnings are errors under `--release` (D103). |
| 8 | size and integer edges | fixed | see "Fixes" 1, 2, 3. `list * huge`, `bytes * huge`, `str * huge`, `range` with huge bounds, slices with `+-2**63-1`, `bytes(huge)`, `center` / `ljust` / `zfill` huge: VM = native after the fixes. |
| 9 | strings | safe as-is | UTF-8 and byte indexing, `s[i] = c`, slices with extreme bounds, `replace` / `split` / `find` with empty arguments: VM = native, ASan clean. One divergence that is not a safety issue: after a byte store makes a string invalid UTF-8, the VM's `upper()` / `lower()` leave it unchanged and native upper-cases the ASCII letters. |
| 10 | raw pointers, references into containers, casts | fixed (2 bugs) | read `strict_rt.hpp`, `strict_rt.cpp`, `transpiler_runtime.hpp`: `reinterpret_cast` of `Big*` (box), of `std::exception_ptr` (guarded by an exact `typeid` test and a `static_assert`, libstdc++ / libc++ only), `memcpy` of two flag bytes. The emitter kept `auto &slot = at_w(list, i)` across the right-hand side: fix 4. The VM crashed on `l.extend(l)`: fix 5. |

## Fixes

1. `list * n` / `bytes * n` in the VM: the size check multiplied `size * count` in unsigned arithmetic, so a count near 2**64 / size wrapped to a small number and the loop then ran for ever (`[1, 2, 3] * 6148914691236517206` hung). It divides now (`count > 1000000 / size`); an empty list or bytes value gives an empty result at once (it used to loop `count` times, also `int i` overflowed). Same in `interpreter.cpp` (`*=`), `vm_ops.cpp` (bytes), strict `check_rep`, old native `__y_binop`, strict `list_mul` / `list_rep_c`. Tests: `tests/mem_repeat_huge.ymm`, `tests/strict/native/mem_repeat_huge.ymm`.
2. Strict native `str * n`: the limit was "1e9 characters", the VM's is "count > 1,000,000" (a message `String repetition too large`), and `"" * 9223372036854775807` ran 9e18 iterations. Now the VM's rule.
3. `round(x)` of a float of 1e19 or more returned a float from the library while the checker types it `int`; native read it with a C++ cast of an out-of-range double (undefined; printed -9223372036854775808). `round(x)` now returns an int (a big int beyond 64 bits, as `int(x)` does; `round(x, n)` is unchanged). `Value::asInt()` of a float saturates (nan -> 0) instead of casting (undefined), and `as_I` in the strict runtime refuses an out-of-range float. Test: `tests/strict/native/mem_float_int_edges.ymm`.
4. Strict native, store into a list element: `l[i] = f(l)` and `l[i] += f(l)` took a C++ reference to the slot before the right-hand side ran. A right-hand side that appends or clears the list (vector reallocation) left the reference dangling: heap-use-after-free (found by ASan on a `list[str]`, also real for `list[int]`, `list[obj]`, `list[float]`, fixed-width lists). The emitter now evaluates the index, then the old value (compound), then the right-hand side, and looks the slot up again for the store (`ys::at_w(list, i)` checks the index again: this is also what the VM does, `l[2] = clear_l(l)` raises `List assignment index out of range`; before, native stored into the cleared list). Cost: zero (prime_sieve, matrix_nested, string_list, list_build_sum, refs_elem_plain, particles, state_machine, fib, method_calls: +2000 to +3000 instructions of 45M..690M, a constant). Test: `tests/strict/native/mem_store_grow.ymm`.
5. VM `l.extend(l)`: `elems.insert(end, o->begin, o->end)` with `o` the list itself is undefined; a list of strings or lists segfaulted. It copies first. Test: `tests/mem_extend_self.ymm`.

6. VM, use after free: a function that nothing else held was freed while it ran. `make_counter()()`, `make_pair()[0](5)`, `[define lambda ...][0](4)` (a returned or temporary closure called at once) and a lambda that clears the list / dict that holds it all freed the `FunctionObject` at the end of `OP_CALL` (`Value callee = pop()` was the last owner; the frame holds a raw pointer). Found by the ASan VM on `tests/closure_full.ymm`. Fixed in `OP_CALL`: a callee that nothing else holds, a closure and a lambda are parked in the frame (`CallFrame::singleCacheKey`, which only a cached function uses). Cost (`perf stat -e instructions:u`, base `206123e`): fib_untyped 3,998,750,115 -> 3,984,586,848 (-0.4%), loop_sum_untyped 3,545,532,099 -> 3,545,537,868 (0.0%), n_queens 3,736,729,761 -> 3,747,993,082 (+0.3%). An extra `shared_ptr` member in every frame was tried first: +1.6% on fib. Test: `tests/mem_call_temp_function.ymm` (the ASan VM reports it on the build without the fix). Open: the fast path `OP_Q_GETVAR_CALL` (a named function held by a global) does not park the callee; a global function that deletes its own variable while running is not covered (the same test with `g = 0` inside a global lambda is clean under ASan because lambdas are parked).
7. Strict native `$x` of a long object chain (`$head` of a 300,000-node linked list): the VM raises `RecursionError: Maximum nesting depth exceeded (1000 nested containers)`, native copied it (recursion on the C stack: it would overflow it for a long enough chain). `ys::dp` has the VM's guard now (999 nodes copy, 1000 raise, as the VM). Test: `tests/strict/native/mem_copy_deep.ymm`. Print / equality of deep structures are not guarded in native (a chain that long cannot be printed, a program has no `println` of a list of 1000 nested lists without nesting its type 1000 deep); not changed.
8. `--max-depth` / `YMM_MAX_DEPTH`: the VM accepts 100 .. 5,000,000 and keeps 20,000 for anything else; native took any positive number (`YMM_MAX_DEPTH=400000000` segfaulted a strict native program, 30,000,000 worked where the VM keeps 20,000). Both native backends clamp like the VM; strict native also checks the stack address once the depth is above 20,000 (`stack_check`, floor set in `runBody`), so 5,000,000 frames of a big function raise `RecursionError` instead of running off the 1 GB stack. Below 20,000 nothing is added to `Frame`'s hot path except one compare of `depth`.

## Refusals (strict native -> old backend -> VM), existing ones that carry the safety argument

Nothing was added: every unsafe shape found was fixed instead. Programs that still use the old backend because strict refuses them were checked on the old backend with the same sanitizers (the reasons: `reference into a list that the function changes, passes on or reassigns`, `reference to a dict entry of this type`, `reference expression`, `reference loop over a list that the body mentions`, `loop over a list the body reassigns`, `dict method clear on a dict of lists`, `__destruct__ outside the matched shapes: objects that can refer to each other in a cycle`). Corpus programs that lost native because of this audit: 0 (`strict_examples_check --all`: 3870 rows, 0 verification failures; `strict_native_all` and the corpus run: identical pass counts to the base).

## Sanitizer coverage (AddressSanitizer + UBSan, `-O1`, leak detection off)

| what | programs | result |
|---|---:|---|
| strict native, `tests/strict/native` (`strict_sanitize.py`), base build | 704 | clean |
| same, final build | 710 | clean (also after the last `Frame` change) |
| strict native, fuzz (`strict_fuzz.py --classes --errors --dicts --tuples --fixed --s15 --s16 --s17 --s18 --s20 --s22 --s23 --s24 --vectors`, seeds 11 12, via `transpile_check.py` + `YMM_CHECK_CXXFLAGS`), base build | 810 | all pass, no report |
| same, seeds 21 22, final build | 813 | all pass, no report |
| strict native, sample of `strict_examples` (every 6th file, unique names) | 367 | 330 clean, 36 not strict-native, 1 not built (a 100,003-line program: ASan compile of 8 MB of C++ did not finish in 38 minutes, killed) |
| old native, `tests/transpile` (`transpile_check.py --expected`), final build | 210 | 196 pass, 4 library modules, 10 depth tests that ASan cannot run (5 `ASan is ignoring requested __asan_handle_no_return` false positives of the stack switch, 5 timeouts at `-O0` + ASan; `tail_gc_many` passes by hand at `-O1`) |
| old native, `example programs` (all) + book examples (every 12th, 306 files), final build | 373 | 353 pass, 17 VM-skipped (stdin, libraries, not deterministic), 0 diffs, 0 reports |
| old native, GC stress (240,000 cyclic objects with destructors while locals hold list / big int / closure / dict / tuple), by hand | 1 | clean |
| VM (ASan+UBSan build, `-DYLANG_SANITIZE=ON`), `tests/*.ymm` | 284 | 1 report that is an ASan artifact (`bugfix3_runtime_values`: 500 nested native-to-VM runs, ASan frames overflow 8 MB; clean with `ulimit -s 262144`) |
| VM, whole corpus (`strict_examples`, book examples, `example programs`, `tests/strict`, `tests/transpile`, files under 200 KB; run from a scratch copy, stdin empty, `ulimit -s 1 GB`) | 7,370 | 2 reports, both ASan false positives of deep recursion with exceptions (`r7_depth_builtin`, `r9_depth_nested_runs`: "nested bug in the same thread" after `__asan_handle_no_return` ignored the stack) |
| VM ASan build, before the fix of fix 6 (`tests/run.sh`) | 306 | 1 real finding (fix 6), the 3 artifacts above |

Every finding of the sanitizers is listed in "Fixes": 4 (heap-use-after-free, strict native), 5 (segfault, VM), 6 (heap-use-after-free, VM). Items 1-3 were found by the targeted programs, not by a sanitizer (hang, wrong text, undefined cast).

## Checks (`scripts/checks_for_change.sh 206123e` on `7fc981f`; after the last commit, which only changed `Frame` in `strict_rt.hpp` / `strict_rt.cpp`, the strict native, `tests/*`, `strict_native_all`, fuzz and sanitizer runs were repeated: same results)

| check | result |
|---|---|
| `tests/run.sh` | 307 passed, 0 failed |
| `tests/transpile/run.sh` | transpile 195 pass, typed 11 pass |
| `tests/strict/run.sh` | 202 passed, 0 failed |
| `tests/strict/native/run.sh` | all programs pass (710 .ymm, 6 new) |
| `strict_examples_check.py --all` | 3870 rows, 0 verification failures |
| `strict_native_all.py` | 0 failures (skips: 31 read stdin, 2 not deterministic, 2 VM timeout) |
| strict fuzz 5 modes x 60 (seed 4242) + `transpile_check --strict` | 300 / 300 pass |
| corpus (`example programs` + book examples, 3,893 files) | 3,746 pass, 89 VM-skipped, 31 modules, 22 by nature, 4 unsupported; 0 runtime diffs, 0 native crashes |

## Performance

| program | base `206123e` | final | change |
|---|---:|---:|---:|
| VM fib_untyped | 3,998,750,115 | 3,984,586,848 | -0.4% |
| VM loop_sum_untyped | 3,545,532,099 | 3,545,537,868 | 0.0% |
| VM n_queens | 3,736,729,761 | 3,747,993,082 | +0.3% |
| strict native, `prime_sieve`, `matrix_nested`, `string_list`, `list_build_sum`, `refs_elem_plain`, `particles`, `state_machine`, `fib`, `method_calls` (`-O2`, instructions:u, measured after fix 4; `fib` and `method_calls` again with the final `Frame`) | 26M .. 691M | +2,000 .. +8,000 each | 0.0% (a constant, process start) |

Cost of each added check: fix 4 none (same bounds check, the slot is looked up after the value instead of before); the `Frame` guard keeps one compare of `depth` against `soft_depth` on every call (native `fib` 691,364,694 -> 691,372,859 instructions, `method_calls` 115,589,204 -> 115,590,750); the stack-address check runs only past 20,000 nested calls. Two first versions of the guard cost +8.6% and +4.3% on `fib` (a second compare, then a returning slow-path call that made the compiler reload `depth`); the shipped one raises from an inline cold block like the original. Copy guard only on `$` of objects. VM call pin: three loads per call (fib: no measurable change).

## Open / not changed

- Divergences found that are not memory safety: strict native `extend` of a list of lists / strings copies the elements (`ys::cellcopy`) while the VM shares them (`q.extend(q); q[0].append(9)` shows 9 twice in the VM only; `r.extend(w)` then `w[0].append(8)` shows in `r` in the VM only). After a byte store that makes a string invalid UTF-8 the VM leaves `upper()` / `lower()` unchanged and native upper-cases the ASCII letters.
- Native `print` / `==` of structures nested deeper than 1000 levels is not guarded (the VM raises); a typed program can only build such a structure through objects, whose `__display__` already has `DispGuard`.
- A destructor chain through a field of the object's own class (`next`, `right`) is freed in a loop since the speed batch (docs/longtail.md, `strict/speed`): a 150,000-node chain no longer uses one C++ frame per link. Chains through two fields of one class (a degenerate tree that only grows to the left) still recurse on the other field; before that batch the limit was about 16 million nodes for any chain (8,000,000 tested, 40,000,000 not run: the machine thrashed).
- `OP_Q_GETVAR_CALL` callee pin (fix 6).
- Library code behind `import Os` / `FileStream` / `Regex` in native programs was not audited here (it is the VM's library code, covered by the VM sanitizer runs above only where the corpus uses it).
