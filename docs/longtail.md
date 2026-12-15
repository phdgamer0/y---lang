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

# Batch 2 (branch `vm/longtail2`, from `70ccf56`, 2026-12-15)

## Status per item

| # | Item | Status |
|---|---|---|
| 1 | strict native `bytes` typed representation | left (see below) |
| 2 | native `T \| bigint` widening unions | left (see below) |
| 3 | native `__ref__` | narrow subset done: a hook whose every `return` is `self`, at `let r = @x` and call statements; the rest still refused |
| 4a | native `__inspect__` | done |
| 4b | native `__delete__` (`delete obj[k]`) | done |
| 4c | non-trivial `__traverse__` | left |
| 5a | dict of dict (`dict[K, dict[K, scalar]]`) | done (scalar inner values; inner lists of a dict of dicts still refused) |
| 5b | sort of lists of lists, no comparator | done (inner int / float / bool); with a comparator left |
| 5c | `set[list]` / `set[Box]` | left |
| 6a | indexing a range variable | done (int ranges) |
| 6b | function values with `@` or variadic parameters | left (see below) |
| 6c | vector functional methods | nothing to do: the VM's vector has only `dimension magnitude vector_reversal expand shrink unitVec projectOnto dot cross`, all native already |

## What changed

* **6a**: `r[i]` on a range value goes through `ys::vm_index` (the VM's own range indexing, so negative indexes and `Range index out of range` are the VM's). Only ranges whose element type is int are
  taken (`range(10)`, `1...5`, a const or never-reassigned variable): the checker types `f[i]` of a float range as `int`, which would truncate, so those stay refused
  (`tests/strict/refused/lt_range_float_index`). Checker bug noted for the owner: `let const f := 0.0...1.0..0.5; f[1]` has static type int, the VM gives 0.5.
* **4a**: `__inspect__` is an allowed magic method. Inside a container (list, tuple, dict value, set) the class shows `__inspect__`, else `__display__` (the emitted `ys_lstr()` override calls the nearest definition up the chain); a bare
  object still prints with `__display__` / `__to_string__`. Must return `str`, no parameters, not on an error class (refused). `tests/strict/native/inspect_hook`.
* **4b**: `delete obj[k]` calls the class's `__delete__(k)` (nearest definition up the chain), result dropped. `tests/strict/native/delete_hook`.
* **5a**: `dictCell` is also true for a dict value of type `dict[int|str, int|float|bool|str]`: the inner dict is a shared cell like the list of a dict of lists (`d[a][b] = v`, `d[a].clear()`, `for k, @inner in d`, a `$d` deep copy, an inner dict
  passed to a function copies). A store or literal entry must be a fresh dict (`{...}`), else refused as for lists (`tests/strict/refused/dict_of_dict_shared`). `tests/strict/native/dict_of_dict`.
  The refusal texts changed from "fresh list" to "fresh list or dict" (manifest reason of `book/ch05/p6/c12` changed with it).
* **5b**: `xs.sort()` of `list[list[int|float|bool]]` as a statement: `ys::list_sort_cells` (stable, element-wise `lseq`), the cells are moved so aliases follow the VM. `tests/strict/native/sort_lists`.

## Left

* **1 bytes**: unchanged. A bytes value is still the VM's `BytesObject` in a `ys::V`; reads, slices, `+`, `*`, comparisons and methods that return a value are native, and every store / in-place method is refused. A typed
  representation needs a new `K` next to `K::VC` (copy on every bind, `@` = C++ reference, containers of bytes, `for b in bytes`) at about 50 emitter sites. No manifest row needs it.
* **2 `T | bigint`**: needs a union kind with the fixed kinds plus `ys::I` and the VM's widening on every operator; quickest route is the boxed `ys::V` through `ys::binop`. No manifest row needs it. Not started.
* **3 `__ref__`**: done for the sound subset: every `return` of the hook (and of the hooks up the chain) is `self`, so `@x` is the plain reference plus the hook's side effects. The hook is called before the statement for
  `let r = @x`, `f(@x, pure args)` and `o.m(@x, pure args)` (`tests/strict/native/ref_hook_self`; `checkRefHooks`, `refHookStmts` in `strict_emit.cpp`). `@x` of such an object anywhere else (inside an expression, a condition, with effectful
  sibling arguments, `@self`, a field) and a hook that can return another object (`ch10/ref2`) are refused (`tests/strict/refused/ref_hook_in_expr`, `ref_hook_other`). The general case needs a run-time choice between a C++ reference and a
  value (a boxed reference form). Found on the way (not changed): a derived-class variable passed to an `@p: Base` parameter is a C++ compile error (`sp<Base>&` bound to a `sp<Derived>`), not a refusal.
  Note: `scripts/transpile_check.py` files every non-passing program that mentions `__copy__` / `__ref__` as `by_nature`, which hides a real failure; check `--json` for the detail when a hook test is not `pass`.
* **4c `__traverse__`**: non-trivial bodies unchanged (refused).
* **5c `set[list]` / `set[Box]`**: unchanged: needs a set of shared cells with the VM's hash and equality.
* **6b function values with `@` / variadic parameters**: the `Fn<R(A...)>` type does not record which parameters are references, and a call through a function value decides at the call site (`b(v)` copies, `b(@v)` binds). Plan: a second callable `std::function<R(A*...)>`
  in `ys::Fn` for functions with scalar `@` parameters (pointer to the variable or to a temporary copy); the lambda emitter has to produce both. Variadic needs the argument pack packed into a list at the call site. 3 manifest rows (`ch08/refvalue`, `ch05/ex/param_methods_values`).
* Also still refused in the book rows after this batch: `ch10/del2` (a dict field `self.d`), `ch10/insp1` (tuple of objects), `ch10/insp2` (`__display__` returning int, a TypeError test), `ch10/text3` (union of objects), `state_machine` (dict in a global).

## VM / native divergences found by the memory audit (no owner answer yet, behaviour untouched)

* `extend` with a list of lists: native copies the inner lists, the VM shares them (the VM's objects are the same ones after `a.extend(b)`).
* `upper()` / `lower()` on a string that is not valid UTF-8: native and VM can differ (noted by the audit, not re-probed here).

## Checks (batch 2)
All on `build/release/ymm` built from the final sources (the only later edits are four `.reason` files):
`scripts/checks_for_change.sh 70ccf56` (native + strict-tests change only): tests/strict/run.sh 205/205 (re-run after fixing the `.reason` prefix of the four new refused tests; the first run had those 4 failing),
tests/strict/native/run.sh all pass, strict_native_all: only the known skips (stdin, non-deterministic VM, VM timeout), 5 fuzz modes x 60: 0 differences. VM and old-transpiler suites and the corpus are not selected (no VM or old-backend change).
Manifest regenerated with `scripts/strict_manifest_native.py`: 2,083 of 2,306 native (was 2,077); `strict_examples_check.py -j 4 --all` re-run after it: 3870 rows, 1 failure, `book/ch01/lap4` (it fails the same on a 70ccf56 build: it prints a timing / reads args).
Unlocked rows: `ch07/dict_update_nested`, `ch15/p7/d/c03`, `ch10/ref1`, `ch05/ex/hook_ref`, `ch01/p7/b84`, `ch15/p7/d/c22`. ASan/UBSan (`strict_sanitize.py`) on range_index, inspect_hook, delete_hook, dict_of_dict, sort_lists: clean ref_hook_self: clean too.
Perf (`perf stat -e instructions:u`, VM, vs a 70ccf56 build made for this): fib_untyped 3.98504e9 vs 3.98497e9, loop_sum_untyped 3.54600e9 vs 3.54594e9, n_queens 3.75134e9 vs 3.75087e9 (no change; no VM source touched). No native bench: none of the changed paths is a hot loop.

# Batch 3 (branch `vm/longtail3`, from `26c1002`, 2026-12-15)

## Status per item

| # | Item | Status |
|---|---|---|
| 1 | strict native `bytes` typed representation | done (containers of bytes still refused) |
| 2 | native `T \| bigint` widening unions | done for variables, parameters, results, expressions (not fields, containers, `is` narrowing) |
| 3 | function values with `@` / variadic params | left |
| 4 | `set[list]` / `set[Box]` | left |
| 5 | non-trivial `__traverse__` | left |
| 6 | general `__ref__` | left |
| 7a | sort of lists of lists with a comparator | done (inner int / float / bool) |
| 7b | dict of dict with inner lists | left |

## What changed

* **1 bytes**: `ys::Bytes` (strict_rt.hpp) is a `ys::V` holding the VM's `BytesObject`; its C++ copy makes a new object (like `ys::Vec`). `kindOf` is still `K::RG`; `cppT` gives `ys::Bytes` when the type is `bytes`,
  so every bind, by-value parameter, result and copy capture copies and `@` is a C++ reference. Added: stores (`b[i] = v`, `b[i] += v`, `b[a:b] = x`, through `ys::bytes_store` / `bytes_slice_store`, the VM's checks and error texts),
  in-place methods as statements (`call_method` on the variable's own object), `for x in b` (live, by position), `x is in b`, truthiness, bytes fields (`feq` for `===` on objects), closure captures (copy capture persists across calls like a list).
  Tests `bytes_store`, `bytes_capture`; `docs/bytes-type.md` updated. Not done: `bytes` inside `list` / `dict` / `tuple` / `bytes | None` (a `K::G` cell of `ys::Bytes` would do it; the element marshalling `ys::vof` / `ys::from` has no `Bytes` case), `for @x in b`.
* **2 `T | bigint`**: `isWideUnion` (an integer fixed kind plus bigint; the checker expands the family) gives `K::RG` with the union type. A store goes through `ys::wide_store` (the VM's `enforceType`: first member the value fits - the declared ones
  are rebuilt as the kinds with no narrower same-signedness member, in kind order, the written order is not kept by the checker - and `FW_PROMOTE` set), `+ - * // %` through `ys::binop`, `=== !==` through `vm_streq`, a plain literal
  next to such a value stays a plain int (as the VM's literal). `typeof`, printing, parameters and results work. Test `wide_union`. Found: after `z = z - z` the VM stores the BigInt 0 back as `int8` (first member it fits), which
  `wide_store` copies.
* **7a**: `rows.sort(reverse, modify, cmp)` on `list[list[int|float|bool]]` as a statement: `ys::list_sort_cells_cmp` sorts a copy with `std::sort` and the comparator exactly like `methods.cpp` (arguments are copies of the rows, `reverse` after
  the sort, the list replaced only when the sort finished), the rows keep their identity. Test `sort_lists_cmp`.

## Left

* **3 function values with `@` / variadic**: unchanged. The checker's function type does not record the marks; a value must carry a second callable taking pointers (see batch 2), the call site `f(@v)` picks it, `f(v)` calls the by-value one. 3 manifest rows.
* **4 `set[list]` / `set[Box]`**: unchanged (set of shared cells with the VM's hash and equality; order never matters).
* **5 `__traverse__`**, **6 `__ref__`**: unchanged.
* **7b dict of dict with inner lists**: unchanged (`K::D` values as cells).
* Containers of `bytes` (see 1), fields / containers of `T | bigint`.

## Checks (batch 3)
All on `build/release/ymm` built from the final sources (docs-only edits after the build):
`scripts/checks_for_change.sh 26c1002` (native + strict tests): tests/strict/run.sh 205/205; tests/strict/native/run.sh all pass; strict_native_all only the known skips (31 stdin, 2 non-deterministic, 2 timeout);
5 fuzz modes x 60: 0 differences. `bash tests/run.sh build/release/ymm`: 314/314. Manifest regenerated with `scripts/strict_manifest_native.py`: 3870 rows, changed 0, native 2,083 of 2,306 (unchanged: no manifest row needed
these features); `strict_examples_check.py -j 4 --all`: 3870 rows checked, 0 verification failures. ASan/UBSan (`strict_sanitize.py`) on bytes_store, bytes_capture, bytes_flow, wide_union, sort_lists_cmp: clean.
Perf (`perf stat -e instructions:u`, VM, vs a 26c1002 build): fib_untyped 3.98503e9 vs 3.99209e9, loop_sum_untyped 3.54600e9 vs 3.54600e9, n_queens 3.74937e9 vs 3.75407e9 (no VM source touched; no change).
