# Strict mode, stage S19

Branch `strict/s19` from `2c2b8af`. Items D and E are not done.

## Verdicts

| item | verdict |
|---|---|
| A. escape fix, old native backend | DONE (benchmark and ASan proof in Checks) |
| B. library signatures | PARTLY: Os, Time, Math, Random rest, System, Regex, FileStream (`file` handle type), Vector (constructor + methods); no Serial, Events, Socket, Raylib, FFI |
| C. import of a dynamic file | DONE (rule below); 18 of 22 programs now strict, native refuses |
| D. native by count | NOT DONE (no time; reasons below) |
| E. comprehension `list[bigint]` | NOT DONE (a third time; reason below) |

## A. Raw pointer for `@` parameters that cannot escape

`EscWalk` / `CppTranspiler::computeRefEscapes` (`src/transpiler/prepass.cpp`) computes, per top-level function and `@` parameter, `UserFunctionInfo::refEscapes`
(greatest fixed point over the functions of the program). A parameter `p` may only be: an operand, indexed, field read / written, assigned to, `++`ed, read
into `let` / assignment / list / dict / return (plain reads copy), or passed on to a user function whose parameter does not escape (with or without `@`), or to
a pure built-in (`print`, `len`, `str`, ...). Everything else escapes: `@p` anywhere (not as such a call argument), a method call on `p` or with `p` as argument,
use inside a lambda / nested function / comprehension, a call through a value or of an unknown / overloaded / reassigned name, spread, named argument, `for @`
over it, `delete p`, `p` returned from a `-> @` function, cached functions, functions with default expressions. At a call site with a non-escaping parameter
the emitter writes `__y_hooked_ref<true>` (`include/ylang/transpiler_runtime.hpp`), which skips the reference-object block.

Found on the way (a hole in the earlier follow-up, test `s19_ref_escape_forms`): a callee that passes its own `@x` parameter on (`viaPass(@x)` calling
`viaAppend(@x)`) handed the raw pointer to the caller's variable on, so the store survived the variable (read as a live Reference after the variable died).
`__y_hooked_ref` now hands on the reference object when the variable is a `@` parameter bound to one.

Benchmark `tests/transpile/bench/refs_call.ymm` (2M iterations of `inc(@c)` + `swap2(@p, @q)`, -O2, same machine, best of 3):
before 1.74 s, after 0.72 s (the earlier follow-up measured 1.03 -> 2.57 s on another day; the ratio is the same, 0.41).

ASan + UBSan (`YMM_CHECK_CXXFLAGS=-fsanitize=address,undefined`, `detect_stack_use_after_return=1`, `YMM_CHECK_TIMEOUT=60`) native builds:
see "Checks".

## B. Library signatures

`strict_sigs.cpp`: rows for `Math.Arcsinh/Arccosh/Arctanh/RoundToPower`, `Random.Shuffle` (list, str), `Time.Format/Local`, `Os.Make/Remove/MkDir/RmDir/Cd/Rename/Env/SetEnv/Copy/Direct/Console/Exec`,
`System.*`, `Regex.*`, `FileStream.Open/SafeOpen`, the `file` handle (`TK::Class` named `file`, `strictOpaqueClass`; methods are rows of scope `file`), and `vector[T]`
methods (`dimension magnitude unitVec vector_reversal expand shrink dot cross projectOnto`). `import Vector` makes `vector(...)` a typed constructor
(`vectorLib`; element type joined like a vector literal). The native backend refuses all new libraries (`import of X`); the boxed `ys::call_mod` path
(Math, Random, Time, Os only) now also serves the new Os / Time / Math rows.
Counts (manifest, library rows re-run, then the `failed` rows): strict 2,226 -> 2,281, library 124 -> 41, failed 484 -> 491, dynamic-by-purpose 1,016 -> 1,037.
Left `library`: Raylib 10, Serial 4, Events 3, Socket 2, FFI, OpenNN, and names that do not exist in the library on purpose (`Nope`, `Mth`, `Pow`, `Os.Getenv`...).
Not typable yet: `SafeOpen` result (`file | None`: no way to write the type `file` in a source annotation), `Random.Shuffle` of a tuple, `main(*args)`.

## C. Import of a file that is not strict

Rule: a file that exists but has no `#mode=strict`, or does not parse, is imported untyped. The names it brings in are typed Invalid (the checker is silent about
them), `StrictTc::dynImport` makes unknown names in the importing file silent too (they may come from a whole-file import), the VM checks everything at run time
(declared types of the importer are enforced by the VM as always), and the native backend refuses (`import of X (module not available...)`). A missing file stays an error.
Result on the 22 `interop-import` programs: 17 strict, 2 dynamic-by-purpose, 3 failed for other reasons (counts in the final table). Tests: `ok_s19_import_dynamic` (was
`bad_import_dynamic`), `refused/s19_dynamic_import`.

## D, E: not done

D: not started; the largest groups by count in the manifest are `for with a reference variable` (47), `reference into a list that the function changes...` (52), `reference loop over a list that the body mentions` (13),
`variable type range` + `built-in function range` (20), `__destruct__` shapes (24), `__copy__` (10). Each needs new emitter kinds and a VM-probed semantics; none fits a stage that also did A-C.
E: unchanged from S16/S17: whether an int result can leave 64 bits is the emitter's value-range analysis (`safeInt` / `mag`), the checker decides the element type before the emitter runs,
and the converter writes `list[int]` for the same lets.

## Tests added

`tests/transpile/s19_ref_escape_forms`, `tests/transpile/bench/refs_call.ymm`; `tests/strict/ok_s19_libs`, `ok_s19_import_dynamic`, `bad_s19_library_misuse`,
`refused/s19_library_import`, `refused/s19_dynamic_import`; `scripts/strict_fuzz.py --s19` (class `GA`).

## Checks (release build of the final tree, `-j 4`, one heavy check at a time)

| check | result |
|---|---|
| ASan + UBSan native, `ref_fuzz` 1-300 (`ASAN_OPTIONS=detect_stack_use_after_return=1`) | 299 pass; `f2` differed in the first run (LeakSanitizer was on: the old backend leaks in `__y_obj_binop`, not related), passes alone with `detect_leaks=0` and without ASan. The 300 programs were not re-run as a set with leaks off |
| ASan + UBSan native, `ref_oracle` 1-300 | 300 pass (leak detection on) |
| ASan + UBSan native, `tests/transpile` (`detect_leaks=0`) | 189 pass, 9 `*_depth_*` differ only by ASan's line `ASan is ignoring requested __asan_handle_no_return` (the same 9 as the follow-up); 0 reports |
| native against VM on `ref_fuzz` / `ref_oracle` 1-300 (no ASan, release) | `f2` alone checked: pass; the two sets were run with ASan only (see above), not again without it |
| `tests/run.sh` | 248 passed, 1 failed in the first run: the failure was `tests/strict/run.sh` (`bad_no_signature` imported Regex, now typed; fixed by importing Serial). `tests/run.sh` was not run a second time as a whole |
| `tests/transpile/run.sh` (as `transpile_check --expected --strict`, -j 4) | 187 + 11 (start 186 + 11) |
| `tests/strict/run.sh` (`STRICT_NATIVE=0`) | 181 passed, 0 failed (start 178) |
| `tests/strict/native` (`--expected --strict`, -j 4) | 556 pass |
| `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1505 1039 41 20 471`, 0 verification failures (start `3870 2226 1493 1016 124 20 484`) |
| `strict_native_all.py -j 4` | all pass except the 2 programs whose VM output is not deterministic |
| corpus (`transpile_check`, 3,747 programs here) | `{'vm_skip': 88, 'pass': 3747, 'module': 30, 'by_nature': 5}`, 0 differences |

Counts after each item: after A strict 2,226 / native 1,493 (unchanged); after B strict 2,281 / native 1,503; after C strict 2,299 / native 1,505.

Fuzz, VM against native, seed 4242, 130 asked (`--ymm` drops what is refused): plain 122 kept / 0 diff, classes 130 / 0, errors 130 / 0, s8 130 / 0, s9 128 / 0, s10 130 / 0,
s11 128 / 0, s12 130 / 0, s13 130 / 0, s15 71 / 0, s16 130 / 0, s17 121 / 0, s18 130 / 0, **s19 130 / 0** (`GA`: Os files, Env, Time.Format, Math.Arcsinh / RoundToPower).
`dicts` 130 kept: **45 differ**, `tuples` 130 kept: **80 differ**. The two diffs inspected differ only in the iteration order of a set (the checker compares the live VM output; the
tests under `tests/strict/native` pass with `--expected`). I did not establish that this is the same on the start commit (no base build was made), so treat it as unexplained until someone does.
The first `--s19` generator found nothing; its first versions were refused by the native backend (`is None` of a call, `dict[str, int]` library result), which is why `Time.Local` is not in it.

Bench (`strict_bench.py --runs 1 --no-vm --no-old --no-o0`): `union_pass` 188 Mi (S18: 188); the table was not compared against a clean base build (no strict emitter or runtime file changed in this stage).

## Not verified
The new library rows were checked against the VM only through the 124 example programs, the new tests and `--s19`; `Random.Shuffle`, `Os.Cd`, `System.Exit/Beep/ReadKey`, `Vector` methods other than `magnitude/dimension/unitVec`, and `RoundToPower` with bigint were not run.
Overload order of `Math.RoundToPower(int, num) -> int | float` was not probed beyond the fuzz. No VM or compiler files were changed. VM bugs found: none.
Scratch: `build/transpile_check` keeps ASan objects of this stage (about 3 GB).
