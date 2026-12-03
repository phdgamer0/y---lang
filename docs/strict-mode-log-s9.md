# Strict mode, stage S9: log (bigint, strict-module imports, cached, enum dict keys; stage PARTLY done)

Branch `strict/s9`, base `1c74b4c`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `src/strict_types.cpp` + `include/ylang/strict_types.hpp`
(module sources for the emitter), `scripts/strict_fuzz.py` (`--s9`), `scripts/transpile_check.py` (backend column, `--native`), tests in `tests/strict/native/`
(`s9_*`, `port_*`, `fuzzb_*`, `mod_*`), benchmarks in `tests/transpile/bench/strict/` (`bigint_fact`, `cached_sq`).

RESULTS_PLACEHOLDER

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
