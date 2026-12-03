# Strict mode, stage S9: log (bigint, strict-module imports, cached, enum dict keys; stage PARTLY done)

Branch `strict/s9`, base `1c74b4c`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `src/strict_types.cpp` + `include/ylang/strict_types.hpp`
(module sources for the emitter), `scripts/strict_fuzz.py` (`--s9`), `scripts/transpile_check.py` (backend column, `--native`), tests in `tests/strict/native/`
(`s9_*`, `port_*`, `fuzzb_*`, `mod_*`), benchmarks in `tests/transpile/bench/strict/` (`bigint_fact`, `cached_sq`).

## State of the work items

| item | state |
|---|---|
| 1 `bigint` | DONE for scalars (parameters, results, variables, `:=` from a bigint), `list[bigint]`, `list[list[bigint]]` (index, store, loops, `transpose`, `$`), `dict[K, bigint]` (index, store, `is in`, `length`, printing), BigInt literals, `int | bigint` conditionals. NOT: bigint fields, bigint in methods / function types / lambdas, dict literals with bigint values. All five bigint programs but `ok_operators` are native. |
| 2 imports of strict `.ymm` modules | DONE: named imports, nested modules, imports inside a function / loop, module state shared, classes and overloads across files. A whole-module `import "x.ymm"` is refused by the checker itself. Not native: a mutable global imported by name, a global imported inside a scope, calls in a module initialiser, non-strict modules, stdlib (`Random`). `ok_modules` stays on the old backend because it imports `Random`. |
| 3 `cached` | DONE for functions and lambdas with int / float / bool / str parameters and int / float / bool / str / bigint / None results. NOT: list or object parameters or results, methods, `int | float` parameters. |
| 4 the open programs | PARTLY: `dict[Color, str]` (enum keys / values) done, `ok_enum_types` native. NOT started: `dict[str, list[int]]`, variadic parameters (measured: a variadic parameter is a TUPLE at run time although the checker types it as a list; `xs.append` raises `append() not supported on this type`), `__traverse__` with `int | str`, dicts returned from functions (measured below), `list | None`. |
| 5 destructors | NOT started (no probe run, so no destruction order was measured); `ok_classes_typed` stays on the old backend. |
| 6 `transpile_check.py` | DONE: each strict program gets a `backend` (`new` when the C++ includes `strict_rt.hpp`, else `old`), the report prints the counts, `--native` turns a strict program on the old backend into `unsupported`. |

A dict returned from a function (probe `scratch`, not used): `{1: a, ...}` built from a parameter prints in the order of a dict literal (reverse fill), a constant literal `return {1: 7, ...}` of a function with no parameters prints in the order of a loop of inserts (the compiler folds the call), a function with a parameter called with constants still prints as a literal. The exact folding rule was not found, so those functions still fall back.

## Coverage (`scratch/cov.sh`: every program of `tests/strict/ported`, `ok_*`, `types_*`; 33 files, 2 dynamic)

**25 of the 31 strict programs are native** (S8: 18). The target of 26 was NOT reached. New: `base_conversion`, `matrix_multiplication`, `memoized_fibonacci_bigint`, `types_basic`, `ok_imports`, `ok_imports_typed`, `ok_enum_types`.
First blocker of the 6 still on the old backend (`ok_dynamic_pragma`, `ok_import_from_dynamic` are dynamic files and never native):

| program | first blocker |
|---|---|
| `ok_operators` | tuple `+` (`t + (2.5,)`), then set difference, `str + int`, `a and f` into `int | float`, `int | bool`, `&`... (not counted one by one: removing a line breaks the checker for the later ones) |
| `ok_classes_typed` | `__destruct__` (by decision: not started) |
| `stack_and_queue` | `__traverse__` (then `int | str` unions, `dict[str, list[str]]`) |
| `ok_collections` | `dict[str, list[int]]` (then set methods, `minmax`, ...) |
| `ok_functions` | variadic parameter (then `**attrs`, spread arguments, `omit`) |
| `ok_modules` | `import Random` (a stdlib import keeps the file on the old backend by rule) |

## Results (final binary, run after the last code change `operands of a BigInt operation are evaluated in order`)

* `bash tests/run.sh build/release/ymm`: 229 passed, 0 failed. `bash tests/strict/run.sh build/release/ymm`: 123 passed, 0 failed.
* `bash tests/strict/native/run.sh build/release/ymm`: all programs pass, every program asserted to report `strict-native: yes`. 366 `.ymm` files (S8: 309 programs); **52 new programs** with an `.expected` file:
  12 hand-written or ported (`s9_imports_basic`, `s9_bigint_basic`, `s9_bigint_containers`, `s9_cached_basic`, `s9_cached_lambda`, `s9_slices`, `port_baseconv`, `port_matrixmul`, `port_memofib`, `port_typesbasic`, `port_okimports`, `port_okimportstyped`)
  and 40 `fuzzb_11_*` kept from the fuzzer; plus helper modules (`mod_s9_counter`, `mod_s9_nested`, `mod_s9_fz`, `mod_strict`, `mod_geometry`).
* Fuzz (`scripts/strict_fuzz.py --s9`, VM against native through `scripts/transpile_check.py --strict --native`, all programs on the new backend, 0 differences): seeds 41 to 45 = 250 + 250 + 246 + 250 + 40 = **1,036 programs**
  (generated 1,040, 4 refused by the checker). The `--s9` programs mix bigint values at the int64 edge (`2**63 - 1`, `2**63`, `-2**63`, `10**30`) with `+ - * // % << ** &&`, `abs`, ternaries, `list[bigint]`, `dict[int, bigint]`, matrices, cached functions and lambdas, slices, imports.
  Also on the final binary, older generators as a regression check: `--s8` (100), `--classes` (100), `--errors` (100), `--dicts` (100), `--tuples` (100), plain (95): all equal to the VM. On earlier binaries of this stage seeds 1, 11, 21 to 24 (and the 40 + 60 + 995 programs of the first runs) also had 0 differences; the leaks found later were not output differences.
* `-O0` against `-O3` (`scripts/transpile_opt_check.sh`), ALL 366 native test files in 4 chunks: 93 + 91 + 92 + 90 = 366 same, 0 different.
* Sanitizers (`YS_LEAKS=1 scripts/strict_sanitize.py`), ALL 366 files: clean 365, 1 report: `obj_mutual` (a reference cycle, by decision, older test). `int_locked_vars` (the BigInt box of an overflowing `:=` variable, known since S3) is clean now: the leak was `V::I_` not freeing the box it consumed.
* `ymm --emit-cpp` of the 242 non-strict programs of `example programs` and `tests/transpile`: byte-identical to the output of a build of 1c74b4c (`scratch/base`), run after the last change (`scratch/emitcmp.py`: exit status and C++ text; the 26 strict programs of those folders are skipped).

### Speed (`scripts/strict_bench.py --runs 3`, machine shared, wall times noisy; instructions in millions; run on the binary before the last leak fixes, which only touch boxed values)

| program | VM | old backend | new backend | hand C++ | new / hand |
|---|---|---|---|---|---|
| bigint_fact (3000! three times, then length and leading characters) | 0.028s 178Mi | 0.028s 167Mi | 0.027s 163Mi | 0.026s 150Mi (`BigIntObject`) | 1.05x time, 1.08x ins |
| cached_sq (3M calls of a cached function, 5000 keys) | 0.566s 6499Mi | 0.168s 1891Mi | 0.038s 196Mi | 0.033s 145Mi (`unordered_map`) | 1.16x time, 1.36x ins |

The BigInt benchmark is dominated by the VM's BigInt class that every backend uses; the new backend saves only the interpreter overhead. Compile time of the generated C++: bigint_fact 0.49s at -O0 (old backend 4.39s), cached_sq 0.56s (old 4.03s).

## Bugs found
1. (leak, fixed) `V::I_` did not free the BigInt box it consumed: every `typeof`, `V::of` and `vof(Num)` of a boxed value leaked; it also was the old `int_locked_vars` leak.
2. (leak, fixed) a discarded BigInt value (`(void)(f())`, `ident(7) === 7.0`) and a temporary evaluated before a later argument raised were never freed: `ys::drop`, `ys::IT`, operands of a BigInt operation are evaluated in order when one has effects.
3. (old backend, NOT fixed, outside the allowed files) a `cached` function returning `None` runs its body on every call (`nn(1); nn(1)` prints twice, the VM once); the old backend also gives wrong output for bigint programs that it does accept (`N N N FF` where the VM prints the numbers).
4. (checker, NOT fixed) a variadic parameter `*xs: int` is typed `list[int]` by the checker but is a tuple in the VM, so `xs.append(1)` passes the checker and raises at run time. (Repro: `scratch/p/f.ymm` of this work: `define function mut(*xs: int) -> list[int]: { xs.append(99) return xs }`, `mut(1, 2)`.)
5. (VM quirks, matched not fixed) `x[a:b]` treats a BigInt or float bound as missing (`s[2**70:]` is the whole string); an index with a small BigInt-typed value raises `List index out of range`; `int(<BigInt-typed value>)` returns a BigInt.
6. (fixed) a strict file with a class whose method read a top-level global was refused by the emitter (`name 'X'`): classes were emitted before the globals were declared.

## Not verified
* Error positions and file names inside module code: an uncaught error in an imported module prints the importer's file name natively (the VM prints the module's, `mod.ymm:16:16  in fail()`); the tests compare the header line only.
* `import` of a module from another directory than the importer's with the same text path (the emitter refuses a path that names two files).
* A module whose top-level initialiser can raise (the initialiser runs at the import statement natively; the VM runs it when the import executes: probed only for pure initialisers, a call in an initialiser keeps the file on the old backend).
* Mixed BigInt / float comparisons at magnitudes above 2**53 for BigInt-typed small values (fuzzed with edge values, not proven).
* Slices with float bounds, `cached` with NaN keys (`unordered_map` with `==`: never matches, like the VM, not run).
* The sanitizers do not instrument the VM library. The three leak fixes were checked on the programs that leaked, then on all 366 files.
* Destructor order (not started), variadics, kwargs, spread, `__traverse__`: nothing was measured or emitted.

## What the VM does (probed on the VM before each construct)

### `bigint`
* A `bigint` value is an int that may be a BigInt. Arithmetic on BigInts gives an int again when the result fits 64 bits (`Value::BigInt(shared_ptr)` demotes), so `big - big` is the int 0.
* A typed place is NOT coerced on `let x: bigint = 5`, on `x = 7`, on a list element, a dict value or an append: the value stays an int (`x === 5` true, `typeof` "integer").
  The coercion `int -> BigInt` (`Value::BigInt(long long)`) happens only when an argument enters a `bigint` parameter (also of a lambda) and when a value is returned from a function declared `-> bigint`.
  A small BigInt differs observably: `ident(5) === 5` is false, `xs[widen(0)]` raises `List index out of range` (an index with a BigInt saturates), `ident(5) === ident(5)` is true.
* A `bigint` field is locked to int by the VM (`let self.v: bigint = 0` then `self.v = <BigInt-typed value>` raises `Cannot change type of locked field 'v': it holds int(), got bigint()`): such fields fall back.
* The checker refuses a bigint as an index or a slice bound, as an argument of `max` / `min` / `clamp`, and `bigint | None`; `int(x)` of a BigInt-typed value is accepted.
* Native: a `bigint` place is a `ys::IOwn` variable (the `dyn` machinery of S3, now with `typedBig`: plain stores), a parameter `ys::I pi_x` turned into `ys::IOwn v_x(ys::to_bg(pi_x))`, a result `ys::I` returned through `ys::to_bg`.
  `ys::I` with a non-null box now means "a BigInt-typed value", also one that fits 64 bits (`fromValue` no longer demotes a BIGINT the VM produced). `list[bigint]` is a list of `ys::Num` cells (the representation of `list[int | float]`, never a float),
  `dict[K, bigint]` values are `ys::Num`. An integer literal that does not fit 64 bits is `ys::big_lit("...")`. `a if c else b` of an int and a bigint is the branch taken as it is.
  Not native (fallback): bigint fields, methods with bigint in their signature, `function[...]` types and lambdas with bigint, `bigint` in a multiple `let`, `dict` literals with bigint values, loops / comprehensions / methods of such dicts, `x is in list[bigint]`.

### `cached`
* The key is the list of the coerced arguments (defaults included, named arguments by position), equal by type and value: `1` and `1.0` are two keys for an `int | float` parameter, but `fl(1)` and `fl(1.0)` are one key for `x: float` (coerced first);
  `0.0` and `-0.0` are one key. A list argument is a key by content, the key shares the list object (a later append to the list makes the stored key stale): such functions fall back.
* A hit runs nothing (no frame, no side effect, a `None` result is stored too: `cnone(1)` prints once). An error is not stored: the next call runs again. A result list is stored as the very object (`mk(1).append(9)` is seen by the next `mk(1)`): list results fall back.
* A `cached` lambda has one cache per source site: two closures made by the same `define cached lambda` expression share it (also across loop iterations). Counted calls: `maker()` twice, `f1(1), f2(1)` run the body once.
* Native: `ys::CallMemo<V, A...>` (an `unordered_map` of the argument tuple) in a function-level `static`; the body runs inside an immediately called lambda so a hit costs no `ys::Frame`. Parameters int, float, bool, str; results int, float, bool, str, bigint, None.
  Methods, reference / variadic parameters and `int | float` parameters fall back. (The old backend runs a cached `None` function twice: it prints `nn 1` twice where the VM prints it once. Not touched.)

### Slices `x[a:b:c]`
* The VM's `getSliceIndices` (a Python-like slice on strings and lists, step 0 raises `ValueError: Slice step cannot be zero`). Only an int that is not a BigInt counts as given: a missing bound takes the default of the step's direction.
  Native: `ys::slice_idx` (a copy of that code) behind `ys::str_pslice` / `ys::list_pslice`. `s[1..3]` (a range index) is the older `ys::str_slice`.

### Imports of strict `.ymm` modules
* Only `let`, `define` and `import` can stand at the top of a file, so a module body has no side effect except through a call in an initialiser (`checkNoCalls` keeps such files on the fallback). A module is run once, at the first `import` that executes; a never executed import loads nothing.
* The checker loads each module once per file now (`gModulesByFile`), so a function imported by two modules is one declaration; `strictModuleSource(path)` hands the typed module program to the emitter.
* Native: the module's functions and classes are emitted with the importer in one C++ unit (names of classes and globals must be unique across the units, else fallback), its top level becomes `ymod_N()` (guarded by a static flag) that the import statement calls.
  A module global that is imported by name must be `let const` (a copy taken at import time equals the global only then); a global imported inside a scope, `main` in a module, an import of a non-strict file or of `Random` / `Time` ... fall back.
  Classes are now emitted after the top-level globals are declared (a method can read a global; this also fixes a strict file with a class reading a global).

### Enum members as dict keys and values
* An enum member is its int / str at run time: `dict[Color, str]` is a `ys::Dict<long long, std::string>` (same hash and order as `dict[int, str]`).
