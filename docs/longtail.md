# Long tail (branch `vm/longtail`, from `d253526`, 2026-12-15)

## Status per item

| # | Item | Status |
|---|---|---|
| A1 | strict native `bytes` with a typed representation (stores, in-place methods, `for b in bytes`, `is in`, `bool(b)`, bytes in containers) | left (see below) |
| A2 | strict native `list[function[...]]` and function-typed fields | done |
| A3 | W0046 also for names captured by `<<@*>>` | done |
| 4 | VM: a fresh object passed to a constructor (or `__call__`) gets no `__copy__` | done |
| 5 | native `__ref__` | left (see below) |
| 6 | old native: `System.Args()[0]` is the source file name | done |
| 7 | Events: portable `Key` Enum, key functions take `Key \| int` | done |
| 8 | native `list[int64]` / `list[float64]` own element type | done |
| 9 | `x++`, `range`, `abs`, `sum/min/max` on fixed-width values (same type back), native too | done |
| 10 | native `T \| bigint` widening unions | left (see below) |
| 11 | VM: `uint8 \| bigint` product past 127 bits | done |
| 12 | native `list[int]` element-store error column | done |
| C | `sort` with a comparator on `list[str]` | done |
| C | `===` on functions | done (identity of the function object) |
| C | `__inspect__`, `__delete__`, non-trivial `__traverse__`, dict of dict, `set[list]` / `set[Box]`, function values with ref / variadic parameters, indexing a range variable, vector functional methods | left, still refused with their reasons (see below) |

## What changed

* **4**: the constructor path (`OP_CALL` on a class, and the `__call__` path) copied its arguments into a local vector and then onto the stack, so a fresh
  object had two holders and looked shared to the `use_count` test of `bindCopyHook`. The arguments are moved now. `Box(Point(1, 2))` runs `__copy__` once (the
  `let self.p = p` inside the constructor binds the named parameter `p`), a named variable twice. `tests/copy_fresh_ctor.ymm`. Changed expectation:
  `tests/binding_hooks.expected` loses one `__copy__ in box'` line (the copy of a copy).
* **11**: `T | bigint` arithmetic computed products in 128 bits and used a marker value when it overflowed; the marker became a wrong BigInt. The exact product is built
  through `BigIntObject::mul` now (`src/fixed.cpp`). `tests/fixed_union_bigint_mul.ymm`.
* **A3**: `ConstLint::captureLint` also handles `<<@*>>`: the names of the body that an enclosing scope declares are declared in the walk, and those never written
  produce one W0046 for the `@*` naming them with the suggested `@const` list (error in strict and under `--release`). The write notion is the old one: a name that is
  returned or passed on counts as written. Changed expectation: `tests/closure_unmutated_ref` (the test used `@*` with a read-only `return c`; it reads `c + 1` now and the
  header says `@*` is linted).
* **12**: element stores `l[i] = v` and `l[i] += v` of plain lists reported the column of the index; they report the column of the assignment operator like the VM
  (`tests/strict/native/list_store_error_col`).
* **6**: the generated `main` fills `g_scriptArgs` with `{ymm, <source>.ymm, args...}` (`tests/transpile/system_args_script`).
* **7**: `src/stdlib/events.cpp` has a table of keys; `Events.Key` is an Enum (members are ints from `0x40000000`, above every Windows VK code and X11 keysym), the key functions translate
  a `Key` to the platform code and pass any other int through. The strict signature table knows `Events.Key.*`. Documentation: `Documentations/LibDoc/Events/events.txt`, book chapter 13.14.1.
* **9**: checker: `++` / `--` accept fixed-width values; rows `abs(fx) -> fx`, `sum/min/max(iter[fx]) -> fx`, `min/max(fx, fx) -> fx`, `range(xnum...)` with `xnum` = int, float, bigint or fixed-width
  (the loop variable is a plain int, as in the VM). New pattern letters `fx` and `xnum` in `src/strict_sigs.cpp`. Native: the generic `ys::call_func` path carries the values, `range` loops
  convert integer fixed-width bounds (`tests/strict/native/fixed_builtins`).
* **8**: `ys::fx::I64` / `F64` wrap the elements, so `vector<long long>` stays the plain int list (`tests/strict/native/list_int64_float64`). Found on the way: native `x === 100` with `x: int32` was `true` (the checker gives the literal the
  fixed type); the VM says `false`; fixed.
* **A2**: `list[function[...]]` is a `K::G` list whose cells hold the `ys::Fn`; a function-typed class field is allowed; `obj.f(x)` calls through the field. A function value now has an identity
  (`Fn::id`: a lambda gets a new one when it is evaluated, a named function has one for good) so `===` works on functions and on objects with function fields.
  Tests: `closure_in_list`, `function_identity` (the refused test `tests/strict/refused/closure_in_list` is gone). A variable holding a closure that is put in a list is copied (the
  `std::function` copy shares the `@` boxes, as the VM shares the object).
* **C sort**: `list[str].sort(...)` with and without a comparator, as a statement (`tests/strict/native/sort_str_comparator`).

## Left

* **A1 bytes**: the existing representation is a boxed `ys::V` (the VM's own `BytesObject`); the stores and in-place methods need value semantics on every bind (the C++ copy
  must copy the bytes, as `ys::Vec` does for vectors), a new kind next to `K::VC` in about 50 places of the emitter (parameters, results, fields, containers, loops). Not started. No manifest row needs it.
* **5 `__ref__`**: `__ref__` runs at every `@x` and decides at run time whether the result is the object itself (a reference) or another object (a value); the native reference machinery
  (C++ references bound at compile time) would have to branch at run time. Needs a boxed-reference form for objects whose class has the hook.
* **10 `T | bigint`**: needs a union kind whose alternatives are the fixed kinds plus `ys::I`, with the VM's widening on every operator; the quickest route is holding the whole union as a boxed `ys::V` and running
  operators through `ys::binop` (typeof, printing and stores then also go through the VM). Not started.
* **C**: `__inspect__` (changes the text of an object inside containers: needs the container printers to call the hook), `__delete__` (one program), non-trivial `__traverse__`, dict of dict
  (needs `K::D` values as cells), `set[list]` / `set[Box]` (a set of shared cells with the VM's hash), function values with `@` or variadic parameters, indexing a range variable, vector
  functional methods natively: unchanged, each is still refused with its reason.

## Checks
All on the final binary (HEAD before this doc commit, `build/release/ymm` built from the same sources):
`scripts/checks_for_change.sh d253526`: tests/run.sh 309/309; tests/transpile/run.sh 196+11 pass; tests/strict/run.sh 201/201; tests/strict/native/run.sh all pass;
strict_native_all and the 5 fuzz modes: 0 differences; corpus (transpile_check on examples and book): only the known skips. `strict_examples_check` failed
on 5 rows before the manifest refresh (native flag changes) and the manifest was then regenerated with `scripts/strict_manifest_native.py` (2,077 of 2,306 native, was 2,075).
ASan/UBSan (`strict_sanitize.py`) on the 7 new native tests: clean.
Perf (`perf stat -e instructions:u`, VM, vs the main checkout's binary): fib_untyped 3.9848e9 vs 3.9850e9, loop_sum_untyped 3.5458e9 vs 3.5460e9, n_queens 3.7499e9 vs 3.7493e9 (no change).
