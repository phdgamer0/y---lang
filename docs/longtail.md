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

# Batch 4 (branch `vm/longtail4`, from `00b6654`, 2026-12-15)

## Status per item

| # | Item | Status |
|---|---|---|
| 1 | function values with `@` parameters | done (scalar and `str` `@` parameters, named functions and lambdas); variadic function values left |
| 2 | dict of dict with inner lists | done (`dict[K, dict[K, list[scalar]]]`) |
| 3 | `set[list]` / `set[Box]` | `set[list[int \| float \| bool]]` done; `set[Box]` left |
| 4 | non-trivial `__traverse__` | done for bodies that return a fresh list; bodies that may return a field list stay refused |
| 5 | general `__ref__` | done for `let r = @x`; `f(@x)` / `o.m(@x)` with a hook that may return another object stay refused |

## What changed

* **1**: `ys::Fn` has a second member `fp`, the same function taking a pointer to every argument. A function with `@` parameters (named, or `define lambda function(@x: int)`) is built with
  `ys::FnRefMaker<Sig>::make(lam, name, id)` from one C++ callable that takes the `@` parameters as references: `f` runs it on copies of the arguments (`f(v)`), `fp` on the caller's variables.
  The call site `f(@v)` (`callValue`) evaluates the plain arguments into temporaries and calls `fp` when it is set, else `f`: the VM binds a plain parameter by value even when the call writes `@`
  (probed), so a function without `@` parameters ignores the mark. Taken: `@` argument is a plain scalar / `str` variable of the parameter's type (not const, boxed, bigint, alias, element reference);
  anything else is refused with its reason. The checker's function type did not need the marks. Variadic function values stay refused: the checker types the value as a fixed-arity function
  (`function[(int, int) -> int]` for `*r: int` after one parameter), so `g(1, 5, 6)` is a checker error today (not changed). Test `fn_value_ref`. Rows: `ch05/ex/param_methods_values`, `ch08/refvalue`.
  (Only two manifest rows had this reason, not three.)
* **2**: `dictCell` is also true for `dict[K, list[scalar]]` as a dict value (the inner dict holds list cells). `ys::deep` got a `Dict` overload, so `$g` copies the inner dicts and their lists
  (the old `ddeep` stopped at the first level). A `let inner = g[k]` copies the inner dict and shares its lists, as the VM does (probed). Methods other than `keys` on a dict of lists stay refused
  (`.clear()` etc.). Test `dict_of_dict_lists` (prints dicts through sorted keys). Rows: `ch05/p7/b50`, `b51`.
* **3**: `set[list[int | float | bool]]` is a `ys::Set<std::vector<T>>` (kind `SE`): elements are copies (the VM copies on insertion: probed, `x.append(3)` after `{x}` leaves the set alone,
  `for e in s: e.append(0)` too), hashed and compared by content (`DH<std::vector<T>>`). Printing, `is in`, `add` / `remove` / `discard` / `clear` / `copy` / `$s`, set algebra and tests, `length`, loops
  work through the existing generic set code. The iteration order is this table's, not the VM's (sets are unordered by design; the test prints single-element sets or sorted copies). Not done: fields and
  containers of such sets (refused with their usual reasons), `set[Box]`: a native object is not a VM value, so the VM's structural equality and hash of objects (the VM keeps a copy of the object
  and `Box(1)` equals `Box(1)`) would have to be rebuilt for the native class layout, with the class's `__eq__` / `__hash__` hooks. Test `set_of_lists`. Row: `ch05/p6/c13`.
* **4**: `for x in obj` calls `__traverse__` natively when its body is not `return self.field` if every `return` gives a list nobody else holds (`freshListReturns`: a list literal, a comprehension, or a
  local `let` list made from one of those that the body only appends to, indexes and returns). The call runs once before the loop and the loop walks the returned vector. A body that may return a
  field list (the VM walks the live list) stays refused (`tests/strict/refused/traverse_alias`). Test `traverse_body`.
* **5**: `let r = @x` of an object whose class has `__ref__`: the variable gets the hook's result as an ordinary value. Probed: with a hook, `r = Other()` never changes `x`, even when the hook
  returned `x`'s own object (without a hook `r` is a true variable reference and does change `x`). The old code bound a C++ reference to `x` (a latent divergence in the self-only path: `ref_hook_rebind`).
  A hook that always returns `self` runs, then `r` holds `x`'s object; a hook that may return another object is called for its result. `f(@x)` and `o.m(@x)` with such a hook stay refused
  (`tests/strict/refused/ref_hook_call_other`, was `ref_hook_other`): the callee's `@` parameter would have to be bound to the hook's result, which needs the call emitter to hoist the hook call into the arguments.
  Tests `ref_hook_general`, `ref_hook_rebind`. Row: `ch10/ref2`.

## Left

* Variadic function values (checker types them as fixed arity).
* `set[Box]` (`ch06/d02b_set_object_copy`), fields and containers of `set[list]`.
* `@` arguments to function values that are fields, elements or non-scalar variables; `@` parameters of type list / dict / object on function values.
* `f(@x)` with a general `__ref__`.
* Note for the owner: `u | u2`, `u & u2`, `u - u2` on sets are refused natively ("`and`/`or` that yields an operand of this type", checked on `set[int]` too): the methods `union` etc. are native.
* Note: `set()` as an empty set is refused natively ("library result of type set"); `{}` of a typed set needs a literal with elements.

## Checks (batch 4)
All on `build/release/ymm` built from the final sources (HEAD `fa82253`; only docs after):
`scripts/checks_for_change.sh 00b6654` (native + strict-tests change only): tests/strict/run.sh 206/206 (205 refused / checker tests + native); tests/strict/native/run.sh all pass; strict_native_all only the known skips (31 stdin, 2 non-deterministic, 2 VM timeout);
5 fuzz modes x 60: 0 differences. A first run found `ref_hook_self` refused (the hook of a derived class returns the base type); fixed in `fa82253` and everything re-run on that binary.
`bash tests/run.sh build/release/ymm`: 314/314. Manifest regenerated with `scripts/strict_manifest_native.py -j 4`: 3870 rows, changed 6, native 2,089 of 2,306 (was 2,083); `strict_examples_check.py -j 4 --all` after it: 3870 rows, 0 verification failures.
Newly native rows: `ch05/ex/param_methods_values`, `ch08/refvalue`, `ch05/p7/b50`, `ch05/p7/b51`, `ch05/p6/c13`, `ch10/ref2`.
ASan/UBSan (`strict_sanitize.py`) on fn_value_ref, dict_of_dict_lists, set_of_lists, traverse_body, ref_hook_general, ref_hook_rebind: clean.
Perf: no VM source touched (only `src/transpiler/strict_emit.cpp` and `include/ylang/strict_rt.hpp`, which native programs include), so the VM perf comparison was not run.
Changed expectations: none of the old ones; `tests/strict/refused/ref_hook_other` became native (replaced by `ref_hook_call_other`, same text for the call shape that is still refused).

# Batch 5 (branch `vm/longtail5`, from `7718e26`, 2026-12-15)

## Status per item

| # | Item | Status |
|---|---|---|
| A1 | set operators natively | `-` was already native. `\|` and `&` on sets are `or` / `and` in the VM (probed: `u \| v` is `u` when `u` is not empty, else `v`; `u & v` is `v` when `u` is not empty, else `u`), not union / intersection: done for every native set kind (`set[int]`, `set[str]`, `set[list[...]]`). The checker types `u ^ v` as `bool`, so there is no set `^`. `set[float]` is not a native kind at all (variable type refused) |
| A2 | empty `set()` | done, typed by the checker (declared / expected type) |
| B | top manifest reasons | six rows of `argument of this type for a library call` (`typeof(None)`, `typeof(x: T \| None)`, `list(set[int])`, `list.extend(set[int])`), `dict[K, scalar]` results of library calls (`Time.Local`), `set()` rows; the rest needs big mechanisms (below) |
| C | `set[Box]`, `@` to function values in fields, `f(@x)` with a general `__ref__`, variadic function values | not started (time went to B) |

## What changed

* **A1**: in the `and`/`or` branch of the binary emitter, two operands of the same native set type give `({ T t = l; truthy(t) ? r : t; })` (or the other way round for `and`): a copy of one operand, as the VM
  hands one operand back (a `let` copies it, probed: `a = u | v; a.add(9)` leaves `u` alone).
* **A2**: `set()` with no arguments and a checker type of kind set emits `ys::Set<T>()`.
* **B**: `vOf` (the library bridge) takes `None` (`ys::V::none()`), `T | None` of int / float / bool / str (`ys::vof(std::optional)`, new overload) and `set[int]` (as a list, the table's order);
  `list(set[int])` is `ys::ssnap`; `fromV` takes `dict[K, scalar]` through a new `read_back` for `std::unordered_map` fed by two new VM bridge calls `V::dict_keys` / `V::dict_vals` (`src/strict_rt.cpp`).
  Tests `set_ops_empty`, `lib_dict_none`. Rows newly native: 17 (manifest 2,089 -> 2,106 of 2,306).

## Top reasons of the 217 `strict / native=no` rows

Before (count, reason): 13 argument of this type for a library call; 11 reference into a list that the function changes, passes on or reassigns; 7 parameter type `<error>`; 6 `is` on this type;
5 function returning a reference; 4 `__destruct__` that can fail in a file with a catch of Error or Warning; 4 library result of type dict[str, int]; 3 `__destruct__` with objects that can form a cycle;
3 const list / dict of lists copied; 3 reference of this type; 3 reference expression; 3 reference variable assigned a reference again; 3 reference into this list; 3 module with a main function; 2 `__destruct__` with try/finally.

After (200 rows): 11 reference into a list that the function changes...; 7 parameter type `<error>`; 6 `is` on this type; 5 function returning a reference; 4 `__destruct__` that can fail with a catch of Error;
3 `__destruct__` cycle; 3 const list / dict of lists copied; 3 reference of this type; 3 reference expression; 3 reference variable assigned a reference again; 3 reference into this list; 3 module with a main function;
2 `__destruct__` try/finally; 2 nested function called before its definition (NameError); 2 list variable put in a tuple that the function also changes.

What the big ones need (not done):
* references into lists / variables / dict entries, functions returning a reference, reference variables assigned again (about 35 rows together): a native reference object (container + index, with the VM's dead-reference rules), not the C++ reference the emitter uses.
* `parameter type <error>` (7): operator overloads whose parameter is a predicate type (`int()`, `object()`): a runtime dispatch on the argument's type between overloads of one name; the checker types the parameter as `<error>`.
* `is` on this type (6): identity of lists / objects held in references, needs the same reference object.
* `__destruct__` shapes (9): the VM's collector for cycles and destructors that may throw; needs a native cycle collector.
* modules with `main`, circular imports (about 8): the native backend has no module system for a module that has its own `main`.

## Checks (batch 5)
Binary: `build/release/ymm` built from the final sources of branch `vm/longtail5` (the last commit changes only the emitter, runtime header, `src/strict_rt.cpp` and tests).
All on `build/release/ymm` built from the final sources: `scripts/checks_for_change.sh 7718e26`: tests/strict/run.sh 206/206; tests/strict/native/run.sh all pass; strict_native_all only known skips (32 stdin, 2 non-deterministic, 2 VM timeout; the stdin count is one higher because `ch01/p5/r5` is now native); 5 fuzz modes x 60: 0 differences.
`bash tests/run.sh build/release/ymm`: 314/314. Manifest regenerated (`strict_manifest_native.py -j 4`): 3870 rows, native 2,106 of 2,306 (was 2,089); `strict_examples_check.py -j 4 --all` after it: 0 verification failures.
ASan/UBSan on set_ops_empty, lib_dict_none: clean. Perf: no VM source touched (emitter, `strict_rt.hpp`, the native runtime `strict_rt.cpp`), not run. Changed expectations: none.

# Batch 6 (branch `vm/batch112`, from `79c43ad`, 2026-12-15)

## Status per item

| # | Item | Status |
|---|---|---|
| 1 | `\|` / `&` on two sets are union / intersection | done: VM, `\|=` / `&=`, checker, strict native, old native |
| 2 | lambda `-> T` without a return on every path is E0008 | done (the survey found 0 files in 7,766 programs that break) |
| 3 | native functions returning a reference (`PRef`) | not started, see "What 3, 4, 5 need" |
| 4 | re-bindable reference variables | not started |
| 5 | native `bytes` inside containers | not started |
| 6 | case methods on a string made invalid UTF-8 | audited: all three backends already agreed; tests pin it |

## Item 1: set operators

* The lexer maps both `|` and `or` to `TokenType::OR` (and `&` / `and` to `AND`). The parser now sets `BinExpr::bar` when the token text is `|` / `&`; nothing else sees a difference, so `and` / `or`, integer bit operators (`||`, `&&`, `^^`) and every old program keep their code.
* VM: four new opcodes numbered after the quickened block (`OP_JUMP_SET_OR`, `OP_JUMP_SET_AND`, `OP_SET_OR`, `OP_SET_AND`, so no stored number moved; the `.ymc` / `.yb` loaders and the stack-depth verifier know them). `a | b` compiles to `a; JUMP_SET_OR end; b; SET_OR; end:`. A left value that is not a set short-circuits exactly as `or` did
  (truthy: it is the result and `b` is not evaluated); a set on the left evaluates `b` too, and `SET_OR` gives the union when `b` is a set as well, else `a or b` on the two values (`{1, 2} | 5` is `{1, 2}`, `e | 5` with an empty set `e` is `5`). `&` is the mirror (intersection; `a and b` otherwise). `|=` and `&=` use the same sequence.
  Performance note: the first version shared one handler between the two jump opcodes and read `instruction`; that made the dispatch keep the variable alive and cost +1.4% instructions on `loop_sum_untyped`. Four separate handlers that pass a constant to a `noinline` helper cost nothing.
* Checker: `a | b` of two sets of different element types is `set[A | B]` (the same type stays as it was). `|=` / `&=` use the old rule.
* Strict native: both operands of one set type give `ys::set_union` / `ys::set_inter` through `binary()` (so the operand evaluation order is the existing one); `if a & b` is the truth of the intersection, not `truthy(a) && truthy(b)`. `|=` / `&=` were never native (refused, unchanged).
* Old native: `barOpCode()` emits the same decision at run time on `Value`s (`__y_binop(BITWISE_OR / BITWISE_AND)` for two sets); in a condition `a & b` goes through the value path.
* `^` on sets was not done (it is `xor`, a bool, and the keyword `xor` shares the token; the symmetric difference stays `^^` / `symmetric_difference`). To add it: `OP_XOR` on two sets, the checker's `XOR` case, `set_symdiff` in the strict emitter and the old native `__y_binop(XOR)`.
* Existing tests / examples that relied on the old meaning: only `tests/strict/native/set_ops_empty` (its expected output and one comment changed by hand: `u | v` is `[1, 2, 3]`, `u & v` is `[2]`, `a = u | v; a.add(9)` is `[1, 2, 3, 9]`). A search of `tests/`, `strict_examples/`, `example programs/` and the book examples for `|` / `&` on sets found no other use (the other `|` / `&` uses are types, booleans and integers).
  `tests/transpile/r14_literals` and `h12_numbers_and_bigint` use `&` / `|` on ints / bools: unchanged.
* New tests: `tests/set_bar_ops` (VM), `tests/transpile/set_bar_ops` (old native), `tests/strict/native/set_bar_ops` (strict native: both operands evaluated, truth of `a & b`, copy semantics).

## Item 2: lambdas

`Parser::parsePrimary` runs the named-function rule on a lambda body (`blockLeaves`), with the same exemptions (`-> None`, a spec that includes `None`, `-> int(5)`, no `->`). Strict files already had the checker's own message for lambdas (`missing-return-value`), the parser check is off there as for functions.
Survey: every `.ymm` under `tests/`, `example programs/`, `strict_examples/` and the book examples (7,766 files) was compiled with `ymm -c`: 0 files report the new error; no repo test changed. New tests `lambda_fall_off_end` (`~ no-compile`) and `lambda_fall_off_ok`.

## Item 6: case methods

`capitalize`, `title`, `swapcase`, `casefold` (and the earlier `upper` / `lower` test `str_case_invalid_utf8`) work byte by byte on ASCII letters in the VM (`pystring.h`, `methods_ext_str.cpp`), and both native backends do the same: no divergence found, nothing to fix. Tests `str_case_more_invalid_utf8` (tests/, tests/transpile/, tests/strict/native/): the strict one prints the bytes with `s.bytes()`; the other two print the raw string (the old native refuses the `bytes` token, and `ord()` refuses a lone invalid byte).

## What 3, 4, 5 need (read, not started)

* **3, function returning a reference.** Probed on the VM: `let r: int = s.top()` where `top() -> @int()` returns `self.items[...]`, then `r = 50`, CHANGES `s.items` (so does `let v: list[int] = f()` with `return @g`, then `v.append(3)` changes `g`): binding to the result of a reference-returning call keeps the reference. A by-value copy at the call is therefore wrong for these programs; what is needed is a returned `PRef<T>` (owner + pointer, as the D111 agent suggested) that a `let` binds as a reference variable, plus the dead-on-return marker for `@l[0]` of a by-value parameter (`ch05/p5/a31`). The current emitter only returns C++ references for plain functions (never methods, `fi.cls`) and scalar / flat-list kinds (`prepFn`, `retElem`, `retRef`).
* **4, re-bound reference variables.** `ch05/p6/a46`, `d10`, `k09` are not only the re-seat: `a46` re-binds a variable that was declared with a plain value (`let r: int = 0` ... `r = @y`) to a variable of a nested block that is dead after the block; `d10` / `k09` make a cycle of aliases (`y = @x; x = @y`, `y = @r` after `r = @y`). The same-block re-seat of a declared alias already works (`scopes.back()[tn] = copy`, a new C++ reference). A pointer variable would have to start at the declaration of the variable, not at the re-binding, and the emitter then has to prove "no re-binding" for every other variable to keep the C++ byte-identical.
* **5, `bytes` in containers.** `kindOf` gives `list[bytes]`, `dict[K, bytes]`, tuples with bytes and `bytes | None` kind `X` (refused at the variable type). `bytes` is `K::RG` (a `ys::Bytes` holding the VM object); a container of it needs either a new vector kind whose element is `ys::Bytes` (index, append, iteration, sort, copy-on-bind, printing, the `ys::V` bridge for library calls, each as the existing list kinds do) or a generic VM-object list kind (`list` held as the VM's own `ListObject` in a `ys::V`, like ranges and bytes) so that every list operation goes through the VM. No manifest row has this reason today, so it has no row-count payoff.

## Checks (batch 6)
All on `build/release/ymm` built from the final sources of `vm/batch112` (the last source commit is the case-method test; only docs after). The shared `YMM_CHECK_SCRATCH` had a stale cache that made old-native programs using `$` fail to link (`undefined reference to deepCopy`, also with the base binary), so the checks used a fresh scratch dir inside the worktree.
`scripts/checks_for_change.sh 79c43ad`: tests/run.sh 318 passed, 0 failed; tests/transpile/run.sh 197 pass + 11 typed, 0 other; tests/strict/run.sh 204 passed; tests/strict/native/run.sh all pass; `strict_examples_check.py -j 4 --all` 3870 rows, 0 verification failures;
strict_native_all only known skips (VM timeouts, stdin); 5 fuzz modes x 60: 0 differences; corpus (`example programs` + book examples): only the known classes (VM timeout / not deterministic / library not installed).
Manifest regenerated: 3870 rows, changed 0, native 2,121 of 2,306 (before 2,121).
ASan/UBSan (`strict_sanitize.py`) on `set_bar_ops`, `set_ops_empty`, `str_case_more_invalid_utf8`: clean.
Perf (`perf stat -e instructions:u`, base = a `79c43ad` build): fib_untyped 3,984,773,076 -> 3,977,681,720 (-0.18%); loop_sum_untyped 3,545,733,528 -> 3,545,719,470 (0.00%); n_queens 3,749,058,888 -> 3,754,062,007 (+0.13%).
Changed expectations: `tests/strict/native/set_ops_empty.expected` (`|` and `&` on sets are union / intersection now; 3 lines).

# Batch 7: strict coverage (`strict/coverage`)

Manifest before: strict 2,306 / native 2,121 / dynamic-by-purpose 1,043 / library 30 / skip 20 / failed 471. After: strict 2,376 / native 2,154 / dynamic-by-purpose 1,148 / library 32 / skip 25 / failed 289 (3,870 rows).

* **Re-label** (`strict_examples/OVERRIDES.tsv`): high-confidence triage rows only: 97 bucket 2 -> dynamic-by-purpose, 2 Raylib -> library, 4 C++ FFI (`cppCompile`) -> skip, plus `book/ch01/p6/.ymm` -> skip (ymm refuses a file named `.ymm`, so neither the original nor a copy can run). Medium / low stay failed.
* **Line numbers**: `scanPragma` accepts code after `#mode=strict ` on the same line (`#mode=strict define function main(): {`); the converter puts the pragma in front of line 1 instead of inserting a line. 15 ch11 rows (asserts and `e.line`) now match. Test `tests/strict_pragma_sameline`.
* **File namespaces**: `import "f.ymm"` declares `f` (a const of its block) as a module value; `f.fn(..)`, `f.Class(..)`, `f["NAME"]`, `f.keys()`, `let g := f`. Calls are checked with the module's signatures but carry no resolved target, so the native backend refuses them. `import * from "f.ymm"` already typed; `ymm -c` now learns the top-level names of a star-imported file (compiler.cpp, compile-only). 24 rows. VM oddity found (not changed): `let g = mod` copies the module dict, and `g.Class(..)` / a function that reads module globals then fails (`Object is not callable`, `Undefined variable`).
* **Narrowing by a store**: `let x: T | None = v` and `x = v` (v surely not None) narrow x to the declared type minus None (not to v's type: a `float | int | None` stores an int as a float); `if x === None: { x = value }` joins to non-None; a branch that only stores values of the narrowed type keeps the narrowing. A store narrowing is checked when it is used: a global, `@` parameter, or a name with `@x` taken is `unsafe-narrowing` ("by this store"). Stores of None never narrow. Changed expectations: `bad_s18_none_nn1..4`, `bad_s18_unsafe_ref` (the error now sits on the `let` and says "store"), `bad_coverage_narrow` is new.
* **Built-ins as values**: a built-in or library function used where a `function[...]` type is expected takes the signature row that fits (`each(println, xs)`, `apply(abs, 3)`, `xs.map(abs)`, `Abs`, `Math.Abs`). VM change (`coerceToType`): a native function is accepted for a declared `function` parameter, as `let f: function[..] = println` already was. Bound methods (`let f := obj.method`, passing `obj.method`) are function values. Changed expectations: `bad_method_assign`, `bad_unsupported` (the method-as-value errors are gone).
* **Iterator classes**: `for x in C()` where `__traverse__` returns an object with `__advance__` types x from `__advance__`; also in `for a, b in C(), list`, `list(C())`, comprehensions.
* **`-> int(-1)`**: any written default return exempts a function from the missing-return rule (was only literals that parse as args). `switch` accepts a range case on an int / float subject.
* **stdlib rows** (from the VM): `sum(a, *more)`, `sum(list of lists)`, `float()`, `list.enumerate(start)`, `reduce(f, init)`, `dict.pop()`, `dict.sorted_keys(bool)`, `range.reverse(bool)`, `str.strip/lstrip/rstrip(chars, keep)`, `center/ljust/rjust(w, fill, keep)`, `sort(bool, bool)`, `find(x, from)`, `indent(n, fill)`. Changed expectation: `bad_str_methods` (the candidate lists).
* **Rows unlocked** (by feature): namespaces 24, harness line numbers 15, stdlib rows ~16, narrowing ~4, built-ins/bound/iterator/default/switch ~12, hand copy 1 (`ch08/builtinvalue`, in HAND.txt). Reclassified by the converter's own rules as a side effect: dynamic-by-purpose +5.
* **Not done**: tuple comprehensions / dynamic-length tuple methods (g), class as a value, `max` via `__less__`, `is in` via `__has__`, `list(obj)` hook, `@const x` with a plain value (h), field / loop-variable narrowing (`b.inner.n` of a copy cannot be proved: needs a hand edit with a guard), `pair()` (needs an opaque type), `Math.Gcd` on bigint (return representation), and bucket 4 (94 rows; the largest family is "function never reached by the trace", which needs hand typing). `d04_set_algebra` calls `set.union(list)` inside a try: the VM raises TypeError there, so it is a deliberate error row, not a gap.
* **Perf** (instructions:u, tests/transpile/bench, vs a 66de9fcd build): fib_untyped 3,984,717,143 -> 3,991,938,135 (+0.18%), loop_sum_untyped 3,545,694,727 -> 3,545,888,040 (+0.005%), n_queens 3,752,919,589 -> 3,762,501,692 (+0.26%). The only VM change is one cold branch in `coerceToType`; the rest is layout noise of that size seen before.

## Batch 115 (branch `vm/batch115`, from `064700be`): owner rulings 2026-12-15

* **Set `^`** (5): `u ^ v` on two sets is the symmetric difference (VM opcode `OP_SET_XOR`, numbered after `OP_SET_AND`; the parser marks `^` with `BinExpr::bar` like `|`/`&`; `^=` goes through it too). A set on the left of `|`, `&` or `^` with a non-set right raises AttributeError in the VM (the class the VM already raised for `self.x` on None, see bugfix_class_structure) and both native backends and is `operator-type` in the checker; a non-set left keeps `or`/`and`/`xor` (`5 | {1}` is `5`). Old native: `__y_set_xor`, `__y_set_bar_fail`. Strict native: `^` on two sets maps to `ys::set_symdiff`; `|=`/`&=`/`^=` on sets stay refused there. Changed expectation: `set_bar_ops` (VM and transpile) used `e | 5` and `u | 5` (now an error): the two operands became `5 | e` and `u | u`, same output. New: `set_xor_errors`, strict `set_symdiff`, `bad_set_bar_nonset`.
* **Module alias** (4): `let const d = @mod` is the only alias. Parser (`Parser::checkModuleAlias`, names bound by `import "f.ymm"`) refuses `let g = mod`, `let g = @mod`, `g = mod`, `f(@mod)` at compile time (also in strict files: `let g := f` is an error, `let const g := @f` is accepted by the checker); `shallowCopy` of a module dict (a plain value pass to a function, a `[mod]` copy path) raises TypeError at run time. Not covered: `f(mod)` to a builtin or a const parameter (no copy happens), `import Math` (library modules are not file modules). Old native has no copy at a `const` parameter either, so the run-time test uses a written parameter. Book example `ch13/j4` (`let g = geometry`) now uses `let const g = @geometry`.
* **F4** (3): the VM no longer copies an `@` argument at a typed non-`@` parameter (`vm_ops.cpp`, the `enforceType` branch). Native: the S24 variant mechanism (a copy of the callee whose parameter is a reference) now also takes list, dict, set and object parameters; refusals remain for methods, cached functions, closures and functions with reference returns. Row `book/ch08/matrix` is strict + native. The checker already accepted these calls. Tests `at_arg_typed` (VM, transpile, strict native).
* **Multiple inheritance** (2): the strict checker accepts `inherits A, B` (C3 `StrictTc::mroC3`, same algorithm as `ClassObject::computeMRO`; `bad-mro` when the VM would raise MROError; `super()` walks the MRO tail of the static class). Native refuses (`strict_emit.cpp` "multiple inheritance"): the VM's `super()` is cooperative (next class after the defining class in the MRO of the object's runtime class), which needs a run-time MRO per class or a vtable layout of C3; not started. Old native: not looked at. Rows: `ch09/ex42-45`, `ex119`, `ch12/y12` are strict (not native); `ch09/ex120`, `ch10/refl4` are deliberate MRO errors (stay failed: the VM raises at run time, the checker at compile time); `ch10/mro1`, `refl3` fail on reflection values (`__var_names__`, `__parents__` have no static type). Test `ok_multiple_inheritance`; `bad_unsupported` lost its multiple-inheritance error.
* **Converter** (1): `unpragma` dropped the whole first line when code shared it with the pragma (the D114 layout), so every probe of the annotated program failed and the repair loop stopped at the first untyped parameter: fixed (+8 rows). `let v := None` that later holds a value gets `T | None` (tries the basic types, keeps the one that lowers the error count and keeps the output); `main(args)` tries `list[str]`; `static_returns` reads `return` expressions of an unreached function (no extra rows). 91 of the 94 bucket-4 rows are still failed: most are programs whose trace ends in an error (recursion-limit probes, 300-parameter functions), functions that are never called with a value that fixes the type, function-valued dicts and lists (`function[...]` is not inferred), and `T | None` results. No hand copies were written (see HAND.txt: unchanged).
* **Single-thread speed** (6, report only): the "hand-written" `.cpp` files in `tests/transpile/bench/strict/` were overwritten by generated C++ in `153b600a` (all 32 start with "Auto generated"), so `strict_bench.py` compared the backend with itself (1.00x). The 44d3eafa originals were used for the table below (`build/tmp/hb`, not committed; restoring them in the repo is a one-line `git show` per file).

| program | S5 new (Mi ins, time) | now (Mi ins, time) | hand C++ now | now / hand | top cost (perf) |
|---|---|---|---|---|---|
| method_calls | 118, 0.052s | 101, 0.013s | 47, 0.011s | 2.16x ins, 1.24x time | `f_main_0` 88%: the `imul`/`sar`/`cmp` overflow check of `self.n += k` |
| object_tree | 218, 0.089s | 146, 0.048s | 58, 0.029s | 2.50x ins, 1.68x time | `m_insert_0` 66%: `shared_ptr` count loads/stores (`mov 8(%rax)`, cache-missing node loads) |
| linked_list | 723, 0.184s | 610, 0.094s | 205, 0.034s | 2.98x ins, 2.80x time | `m_sum_1` 33% (76% of it the count load of each `cur = cur.next` copy) + recursive `~C_Node` 22% |
| particles | 52, 0.022s | 50, 0.011s | 26, 0.010s | 1.93x ins, 1.19x time | the float loop itself; ld.so start-up about 15% of a 11 ms run |
| state_machine | 26, 0.011s | 27, 0.009s | 17, 0.009s | 1.60x ins, 1.10x time | the integer loop; ld.so start-up |

Best of 5, `perf stat -e instructions:u`, -O3, machine otherwise idle during the bench. Time ratios are 1.1x to 2.8x; instruction ratios 1.6x to 3.0x, only linked_list is above 2.5x on time.
* **Manifest** (3,870 rows): strict 2,376 -> 2,391, native 2,154 -> 2,159, failed 289 -> 274 (unlocked: converter +8, multiple inheritance +6 strict-only, F4 `ch08/matrix` +1 strict+native; the rest from set / module changes: 0). `ch13/j4` was edited to the new alias rule.
* **Not done**: native multiple inheritance (cooperative `super()` needs a run-time MRO), the 91 remaining converter rows, hand copies (HAND.txt unchanged), module alias at a `const` parameter / builtin argument, native `|=`/`&=`/`^=` on sets, restoring the hand-written bench `.cpp` files.
* **VM perf** (instructions:u vs a 064700be build): fib_untyped 3,992,207,344 -> 3,978,128,929 (-0.35%), loop_sum_untyped 3,546,155,664 -> 3,546,162,380 (0.00%), n_queens 3,763,831,535 -> 3,755,278,809 (-0.23%).
* **Checks** (final binary `build/release/ymm`, `scripts/checks_for_change.sh 064700be`): tests/run.sh 326 pass; transpile 201 + 11; strict 211; strict native suite pass; strict examples `ALL 3870 2391 2159`, 0 verification failures; native-all, fuzz (5 modes x 60) 0 differences; corpus 3,749 pass, 0 differences, 4 unsupported (`bytes` x3, a capture list on a top-level function).

# Batch 116: checker types (`strict/checker116`, from `2e7d8799`): owner rulings 2026-12-16

Manifest before: strict 2,391 / native 2,159 / failed 274 (3,870 rows). After: strict 2,450 / native 2,178 / failed 211 (dynamic-by-purpose 1,152, skip 25, library 32).

* **Item 1, field narrowing of `T | None`** (6 rows: `ch09/ex54`, `ex111`, `ch10/deep2`, `dtor3`, `ch15/p7/d/c36`, `example programs/linked_list`; ex54 also native). A field path (`b.inner`, `self.top`, `c.next.next`) is narrowed by `is None` / `!== None` like a name, keyed by its text (`narrows[i].v["b.inner"]`). Only `C | None` -> `C` narrows (the native emitter reads such a field the same way narrowed or not; `int | None` stays as it was, use `as`). The narrowing ends at: a call that may run user code (user function / method / constructor / function value; a built-in only when an argument is an object, a function or `any`); an f-string or operator on an object; a store to a field with the same last name through any variable (aliases), an element store, `del`; a new value for the root variable (`cur = cur.next` ends `cur.*`); entry of any loop; `x.f !== None and g()` (g runs after the test); `__to_bool__` of an object. `if c: { ...; return }` restores the narrowings that held at the test for the code that follows (the store inside the branch did not run on that path). A reference `@root` anywhere in the function makes it `unsafe-narrowing` (as for names). Rows that need a guard that never fires are hand copies (HAND.txt): ex111, deep2, dtor3, c36.
* **Items 2-4: types.** `tuple[int, ...]` (parser; `TypeSpec::variadic`; VM `fitAlt` checks every element; `.ymc` / `.yb` round trip through `TypeSpec::str`) is the type of `tuple(xs)`, `(x for ...)`, tuple slices, `t + u` with a variable tuple, and the length-changing tuple methods (probed on the VM, all return a tuple: take, drop, sample, reversed, reverse, map, select, filter, reject, take_while, drop_while, sorted_by, cumsum, diff, scan, flat_map, windows, pairs, enumerate, zip; `partition` gives `list[tuple[T, ...]]`). A fixed tuple goes into `tuple[T, ...]`; the other way is a type mismatch. `class[Shape]` / `class` (parser `ValueType::CLASS` + `className`; VM checks the class and its MRO): `kind()` calls the Shape constructor and gives `Shape` (a subclass may take other arguments; the VM decides), a bare `class` gives an `object`. Reflection (probed): `__parents__` `tuple[str, ...]`, `__mro__` `list[str]`, `__var_names__` `set[str]`, `__super__` `class[Parent]` (no parent: error, the VM raises AttributeError). Not typed (values of mixed types): `__var_values__`, `__var_pairs__`, `__var_reverse_pairs__`, `__variable_pairs__`. `ClassObj::str()` is `class[Name]` now. Rows: 22. Native: refuses every new type with a reason (parameter / variable type, comprehension, attribute); checked with `--strict-report`.
* **Item 5, single rows** (5): `max(a, b)` / `min(xs)` / `sorted(xs)` of objects with `__less__` / `__greater__`; `x is in obj` via `__has__`, `__lacks__` only (answers the negation), neither (false: as the VM); `list` / `set` / `tuple` / `dict` / `length` of an object with `__to_list__` ... `__count__` (the hook's declared type); `@const x` takes a plain value. Implemented as a rescue after the signature lookup failed (`classHookResult`): a call that already type-checked keeps its row and its native flag.
* **Item 6, converter** (26 rows strict, 15 of them native). The cause of most "traced run never reached it" rows was a bug: `check_text` read the error count from `(N errors)` only and took `(N errors, M warnings)` (any program with a `never-changed` warning) for a crash, so the repair loop stopped at the first untyped parameter. New: the tracer reports `class[Name]`, tuples of other lengths unify to `tuple[T, ...]`, two classes to `class[Common]`; the repair loop widens a declared fixed tuple that receives a `tuple[T, ...]` and a return type to the type the body returns. Hand copies: only the four narrowing rows above. Still failed (211): functions never called whose parameter type cannot be derived, built-ins as values, mixed `int | float` results, empty collections with no element type, `T | None` results, 300-parameter functions.
* **Changed expectations**: `bad_subscript` (a tuple slice is a `tuple[T, ...]` now: the line `t[0:1]` left the test), `bad_unsupported` (a tuple comprehension is typed: the test uses `let t := exit`), `bad_no_signature` (`t.reversed()` has a row: the test uses `t.to_tuple()`), `types_enum.types` (`class[Color]` for `class Color`), `scripts/strict_soundness.py` knows `class`.
* **Perf** (instructions:u, tests/transpile/bench, base = a `2e7d8799` build): fib_untyped 3,977,782,029 -> 3,978,443,108 (+0.02%), loop_sum_untyped 3,545,894,403 -> 3,546,473,832 (+0.02%), n_queens 3,755,429,361 -> 3,752,386,084 (-0.08%). The VM change is one branch in `fitAlt` (typed-container check) and the parser's type spelling.
* **Not done**: native types for `tuple[T, ...]` and `class[T]`; the reflection values of mixed types; narrowing of `int | None` fields (needs the emitter to unwrap the optional); about 40 rows that are programs with deliberate errors but are classified `failed` because the first error is a missing annotation.
## Batch 116 (branch `strict/native116`, from `2e7d8799`): native multiple inheritance, namespace calls

* **Multiple inheritance (item 1).** `CInfo` has `parents`, `mro` (C3, the algorithm of `ClassObject::computeMRO`; a single-inheritance chain is the old `par` chain, so every old walk now loops over `mro`) and `fam` (the class belongs to an inheritance family that contains a class with two parents).
  Only family classes change: `struct C_X : virtual C_P1, virtual C_P2` (roots `virtual ys::Obj` / `virtual ys::ErrObj`), a virtual `ys_cid()` (run-time class id), every method virtual, and a forwarding override in each class for a method it inherits (C++ needs one final overrider). `super().m(..)` in class X becomes a ternary over `ys_cid()`:
  for each class R with X in its MRO the target is the next class after X in MRO(R) that defines `m` (computed at compile time, the program is closed); one target gives a plain qualified call. A sibling target is reached by `dynamic_cast<C_Y *>(this)`. `__construct__` chains work the same way (cooperative). Down-casts of an object (`self`, `$`, a caught error object) use `dynamic_pointer_cast` for family classes (`ys::IsFam<T>`, `ys::down<T>`).
  Refused inside a family (reasons in the source): `__destruct__`, static fields, `__copy__` / `__clone__`, two classes of one MRO declaring the same field name (`ch09/ex45`: the VM has one slot), an inconsistent MRO, a built-in parent next to another parent, mixed error / plain roots. Rows now native: `ch09/ex42`, `ex43`, `ex44`, `ex119`, `ch12/y12` (5 of 6; `ex45` stays refused).
  Cost on programs without multiple inheritance: the C++ emitted for 2,423 programs (every `.ymm` under `strict_examples/`) and for the 788 programs of `tests/strict/native` + the strict benches is byte-identical with a build of `2e7d8799` (0 differences; script `build/tmp/cmp_emit.sh`, not committed).
* **Namespace calls (item 2).** `f.fn(args)`, `f.Class(args)`, `f.NAME` (a variable of the module) and the same through `let const d := @f`. The checker leaves no resolved target for these (the VM looks the name up at run time), so the emitter resolves it itself (`Emitter::nsCall`): the module's one function / class of that name, called as a plain call or constructor (named arguments, defaults and reference parameters work as for a plain call). Refused: `@` / `$` / spread arguments, overloaded names, a class with several constructors, `keys()`, `f["name"]`, `typeof(f)`, `f.area` as a value. No checker file was touched.
  Rows: 22 more native (manifest native 2,159 -> 2,181 of 2,391 strict).
* **Module to a const parameter (item 5).** The VM copied the argument at every `SHALLOW` parameter, so `w(lib)` with `const m` raised "cannot be copied" (the owner ruling says it is allowed). Now a const parameter takes a module as it is (`isModuleValue`, `vm.cpp` / `vm_ops.cpp`, both binders); a non-const parameter still raises. A write through the const parameter (`m.count = 9`, `m["count"] = 9`) raises ConstError. Tests: `tests/module_const_param` (VM) and `tests/transpile/module_const_param` (old native, same output). A builtin argument (`typeof(lib)`) already worked. Strict native has no test for it: a module value is not a native value (it is refused as a value).
* **Not done: items 3 and 4** (functions returning a reference, re-bindable reference variables: 6 + 3 rows). Read, not started: the result of `return @self.items[..]` / `return @g` must stay a reference when bound (`let r = s.top(); r = 50` changes `s.items`), and the VM kills the reference of `@l[0]` of a by-value parameter at return. The emitter's references are C++ references into locals (`ERef` for lists); an owning `PRef` (shared owner + pointer + dead flag) is the right type and needs the generation rules of `LCore` extended to object fields and globals. Each of the 9 rows also needs the "dead after rebind" rule (`b10`: `g = [7]; println(r)`).
* Flaky checks under load: with the load average above 20 (another agent building) the default `YMM_CHECK_TIMEOUT=10` makes ~80-100 native programs report `native='rc=0'` (no output); they pass alone and with `YMM_CHECK_TIMEOUT=60`.

## Batch 117 (branch `strict/failed117`, from `8ef07d04`): the `failed` rows

Manifest before: strict 2,450 / failed 211 / dynamic-by-purpose 1,152 / skip 25 / library 32 (3,870 rows). After: see the report of the batch (strict 2,465 + the later rows, failed 185 before the final regeneration).

* **Grouping.** `scripts/strict_examples_hist.py` groups the failed rows by first checker error. Top groups before: missing return type 14, untyped parameter 10, `float` returned through `-> int` 5, builtin used as a value 5, `list()` with no element type 5, bare collection type 8, no strict signature 11. Most of the long tail is one row per error.
* **Converter** (`scripts/to_strict.py`): a parameter or return that saw several plain types (no common type) now gets their union (`int | float`, `str | int`, at most 4 members, `int` first so `7` is not turned into `7.0`, `None` last); `*args` / `**kwargs` get the union of their element / value types; a bug in the tuple unifier (`tuple[int, ...]` unified with a later element of another type kept the last element) is fixed; a declaration `let r: int = f()` whose value is a union is widened to that union. 8 rows strict (ch07/r02, switch_strings, ch08/both, cachetypes, first, logging, starlist, ch10/ops1).
* **Hand copies:** ch01/lap6, lap7, p4/l7 (input-driven: the traced run with empty stdin saw no value; laps are `float`). `scripts/strict_promote.py REL...` verifies a hand file and sets its row.
* **Checker:** `Math.Gcd(bigint, bigint) -> bigint` (VM `Math.Lcm` refuses bigint: no row), `Random.Shuffle(tuple[T, ...])` (native refuses: library result tuple). 3 rows strict (convert_big native).
* **Stale override:** `dictionaries` converts now.
* **Re-labelled dynamic-by-purpose (11):** ch12/i04, ch15/inh, ch15/p6/base_inh (AttributeError, `Math.sqrt` / `Math.floor` do not exist), ch09/ex120, ch10/refl4 (deliberate MRO conflict), ch13/even (CircularImportError), ch14/proj/main7, proj_old/main7 (NameError, missing imports), ch05/p6/c27, c28 (TypeError through a reference), ch08/nodefault (E0008 missing return, original does not compile).
* **Not done:** `pair()` (needs a new strict type), `list.get(i, other)`, `let f = println` without an expected type, `input(prompt, int)`, `typeof(Abs)`, predicate-typed operator parameters, uncalled functions (hand typing), classes unions that the body uses without narrowing (ch10/fraction, ref3).
# Speed batch (`strict/speed`, from `8ef07d04`): strict native, single thread

Goal: speed of the strict native backend against the hand-written C++ of `tests/transpile/bench/strict`, behaviour unchanged. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`.

* **Intrusive handles (kept, the big one).** A class instance was a `std::shared_ptr` (single-thread policy) to a struct that also carried `enable_shared_from_this`: a 16-byte control block, a 16-byte weak pointer, a 16-byte handle. Now `ys::op<T>` is one pointer and `Obj::rc` (32 bit) is the count; `ys::omk<T>()` is `new`, `self` as a value is `ys::op<C>(this)`, `_keep` is `ys::op<ys::Obj> _keep(this)`. A list node went from 80 to 32 bytes (48 with malloc rounding). The count is parked at `1<<30` while the destructor runs, so a handle made to `this` there cannot delete twice (the old code threw `bad_weak_ptr`); the exit sweep skips an object that is dying. `Obj`'s copy constructor does not copy the count (`$x` copies). linked_list instructions 610M-equivalent -> 480M, object_tree 146 -> 114.
* **Chain destructor (kept).** A class with a field of its own type gets `~C() { while (f && f.use_count()==1) { steal f's link } }` (the last such field; not for classes with `__destruct__`). A 150,000-link chain no longer uses a C++ frame per link (`speed_chain_free`). A tree still recurses on its other field. linked_list -15% time on its own.
* **Receiver temporary (kept).** `c.add(i % 7)` copied the handle into a temporary (an increment and a decrement per call). A plain local that is not global, boxed, captured, an alias or passed as `@name` is borrowed as a raw pointer: method_calls 2.16x -> 1.45x instructions, 1.26x -> 1.07x time.
* **Handle-pure functions (kept).** A function is handle-pure when it stores into no object place (scalar field / element stores are fine), creates nothing, runs no hook (operators, printing, `$`, constructors) and calls only handle-pure functions (per method NAME; fixed point; whitelist in `computePure`; off with imports or `__copy__`). The object graph is frozen while it runs, so (a) it gets no `_keep` guard, (b) a local declared once, only given field reads from `self` / an unreassigned parameter / another such local, and used only as the object of a field read or method call or against `None`, is a raw pointer (`cur = cur.next`), and (c) in any function a `for x in xs` over a plain local list of objects whose body is handle-pure binds `x` as a raw pointer (the list cannot change under it). particles 1.93x -> 1.01x instructions; linked_list sum and object_tree sum / height lose their counts.
* **Overflow checks (dropped).** Measured on state_machine: unchecked `+=` saves 7M of 26.6M instructions and no measurable time (the `jo` is predicted); the existing `mag()` bounds already remove the checks that a range proves. Proving a counter bounded by its loop needs an accumulator analysis for about nothing in time. Typed int semantics untouched.
* **Keep-alive guard (done before, extended).** The existing `unsafeKeep` analysis already skipped the guard in the bench programs; the handle-pure rule adds the functions above.

Bench (best of 5, -O3, `scripts/strict_bench.py`, time / instructions against hand C++; before = `8ef07d04`):

| program | before | after |
|---|---|---|
| method_calls | 1.26x / 2.16x | 1.09x / 1.45x |
| object_tree | 1.63x / 2.50x | 1.39x / 1.95x |
| linked_list | 2.78x / 2.98x | 1.77x / 2.34x |
| particles | 1.22x / 1.93x | 1.05x / 1.01x |
| state_machine | 1.11x / 1.60x | 1.08x / 1.60x |
| fib, collatz, matrix_nested, prime_sieve, string_list | no objects: emitted C++ identical | 3.18x, 1.56x, 2.27x, 1.30x, 1.72x (time; not touched) |

Targets: object_tree and linked_list under 2x time: reached (1.39x, 1.77x); method_calls under 1.15x: reached (1.09x). What is left in object_tree is `insert` (it stores, so its handles stay counted) and cache misses; in linked_list malloc / free of 1M nodes and the three walks.

* **Emitted C++ changed** (all 2,482 `.ymm` under `strict_examples/`, 2,219 native): 2,000-odd identical, 245 differ only in the handle type spelling (`ys::sp` -> `ys::op`, `mksp` -> `omk`, `shared_from_this` forms), 7 more in structure (raw pointers, no guard, chain destructor), 263 not native in both.
* **Sanitizers** (`strict_sanitize.py`, ASan + UBSan): the 5 bench programs and the 4 new tests clean (use-after-free tests: `speed_borrow_walk` clears the list while a counted handle walks it, `speed_self_drop` drops the last other reference to `self`, `speed_loop_walk` shortens the list inside a loop, `speed_chain_free`).
* **Checks** (final binary `build/release/ymm` of this branch): `scripts/checks_for_change.sh 8ef07d04` strict 220/220, native suite pass, `strict_native_all` pass, fuzz 5 x 60 pass; `tests/run.sh` 328 pass; `strict_examples_check.py --all` ALL 3870 (strict 2,450 / native 2,200 / 211 failed), 0 verification failures.
* **Bug found by the checks and fixed:** the loop-variable borrow also fired in the synthetic loop of a comprehension (`[q for q in l]` pushed a `C*` into a vector of handles); it is excluded (`compBodies`).
* Not done: borrowing a loop variable when the body is not handle-pure; handle-pure analysis through lists of objects (`self.children[i]`) and `println`; fixed-width and `fib`-style call overhead (`Frame` + overflow on every call, 3x, outside this brief).

# Cycles batch (`strict/cycles`, from `9fbed801`): owner ruling 2026-12-16 (native cycle collector matches the VM)

Manifest native 2,205 -> 2,219 of 2,465 strict (14 rows). Changed C++: only programs that were refused before change (14 rows); every gate is on a flag that was a refusal (`gcOn`, `pendOn`, `retFld` / `retGlob`), so the C++ of every program that was native before is byte-identical (no class that can form a cycle in the 5 bench programs).

* **Cycle collector** (`CReg`, `gc_collect` in `strict_rt.cpp`). The VM collects at a call or a loop turn once more than 50000 heap objects were allocated (`gc_alloc_count`; the next wait is as long as the live heap), runs every `__destruct__` of the unreachable objects oldest first while they are whole, marks again (an object a destructor stored somewhere stays), then cuts the rest (`breakCycles`). Native: a holder class that can reach itself through its fields (the type graph that used to refuse the file) derives `ys::CReg` (registered in creation order) and gets `ys_ckids` / `ys_cclear` (fields of kind object and list of objects only; any other field that holds a class, a class in a hierarchy, or a cycle through a dict / tuple / union is still refused). `gc_tick()` counts objects made and list literals (the allocation the churn loops of the examples are made of), `gc_poll()` runs at a function entry, a constructor and a loop turn; none of these is emitted unless the file has such a class. Trial deletion on the intrusive count: an object whose `rc` exceeds the handles the registered objects hold of it is held from outside (a local, a temporary, a global, a container) and is live, with what it reaches; the rest is garbage. Destructors run oldest first (`cseq`), then, if any ran, the analysis is repeated with the collector's own handles subtracted (resurrection), then `ys_cclear` on what is left. An error in a destructor is shown as the Warning (`dtor_failed`), as before. The survivors at exit stay with `run_exit_destructors` (newest first). Not matched: the allocation count is not the VM's (strings and other heap objects are not counted), so a program that depends on the exact moment of a collection could differ; the order of a destructible object that hangs only below garbage (not itself in a cycle) is C++'s (released when the cycle is cut), not the VM's creation order.
* **Destructors that fail under a catch** (`dt_a`, `dtor6`, `dtor2`, `destruct5`). A failing `__destruct__` with a `catch` that takes a Warning active (`TryReg` stack) becomes a pending warning (`g_pend`, the first only); it is raised where the VM raises it: at the normal end of a try body (`ys::pend_check()` after the body's locals died) and as a function returns (`ys::PendGuard`, first local of the function, throws from its destructor when nothing is unwinding). Emitted only when the file has a destructor that can fail and a catch of Error / Warning (`pendOn`).
* **try/finally with destructors**. The ordinary flows already matched (normal end, throw, `exit`: locals die, then the finally; `exit` skips it). A `return` / `break` / `continue` out of the try runs the finally BEFORE the locals of the try die in the VM (probed: `fin early` then `free 1`), C++ destroys them first. A try with finally that has such a jump and a local holding an object with a destructor is refused (`tests/strict/refused/dtor_finally_return`); every other try with finally is native.
* **Functions returning a reference** (`b10`, `b14`, `return_ref_method`, `w02`). Three shapes: `return @g` of a global variable of int / float / bool or a list of them (the function returns `T &`; a global never dies and `g = [7]` assigns in place, which is what the VM shows: `r` prints `[7]`); `return @self.f` of a field; `return self.items[i]` of a field list. A method returns `T &`; the binding `let r: T = recv.m(..)` emits `ys::op<C> _koN = recv; T &v_r = _koN->m(..);`: the owning handle keeps the object alive for the binding's scope (the VM's reference holds the instance). A field list element is a C++ reference into the vector, sound only while the vector is not resized or replaced, so (`elemRefSafe`) from the binding to the last statement that mentions the alias there may be no user call (a method that only returns a member is fine), no resizing method, no store into a list place (`tests/strict/refused/ref_return_elem_resized`). A receiver that is not a plain variable / field chain, a virtual method, a top-level binding and `try` with `finally` stay refused.
* **Not done**: item 3 (`a31`: the dead reference of `@l[0]` of a by-value parameter: the VM raises ReferenceError when the RESULT is read or bound, not in the callee and not for a bare statement `f(l)`, so the callee cannot raise it itself; needs a "dead result" marker consumed at the call site; `a46` / `d10` / `k09`: re-seated references and alias cycles, RuntimeError "A reference cannot refer to the place it is stored in" at run time: need a pointer variable from the declaration on) and item 4 (`int | None` field narrowing in the emitter: not started, the checker side stays off).

# Native batch 120 (`strict/native120`, from `d1886dfb`)

* **Item 1, `int | None` field narrowing (done, 0 manifest rows).** The checker (`narrowFor`, `strict_types.cpp`) now narrows a field path `T | None` to `T` for int, float, bool, str, enum and fixed-width T (same invalidation rules as `C | None`). The emitter (`Emitter::narrowedOpt`): a field declared `T | None` is a `std::optional<T>` in the C++ class; a read whose checked type is the narrowed `T` is emitted as `->f_x.value()` (the checker guarantees it is set; `.value()` is the safety net). A reference to such a narrowed field (`@o.f`, `let r = @o.f`) is refused. Test `opt_field_narrow`. No example in the corpus uses the shape, so no row moved.
* **Obj::rc is 64 bit** (owner, 2026-12-16): `unsigned long long`, parked value `1<<62`, the sweep thresholds `1<<61` / `(1<<62)-1`. `Obj` already had 4 bytes of padding after the 4-byte count (vptr + count = 16 bytes either way), so object size is unchanged.
* **Item 5 (done for the 3 cyclic rows; manifest native 2,219 -> 2,224 with d10, k09).** The 3 "module with a main function" rows were all CircularImportError programs (`ch13/circular`, `m1`, `m2` became native; `ca`, `cb` were native before and their C++ changed to the same error). `loadModules` records the first top-level import of a module that is still loading (`cycHit`); when the file and every module have only imports / functions / classes at the top level (nothing ran before the cycle), the program is `ys::raise("CircularImportError", "Circular import detected: <lib>")` at the import's position (the VM names the module that is still loading; verified for main-file and module cycles). Otherwise refused. Tests `cyc_a`, `cyc_b`. A module that has its own `main` and is NOT circular was already native (the main of the first file runs); no row was left for it.
* **Item 2 (partly): alias cycles `d10`, `k09`.** `VarInfo::home` names the storage an alias refers to (through chains and re-binds); `y = @r` where `r` names `y`'s place now emits the VM's `RuntimeError: A reference cannot refer to the place it is stored in`. Tests `alias_cycle1`, `alias_cycle2`. NOT done: `a46` (`r = @y` of a plain outer variable to a variable of a nested block, dead after the block: needs a pointer variable from the declaration on and a use-site dead check) - still refused.
* **Not done:** item 3 (`a31` is not a manifest row: its strict file does not pass the checker as a row of the manifest, so it unlocks nothing; the dead-result marker design in the cycles batch note stands), item 4 (predicate-typed overload parameters: the checker types them `<error>`; the VM dispatches at run time, error texts of the failing calls (`a + "x"`) need the VM's wording; 8 rows), item 6 (cyclic classes inside a hierarchy), item 7 (native `tuple[T, ...]` / `class[T]`; owner said yes: needs a `std::vector`-backed tuple kind and a class-id value, ~10 rows by their refusal reasons `variable type tuple[...]`, `library result of type tuple[int, ...]`, `attribute .__parents__`).

# Native batch 121 (`strict/native121`, from `0ddc4449`)

Manifest (strict / native / failed): 2,465 / 2,224 / 185 -> 2,465 / 2,240 / 178 (7 `failed` rows re-labelled `dynamic-by-purpose`, so `dynamic-by-purpose` 1,163 -> 1,170). `strict_examples_check.py --all`: 3,870 rows, 0 verification failures. Emitted C++ of all 3,346 strict programs (`strict_examples/**`, `tests/strict/**`) with a build of `0ddc4449` (plus only the checker message of item 5) and the final one: 20 differ, and every one of them was refused (old backend) before and is native now (16 corpus rows, 4 new tests); 0 programs that were native before changed.

## Status per item

1. `tuple[T, ...]` / `class[T]`: partly. Done: `X.__parents__` and `X.__mro__` (a class named in the file, a built-in error, or an instance of a class nothing derives from) and tuple comprehensions `(x for ...)`, as a tuple of any length held as the VM's own tuple (`ys::V`, `K::RG`): 5 + 3 rows. NOT done: a `tuple[T, ...]` variable / parameter / field (`kindOf` stays `K::X` for a flex tuple: it is also the type of a variadic parameter in the checker), library results of that type, `class[T]` (3 rows: `ex07`, `ex115`, `sup2`; needs a class-id value with `is`, a call and `__super__` printing: not started).
2. Predicate-typed overload parameters: NOT done. The reason is that `object()` resolves to `<error>` in `resolveSpec` (the `!s` branch for `ValueType::INSTANCE`); typing it as the class `object` makes the checker accept the rows (tried: `ovl3/4/7/9/10` pass the checker), but the emitter has no kind for "any instance" (`classOfType` needs a user class, so `K::O` has no C++ type to use), and `ovl1/ovl2` read `o.x` of such a parameter (the VM dispatches at run time; no static member). The checker change was reverted. Needs: either a common C++ base `C_object` that every root class derives from (only in files that have an `object()` parameter) or a `ys::op<ys::Obj>` kind, and a rule for members of an `object()` parameter.
3. Cyclic classes in a hierarchy: NOT done. No manifest row depends on it (searched the refusal reasons), so it was left.
4. `a46`, `a31`: NOT done (the items before were not finished; designs in the cycles and 120 batches stand).
5. Owner ruling 2026-12-16: (a) the checker's error for a member on a union now ends `narrow it first: `if x is list: { ... }` or `if x is list as v: { ... }`` (corrected after the batch: `is` takes the bare kind and `x as T` alone is not an expression), with the same in the help line (the alternative shown is the first list / set / dict / class of the union); no expected file contains the old text. (b) `OVERRIDES.tsv`, 7 rows `dynamic-by-purpose`: `book/ch05/a02`, `p10`, `z03` (`.append()` on `int | list[int]`: explicit narrowing needed) and `book/ch06/l06_typed_copies`, `book/ch06/l02_typed_init`, `book/ch09/ex133`, `book/ch15/p7/d/c11` (a `str` put into a `list[int]` on purpose, to show the TypeError).
6. Others: done: the 5 NameError rows (`ch01/p6/c2`, `ch02/order`, `ch04/scope_order_bad`, `ch12/y07`, `ch14/lints2`): a top-level initialiser that calls a plain function defined later is emitted as `ys::raise_as<T>("NameError", "Undefined variable 'f'", line, col)` at that call (earlier initialisers run first; only when no argument contains a call; nested cases still refused), and the None result of a call (`let a: int | None = f()`, `println(f())`: `ch08/noreturn`, `ch08/nothing`). NOT done: `__to_int__` (the 3 rows also need `__to_float__`, `__to_list__`, `__count__` ... hooks and the VM's error texts), `conversion to int` (`lap4/lap5`: float from `input` into a list[int]), the const list / dict of lists copy (needs per-inner const flags).

## What changed

* `src/transpiler/strict_emit.cpp`: `__parents__` / `__mro__` in the `GET` case; `compExpr` builds a tuple comprehension as the list and wraps it in `ys::tup_from`; `checkNoCalls` records `nameErrCalls`, `callExpr` emits the raise; `conv` (`T | None` from a None call), `fmtAny` and the `println` argument loop (K::N); `typeof` of a tuple held as `ys::V`.
* `include/ylang/strict_rt.hpp`: `ys::raise_as<T>`, `ys::tup_el` / `ys::tup_from`.
* `src/strict_calls.cpp`: the union-member message. `strict_examples/OVERRIDES.tsv`, `MANIFEST.tsv`.
* Tests (native): `nameerr_later`, `reflect_parents`, `tuple_comp`, `none_result`.

## Left (what each needs)

* `tuple[T, ...]` as a variable: a kind for it that is not the variadic-parameter type (`K::RG` over `ys::V` works for printing, `length`, `typeof`; indexing / iteration / `==` would go through the VM's own tuple); `tuple(list)` and the `Random` results then follow.
* `class[T]`: a class-id value (`ys::ClassId`: name, `isa`, a factory), `is kind`, calls, `D.__super__`.
* `object()` parameters: see item 2.

## Added at the owner's request: fixed-width unions, one refusal message

* **Unions of fixed-width kinds** (`uint8 | uint16`, `int32 | float32`, with or without `None`; `isFxUnion`): held as the VM's own value (`ys::V`, `K::RG`, like `T | bigint`). A store goes through the VM's own `enforceType` (`ys::enforce_spec(value, "uint8 | uint16", line, col)`; a plain number literal is passed as the plain number, because the checker types the literal as one member); `uint16(a)` of such a value, operators (`ys::binop`), `typeof` and printing are the VM's. Limit: the checker keeps no written order, so the spec lists integer kinds ascending, then floats (`float32 | int32` written float first stores an int as int32, the VM as float32). The checker accepts no `+` between the members (`uint8 + uint16`), only after a conversion. Test `fx_union` (output equals the VM), also ASan clean. No corpus row moved (the manifest is unchanged by it).
* **`ymm -t` on a strict program the strict backend refuses** says so once, at the position of the strict reason (`this strict program (the strict native backend refuses it: magic method __to_int__)`), not once per fixed-width / bytes mention with the old-backend wording. Test: `tests/transpile/driver_paths.sh` ("strict refusal once").

# Native speed 2 (`strict/speed2`, from `34caa651`)

Goal: make the strict native backend's C++ faster against hand-written C++ without changing any output.

## Measuring

The programs of `tests/transpile/bench/strict` run 10 ms, so start-up is noise. `scripts/mk_long_bench.py` writes `tests/transpile/bench/strict/long/`: ten of them (method_calls, object_tree, linked_list, particles, state_machine,
fib, collatz, matrix_nested, prime_sieve, string_list) scaled to about 0.1 to 1.3 s with the same hand-written C++ beside them (lists are capped at 1M elements, so prime_sieve repeats a 900k sieve 300 times).
`YMM_BENCH_FLAGS` adds compiler flags to `scripts/strict_bench.py`. Best of 7 (long) and 15 (short) runs, `perf stat -e instructions:u`, before = the tree at `34caa651` with its own runtime header, after = this branch,
same session. "ins" is the instruction ratio to the hand version.

Long set (about 1 s):

| program | hand C++ | before | after | before / hand | after / hand |
|---|---|---|---|---|---|
| collatz | 0.395s 1921Mi | 0.625s 5187Mi | 0.618s 5609Mi | 1.58x / 2.70x ins | 1.56x / 2.92x ins |
| fib | 0.127s 2320Mi | 0.605s 7621Mi | 0.348s 5472Mi | 4.76x / 3.28x ins | 2.74x / 2.36x ins |
| linked_list | 0.137s 710Mi | 0.243s 1556Mi | 0.236s 1520Mi | 1.77x / 2.19x ins | 1.72x / 2.14x ins |
| matrix_nested | 0.193s 2012Mi | 1.254s 6238Mi | 0.429s 5765Mi | 6.50x / 3.10x ins | 2.22x / 2.87x ins |
| method_calls | 0.657s 11205Mi | 0.867s 16805Mi | 0.848s 16005Mi | 1.32x / 1.50x ins | 1.29x / 1.43x ins |
| object_tree | 0.572s 860Mi | 0.871s 1904Mi | 0.849s 1876Mi | 1.52x / 2.21x ins | 1.48x / 2.18x ins |
| particles | 0.181s 3155Mi | 0.224s 3185Mi | 0.221s 3185Mi | 1.24x / 1.01x ins | 1.22x / 1.01x ins |
| prime_sieve | 0.384s 3117Mi | 1.255s 12688Mi | 0.920s 9585Mi | 3.27x / 4.07x ins | 2.40x / 3.08x ins |
| state_machine | 0.330s 6005Mi | 0.583s 11005Mi | 0.565s 10505Mi | 1.77x / 1.83x ins | 1.71x / 1.75x ins |
| string_list | 0.107s 949Mi | 0.255s 2653Mi | 0.253s 2582Mi | 2.38x / 2.80x ins | 2.36x / 2.72x ins |

Short set (the programs as they were; start-up is about 10 to 25% of these):

| program | hand C++ | before | after | before / hand | after / hand |
|---|---|---|---|---|---|
| method_calls | 0.010s 47Mi | 0.011s 68Mi | 0.011s 65Mi | 1.10x / 1.45x ins | 1.10x / 1.38x ins |
| object_tree | 0.028s 58Mi | 0.038s 114Mi | 0.038s 112Mi | 1.36x / 1.97x ins | 1.36x / 1.93x ins |
| linked_list | 0.034s 205Mi | 0.057s 473Mi | 0.061s 454Mi | 1.68x / 2.31x ins | 1.79x / 2.21x ins |
| particles | 0.009s 26Mi | 0.009s 26Mi | 0.009s 26Mi | 1.00x / 1.00x ins | 1.00x / 1.00x ins |
| state_machine | 0.009s 17Mi | 0.009s 27Mi | 0.009s 26Mi | 1.00x / 1.59x ins | 1.00x / 1.53x ins |
| fib | 0.020s 221Mi | 0.063s 691Mi | 0.039s 498Mi | 3.15x / 3.13x ins | 1.95x / 2.25x ins |
| collatz | 0.043s 165Mi | 0.064s 437Mi | 0.064s 472Mi | 1.49x / 2.65x ins | 1.49x / 2.86x ins |
| matrix_nested | 0.010s 33Mi | 0.024s 93Mi | 0.014s 86Mi | 2.40x / 2.82x ins | 1.40x / 2.61x ins |
| prime_sieve | 0.010s 15Mi | 0.015s 47Mi | 0.012s 37Mi | 1.50x / 3.13x ins | 1.20x / 2.47x ins |
| string_list | 0.020s 102Mi | 0.034s 270Mi | 0.034s 262Mi | 1.70x / 2.65x ins | 1.70x / 2.57x ins |

## What the profile said, and what was done

* **Run-once code was size-optimised (found by perf, not on the list; the largest gain).** `perf annotate` of matrix_nested showed `idivq` for `% 1000` although the divisor is a literal. GCC's `-fno-guess-branch-probability` removed it
  (1.5 s to 0.6 s), and so did `__attribute__((hot))` on `f_main_0`: a function only `main` calls is "executed once" and its loops are optimised for size, so constant divisions stay divisions. Every emitted
  function and method now carries `__attribute__((hot))`. matrix_nested 1.25 s to 0.43 s, fib 0.61 s to 0.35 s (before the int work), the rest within noise. No output changes: attributes only.
* **Item 1, int arithmetic (done, small).** A typed int expression whose leaves are native ints (`+ - * % //`) is evaluated in 64 bits with one overflow flag (`ys::addo` and friends; `modo` / `fdivo` set the flag for a divisor
  of 0 or -1); only when the flag is set does the generic `ys::I` code run, built from the same tree, so BigInt intermediates, the TypeError wording of the sink and the left-to-right order of errors are those of the VM. Leaves are
  bound to temporaries left to right first, so a call in a later operand cannot change what an earlier operand read. Used by every store into a typed int (`conv`), by comparisons and `===` / `!==`, and by one int argument of a
  call (when no other argument can raise). prime_sieve 1.30 s to 1.10 s, method_calls about 8%; collatz and state_machine gain nothing (their time is the unpredictable branch and the checked `count += 1`, which the VM's
  semantics require), collatz even executes 8% more instructions for `3 * n + 1`. Test `speed2_int_fast`, `speed2_int_args` (overflow at the boundary, BigInt intermediates that come back, 2**63, the sink wording, order of two raising operands).
* **List index, one compare.** `at` / `at_w` test `(unsigned)i < size` first and handle a negative index only on the other branch. prime_sieve executes 17% fewer instructions, time unchanged (it is bound by the checked loop and branch misses).
* **Item 9 (part).** A loop variable over a list of strings / lists names the element instead of copying it when the body only reads (no call but a few built-ins, no method call, no store but to a plain name): string_list 0.297 s to 0.271 s.
  Test `speed2_loop_ref` (body appends to, replaces in, or calls a function that changes the list it loops over: those keep the copy). `str` and list-of-list parameters were already `const &`; `list[int]` parameters are still copied by value (see below).
* **Item 7 (nothing to do).** `gcOn` is set only when a class can form a cycle; no emitted benchmark contains `gc_poll`, `CReg` or `gc_tick`.
* **Item 2, `ys::Frame` (not done).** Removing the frame of fib gives 0.37 s to 0.20 s, but only because GCC then unrolls the recursion; a recursive function needs the frame, and the leaf functions already use `leaf_check`.
  Restoring a saved depth instead of `--depth` was measured: no change. No function of the set is non-recursive and non-leaf, so nothing to elide.
* **Item 3, row hoist / bounds (not done).** Hand-edited experiment on matrix_nested: hoisting `a[i]` out of the k loop saves 8% of the instructions and no cycles; removing every bounds check saves 48% of the instructions and 12% of the cycles.
  The 2.2x that remains is the `shared_ptr<vector>` rows and the checked `s += ...` (overflow and index checks the VM semantics require). A hoist must stay lazy (the first lookup raises where the original does, also for a loop that runs zero times).
* **Item 4 (not done).** Skipping the exit teardown would save the 3M node deletes of linked_list (about 15% of its time) but has to know that no `FileStream` or other RAII object, thread or buffered output depends on the destructors running; not worth the risk here.
* **Items 5, 6, 8 (not done).** Constructor double init is plain stores of zeros into zeroed memory (the compiler merges them); a move on last use needs liveness the emitter does not have; dropping the vptr is a layout change for 8 bytes of a 48-byte node.

## For the owner

* `list[int]` / `list[float]` / `list[bool]` parameters are passed by value, a copy per call (a recursive function over a list copies it at every level). Lists of strings or lists already use `const &` when the callee does not write them,
  with the caller copying a global argument. The same rule would fit the scalar lists; not done here (no benchmark needs it, and it changes which calls copy).
* `-fno-guess-branch-probability` helps matrix_nested but loses on method_calls and prime_sieve, so the hot attribute was used instead.

## Native speed 3a (branch `strict/speed3a`, from `f7394617`): group A of `docs/native-optimisation-hunt.md`

Measured as min of 9 interleaved single runs (long set) or 5 (short set), `taskset -c 3`, `perf stat` user cycles / instructions, base build (f7394617) against this branch, same flags as `ymm -t`. The machine was shared (load 3 to 6), so a ratio below a few percent is noise; instructions are exact. Method: `build/tmp/ab.sh` (not committed).

### Per item

| item | state | measured |
|---|---|---|
| A1 slab for objects (`Obj::operator new/delete`, 8-byte classes to 256, 64 KiB blocks, off under ASan/TSan/MSan and `-DYS_NO_SLAB`) | done | linked_list 1040 to 565 Mcyc (instr 1520M to 485M), object_tree -24%, particles -16% |
| A2 `noreturn` overflow call for the last `+ - *` stored into a typed int | done | fib -24% cycles (instr 5472M to 4502M), state_machine -6%, method_calls -3.5% |
| A3 cold out-of-line generic recompute (`[=]` noinline cold lambda) | done | matrix_nested -6%, method_calls -2%, rest neutral |
| A4 `[x] * n` / `str * n` fill | done | prime_sieve 4536 to 2926 Mcyc (-35%), instr 9585M to 4868M |
| A5 floor `%` `//` by a positive literal | done (with A6) | see A6 |
| A6 multiply by literal 2..2**31 with one range compare | done | collatz 3119 to 2300 Mcyc (-26%), instr 5329M to 3403M; state_machine and narrow_class_union +1 instruction per iteration (register copy / compare vs `imul`+`jo`), up to +8% on those two, not a loss elsewhere |
| A7 stack-address test out of line (`frame_slow`) | done | object_tree -9%, fib +3.4% (GCC inlines the recursion less with a call in the prologue; a bool-returning variant was +8%) |
| A10 one buffer per print/println line (`ys::LB`) | done | print_lines (1M lines, 4 items) 411 to 157 Mcyc (-62%); an item whose formatting can run user code flushes the buffer first |
| A11 inline `divf` `divi` `fmodf_` | done | float_kernel -5% |
| A12 `s += "lit"` as `append`, `a + "lit"` as one allocation, int formatting through the native-int path | done | string_build 18 to 9 Mcyc (hand 7), string_list -4% |
| A13 `s[i] === "c"` as bounds check + byte compare | done | in string_build above |
| A15 inline `range_check` | done | within noise |
| A18 cold on the raising helpers | done | within noise |
| A8 lazy counting, A9 self tail call as a loop, A14 intrusive cells, A16 print by reference, A17 no vptr | NOT done | see below |

Not done, and why: A14 and A17 each touch the cell / handle type across the emitter, header and library (48 + 53 `shared_ptr` sites; the `Obj` base is used by deep copy, the cycle collector, `same_obj`, `_keep` and class unions) and need their own batch with the full corpus run in between. A9 needs a "no live local with a destructor" proof and gains nothing on the benchmarks without B5 (no scalar self tail call in the set). A8 estimated 0 to 2%. A16 is only safe when no later argument can run user code; the gain is small.

Bug found on the way: the first A2 version put a pointer to a run-time sink name (`(std::string(this->ys_cname()) + ".v").c_str()`) into a static record; ASan found it in `h13_static_overflow3`. Records are now used only for names known at compile time.

Not in the corpus: native `[obj] * n` is refused by the backend ("operator on these types"), so no test for its sharing semantics exists here.

### Tests (`tests/strict/native/`, expected from the VM)

`speed3a_slab_reuse` (objects freed and reallocated, destructor order, a class above 256 bytes, subclasses), `speed3a_ovf_sink` (every sink, boundaries, inner overflow that comes back), `speed3a_println` (huge and mixed values, non-ASCII, `__display__` that prints, lines longer than the buffer), `speed3a_fill`, `speed3a_lit_arith` (K boundaries of the range compare, negative floor `%` `//`), `speed3a_strings` (non-ASCII, negative index, escapes), `speed3a_depth` (RecursionError depth, also with `YMM_MAX_DEPTH=60000` by hand), `speed3a_float_div`. New bench: `tests/transpile/bench/strict/print_lines.ymm`.

### Final tables (base f7394617 / this branch; cycles in millions, instructions in millions)

Long set:

| program | base Mcyc / Minstr | now Mcyc / Minstr | cycle ratio |
|---|---|---|---|
| collatz | 3006 / 5609 | 2357 / 3476 | 0.78 |
| fib | 1612 / 5472 | 1087 / 4122 | 0.67 |
| linked_list | 990 / 1520 | 538 / 539 | 0.54 |
| matrix_nested | 2862 / 5765 | 2337 / 5149 | 0.82 (loaded run; 0.94 in a calm one) |
| method_calls | 4069 / 16005 | 4046 / 15205 | 0.99 |
| object_tree | 5683 / 1876 | 4304 / 1284 | 0.76 |
| particles | 1009 / 3185 | 855 / 3155 | 0.85 |
| prime_sieve | 4440 / 9585 | 2894 / 4868 | 0.65 |
| state_machine | 2675 / 10505 | 2679 / 10505 | 1.00 |
| string_list | 904 / 2582 | 866 / 2431 | 0.96 |

Short set (Mcyc base to now, ratio): bigint_fact 77 to 78 (1.01), cached_sq 117 to 115, collatz 263 to 209 (0.80), dict_count 22 to 22, dict_lists 23 to 22, dict_str_count 46 to 43, errors 1729 to 1720, fib 148 to 101 (0.68), float_kernel 178 to 167 (0.94), float_loop 43 to 43, lambda_apply 75 to 77 (1.03), lib_int 28, lib_math 31, lib_text 20, linked_list 201 to 83 (0.41), list_build_sum 15 to 16 (1.07, 5 ms program), list_tuples 109 to 106, loop_sum 153 to 153, matrix_nested 28 to 26, method_calls 18 to 18, narrow_as_copy 37 to 37, narrow_class_union 36 to 39 (1.08), narrow_ref 37 to 33, nested_loops 30 to 21 (0.70), object_tree 132 to 101 (0.77), optional_scan 18 to 13 (0.72), particles 10 to 9, prime_sieve 19 to 14 (0.74), print_lines 411 to 157 (0.38), refs_elem_dying 90 to 43 (0.48), refs_elem_plain 64 to 63, state_machine 8 to 8, string_build 18 to 7 (0.39), string_list 89 to 86, tuple_step 834 to 828, union_dict 606 to 598, union_list 106 to 98, union_pass 49 to 45, variadic_calls 1047 to 1017, while_loop 50 to 50.

The D122 numbers in `docs/native-optimisation-hunt.md` section 1 were taken on a quieter session; compare ratios, not milliseconds.

### Checks on the final binary

`scripts/checks_for_change.sh f7394617` (native + strict tests selected, no old-transpiler corpus): its only failure was a test of mine that fell back to the old backend (fixed, rerun green); strict_native_all, fuzz (plain, classes, errors, dicts, tuples, 60 each) clean. `tests/strict/native/run.sh` all pass; `tests/strict/run.sh` 223/0; `tests/run.sh` 328/0; `strict_examples_check.py --all` ALL 3870 2465 2240, 0 verification failures; `strict_sanitize.py` 783 clean, 0 reports. Emitted C++ of 3467 strict `.ymm` files (strict_examples + tests/strict) against the base build: 2985 changed, 0 exit-status changes of `--emit-cpp` (118 file names with spaces were counted as not emitted by the script).

## Rulings 3c (branch `strict/rulings3c`, from `f7394617`, 2026-12-17)

### 1. One faster dict / set table for the VM and native code (hunt item C6)

* `include/ylang/ordtable.hpp` adds `OrdMap` / `OrdSet`: a dense vector of entries in insertion order plus an open-addressing index (linear probing, 32-bit slots,
  Fibonacci hashing so the identity hash of an int does not cluster, at most 2/3 of the slots used). An erase leaves a hole in the entry vector; the next
  rebuild (an insert that finds the vector full) drops the holes, so an erase never moves another entry. `DictObject`, `SetObject` (`ValueMap` / `ValueSet`) and
  `ys::Dict` / `ys::Set` use it. Iteration is in insertion order, so the VM and native code have the same order for the same operations, on every platform, with
  no bucket counts: the libstdc++ mimicry (`rehash(bucket_count)`, fills last to first, the libc++ and MSVC copy rebuilds in `src/objects.cpp`) is deleted.
* Dict and set literals now fill in source order (the VM used to pop the entries last first); a repeated key keeps its first position and takes the last value.
  `tests/run.sh` no longer tolerates a different order on macOS / MSVC (`YMM_UNORDERED_DIFFERS` and the darwin lists in `scripts/transpile_check.py` are gone).
* Kept: mutation-during-iteration errors, reference generations, deep copy (`$d` keeps the order), equality, the hashes of every key kind.
* Speed (best of 5, `scripts/strict_bench.py`, native; the VM row is a program of 400k int keys, 200k string keys, a 300k-add set, 200k lookups,
  100k deletes):

| program | before | after |
|---|---:|---:|
| union_dict | 0.143 s | 0.102 s |
| variadic_calls | 0.239 s | 0.143 s |
| dict_count | 12.8 ms | 11 ms |
| dict_lists | 13.8 ms | 13 ms |
| dict_str_count | 18.7 ms | 15 ms |
| VM dict-heavy program | 0.385 s, 64 MB | 0.315 s, 68 MB |

* Expectations changed (each reviewed: only the order of dict / set printing or of what that order decides, such as `set.pop()`, the first of a dict, ties in a sort
  by value): `tests/` 12 (`bugfix2_values_core`, `bugfix2_values_refs`, `bugfix_class_dunders` (instance field reflection), `closure_full`, `const_args_by_value`,
  `copy_const_collections`, `dict_comp_nested`, `enum_types`, `hunt_vm_print_copy_reentry`, `parser_comprehension_filter_else`, `reflection`,
  `stdlib_dict_set_tuple_methods`); `tests/strict/ok_collections`; `tests/transpile` 12 (`const_args_by_value`, `diff_comprehensions`, `mod_props`, `r13_args_copy`,
  `r13_comprehension_live`, `r13_order_calls`, `r14_comp`, `r14_inplace`, `r16_dict_errors`, `rt_literals_warnings`, `tail_kw_twice`); the example
  programs `huffman_tree` and `wordle` (`unused letters` now prints a..z); and 147 files of `tests/strict/native` (the `fuzz*` families, `dict_*`, `set_*`, `s10_*`,
  `h12_set_methods`, `lt2_set_pop_join`, ...). In 14 of those the characters differ, not only their order, because a sort by value breaks ties by dict order or
  `set.pop()` returns the first element (`dict_comp`, `fuzzn_*`, `lt2_set_pop_join`). The expectation files were regenerated from the VM and unchanged-in-substance
  files were restored, so the diffs show only the lines that moved.
* Not changed on purpose: `tests/strict/native/r14_hooks_bindings` and `r14_hooks_fresh_args` already disagreed (VM: a fresh object passed to a constructor gets no
  `__copy__`, rule of 2026-12-15; native still calls it). Not part of this change; see the owner questions.

### 2. Fixed-width union order in the VM

`fitSpec` (src/vm_ops.cpp) tries the fixed-width members of a union integers first by kind (narrow to wide), then floats, whatever the written order: the order
native code already used (`strict_emit.cpp` sorts the spec it hands to `enforceType`). `float32 | int32` and `int32 | float32` both store a plain 7 as `int32`.
Tests `tests/fixed_union_order` (VM) and `tests/strict/native/fx_union_order` (VM and native agree). Found on the way: a negative literal (`-3`, which is `0 - 3`)
stored into such a union was typed by the checker as the first member and kept as it; it is now left to `enforceType` like a positive one.

### 3. `object()` is any class instance

The checker types a bare `object()` parameter as the class `object` (before: `<error>`, so every native build of such a function was refused). Every class instance fits it;
members need `if o is C as v:`, which now types `v` as `C`. Native: kind `K::O` held as `ys::op<ys::Obj>`, `v` bound with `ys::downcast<C_C>`. A member read without
narrowing is refused with "member .x of an `object()` read without narrowing". Rows of `strict_examples/book/ch10`: `ovl3`, `ovl4`, `ovl7`, `ovl9`, `ovl10` are
native (`ovl8`, `ovl5`, `ovl12` already were); `ovl2` stays refused for the reason above. `ovl1` and `ch09/ex117` call an `object()` parameter with a value that is no instance (`a + "x"`,
`takes(5)`) inside a `try`: the checker now rejects them at compile time, so their rows became `dynamic-by-purpose` (the strict files were removed). Manifest ALL: 3870 rows,
strict 2463, native 2245. Test `tests/strict/native/object_param`.

### 4. Lists and strings by `const &` at the call

The parameter was already `const &` when the callee only reads it, but a call that needed temporaries copied the argument first (`xs` in `total(xs, i + 1)`), so a
recursive function over a list was quadratic, and a *global* argument was not copied at all (a callee that appended to the global it was handed saw its own parameter
grow: native printed 4, the VM 3). The caller now binds a local variable as it is and copies a global, a boxed / aliased variable, an `@x` among the arguments, and an
argument with effects that mentions it. Test `tests/strict/native/list_param_const_ref` (recursion over lists of int, float, bool; a callee that writes; the global aliasing case).

### Checks

Final binary, `scripts/checks_for_change.sh f7394617` (all pass): `tests/run.sh` 329 passed, 0 failed (it also runs the transpile, strict and example-program suites);
`tests/transpile/run.sh` 202 + 11 typed pass; `tests/strict/run.sh` 223 passed; `tests/strict/native/run.sh` all pass (3 new programs); `strict_examples_check.py --all`
3870 rows, 0 verification failures, ALL = strict 2463, native 2245 (before: 2465 / 2240); `strict_native_all.py` clean (only the usual stdin / nondeterministic / timeout skips);
strict fuzz (plain, classes, errors, dicts, tuples; seed 4242, 60 each) 300 of 300 equal; the old-transpiler corpus (example programs and the book examples) no difference.
`scripts/strict_sanitize.py tests/strict/native`: clean 778 (775 + the 3 new tests).
Two more things the dict change reached and the first run of the suites found: `__y_dict_lit` / `__y_set_lit` of the old transpiler runtime (they filled last to first to copy the
VM's old order) and the expectation files of `tests/transpile`, `tests/strict` and `example programs`, which only `tests/run.sh` reads.

### For the owner

* `r14_hooks_bindings` / `r14_hooks_fresh_args`: native still runs `__copy__` on a fresh object passed to a constructor (the 2026-12-15 VM rule says no). Should native follow the VM?
* `object()` now rejects a non-instance argument at compile time in strict files (`takes(5)`); `ovl1` and `ex117` relied on the runtime TypeError inside a `try`.
* Instance reflection (`__var_pairs__` and friends) still iterates the object's own `unordered_map` of fields: its order is hash order, not declaration order.

## Native speed 3b memory (branch `strict/speed3b-mem`, from `cdbcb5a9`, 2026-12-18)

Items 1 to 4 of the memory-and-unboxing batch. Only one change shipped; the rest were stopped on purpose (reasons below).

### Done: intrusive shared cells (A14 for cells, part of B6's memory goal)

`ys::Cp<T>` (`include/ylang/strict_rt.hpp`) replaces `std::shared_ptr<T>` for every cell: a string or list that is an element of a list, a dict value, a
boxed variable. It is a pointer to `CellBox<T> { u64 refcount; T v; }`, taken from the slab pool of the objects (8-byte classes, no malloc header; plain `new` under
ASan/TSan/`-DYS_NO_SLAB`). Single-threaded, 64-bit count, `==` compares identity, `use_count()` kept. The deep-copy memo (`DMemo`) holds raw boxes with a manual
count and a release function per entry. Sizes: a string cell 64 bytes (control block 16 + string 32, malloc rounding) to 40; a vector slot 16 to 8. The emitter
spells the type `ys::Cp<...>` (`cppT` for `K::G` lists, dict value cells, loop-variable aliases, literals). Semantics are unchanged: sharing, `$` copies,
`[x] * n` (`cellcopy`), `extend`/`+`/slices (shared), dead cells; `std::shared_ptr` stays only where it is not a cell (closure capture boxes, function ids,
`LCore`/`LDetach`, emitter-internal `FT`).

| program | base (cdbcb5a9) | now |
|---|---|---|
| string_list, instructions | 2431 M | 973 M |
| string_list, best wall (3 runs, shared machine) | 0.262 s | 0.147 s (hand 0.114 s) |
| string_list, peak RSS | 332 MB | 199 MB (-40%) |
| matrix_nested, instructions / peak RSS | 5149 M / 12.1 MB | 4898 M / 11.2 MB |
| linked_list, object_tree | 539 M / 1284 M, RSS 100 / 65 MB | unchanged (objects were already intrusive, A1/A14) |

Test: `tests/strict/native/speed3b_cells.ymm` (a string put in a list twice, `$` copy of lists of strings and lists, `[row]` aliasing a named list, `r * 2`
copying rows, dict of lists with `$`, `+` of lists, a 1000-string list copied then cleared, destructor order at exit).

### Not done, and why

* Item 1 (B2/B5 escape and borrow analysis, A9): not started. Needs the "releases nothing" and "does not store parameter" summaries (B3) over the whole call
  graph; getting one wrong shows up as a missed destructor, a dangling `@x` reference or a different cycle-collector count, which are exactly the observable behaviours
  the rules protect. A stack object also has to keep `rc` semantics for `use_count` hooks (`hk_fresh`). Too big to do safely beside item 4; belongs in its own batch.
* Item 2 (flat `list[str]` / `list[list[T]]`): not started. It needs a whole-program "no element identity is observable" proof and a second representation of kind `G`
  through every library boundary (`strvec`, `vof`, `read_back`, `feq`, `dfmt`, `deep`, `sorted`, `join`, `split`, the loop alias at `strict_emit.cpp:4163`). The cell
  change above already takes string_list to 1.28x of hand; flat storage would gain the rest (about 20% of the time) for a large risk surface.
* Item 3: `list[int]`, `list[float]`, `list[bool]` and the fixed-width lists are already contiguous `std::vector` of the raw type (only str and list elements are cells),
  so there was nothing to unbox. Unions are `std::variant` and tuples `std::tuple` already.
* A17 (smaller header): the 64-bit count is kept. Objects are `vptr + rc`; dropping the vptr means replacing `ys_str`, `ys_clone`, `ys_ideq`, destructor dispatch,
  `DReg` and `CReg` virtuals with a per-class table, which touches class unions, `dcast`, the exit-destructor sweep and the cycle collector. Not attempted.

### Open owner questions

1. Is a flat `list[str]` still wanted now that cells cost 40 bytes (string_list is at 1.28x of hand)?
2. Escape analysis for objects (item 1): start with "object never leaves the function and its class has no `__destruct__`", or wait for the function summaries?

## Rulings 3b (branch `strict/rulings3b`, from `cdbcb5a9`, 2026-12-17)

### 1. `[obj] * n` in native, sharing like the owner said

* Owner ruling: all n slots hold the same object. The VM did NOT do that (`list * n` deep-copied every element, so `[Box(1)] * 3` made three objects); the ruling says "like the VM", so the VM
  was changed too: while `list * n` copies, class instances are shared (`g_shareInstances`, `ShareInstancesScope` in `include/ylang/objects.hpp`; `src/vm.cpp` and the constant-fold path in
  `src/interpreter.cpp`). Lists, dicts and strings inside the list are still copied per slot (`[[a]] * 2` gives two lists that hold the same `a`).
* Native: `list[Class] * n` emits `ys::list_mul` (handles are copied, so the objects are shared). A literal list on the left of `*` is no longer refused as "a temporary object in the middle of an
  expression" (the result holds the objects; the literal only drops handles). Still native-refused: `list[list[Class]]` variables.
* Tests: `tests/list_repeat_share` (VM, nested lists, destructor timing, `* 0`), `tests/strict/native/obj_list_repeat` (sharing through another slot, `xs * 2`, `* 0`, destruct order).

### 2. Fresh object passed to a constructor: no `__copy__` (native follows the VM)

`checkHooks` marked every constructor argument `hk_held` (always copy). Now it uses the same marks as other bindings: a variable / field / element copies, a call result copies only when something else
holds it (`ys::hk_fresh`). Expectations changed: `tests/strict/native/r14_hooks_bindings.expected` and `r14_hooks_fresh_args.expected` (the `copy of` lines for fresh constructor arguments are gone). Both equal the VM.

### 3. Instance reflection in declaration order

`ClassObject::fieldOrder` records the first `let self.x` of each class. `orderedFields()` (src/reflection.cpp) sorts an instance's fields: base classes first, each in its declaration order, fields no
class declared (an error's `message` / `code`) last by name. Used by `__variable_names__` / `__variable_pairs__` and `__var_names__` / `__var_pairs__` / `__var_values__`. The `fields` map stays an
`unordered_map`: OrdMap would cost memory and time on every object for a reflection-only benefit, so the hot path is untouched (no attribute timing needed). Other iterations of `fields` (GC mark,
destructor pass, hash) are order-independent or sorted. Native has no instance reflection (it is refused), so nothing to match there.
Expectation changed: `tests/bugfix_class_dunders.expected` (`{"a" : 0, "b" : 0}`; this also fixes the MSVC CI difference, hash order was platform dependent).

### 4. Long source lines in diagnostics

`quoteWindow` (src/diagnostics.cpp): a line over 120 characters is quoted as a 120-character window (a third before the column), `...` marks the cuts, the caret and underline are placed by code points
(right for multi-byte UTF-8 too), the underline is cut at 60. The `~` suggestion line is windowed around its first change. A 12,000-variable one-line file (206 KB) now prints 6 MB of warnings in
18 s instead of about 1 GB (the 18 s is the per-diagnostic scan of the long line; not optimised). Test `tests/diag_long_line`. Expectations changed (long lines clipped): `bugfix2_modules_io`,
`bugfix4_front_runtime`, `bugfix_runtime_int_limits`, `closures_capture_missing`, `const_args_by_value`, `feature_return_types`, `fixed_width_basic`, `fixed_width_lib`, `stdlib_string_methods`, `switch_table`.

### For the owner
* `list * n` in the VM changed (instances shared, was a copy per slot); say so if only native should have changed.
* Declaration order across inheritance is "base classes first".

## Native speed 3b proofs (branch `strict/speed3b-proofs`, from `cdbcb5a9`)

The native backend proves more, so it checks less. All proofs live in `src/transpiler/strict_range.hpp` (one analysis per function, run from `emitFunc0`); the emitter only asks "is this node proven". `YS_NO_PROOFS=1` in the environment of `ymm` switches every item below off (the A/B switch of the numbers); `YS_DEBUG_PROOFS=1` prints per function whether the recursion proof held.

### What the analysis is

Flow-sensitive intervals of the int variables of a function (loops by widening to the type range, then two narrowing rounds, branch refinement by `< <= > >=`, `v * v <= c`, `i < length(xs)`), `break` / `continue` / `try` / `switch` handled by joining or widening. A name is tracked only if it is a local or by-value parameter that is never passed as `@x`, bound by `= @x`, captured by a lambda or nested function, changed by `++` inside an expression, or hit by `skip` / `delete`; every other name is the whole int64 range. A call cannot change a tracked name, so an expression has one value of each variable. A fact is only emitted when proven; otherwise the old checked code runs unchanged (same errors, same order).

### Per item

| item | state | what it does | measured (instructions, base to now) |
|---|---|---|---|
| 1 range analysis | done | `+ - *` proven inside 64 bits are plain C++ (also compound assignment and `++`); `%` `//` with dividend >= 0 and divisor > 0 are plain `%` `/`; `xs[i]` with 0 <= i < known length (`[x] * (n+1)`, literal list, `for i in range(length(xs))`, `i < length(xs)`) is unchecked (`ys::atu`). Lists count only if they are never resized, aliased or passed anywhere (local lists; parameters only in functions with no user code). Bump-only accumulators of counted loops get `entry + turns * what one turn adds` (`s += i * i` over a literal range, nested counted loops multiply) | prime_sieve 4868 to 3117Mi (= hand), state_machine 10505 to 5005Mi (hand 6005), loop_sum 605 to 365, nested_loops 75 to 50, collatz 3476 to 2466, tuple_step 47 to 22, refs_elem_dying 185 to 55, float_loop 25 to 20 |
| 2 C2 counter | done | an int only ever set to constants within +-2**32 and moved by at most 8 per statement stays within +-(2**61 + 2**32): 2**58 increments is years (owner-accepted). Emitted unchecked; used as the widening bound | state_machine, prime_sieve `c += 1`, loop_sum (in the numbers above) |
| 3 B4 recursion depth | done | a top-level function whose every self call passes `p - k` (k literal >= 1) for a parameter `p` that is never assigned, only at call sites where the analysis knows `p >= lo`, and that calls nothing but built-ins and itself, has depth <= `p0 - lo + 1`. The checked function starts with `if (ys::rec_ok(p, lo)) return f_u(...)` (`rec_ok`: that many frames fit under `soft_depth - depth`, with 4 spare); `f_u` is the same body with no frame, calling itself. When they do not fit the checked version runs and raises RecursionError at the VM's depth (also under `YMM_MAX_DEPTH` 100 .. 5,000,000, tested by hand) | fib 4122 to 1036Mi (hand 2320), 0.27 s to 0.10 s |
| 4a B7 reserve | done | `xs.append(e)` as a statement of a counted `for` body (not inside `if` / inner loop) reserves `size + min(count, 2**24)` before the loop | list_build_sum 35 to 32Mi, 16.2 to 11.2 ms |
| 4b B8 loop versioning | done (one shape) | `for i in a..b` (step 1) whose body reads or writes `xs[i]` of a list nothing can resize: `const bool ok = a >= 0 && b <= xs.size()` once, each access is `ok ? unchecked : checked` and GCC unswitches the loop. Not applied if the body has `skip`, rebinds the loop variable name, or has a lambda / comprehension. The checked loop raises at the same turn after the same side effects (test `speed3b_versioned`) | float_kernel 363 to 251Mi (hand 193) |
| 5 hints | partly | `#pragma GCC unroll 4` before every counted `for`: -10 to -27% instructions on small bodies, never worse in the set. `always_inline` on a small leaf function (collatz_len, total): no change, GCC already inlines what pays (measured, not emitted). Folding pure calls with constant arguments: not done, no program of either set has a closed hot call that fits a compile-time budget (see B10 in the hunt) | loop_sum 425 to 365Mi (cycles -13%), nested_loops 68 to 50Mi, matrix_nested 5149 to 4834Mi |
| 6 `--int-overflow` | done | see below | see below |

Long set, instructions in millions (cycles are noise on a shared machine; `scripts/strict_bench.py --no-vm --no-old --no-o0 --runs 5`, base = the same binary with `YS_NO_PROOFS=1`, so it is cdbcb5a9 behaviour):

| program | hand | base | now |
|---|---|---|---|
| collatz | 1921 | 3476 | 2466 |
| fib | 2320 | 4122 | 1036 |
| linked_list | 710 | 539 | 535 |
| matrix_nested | 2013 | 5149 | 4834 |
| method_calls | 11205 | 15205 | 14005 |
| object_tree | 860 | 1284 | 1283 |
| particles | 3155 | 3155 | 3155 |
| prime_sieve | 3117 | 4868 | 3117 |
| state_machine | 6005 | 10505 | 5005 |
| string_list | 949 | 2431 | 2421 |

Short set: the rows that moved are in the per-item column; every other row is within 1% except `lib_int` (+8%, 99 to 107Mi: the unroll pragma on its loops) and `dict_str_count` +1%. Times of a calm run: fib 271 to 101 ms, state_machine 654 to 309, prime_sieve 749 to 378, matrix_nested 900 to 411, method_calls 1460 to 790, float_kernel 71 to 43 (short), loop_sum 46 to 30 (the machine was loaded differently in the two sessions, so only the instruction columns are exact).

Not done and why: collatz keeps the real `3 * n + 1` check; method_calls keeps `self.n += k` (a field is not tracked: needs B2/B9); matrix_nested keeps `a[i][k] * b[k][j] % 1000` (element ranges, B9) and the row accesses (rows have unknown lengths); string_list needs B6.

### `--int-overflow=bigint|raise|wrap` (item 6)

Native strict code only (`--emit-cpp`, `-t`; the VM and the old backend ignore it). `bigint` is the default and today's behaviour. `raise`: `+ - * // %` and unary minus of two plain `int` operands are 64-bit operations that raise `OverflowError: Integer overflow: 9223372036854775807 (63 bits) + 1 (1 bit) needs 65 bits, int holds 64 (signed: 63+sign) (--int-overflow=raise)` (and `ZeroDivisionError` as before). `wrap`: two's complement (`MIN // -1` is `MIN`, `MIN % -1` is 0). `bigint` variables, `**`, shifts, bit operators and library calls keep their rules. Test: `tests/int_overflow` (run by `tests/run.sh`). Instructions, long set (bigint / raise / wrap): collatz 2466 / 4029 / 1742 (raise loses the literal-divisor code of A5/A6: it calls the generic `rfdiv`), fib 1037 / 1041 / 2240 (GCC inlines the recursion differently, a layout effect), matrix_nested 4834 / 4827 / 3827, method_calls 14005 / 14005 / 9605, prime_sieve and state_machine 3117 and 5005 in every mode (already fully proven).

### Tests (`tests/strict/native/`, expected from the VM)

`speed3b_range` (boundaries that must still raise, counters, `i * i <= n` up to 2**63, shadowing, `try`, `switch`, `skip`, loop variable rebinding, list index == length, negative index, a list resized in the loop), `speed3b_trips` (accumulators, nested counted loops, bounds that are too big and still raise), `speed3b_rec_depth` (depth 19990 .. 20001, 1e11, tail frames at 19000 below a recursion, a guard that is not a bound, a parameter that is assigned, checked equal to the VM under `YMM_MAX_DEPTH` 100, 150, 1000, 50000, 5000000), `speed3b_reserve`, `speed3b_versioned`.

### Checks on the final binary

`scripts/checks_for_change.sh cdbcb5a9`: fuzz (plain, classes, errors, dicts, tuples), strict_native_all and the corpus clean except the usual skips; `tests/run.sh` 331 passed 0 failed; `strict_examples_check.py --all` 3870 rows, 0 verification failures (ALL = strict 2463, native 2245, unchanged: no manifest change); `strict_sanitize.py tests/strict/native` clean 791. A stale `build/transpile_check/cache` of an earlier build gave 10 bogus link errors (`deepCopy`) once; deleting it fixed them.

### For the owner

* Found, not mine, not fixed: assigning a too big value to a by-value **parameter** (`n = n * 2` with `n: int`) says "Type mismatch for 'n': expected int(), got bigint()" natively, the VM says "Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)".
* The counter rule leans on "2**58 increments is years". If you want it stricter, shrink the 8 and 2**32 in `strict_range.hpp` (`cx` users) and the bound `CNT`.
* `--int-overflow=raise` message wording is mine; say if it should read like the fixed-width one.
* Unrolling is on for every counted loop (4x); `YS_NO_PROOFS=1` turns it off.

## Native list order (branch `strict/listorder`, from `b4471cd5`, 2026-12-18)

* Rule (2026-12-14): a list's elements die first to last. libstdc++'s `std::vector` does that, libc++ (macOS) destroys back to front, so `r14_destruct_list_order` failed there.
* A native `list[Class]` is now `ys::Lst<ys::op<C_X>>` (`include/ylang/strict_rt.hpp`): a `std::vector` whose destructor, `clear()` and move assignment first reset the elements in order. Lists of int, float, bool, str and fixed-width numbers (no observable destructor) stay plain `std::vector`: the generated C++ and the instruction count are unchanged (`particles`, the only long bench with an object list: 3155348272 vs 3155347878 instructions).
* Helpers that take `const T &` for any T (`feq`, `deq`, `deep`, `vof`) would beat the vector overloads on an exact match, so `Lst` has one-line forwarders at the end of the header. A new generic helper with a vector overload needs the same.
* `OrdTable` (dict/set, native and VM) got a destructor that resets the entries in insertion order. Native dict values are scalars or cells of scalars, so it is not observable there.
* Tuples: native tuples hold only scalars and tuples (no destructors); a tuple with a list or object is a VM `ys::V` (VM order). Nothing to change.
* `list[list[Res]]` is not native yet, so no `G` cell list can hold an object.
* Not tested on real libc++ (no libc++ here): the order comes from an explicit loop, not from the standard library.
* By-value `int` parameter, a store that leaves 64 bits: native now says "Cannot change type of locked variable (...)" like the VM (`param_int_overflow`).

## MSVC-portable native code (branch `strict/msvc-native`, from `9b525e9f`)

Goal: the C++ both native backends emit (`ymm -t`, `ymm --emit-cpp`) compiles with cl.exe (C++17), so an MSVC-built ymm can build native programs.

### What was not portable, what changed

* **Statement expressions** `({ ...; value; })` were the cause of nearly all the cl errors (C2059, C2143, C2065, C2447, C1003 are the cascade). The strict emitter still writes them internally, as a marker (`\001` for the `({`) in about 60 places; one pass at the end (`lowerStmtExprs` in `src/transpiler/strict_emit.cpp`) turns each into an immediately-invoked lambda `[&]() __attribute__((always_inline)) { stmts; return value; }()`. A last statement that is `if/for/while/...` gives a void lambda.
* `always_inline` is needed for speed: with a plain lambda GCC stops its recursion inlining (`fib` ran 1.56x the instructions, `nested_loops` 1.36x, `optional_scan` 1.30x); with it the numbers equal the old code. cl ignores it (`msvc_compat.hpp` maps `__attribute__(x)` to nothing; cl inlines these small lambdas by itself).
* The old backend (`src/transpiler/*`, `transpiler_runtime.hpp`) already emitted no statement expressions and no computed gotos (those exist only inside `vm.cpp`, which is not emitted); the check found nothing to change there.
* `__builtin_expect`, `__builtin_*_overflow`, `__builtin_clz*`, `__attribute__`, `__builtin_frame_address`, `__int128` were already mapped by `include/ylang/msvc_compat.hpp` / `int128.hpp`.
* `src/yrun.cpp`: the MSVC refusal of `-t` is gone. `ymm -t` under MSVC takes the source-tree route (`cmake --build <build dir> --target transpiled_bin`, which already has `/FIylang/msvc_compat.hpp` and `/STACK`). The installed-layout route (plain `c++` command line) does not apply: Windows has no `cmake --install` and no `libylang_core.a` from cl, so it is skipped automatically.
* Debug switch: `YMM_GNU_STMT_EXPR=1 ymm --emit-cpp ...` writes the old GCC statement expressions (used for the before/after benchmark; GCC/Clang only).

### Local proxy: `scripts/portable_cpp_check.py`

Emits C++ for every program of `tests/strict/native`, `tests/transpile` and every 10th of `strict_examples`, and compiles each with `g++ -std=c++17 -pedantic-errors -fsyntax-only` (`--clang`: also `clang++ -pedantic-errors -fms-extensions`). The first version of the pass failed 100+ programs (nested statement expressions), the final one reports 0 failures. It cannot catch cl-only differences (two-phase lookup, lambda corner cases, `C1128`/object size limits); the CI preview job is the real test.

### Speed (instructions:u, best of 3, `strict_bench.py --no-vm --no-old --no-o0`)

Base = same compiler run with `YMM_GNU_STMT_EXPR=1` (the old code). Programs outside 0.97..1.02 are listed; all other programs are 1.000 +- 0.01.

| program | base Mi | new Mi | ins ratio | base s | new s |
|---|---|---|---|---|---|
| collatz | 2466 | 2466 | 1.000 | 0.485 | 0.500 |
| fib | 1036 | 1049 | 1.012 | 0.101 | 0.104 |
| method_calls | 14005 | 14005 | 1.000 | 0.791 | 0.802 |
| string_list | 958 | 928 | 0.968 | 0.135 | 0.130 |
| collatz | 210 | 210 | 1.000 | 0.053 | 0.051 |
| dict_count | 26 | 25 | 0.966 | 0.010 | 0.010 |
| dict_str_count | 85 | 88 | 1.031 | 0.015 | 0.015 |
| fib | 102 | 100 | 0.983 | 0.017 | 0.017 |
| method_calls | 57 | 57 | 1.000 | 0.012 | 0.012 |
| nested_loops | 50 | 50 | 1.000 | 0.011 | 0.012 |
| optional_scan | 42 | 42 | 1.000 | 0.010 | 0.010 |
| string_list | 100 | 97 | 0.969 | 0.023 | 0.021 |
| union_dict | 1137 | 1164 | 1.024 | 0.088 | 0.090 |

Before the `always_inline` the same table showed fib (long) 1.56x, fib 1.47x, nested_loops 1.36x, optional_scan 1.30x, print_lines 1.06x. Wall times: all within noise (best of 3).

### Open points

* cl has never compiled this output: expect a few new errors in the preview job (see msvc.yml: the log prints the first error of each failing program and a count per error code).
* A very long expression is now a deeper lambda nesting; cl limits (C1061 blocks nested too deeply, 128) could show up on huge generated expressions. If so, split the expression into temporaries in the emitter.

## MSVC lambda_assign

`ymm --emit-cpp` on `tests/strict/native/lambda_assign.ymm` crashed (std::bad_alloc) only under MSVC. Root cause: the emitter's scope stack was a `std::vector<std::map<...>>`. `varAssignExpr` holds a `VarInfo *` from `find()` and then emits the assigned value; a lambda value pushes a scope. When the vector grew, MSVC copied the maps (its `std::map` move constructor is not `noexcept`, libstdc++'s is and keeps the nodes), so the held pointer dangled: the emitted target was empty and later reads gave a huge size. Fix: `scopes` is a `std::deque`, whose push/pop never move the other elements.
## Rulings 4 (branch strict/rulings4, from `f5674c44`, 2026-12-18)

* **Ordered reflection.** `__var_names__` (set) and `__var_pairs__` (dict) are for lookup; their order is not promised. New `__ordered_var_names__` (a `list[str]`) and `__ordered_var_pairs__` (a dict, which keeps insertion order) give the public variables in declaration order, base classes first (`orderedFields()`); fields added later come after the declared ones. Class fields (`let X = ...` in the class body) follow the instance fields, per class along the MRO, sorted by name (the class keeps no declaration order for them). VM: `src/vm.cpp` (same block as `__var_pairs__`), name table in `src/reflection.cpp`; checker: `src/strict_expr.cpp` types `__ordered_var_names__` as `list[str]` (the pairs dict is untyped, like `__var_pairs__`). The native backend and the old transpiler do not support any `__var_*__` member (only `__mro__`, `__parents__`), so there is nothing to add there. Test `tests/reflect_ordered`.
* **Overflow wording.** One function builds the text for the VM, the native fixed-width runtime and `--int-overflow=raise`: `fwOverflowDetail` (`src/fixed.cpp`). Form: `A (n bits) op B (m bits) needs N bits, T holds W (signed: W-1+sign)` (unsigned types: `T holds W (unsigned)`). A value's bit count is the bits of its magnitude, 0 counts as 1 bit. `N` is exact, from 128-bit math (`y_u128`, the soft class on MSVC): the bits of the true result's magnitude plus one sign bit when the type is signed or the result is negative (so `2147483647 + 1` needs 33 bits for int32; the ruling's first example said 32, its second example said 65 for int, which follows this rule). `**` and `<<` past 126 bits print `needs more than 126 bits`. Fixed-width messages keep the type prefix (`uint8 overflow: ...`); plain int says `Integer overflow: ...`. Float operands and operators without a closed form (`%`, bit operators) keep the old `does not fit <range>` text. Constructor messages (`uint8(300) does not fit uint8 (0 to 255)`) are unchanged. Tests updated: `tests/fixed_width_*`, `tests/int_overflow`, `tests/strict/ok_fixed_width*`, nine `tests/strict/native` files.
* **`[obj] * n`** shares the instance (already implemented); `docs/strict-mode-log-s4.md` said "elements copied" and now says instances are shared. No other doc in this repo says copy.
## Escape analysis 1 (branch `strict/escape1`, from `f5674c44`, 2026-12-18)

Owner ruling 2026-12-18: start with the simple rule (item B2 of `docs/native-optimisation-hunt.md`; item 1 of "Native speed 3b memory" was left undone for want of function summaries).

### The rule (`Emitter::stackObjects`, `escBodyOk`, `escSelfSafe` in `src/transpiler/strict_emit.cpp`)

A local `let c := C(args)` (or `let c: C = C(args)`) of a function body is a stack object when ALL of these hold:

* `c` is declared once in the function (no other `let`, loop variable, catch binding or parameter of that name); no lambda, nested function, class or import in the function mentions it.
* Every mention of `c` is `c.field` (field of kind int, float, bool, string or object, read or written) or `c.m(...)` where `m` returns int, float, bool, string or nothing, is not a by-reference-returning method (`retFld`, `retElem`) and is "self-safe". Nothing else: not passed, returned, stored, aliased (`let q = c`), rebound (`c = ...`), compared with `is` / `===`, printed, `typeof`, `$c`, `@c`, `@c.f`, spread, put in a list / tuple / set / dict literal, tested for truthiness.
* A method is self-safe when every mention of `self` in its body is `self.field` or `self.m2(...)` with `m2` self-safe (calls in a cycle are assumed safe, the uses are checked once), with no `super()`, lambda, `@self...`, `$self...`, capture list or cache. The constructor is checked the same way, and no class-body field initialiser mentions `self`.
* The class has no parent and no `__` method except `__construct__` (so no `__destruct__`, `__copy__`, `__clone__`, `__display__`, operators), no static fields, is not an error class, not part of a multiple-inheritance family, the constructor called is public, and the file has no `__copy__` class, no imported strict module and no cycle collector (`gcOn`; the collector counts allocations, a stack object would change when it runs).

Generated code: `C_X so_v_c; so_v_c.rc = 1ull << 40; [so_v_c.ys_init_X();] C_X *v_c = &so_v_c; v_c->ctor(args);`. The variable is a raw pointer (`VarInfo::borrowed`, the existing handle-pure machinery), so field reads and method calls already work on it; `ys_init` runs only when there is no constructor, like the factory. The count starts at 2^40: a handle to `this` made inside a method (`ys::op<C_X>(this)`) goes up and down but never reaches 0, so the object is never deleted. The object dies with the C++ scope, which for a class with no destructor is not observable. `YS_NO_PROOFS=1` turns it off.

### What it does not do

* No method call may pass `c` anywhere, so `c.m(other)` is fine but `take(c)` and `c.add_to(list)` never are. Methods that hand back a list or object field by reference (`retFld`) keep the heap object.
* List and dict fields: `c.items.append(x)` in the function is not allowed (a field read of a list is not one of the allowed kinds); inside a self-safe method `self.items.append(x)` is allowed.
* Inheritance, `__display__` (so `println(c)`), `__destruct__`, `__copy__`, closures: always the heap.
* The `gcOn` and `mods` conditions are the blunt ones: a program with a cyclic destructor class or an import of a strict module gets no stack objects at all.

### Numbers (long bench set, 800M iterations, best of 3 on a shared machine)

| program | before | after | hand C++ |
|---|---|---|---|
| method_calls instructions:u | 14,005 M | 13,205 M | 11,205 M |
| method_calls wall | 1.112 s | 0.862 s | 0.751 s |
| native / hand | 1.37x time, 1.25x ins | 1.15x time, 1.18x ins | 1.00 |

Other long-set programs with a stack object: linked_list (the `Stack` in `main`): 535 M to 583 M instructions:u (+9%), wall time unchanged (0.17 to 0.18 s, noise): everything is inlined into `main` and GCC lays out the `sum` loops a little worse around a stack address; the C++ semantic cost is zero, the instruction count is code-generation luck. object_tree (one object): 1284 M to 1283 M, no change. The other programs have no local object.

method_calls qualifies (the counter never leaves `main`). What is left to the hand version is the checked `self.n += k` (the sum is not bounded, so the overflow check stays; B1 cannot prove it) and the loop range check.

### Tests

`tests/strict/native/escape1_eligible` (five stack objects: loop, constructor with arguments, per-iteration object, field of an object field, a second `main`-level object), `escape1_escapes` (passed, stored in a list, returned, aliased, `self` handed out, `__destruct__`, inheritance, `is None`, `println` / `typeof`, `$p`: all stay on the heap), `escape1_try_list_lambda` (exception and `catch` with a stack object, f-string, list field inside a self-safe method, a lambda in the function, a method returning a field list). All three equal the VM.

### Checks

`checks_for_change.sh` (native + strict tests): `tests/strict/run.sh` 223 pass; native suite pass (incl. the 3 new); `strict_native_all` rc 0 (3 cpp_error and 3 runtime_diff in programs whose C++ is byte-identical to the base build: eq9, ex018, l3, defaultret x2, string_methods_edit: pre-existing); fuzz (5 modes x 60, seed 4242) 300/300 pass (the first run failed only because I deleted its scratch folder mid-run; rerun clean); ASan/UBSan over `tests/strict/native`: clean 797.

### Left

* Method summaries over the whole call graph (B3) would let `take(c)` / `c.m(other)` stay on the stack when the callee provably does not store the parameter.
* Allow list / dict fields read in the function, inheritance (exact-class receiver), and cycle-collector files (needs the same allocation tick).
* Stack object for a field-less pure record could become plain locals (SROA already does it when everything inlines). `ymm --emit-cpp` and a grep for `C_X so_v_` shows which locals went to the stack.
## Long tail 5 (branch `strict/longtail5`, from `f5674c44`, 2026-12-18)

Strict examples: 2,463 strict rows, native 2,245 -> 2,259 (accepted but not native 218 -> 204). 14 rows moved; the checker moved none.

* **`list[list[Class]]`** (and any `G` list whose element is a list of objects): `kindOf` returns `K::G` when the element is `K::LO`. The inner lists are `ys::Lst<ys::op<C_X>>`, so the destroy order is the rule of "Native list order" at every level (outer front to back, each row front to back). `$g` goes through `ys::deep`, which now clones the objects with one shared `ys::Memo` per copy (`DMemo::om`), with the `__clone__` hook; `list * n` (`cellcopy`) copies the rows and shares the objects (`DMemo::objs = false`). Tests `nested_objlist`, `nested_objlist_copy`.
* **`tuple[T, ...]`** (T int, float, bool, str, or a tuple): `kindOf` is `K::RG` (the VM's tuple in a `ys::V`), so variables, parameters, results, fields and library results work (variadic parameters are untouched: they use the element type). Indexing and slicing reuse the bytes path (`ys::vm_index` / `vm_slice`), `for` runs over `list(t)` (a tuple never changes), `===`, `!==`, `+` and ordering are the VM's (`vm_streq`, `binop`, `vm_ord`; ordering compares the first element only), `feq(V, V)` for object equality. Tests `tuple_var`, `tuple_var_field`. Moved `ch06/c03_tuple_rebuild`, `ch13/c1`, `ch13/random_tour`.
* **Tuple methods** (`count`, `index`, `sum`, `min`, `sorted`, `take`, `to_list` ...): a `K::T` receiver goes through the VM's own method on a copy (`V::of(std::tuple)` new); set results from the library are read back (`read_back` for `OrdSet`). `dict.sorted_keys()` / `sorted_by_value()` are native (`ys::dsorted_keys`, stable sort then reverse, as the VM's `pairsOf`). Test `tuple_methods_dict_sorted`. Moved `a08_tuple_in`, `c04_tuple_methods`, `comprehensions`, `time_module`.
* **Checker fix** (`scanCtorFields`): a local of the constructor (`let g := gcd(a, b)`) was not declared when a later `let self.x := a // g` was typed, so the field got `<error>` (the checker accepts `<error>` silently, the native backend refused). The locals are now typed first. This showed a real type error the `<error>` had hidden in four strict book files (`__less__` / `__equals__` declared `-> int` returning a bool): `ch14/proj/{p1,stage2}`, `proj_old/{p1,stage2}` now say `-> bool`. Moved those 4. Test `ctor_local_infer`.
* **`dict[K, Class]`**: `ys::Dict<K, ys::op<C_X>>` (K int or str). Printing (`dfmt` of a handle), `$d` (`ys::dp` of a dict: one `Memo`, `__clone__` runs per object), `values()` (`list[Class]`), `get(k)` (`Class | None`, null handle), `d["k"].f = v` (a string-literal index of a dict is a simple object), the rest as for scalar dicts. Tests `dict_of_objects`, `dict_of_objects2`. Moved `ch09/ex36`, `ch10/clone2`, `ch10/display2`. Not done: a field of a dict type (pre-existing refusal), `d[k].f = v` with a variable key, `for k, @v in d` (`ch07/p7/k04`).
* **Item 4, `object()` parameters**: already done in "Rulings 3c" (`object()` is `ys::op<ys::Obj>`; a member of one needs `if o is C as v:`; `ovl1`, `ovl2` are dynamic by purpose). Nothing left there.
* **`class[T]`**: NOT done. `TK::ClassObj` already types a class name used as a value (`let p := Point`); a held value needs `ys::ClassId` (name, `isa` through `dynamic_cast`, a factory), `is kind`, a call through the factory (the checker types the call by T's constructor, a subclass with another constructor would have to raise at run time as the VM does), `D.__super__` printing. 3 rows (`ex07`, `ex115`, `sup2`).
* **Left, by count** (reasons in `MANIFEST.tsv`): references (`reference of this type`, `reference into this list`, `reference expression`: about 25 rows, each a different shape), `__advance__` iterators (3: a loop that calls the hook until `IteratorError`), `__to_int__` and friends (3), const list / dict of lists copy (3), imports of broken or missing modules (about 12, by nature), function values from built-ins (`abs`, `int`, `println`: 5).
* Found by `strict_native_all` after the first batch: `Random.Sample` was typed `list[T]` for every input, but the VM returns a str for a str, a tuple for a tuple and a set for a set (the native `list[str]` read of a str crashed in `vector::reserve`, `ch13/c1`). Signatures added in `src/strict_sigs.cpp`.
* Checks: tests/strict 223; native suite 789 + 8 new pass; strict examples `ALL 3870`, 0 verification failures (strict 2463, native 2259); strict_native_all: 2197 pass; the other differences are not from this branch (`ch03/eq9` fails to compile against the baseline header too: `[f] === [f]` on function values; `ch08/defaultret`, `A/string_methods_edit`, `ch11p3/ex018`, `ch01/p5/l3` timeout: files staged beside the manifest rows, not manifest rows); ASan/UBSan on the 8 new tests clean (the full native folder run had 3 link errors `ys::depth` undefined in the sanitizer build, unrelated names `h12_*`, `h13_*`).

## Long tail 6 (branch `strict/longtail6`, from `strict/longtail5`, 2026-12-18)

Strict examples: strict 2,463, native 2,259 -> 2,288 (accepted but not native 204 -> 175). 29 rows moved; the checker moved none (one signature fix, below).

* **Built-in functions as values** (`abs`, `println`, `int`, `float` passed or bound): a lambda that calls the VM's own function through `ys::call_func`, args and result by the checker's function type (scalars only). Test `builtin_values`. Rows `ch01/p5/r1`, `r3`, `ch08/builtinvalue`, `ch15/p4/b`, `d03`.
* **Import of a module file that does not parse** (not strict, syntax error): the checker keeps the file text (`strictBadModule`); the native program is one function that calls `ys::import_syntax_error`, which re-runs the VM's own lexer/parser pipeline (`vmParseModuleOrThrow`, shared with the checker) and throws its first error with the module file name. Only a top-level import in a program whose files hold nothing but imports, functions and classes before it (otherwise earlier output would differ). Test `import_syntax_error` (+ `bad_modules/`). 4 rows (only a name ending in `.ymm`: the VM answers ModuleNotFoundError to any other, `ch13/l7`). Not done: the other import rows are modules that parse but are not strict (the VM runs them untyped: by nature), `ModuleNotFoundError` with a machine path, cycles through non-strict files.
* **Hooks `__to_int__`, `__to_float__`, `__count__`** on `int(o)`, `float(o)`, `length(o)`; a hook that returns the wrong type calls the hook, then raises the VM's TypeError (`__to_int__ must return an int, not float`); a negative `__count__` raises the VM's ValueError. Tests `to_int_hook`, `to_int_hook_bad`. No row moved by itself (the three rows also use `__to_list__`, variadic `list(songs)`).
* **`__advance__` iterators**: `__traverse__` returning an iterator object: the VM calls `__advance__(0), (1) ...` until IteratorError into a list, then loops. Native does the same (`travIter`), in a single `for`, a `for a, b in x, y`, a comprehension and `list(obj)`; element int / float / bool. Tests `advance_iter`, `advance_iter_zip`, `advance_both`. 3 rows (`iter3`, `iter4`, `iter7`).
* **Operator methods** `__xor__ __nxor__ __nand__ __nor__` (and `__r_`), `__positive__`: the checker already resolved them; only the whitelist was missing. Tests `dunder_*`. 4 rows. A method named `__parents__` is a NameError when the class is defined: native raises it first (`reserved_parents`). 2 rows.
* **Dict methods** not written natively (`pop`, `update`, `merge`, `merge_with`, `has_key`, `sorted_*`, `get_default`, ...) on `dict[int | str, scalar]`: the VM's own method on a copy, read back when it mutates (`ys::mcall`; new `V::newdict`, `vof(OrdMap)`). `dict === dict` through the VM's `vm_streq`. A dict of scalars as a field (read, `self.d[k] = v`), `group_by` result `dict[int, list[int]]` (`read_back` of a dict of list cells). Checker signature fix: `get_default` and `merge_with` change the dict in the VM and are now marked `!`. Tests `dict_vm_*`, `dict_field`. 7 rows.
* **Temporary list read once** (printed or looped over): `enumerate`, `unique`, `sort` of strings, `d.keys().sort()` and `Os.ListNames(x).sort()` edit a local copy (no element sharing can be seen). The loop body must not call anything but printing. Tests `enumerate_once`, `chars_unique_once`, `enumerate_zip_once`. 5 rows.
* **Default return** `-> int(5)` (a literal of the result kind) is what a function returns when it falls off the end (`default_return`). String method chains `t.trim().title()` edit `t` at any chain length (`string_chain_edit`); a string method with a non-string result on a field (`split`) is allowed. `ys::deq` of function values compares identity (`[f] === [f]`, `fn_list_eq`). Two methods of one class with the same name and signature are refused instead of a C++ error (`ch11p3/ex018`).
* **Pre-existing differences**: `eq9`, `defaultret`, `string_methods_edit`, `ex018` fixed as above. `ch01/p5/l3` (100,003 `println(1)` lines) is not a bug in the emitted code: each print statement holds a 1 KiB buffer local and gcc's time is quadratic in them (5,000 statements 1 s, 30,000 32 s, 100,000 over 5 minutes, at -O0 as well); a shared buffer per function is unsafe (a print inside the arguments of another) and was not done. The three sanitizer link errors (`ys::depth` undefined in `h12_*`, `h13_*`) did not reproduce: the 51 tests link and run clean with a freshly built `libylang_core.so`; the earlier run linked against a stale library.
* **Left**: `class[T]` values (3 rows): needs a new value kind (`ys::ClassId`: name, `isa`, factory typed by T's constructor, `__super__` printing) across variables, parameters, fields, `is`, calls and printing; not started. References (~25 rows, each its own shape: generation counters, element references, `for @v`). `reserve()` (3 rows): the VM decides by `std::vector::capacity()` and warns; native vectors have other capacities. Dict `d[k].f = v` with a variable key, `for k, @v in d` over a dict of objects, `delete self.d[k]`. `__to_list__` and the other conversion hooks, `__equal__` in `switch`, `__missing__`, `__and_equals__`. Imports of non-strict modules (by nature).
* Checks: see report.md D126.

## Long tail 7 (branch `strict/longtail7`, from `feature-transpiler`, 2026-12-18)

Strict examples: strict 2,463, native 2,288 -> 2,306 (accepted but not native 175 -> 157). 18 rows moved. The full classification of the 175 rows is `docs/native-gap.md`: (a) fixable 153, (b) by nature 13, (c) checker bug 9. "100%" = every (a) and (c) row; 135 (a) and 9 (c) are open.

* **Done**: `&&=` `||=` `^^=` `<<=` `>>=` on objects go through `__bit_*__` (`__and_equals__` and kin are plain names, never called); `__missing__` / `__not_missing__` are plain names and an object is never `is in` a number list or string; `delete self.d[k]` on a dict field; `skip n` in a dict loop (the loop runs by index over the snapshot); `exit(x + 20)` (checked sum, ValueError beyond 64 bits); `@l[i]` of a `let const` list (const copy, write raises ConstError); `let r2 := @r` of an element reference of a list that keeps its size; `a > b`, `a <= b`, `a >= b` derived from `__less__` only, `a < b` from `__greater__` only (checker marks the resolution), `list.sort()` and `max` / `min` of objects by `__less__` (first of equals wins, stable sort; the hook must contain no calls); `__to_bool__` returning None / int / float / str counts by truth; `ok &= v`, `ok |= v` on bool; `-> int(-1)` default; `{,}` empty set literal; tuples of int / str as dict keys and set elements (`DH<std::tuple>`).
* **Tests** in `tests/strict/native`: `bit_assign_ops`, `bit_and_equals_name`, `delete_field_dict(2)`, `skip_dict_loop`, `missing_plain_name`, `exit_checked_sum`, `ref_const_list_elem(2)`, `ref_of_elem_ref(2)`, `derived_compare`, `less_sort_max`, `less_cmp2`, `greater_only_lt`, `to_bool_other_result`, `to_bool_none_throws`, `and_or_assign`, `prec_compound_bool`, `empty_set_literal`, `tuple_keys`.
* **Not done** (honest): `class[T]` (3 rows) and most references (generation counters, `for @v`, `for k, @v in d`) were not started; unions with lists (about 14 rows) need a shared-list alternative in the variant; `__display__` / `__inspect__` with a non-string result need the print site for the TypeError location; `__to_list__` family hooks; `__equal__` in `switch` (the VM matches without `__equal__`, shape unknown). (c) rows need checker refusals (then the rows leave the strict set): NameError cases, protected constructor, redefined class `y03c`, overrides with another result type.
* Lead's note: `tests/transpile/driver_paths.sh` used `__to_int__` as its refused construct; none of the constructs made native here is used by a refusal-text check (grep of `refuses it`).

## Long tail 8C (branch `strict/lt8c`, from `feature-transpiler`, 2026-12-18)

The (c) bucket of `docs/native-gap.md`: strict rows the checker accepted although the VM raises. Strict examples 2,463 -> 2,452 (11 rows left the strict set, now `dynamic-by-purpose`); native 2,306 -> 2,301.

* **Checker fixes** (all in `src/strict_types.cpp` / `src/strict_calls.cpp`): (1) a function or class used (or inherited) at the top level before its `define` is S0018 unknown-name (the VM runs the top level in order: NameError). This also caught five rows that were not in the (c) table because their native flag was `yes`: `ch02/order`, `ch04/scope_order_bad`, `ch12/y07`, `ch14/lints2`, `ch01/p6/c2`. (2) A nested function no longer leaks into the global scope of the checker (`checkFunc` handed its own name back with the global scope), so a call from another function is S0018. (3) A class defined twice is S0034: the old test looked at `decl`, which is only set later. (4) A protected/private constructor called from outside is S0021 `cannot create 'C': its constructor is protected` (the VM's AccessError).
* **Rows**: `ch02/global_fnval`, `ch02/nested_scope`, `ch08/nested_scope`, `ch09/ex47`, `ch12/y03c`, `ch09/ex109` done. `ch09/ex39`, `ex55`, `ex92` are not checker bugs: the VM runs them correctly. ex39 / ex55 override a method with another result type (the checker has no override rule; a covariance rule would be new strict policy, left for the owner); ex92 is `-> class`, which the checker takes, only the native emitter prints it as `<error>`. They go back to (a). VM question for the owner: `Who.me()` (an instance method called on the class) prints `None`.
* **Tests**: `tests/strict/bad_nested_scope`, `bad_use_before_define`, `bad_class_twice`, `bad_protected_ctor`.
* Checks: see report.md D132.
* The tests `refused/h15_protected_ctor`, `refused/h15_function_value_before_def`, `refused/h15_inherits_forward` and `native/nameerr_later` tested native behaviour of programs the checker now refuses; removed (covered by `bad_protected_ctor`, `bad_use_before_define`).
## Long tail 8A (branch `strict/lt8a`, from `feature-transpiler`, 2026-12-18)

Scope: `class[T]` values and references. 8 rows moved: `ch09/ex07`, `ch09/ex115`, `ch10/sup2` (class[T]); `ch07/p7/k04`, `ch05/p5/b44`, `ch05/p4/d08`, `ch08/refdict`, `ch15/p5/rich2` (references).

* **`class[T]`**: new kind `K::CL` (`ys::Cls`, a pointer to the `ys::ClassId` emitted next to each class: name and an `isa` through `dynamic_cast`). Variables, parameters, fields, `===` / `!==` (identity), `x is kind` (class or ancestor), `Dog is Dog` (identity, probed: `Dog is Animal` is false), `__class_name__`, printing `<class 'N'>`, `X.__super__` / `obj.__super__` (first parent; an instance whose class has derived classes is refused). `kind(args)` is one branch per class that is T or inherits it, each with the constructor it runs; a subclass whose constructor cannot take the argument types raises the VM's `Type mismatch for 'p': expected string(), got int()`. Not done: lists / dicts of classes, bare `class`, overloaded constructors, subclasses with another arity.
* **References**: `for k, @v in d` over a dict of objects (key snapshot only, so a replaced object is destroyed at once); `[@l[0]]` in a list literal is a value copy; `f(l[i])` / `f(@l[i])` to an `@s: str` parameter of a `list[str]`; `f(@d[k])` of a local dict of int / float (missing key: KeyError as the VM); element references stay native when the function uses the list in `is in`, `sorted/min/max/sum/typeof`, or has a lambda without a capture list.
* **Not done** (each a different deep shape): `c16`, `b43`, `b31` (loop bodies that change or reassign the list/dict being iterated by reference: need the VM's detached-core semantics), `m02` (bigint reference loop), `a31` (function returning a reference, dead at the caller), `a29`, `c17`, `c18`, `c19`, `k07`, `b13`, `q07`, `a46`, `c02`, `c26` (references that die / rebind / into nested lists, fields or objects, locked-type TypeError), `top_level_ref_index` (global element reference), `p5/b43`, `copy1`, `copy2`, `references_and_copies`.
* Tests: `class_value_call`, `class_value_var`, `class_value_is`, `class_super_print`, `ref_loop_dict_obj(2)`, `ref_in_list_literal`, `ref_arg_str_elem(2)`, `ref_arg_dict_entry(2)`, `ref_elem_pure_uses(2)`.
## Long tail 8B (branch `strict/lt8b`, from `feature-transpiler`, 2026-12-18)

Strict examples: native 2,306 -> 2,327 (21 rows, `docs/native-gap.md` marks them `done (8B)`); the checker moved none.

* **Unions with flat list members** (`int | list[int]`, `list[int] | None`, `list[list[int] | int]`, `dict[str, int | list[int]]`): a list alternative of the `std::variant` is a shared cell `ys::Cp<std::vector<T>>`. A let, parameter or result copies the container (a new cell), a list literal / `append` shares the variable's own cell (the variable is then boxed: `computeBoxed` already marks list elements; a variadic parameter of a union type marks its arguments). Narrowing (`if x is list`) reads `(*std::get<Cp<..>>(x))`; `===` compares lists by value (`ueq_val`), printing and truthiness through `vof`; `$` goes through `deep(variant)`. Variadic (`*args: int | list[int]`) and keyword (`**kw: str | int`) parameters of a union type. Tests `union_list`, `union_list_variadic`. Rows `ch02/gc2`, `ch05/ex/nested_alias`, `ch07/foreach_pairs`, `ch08/overload`, `ch15/p4/d/d01`, `ch08/starlist`, `ch08/both`, `ch08/logging`, `ch08/starkwargs`.
* **`__display__` / `__to_string__` / `__inspect__` with a non-string result**: the hook runs, then the VM's TypeError (`__display__() must return a string, got int`) is raised at the print site (`ys::disp_at`, set by every print of an object when some class has such a hook). Test `display_nonstring`. `ch10/disp4`, `ch10/insp2`.
* **BigInt into a union with a float member** becomes the float (`to_un_num`); `int | bigint` is held as a bigint (`isIntBig`, also as list element / dict value). Tests `union_big_float`, `union_int_bigint`. `ch07/r02`, `ch07/switch_strings`, `ch08/fibcached`.
* **`cached`** with `list[int|float|bool]` and scalar-union parameters (key hashed through `khash`, a list key is a copy) and union results. Test `cached_list_union`. `ch08/cachelist`, `ch08/cachetypes`.
* **`switch` on an object** (deep `===`; refused while any class defines `__identical__`, the VM calls it there); `__equal__` is a plain method name. Test `switch_object`. `ch07/p7/g10`.
* **`list()` / `set()` / `tuple()` / `dict()` of an object** call the class's `__to_*__` hook when its declared result is the call's type. Test `to_collection_hooks`. No row alone (`ch10/conv1` also has `[self.d, self.d + 1]`, an int expression that can overflow in a list literal).
* **`__copy__`**: `@x` (let, argument) and an argument bound to an `@` parameter run no copy hook (probed); an `@` parameter bound to a `__ref__` class runs the ref hook (`refArgs` looks at the callee's parameter). `c++` as a value on a class with `__clone__` is refused (the VM copies without the hook; native ran it). Tests `copy_hook_ref_args`, `copy_hook_ref_param`. `ch10/copy1`, `ch10/copy2`, `ch05/p12`.
* **Fields of type `int | float`** (`ys::Num`). Test `field_num_union`. `ch10/ops1`.
* **Left, with reasons**: `bigint | None` and unions with a bigint member plus others (`ch07/p7/g09`, `ch07/b02`, `ch07/switch_int_keys`: a P kind of `ys::Num`, a 7-member union; the store wording per place depends on the written order of the members, which the checker's fixed order loses); unions with `list[str]`, tuples or dicts (`ch15/p7/d/c04`, `ch08/spreaddict`); `ch05/p4/b13` (reference argument); imports of variables (`ch13/j3`, `k4`, `star_collision`, `import_star_file`: the importer needs its own global copied at import time, next to the `__ymod` renaming); enums with float values / mixed kinds (`ch10/enum2`); `ch10/copy5` (a `__copy__` returning None binds None); `ch10/inc4` (`c++` as a value with both hooks); `ch10/conv1` (list literal overflow); `__destruct__` shapes, constructors without `super().__construct__`, static fields: not started.

## Long tail 8E (branch `strict/lt8e`, from `feature-transpiler`, 2026-12-18)

Strict examples: native 2,331 -> 2,350 (19 rows, `docs/native-gap.md` marks them `done (8E)`); the checker moved none. `scripts/strict_manifest_native.py`: problems 0.

* **Imported variables** (`ch13/j3`, `k4`, `star_collision`, `import_star_file`): the VM binds an imported variable to a copy taken at import time. Native renames the module's own variable (`name__ymod<id>`, `renameModuleVar` with `allowImport`) and puts `let name : T = name__ymod<id>` right after the top-level import in the file (scalar `int` / `float` / `bool` / `str` only, the module imported once in the whole program, the name not declared by the file). A named or star import; module functions keep using their own. Everything else (a list variable, an import inside a scope, two imports of the module) is still refused. Tests `import_var_copy`, `import_var_named` (+ `mod_8e_vars`).
* **A name imported from a library and defined by the file** (`ch13/lockedname`, `n6`): the VM raises the type-lock RuntimeError when the definition runs. When only imports, functions and classes come before it, the program is that error (a `y_top` that raises, like the circular import). Test `locked_name`; `tests/strict/refused/h15_redefine_imported_name` removed.
* **List literal with an int expression that can outgrow 64 bits** (`ch10/conv1`): in a typed `let` / `return` the literal is built as `ys::I` and `ys::comp_li` raises the VM's TypeError naming the element types (as the comprehension already did). Anywhere else (untyped `:=` let, call argument) it stays refused. Test `list_literal_overflow`.
* **A list / list-of-strings local declared again in its own scope** (`ch12/t14`: a parameter `a: list[str]` and `let a : int`): the new name gets a fresh C++ name; the old one must not hold objects. Test `redeclare_list`.
* **`is in` / `is not in`** with only `__lacks__` (`is in` is `!__lacks__`), with neither hook (false / true) and with a non-bool answer of the hook (truth value) (`ch10/cont2`). Test `contains_lacks_only`.
* **`xor` / `nand` / `nor` / `nxor`** kept no class for an object operand (part of `ch10/logic6`, which still stops at `v and 1`).
* **A string key of a dict loop that a list element may share** (`ch06/k01b_comp_dict_dup`): the loop variable is a cell (`ys::mkc<std::string>`), as in the string loop. Test `dict_loop_boxed_key`.
* **Sets**: chained `s.add(1).add(2).remove(3)` (every one returns the set; run as statements, innermost first, each with its own position for the KeyError), `min()` / `max()` / `sum()` of a `set[int]` / `set[str]` through the VM's own method (`A/tuples_and_sets`). Tests `set_method_chain`, `set_min_max_sum`.
* **Tuple members in unions of scalars** (`ch15/p7/d/c04`): the alternative is the `std::tuple` itself (immutable: no cell); printing, truth value, equality (`ueq_val`), `$`, `as t` and `is tuple` work. A union compared with a tuple (`u === (1, 2)`) is still refused. Test `union_tuple`.
* **Enums**: `Cls.__mro__` / `__parents__` of an enum class; private / protected members are left out of every query (the VM hides them, the checker refuses an access), unless another enum inherits the class (`ch10/enum7`, `enum8`). Tests `enum_mro`, `enum_hidden_members`; `tests/strict/refused/h15_enum_private` removed.
* **`__traverse__` returning `str.split(..)`** counts as a fresh list (`ch10/iter2`). Test `traverse_split`.
* **`and` / `or` with a list operand and an int operand** (`items and items[0]`, `ch03/log4`): the union takes a copy of the list, as a let does. Test `and_or_list_operand`.
* **`swap(@a, @b)` of a name bound once by `let const`**: ConstError `cannot swap constants` (`ch05/p4/g07`). Test `swap_const`.
* **A loop over a string whose body only appends to it or assigns it** (`ch07/p7/m12`): the loop keeps the string it started on (the loop already copied it; the refusal covered in-place methods too, which are still refused). Test `string_loop_body_appends`.
* **`delete l[i]` of a list of objects** (`ch01/p7/b71`): the element is erased and its destructor runs at once. Test `delete_list_object`.
* **Left, with reasons**:
  * `bigint | None` and unions with a bigint member (`ch07/p7/g09`, `ch07/b02`, `ch07/switch_int_keys`): investigated. The written order is not carried by the checker's union type (`TypeSpec` keeps text only for a declared `spec`, and a parameter / result type goes through the fixed order), and the native kinds have no bigint alternative: `std::optional<ys::I>` and a 7-member variant with an owning `ys::IOwn` alternative need their own copy / drop / compare / print paths (the unions of 8B hold only flat values). Not done: it is a new kind, not a shape.
  * `ch08/spreaddict` (`list[int | dict[str, int]]`): a dict alternative is a shared, mutable cell like the list alternative, but its sharing rules (kwargs dict put in a list literal) are not probed.
  * `ch10/enum2` (float or mixed member values): the enum kind is one of int / str (`gEnumKind`); a mixed enum needs a variant per member and every enum method typed over it.
  * `ch10/copy5` (`__copy__` returning None binds None to a class-typed variable), `ch10/inc4`.
  * `__destruct__` shapes (`ch10/dtor7` self put in a list, `dtor8` and `ch01/p7/b64` derived classes): the destroy-order model (`DReg`, `release_kids`) is per final class; a base class with a derived class needs the whole order rethought.
  * Constructors without `super().__construct__` (`ch09/ex78`, `ch12/k17`): the base fields would be missing in the VM (an AttributeError at use), present in the C++ struct. Static fields of list type (`ch09/ex11`, `ex86`): the slot is read by value; a list static needs a shared slot and the per-class copy-on-write of the VM.
  * `ch09/ex76` (an override with another default): the default must come from the run-time class (a virtual per method and parameter).
  * `ch09/ex81` (a field of type None), `ch10/text3` / `inh1` (unions of objects), `ch10/logic6` (`v and 1`: object | int), `ch06/e10_key_types`, `ch04/const_listcopy`, `ch05/ex/const_copy_inner`, `ch05/p6/b17` (the VM marks the inner values of a const list const at run time), `A/float_formatting` (`float.clamp` with an int bound gives the int: a union result), namespace imports (`ch13/import_file`, `j1`, `j6`, `scope_snapshot`).
## Long tail 8D (branch `strict/lt8d`, from `feature-transpiler`, 2026-12-18)

Scope: the reference rows 8A left open, and the `class[T]` limits. 13 rows moved: `ch05/p4/c16`, `ch05/p5/a31`, `ch05/p5/b43`, `ch05/p6/c18`, `ch05/p6/c19`, `ch05/p6/c26`, `ch05/p6/k07`, `ch05/p7/b31`, `ch07/p7/m02`, `ch10/copy1`, `ch10/copy2`, `ch15/bugs/top_level_ref_index`, `A/references_and_copies`.

* **Loops that change what they iterate**: `for @v in l` whose body reads `v` in an operator (`if v === 3: l.sort()`) now keeps the `ERef` of the generation counter (a read is `ERef::val()`, a dead one raises ReferenceError; c16). A body that reassigns the list (`l = [9]`, nothing else touching `l` but println / print / length) runs over `*cur`: the first reassignment moves the old core into a `holds` vector, `cur` follows it, so the references stay valid and the loop finishes on the old core as the VM does (b43). A dict loop `for k, @v in d` may `delete d[k]` at the top level of its body: a `GoneFlag` is bumped after the delete and a guard in front of the round's first statement (which must be `v op= x` / `v = x`) raises ReferenceError, because the VM kills every reference of the loop at the first delete (b31). `for @x in list[bigint]`: x is a copy, `ys::BigWB` writes it back to the slot when the round ends (m02).
* **References that die or differ**: `return @p[i]` of a by-value list parameter evaluates the index (IndexError first) and raises ReferenceError at the return (`dead_ref_at`); the call site of the VM reports the same text (a31). `let r: bigint = @x` of an int variable is r = x with the locked-type TypeError on a bigint store (c26). `q = @l[3]` again for `let q = @l[3]` does nothing (VarInfo::elemKey; k07). `@l[i]` of a list of objects is a C++ reference to the slot (an assignment replaces the element and destroys the old object there; c18). `@l[i].f` holds the object the element had (c19, the object outlives the replaced element). `let e = @xs[i]` at the top level of a global list no code resizes is a pointer bound when the line runs (top_level_ref_index).
* **`__copy__` and `@`**: `let d = @a` and `f(@a)` of a variable to a by-value parameter bind `a` itself (no copy, no hook); `$` parameters of `list[str]` / lists of lists copy the cells at the top of the callee (`ys::deep`), `@l[i]` next to a `let w = @l` alias is allowed when the call's own arguments do not mention l or w (copy1, copy2, references_and_copies).
* **`class[T]`**: `list[class[T]]` (cells of `ys::Cls`, printing `[<class 'A'>, ...]`), `dict[K, class[T]]`, a bare `class` as parameter / result / variable type (the checker answered Invalid for it as a parameter or result type: `resolveSpec` now returns `class`; `ys::Cls` for the native kind), and a class value call to a subclass whose constructor has another arity (TooManyArgumentsError / MissingArgumentError texts of the VM, after the arguments are evaluated).
* **Left, with reasons**: `a29` (reference into an inner list, dead when the inner list is replaced: needs a generation counter on nested cells), `a46` / `c02` (`r = @y` / `r = @b.f` turns a plain variable into a reference that dies with another scope: a plain C++ variable cannot rebind), `c17` (needs `pop` on a list of objects plus a dead object reference), `b13` / `q07` (reference to a dict entry that is a list: `DRef` holds scalars; the cell would need a kill flag like b31's), `ex92` (`obj` as a class value needs the runtime class of `self`), classes with overloaded constructors in a class value call (the VM picks by run-time types; the emitter has no overload chooser), variadic constructors of such subclasses, constructors with defaults called with fewer arguments.
* Tests: `ref_loop_eref_read`, `ref_rebind_same_elem`, `ref_bigint_over_int`, `ref_loop_bigint`, `ref_return_dead_param`, `ref_return_plain_elem_dead` (was refused), `ref_loop_dict_delete`, `ref_loop_rebind`, `ref_global_elem`, `copy_hook_ref_binding`, `dollar_param_list_cells`, `ref_field_of_element`, `ref_slot_of_objects`, `class_value_list`, `class_value_dict`, `class_value_bare`, `class_value_arity`.

## Long tail 8F (branch `strict/lt8f`, from `feature-transpiler`, 2026-12-18)

Scope: the reference and class-value rows 8D left open. 7 rows moved: `ch05/p6/a29`, `ch05/p6/a46`, `ch05/p6/c02`, `ch05/p6/c17`, `ch05/p7/b13`, `ch05/q07`, `ch09/ex92`; plus overloaded, variadic and default-taking constructors in a class value call.

* **`r = @y` / `r = @b.f` (a46, c02)**: a plain scalar local that is the target of such a statement (`vrefInfo`, per function; refused with a lambda or nested function, or when r is also used as `@r`, `r += x`, `r++`, a loop variable, a multi-assignment target or a parameter) is a `ys::VRef<T>`: its own value until bound, then a pointer. A bound `r = @y` keeps y's `ys::AliveG` token (emitted after y's declaration, cleared at the end of y's C++ scope), so a read or write after y's block raises ReferenceError. A bound `r = @b.f` holds the object (`op<Obj>`), which then outlives its variable and is destroyed when r goes (the VM prints `d 1` after the `1`). Alias lets (`let q = @x`) keep the older rule (`k09` stays native).
* **c17**: a list of objects gets a generation counter too (`listBumps` for `K::LO`, only when a statement really kills references: `pop`, `insert`, `sort` ...). `let r = @l[i]` is then an `ERef` of op handles, read by `println` / `print` / `typeof` (`instance`). New: `pop(i)` on a list of objects (`ys::list_pop_at_o`; a bad index takes the VM's text from a list of as many ints).
* **b13, q07**: `let r = @d["k"]` of a dict whose values are lists is a `DRef` whose `ref()` gives the list in place (`cell_ref` strips the shared cell), so `r.append(3)` shows in the dict; it dies on a `delete` of any key (generation) as scalar entries do. A replaced value (`d["a"] = [5, 6]`) shows through r (probed).
* **a29**: `let r = @l[i][j]` of a local list of lists built from list literals is an `ys::NRef`: it keeps the row cell and the outer vector; it is dead when the slot `l[i]` holds another cell (pointer identity of the shared cell, so an address reused later cannot revive it). `l` may only be used as `l[i][j]` (read, store, reference), `l[i] = <list>`, `l.append(<list literal>)`, println / print / length; any other use is refused (an in-place method on a row or `l` kills the reference differently in the VM).
* **ex92**: `obj` in a method is `this->ys_clsid()` (a new virtual of `ys::Obj`, overridden by every emitted class, defined next to the `ys_cid_*` objects); `typeof` of a class value is `class`; an instance method whose whole body is `return self`, called on the class (`Who.me()`), gives None (the VM's self is None there).
* **Class value calls**: `classCall` picks among overloaded constructors of the run-time class with `fitOf` (arity with defaults and variadic tail, every argument of the parameter's own plain type or class); exactly one fitting overload is called through `newObject`, a call that only the VM's scoring could decide is still refused. A subclass constructor with defaults called with fewer arguments, and a trailing `*xs` taking the rest, bind through `newObject` (the VM's `Type mismatch for 'xs'` text for a wrong type is matched).
* **Left, with reasons**: `ch05/p6/c12` (a dict literal sharing a plain local list: native locals are not cells), `ch05/p4/e02` (a string method on a dict value edits the stored string; native dict values are copies), `ch05/ex/deep_tuple`, `ch05/p11` (a list put in a tuple that the function also changes), the `const_copy_inner` / `const_listcopy` / `b17` rows (the VM marks inner values const), `ch09/ex132`, `ch09/ex114`, `ch10/insp1` (objects inside tuples, `index` / `count` on objects). A reference into an inner list whose row is also resized, a rebinding `r = @y` where r is read through `@r` or a lambda, and a dict-entry reference to a list of strings stay refused.
* Tests: `ref_rebind_scalar`, `ref_dead_object_elem`, `list_obj_pop_index`, `ref_dict_entry_list`, `ref_dict_entry_list_unused`, `ref_nested_cell`, `class_value_obj_self`, `class_value_overloads`, `swap_const_raises`.

## Long tail 8G (branch `strict/lt8g`, from `feature-transpiler`, 2026-12-18)

Rows moved (`done (8G)`): `ch09/ex81`, `ch10/copy5`, `ch10/inc4`, `ch09/ex76`, `ch09/ex78`, `ch12/k17`, `ch09/ex11`, `ch09/ex86`, `ch11p3/ex018`, `ch09/ex45`, `ch09/ex33`.

* **Field of type None** (`ex81`): `std::nullptr_t` member; reading it, `self.f is None` and `return self.f` in a None function are static (the read still runs for its guard). Test `field_none`.
* **`__copy__` returning None** (`copy5`): the hook runs, the binding is None. A variable of such a class is guarded like a nullable one (`mayBeNull`); the class may only be bound by a `let` / `=` to a variable (other binding sites refuse). Test `copy_hook_none`.
* **`c++` as a value on a class with `__clone__`** (`inc4`): the VM copies the old value field by field without the hook; `ys_plain_<C>` does the same. Test `inc_value_clone_nested`.
* **Override with another default** (`ex76`): a default another override changes (literals only, scalar parameter) is a virtual `ys_dflt_<method>_<i>()` per class; a call that omits the argument reads it through the receiver (`super().m()` through its class). Receivers that are not a plain name / `this` / super refuse. Test `override_default`.
* **Constructor that skips `super().__construct__`** (`ex78`, `k17`): every field of the ancestors gets a `h_<f>` presence flag (only in classes above such a class); the factory of the class (and its descendants) clears them, a store sets one, a read checks it (`ys_ck_<f>`: AttributeError `Instance of 'D' has no attribute 'f'`, the VM's text). References / traversal of such a field refuse. All constructors of the class must agree. Test `ctor_no_super`.
* **Flat list static fields** (`ex11`, `ex86`): `sget_` returns the slot by reference, a subclass without its own slot shares the parent's; assigning a list static refuses. Test `static_list_field`.
* **A method defined twice with the same parameters** (`ex018`): the VM's NameError at class definition; the program is that error when only imports / functions / classes come before (like the locked-name case). Test `method_defined_twice`.
* **A field a derived class declares again at the ancestor's scalar type** (`ex45`): one C++ member (the derived `let` is an assignment). Test `field_redeclared_family`.
* **`list[str]` fields assigned** (`ex33`). While probing: the VM stores the very list on `obj.f = other.f` / `= var` (both places see later changes), native copied (wrong for every list field kind). A list field assigned a variable / field / element now refuses (`tests/strict/refused/list_field_shared`). Test `field_assign_strlist`.
* **Left, with reasons**:
  * Destructor shapes (`dtor7`, `dtor8`, `ch01/p7/b64`): the destroy order (`DReg`, `release_kids`) is per final class; a base class with a derived class needs its own design (the order of the base destructor vs the derived fields, `self` stored in a list keeps the object alive past the scope).
  * `ch10/logic6`, `text3`, `inh1`: a union with an object alternative has no kind (`ys::Un` holds scalars).
  * `ch10/enum2`: float / mixed enum values: `gEnumKind` is int or str, every enum method would be typed over a variant.
  * `ch08/spreaddict`, `ch04/const_listcopy`, `ch05/ex/const_copy_inner`, `ch05/p6/b17`: the inner cells would need a run-time const flag checked by every mutation.
  * Bigint unions (`g09`, `b02`, `switch_int_keys`): same as 8E, a new kind (a bigint alternative and the written member order that the checker does not keep).
  * Namespace imports (`import_file`, `j1`, `j6`, `scope_snapshot`): not reached.
  * `ch10/clone1` (`is` on lists): list identity needs to know whether an assignment shares the container, see the list-field finding above.

## Long tail 8H (branch `strict/lt8h`, from `feature-transpiler`, 2026-12-18)

Rows moved (`done (8H)`): `ch05/p4/e02`, `ch05/p6/c12`, `ch04/conv_int_err`, `ch13/vc`, `ch13/vd`, `ch06/f08_vector_functional`, `ch10/clone1`, `ch05/ex/deep_tuple`, `ch05/p11`, `ch10/insp1`.

* **String method on a dict value** (`e02`): `d["k"].upper()` edits the stored string; `dat()` of a plain local dict variable is the string itself, so the method runs on it in place (a missing key raises the VM's KeyError first). A const, global, boxed or alias dict stays refused. Test `dict_str_inplace`.
* **Dict literal sharing a list variable** (`c12`): a list variable that is a value of a dict literal is boxed (`computeBoxed`) and the literal takes its cell (`handle`), so `{"a": x, "b": x}` holds x's own list. Test `dict_literal_shares_list`.
* **`int()` of a container** (`conv_int_err`): a list, tuple, dict or None goes to the VM's own `int` (TypeError "Cannot cast ... to int"). A set stays refused (`vOf` makes it a list: the text would differ). Test `int_cast_container_error`.
* **Lists of objects**: `xs.index(o)` and `xs.count(o)` (`ys::list_index_o` / `list_count_o`, the class's own structural equality `oeq`, -1 when absent) and `o is in xs`. `l is p.all` between two lists of objects (variables or fields) is address identity. Part of `ex132` (still refused further down, see Left).
* **Const vector** (`vc`): `let const v := vector(...)` is native when the function only reads it (no element store, no `expand` / `shrink` / `vector_reversal`, no `@v`, no `for @e in v`). In-place vector methods whose result is printed (`vd`): `println(a.shrink(1))` prints the receiver after the change (refused next to the receiver in the same println: the VM prints the one changed object; refused when the result is bound, the VM binds the receiver itself). Tests `vector_const_read`, `vector_inplace_printed`.
* **Vector methods with a function** (`f08`): `select`, `reject`, `map` (vector or list[str] result), `All_Of`, `Any_Of`, `None_Of`, `One_Of` run in the VM on the vector with the function value passed through `ys::vfn`. Test `vector_functional_methods`.
* **Deep copy order** (`clone1`): the VM copies the fields of an instance in the order of its `unordered_map<string, Value>`; for a class without a base the emitter now orders the `ys_deepen` statements by an `unordered_map` built from the field names in declaration order (the same library gives the same order; it only shows when `__clone__` has side effects). Test `clone_fields_order_is_list`.
* **Tuples of lists that share a changing list variable** (`deep_tuple`, `p11`): `let t = (a, 2)` where the function also changes `a` is native when `t` is only printed, `$`-copied, compared, indexed or bound to another name (`tlUsesOk`), `a` is never rebound and there is no lambda or nested function. The tuple keeps the VM's list object; every read of `t` first copies the variable into it (`ys::tl_sync`, in place, so a `let u = t` tuple that shares the list sees it too). Test `tuple_lists_shared_changing`.
* **Printed tuple / set literals of objects** (`insp1`): `println((a, b))` and `println({a, b})` of class instances build the text from `ys_lstr` (a set drops an element equal to an earlier one; refused when the class has `__equal__` / `__hash__`). Test `print_tuple_set_of_objects`.
* **Left, with reasons**: `ch09/ex114` (a tuple variable of objects: `std::tuple` destroys its members back to front on libc++, so a tuple that holds objects needs its own type, plus `$` copy through `Memo`, printing and `is` on its elements), `ch09/ex132` and `ch06/d02b_set_object_copy` (`set[Pt]` / `dict[Pt, str]`: a table keyed by objects needs `oeq` as the equality and a hash that the VM's field hash agrees with after a field changes; the kinds `K::SE` / `K::D` assume scalar or tuple keys in about 50 places), the `const_copy_inner` / `const_listcopy` / `b17` rows (8G's), and the open rows whose shapes need runtime-typed values (`int | list[int]` parameters, `object()` field reads, a spread argument `f(*xs)`, `__traverse__` in a multi-collection loop). `ch10/clone1` is native only for classes without a base (a derived class keeps declaration order).
* Tests: `dict_str_inplace`, `dict_literal_shares_list`, `int_cast_container_error`, `vector_const_read`, `vector_inplace_printed`, `vector_functional_methods`, `clone_fields_order_is_list`, `tuple_lists_shared_changing`, `print_tuple_set_of_objects`.

## Long tail 8I (branch `strict/lt8i`, from `feature-transpiler`, 2026-12-18)

Rows moved (`done (8I)`): `ch13/scope_snapshot`, `ch13/j6`, `ch15/p4/d/e16`, `ch10/dtor8`. (`ch10/clone1`, `ch13/vc`, `ch13/vd` and the hash order of `$obj` were done in parallel by 8H; the merge kept 8H's code and rows.)

### What the VM does when a list is stored (probed, docs for the audit below)

* `let x : list[T] = y`, `x = y` (a plain variable), `let m = o.f`, `let x = ll[i]`, `let x = d[k]`, `b.items = $l`: a **copy** of the outer list (the elements of a list of lists / strings / objects stay shared).
* `o.f = x` (a field assigned with `=`): the **very list** is stored, for `x` a local, a global, a static, another object's field, an element of a list of lists, the result of a call that returns a field / global / static / element (`return self.items`), and for a conditional that picks one of those. Later changes show on both sides. This holds for flat lists, lists of lists, `list[str]`, `list[Class]`, `list[int8]` and for a union / optional field that holds a list.
* A function result: `return xs` of a parameter or a local gives a **copy**; `return self.f` / a global / a static / `ll[i]` gives the very list. A list literal element `[call()]` and `ll.append(call())` therefore share exactly when the call returns the second kind.
* A parameter is the caller's list (a callee's `xs.append` shows in the caller; `xs = [...]` rebinds the parameter only).
* `ll.append(l)`, `[l]`, `ll[i] = l`, `d[k] = l`, `(l, 1)`, `extend`, `+`: the elements are shared (the owner's ruling). `[t] * n` shares.
* The order in which `$obj` copies the fields is the iteration order of the VM's `std::unordered_map` (not the declared order): a `__clone__` that prints shows it.

### Native: what is checked now

* A list field (`list[int|float|bool]`, `list[Class]`, `list[int8]` ..., lists of lists / strings) or a union / optional field assigned with `=` takes the value only when it is **fresh**: a list literal, comprehension, `$x`, slice, `a + b`, `a * n`, a conditional of fresh values, a built-in call, a user function whose returns are all literals / comprehensions / `$` / a local or parameter (`ownedReturns`, `freshListReturns`), a method that no subclass overrides and that returns like that. Anything else refuses (`tests/strict/refused/list_field_shared*`, `union_field_shared`). Before 8I the check covered only a variable / field / element on flat lists: `b.ns = a.ns` (list[Node]), `b.items = a.give()`, `b.items = a.items if c else l` and a union field gave the wrong output natively (found by the audit, see the table in report.md).
* `[call()]` / `ll.append(call())` where the call may return a list held elsewhere refuses (`list_elem_call_shared`).
* No strict example row is blocked by these refusals (the manifest did not change when they were widened); a native shared list field (a `ys::Cp` field, every access through the cell, the local that flows in held as a cell too) would help no row, and touches every field read / write / copy / reflection site: not done.
* `$obj` copies the object fields in the VM's hash order (8H and 8I found it independently; the VM now copies in declaration order, base classes first, so native uses `allFields`). Test `clone_field_order`.
* Namespace import: `ns["name"]` with a literal key reads the module variable like `ns.name` (live, not a snapshot: probed), `ns.f` as a value is the module's function (`<function area>`). Test `ns_index`. Rows `scope_snapshot`, `j6`.
* `xs.sort()` on a list of scalar unions: the VM's own sort over a copy (its comparison order, its `TypeError` text), the cells are written back on success. Test `union_list_sort`. Row `e16`.
* Destructors in a single-inheritance family whose classes hold only scalars / strings (no object, list of objects or list of strings field): a derived class and a class with derived classes are matched. `DReg` is a base of the topmost class with a destructor only; `ddead` is one flag, the C++ destructors run derived first, so the most derived `__destruct__` runs once and its `super().__destruct__()` is a plain call. Test `dtor_family` (three levels, a class that inherits the destructor, `Base`-typed variables, lists, scope exit order, survivors at exit). Row `dtor8`.

### Audit: VM against native, collections that share (all probes in one table)

Every probe was run on the VM and on the native build (`#mode=strict`); "same" = identical output, "refused" = the native backend says no.

| probe | before 8I | now |
|---|---|---|
| `o.f = x.f`, `o.f = local`, `o.f = global`, `o.f = Cls.static` (list[int], list[str], list of lists) | refused (var / field / element only) | refused |
| `o.f = <call returning self.f>` (list[int]) | WRONG (copied) | refused |
| `o.f = c if k else l` | WRONG | refused |
| `o.ns = x.ns` / `= local` (`list[Node]`) | WRONG (IndexError natively) | refused |
| `o.xs = local` (`list[int8]`) | WRONG (not covered) | refused |
| `o.u = l` / `o.u = x.u` (union field with a list) | WRONG | refused |
| `[b.view()]`, `ll.append(b.view())` where view returns `self.xs` | WRONG | refused |
| `[id(a)]`, `ll.append(mk())`, `o.f = id(a)` (parameter / local returned: the VM copies) | same | same |
| `$l`, `l + m`, slices, literals, comprehensions into a list field | same | same |
| `ll.append(l)`, `[l]`, `ll[i] = l`, `[l]*n`, `extend`, `b = a` of lists of lists, loops over lists of lists | same | same |
| `let x = ll[i]`, `let x = d[k]`, `let m = a.items`, `d.pop(k)` | same | same |
| `let self.f = param` in a constructor (list[int], list[Node]) | same | same |
| a callee that appends to / rebinds a list, dict, set, list-of-lists parameter | same | same |
| `g = xs` of a global list / list of lists inside a function | same | same |
| strings: `[b.name()]`, `ls[0] += "z"`, `m.append(s)`, `for s in ss` | same | same / refused (strings in a list from a field or a call already refused) |
| objects: `b.n = a.n`, `ms.append(n)`, `[a, a]`, list copy, `$list` | same | same |
| dict / set fields, dict of lists, dict literal with a variable value, list of dicts / sets, tuple holding a dict / set / list | refused | refused |
| `$obj` of a class with two object fields and a `__clone__` that prints | WRONG (declared order) | same (hash order) |

### Left, with reasons

* Native shared list fields: no row needs them (above); the cost is every field site.
* `ch10/enum2` (a float member next to str ones: `gEnumKind` is int or str), `ch08/spreaddict` (`**dict` into named parameters and `**rest`: the keys are known only at run time, the errors are the VM's), `ch04/const_listcopy`, `ch05/ex/const_copy_inner`, `ch05/p6/b17` (the inner cells would carry a const flag that every mutation checks, and `isConst` reads it).
* `ch13/import_file`, `ch13/j1`: `geometry.keys()` is the VM's hash order of the module dictionary (`typeof(ns)` and `ns["x"]` work now, the key list does not).
* `ch10/ovl2` (member of an `object()` read without narrowing: needs a run-time field lookup by name and a type), `ch10/refl9` (`__super__` as a value and `D.__mro__` through several parents).
* `ch10/dtor7` (the destructor stores `self`: the object lives on), `ch01/p7/b64` (a destructor on an Error subclass: the object is the caught error, held as `ys::Error`).
* `ch10/logic6`, `text3`, `inh1`: a union with an object alternative (`ys::Un` holds scalars).

## Long tail 8J (branch `strict/lt8j`, from `feature-transpiler`, 2026-12-18)

Rows moved (`done (8J)`): `ch09/ex114`, `ch09/ex132`, `ch06/d02b_set_object_copy`, `ch05/p7/b58`, `ch14/proj/stage1`, `ch10/iter6`, `ch05/p4/b13`, `ch15/tour/t_args`.

* **Tuple of objects** (`ex114`): kind `K::TO`, C++ type `ys::OT<...>` (a `std::tuple` whose destructor resets the members front to back, so the order is the same on libc++). `$t` copies the objects front to back with one memo, `println(t)`, `length`, literal index, `is` between elements. The VM makes an element of a tuple const unless the tuple came from `$`, so an object element may only be read through (`t[0].n`, `t[0] is x`); a call on it, a store, a binding or a reference is refused (`computeTO`). Refused: parameter, result, field, global, list/dict element, unpack, `===`, `+`, loops. Test `tuple_objects`.
* **`set[Obj]` / `dict[Obj, V]`** (`ex132`, `d02b`): `ys::OKey<C>` is the element (equality `oeq`, hash = the VM's `ValueHash` of an instance, emitted per class as `ys_vhash`: class name, xor of (field name, field value) pair hashes). A set keeps a copy of each element (probed: `{b}` then `b.v = 5` leaves the set at 1; **replaced by Rulings 6: a set holds the objects themselves**); a dict keeps the first key object itself. Only classes with no base and no descendant, scalar fields made at the top of the one constructor, and none of `__destruct__`, `__clone__`, `__copy__`, `__equal__`, `__hash__` (`gHashCls`). Only these uses are native (`computeSO`): `let` from a literal, `length`, `is in`, a loop, an index read, `d[k] = v`, `println`; everything else (methods, `$`, aliasing, parameters, results, `delete`) is refused. Test `set_dict_objects`.
* **`let a, b = list_of_lists`** (`b58`): the names are the elements' own cells (boxed), the length is checked at run time with the VM's ValueError. Test `unpack_list_cells`.
* **f-string spec on an object** (`stage1`): the object's text goes through the VM's `__format__`; a literal text spec only (a type letter makes the VM name the class, refused). Test `fstring_object_spec`.
* **`for a, b in range(..), obj`** (`iter6`): an object whose `__traverse__` builds a fresh list is called once at loop start. Test `traverse_multi_loop`.
* **`@const x: int | list[int]`** (`b13`): a leaf callee gets a converted copy. Test `const_ref_union_param`.
* **`f(*xs)` with defaults / a variadic tail** (`t_args`): one call per length, the VM's MissingArgumentError / TooManyArgumentsError for lengths that do not fit. Test `spread_list_defaults`.
* **Left, with reasons**: `ch05/p7/b26` (a typed reference `@l[0]` into a `list[bigint | int]`: the element is a ys::Num, a `bigint` reference needs a live alias of it), `ch15/p7/d/c42` (`sum([sum(x) for x in l])`: the comprehension holds BigInts in an untyped list that only the VM can hold), `ch10/refl1` (`a.__function_names__` / `__variable_names__`: needs per-class reflection tables, with access levels and the instance's live fields, that no native class has).
## Long tail 8K (branch `strict/lt8k`, from `feature-transpiler`, 2026-12-18)

Rows moved (`done (8K)`): `ch13/import_file`, `ch13/j1`, `ch10/text3`, `ch10/inh1`, `ch10/logic6`, `ch10/dtor7`, `ch01/p7/b64`. Native 2,393 -> 2,400 of 2,452 (manifest refresh, problems 0).

### VM: the names of a module namespace are in definition order

`import "f.ymm"` gives a dictionary built from the module's `Env::vars`, an `std::unordered_map`: `keys()`, `values()`, `items()`, printing and iteration listed the names in the hash order of the standard library (libstdc++, libc++ and MSVC differ). A module's `VarMap` now keeps a `shared_ptr<vector<string>>` of the names in the order they were first bound (set only for the globals of an imported file, so function calls pay nothing); the namespace dictionary is built from `orderedNames()`. For `geometry.ymm` (`import Math`, `SIDES`, `counter`, `area`, `circle_area`, `Point`) the list is now `["Math", "SIDES", "counter", "area", "circle_area", "Point"]` on every platform; before, `area, Point, circle_area` came out of the hash. The VM test suite and the strict examples did not print any other namespace dictionary (checks below).

### Native

* `ns.keys()` of an imported file: the names are known at compile time when the module has only `let`, `define` and plain `import Lib` at the top level (the grammar allows nothing else); the list is emitted in definition order. `typeof(ns)` is `dictionary` (it was `class`, the library-module answer). Test `ns_keys`.
* Unions with object members (`ys::Un` now also carries `ys::op<C>` alternatives next to scalars; the member order is the checker's):
  * a list of such a union (`list[Sq | Ci]`) is a list of shared cells holding the variant; printing a union value or such a list (`fmt_ux(op)`, `lstr_ue`), the display hooks keep their print site;
  * `sort()` of that list: a stable sort whose comparison calls the left operand's own `__less__` (the right operand converted to the parameter class); only when every `__less__` of the union only reads (`readsOnly`: no assignment, no ++/--, nothing that can raise, calls only to like functions; for a method every method of that name in the program), because the order in which the VM's sort compares cannot then be seen (`inh1`);
  * `if u:` on a union with objects: per alternative, an object by its `__to_bool__` (else true), a scalar by its value; `a and b` / `a or b` / `a & b` / `a | b` that yield an operand of an object and a scalar (`logic6`);
  * `isClassUnion` also takes one class plus scalars (`F | int`); `===` / `!==` on such unions: same alternative and same object (identity) or the same scalar.
  * Tests `union_obj_list`, `union_obj_dtor` (reassignment, sharing in two lists, `None`, destroy order at scope exit).
* A destructor that stores `self` (`dtor7`): the object lives on and its destructor does not run again. `op_dec` now runs the destructor first (`Obj::ys_predtor`, overridden by the classes that have `__destruct__`) with the count parked high; if a handle made in there is still held when it returns the count is restored and the object is not deleted; the C++ destructor's own `ys_run_dtor` is then a no-op (`ddead`). Test `dtor_resurrect` (a list, a global, a union global, a function-local object).
* A destructor on a class that inherits `Error` (`b64`, also a derived error class): the family check no longer excludes an error root, and `throw E(...)` may build the object in the statement (it goes into the thrown error). The destructor runs when the last handle of the caught error goes, as in the VM (end of the catch body; after a rethrow, at the outer handler). Test `dtor_error_class`.

### Left, with reasons

* `ch10/refl9`: `self.__super__.hi()` calls a method of the first parent of the **run-time** class with `self` = None (probed: `self.v` in it is `AttributeError ... of None`). In `B`, which has a subclass `D` with another first parent, the target depends on the run-time class (`D().hi()` recurses in the VM), so a static target is wrong; a per-class dispatch chain with a result kind common to all targets was not built. A class nobody derives from would be static (not needed by any row).
* `ch10/ovl2`: `o.x` on an `object()` has no static type (the checker hands back an invalid type without a diagnostic; the VM looks the field up by name at run time and raises `Instance of 'W' has no attribute 's'` / `Cannot access private field`). The value would be an untyped run-time value flowing into `self.x * o.x`: needs boxed dynamic values through the whole expression typing. Not done.
* `ch10/enum2`, `ch08/spreaddict`, `ch04/const_listcopy`, `ch05/ex/const_copy_inner`, `ch05/p6/b17`: as in 8I.

## Rulings 5 (branch `strict/rulings5`, from `feature-transpiler`, 2026-12-19)

* **`__var_reverse_pairs__`**: when two fields hold the same value the LAST field name (declaration order, base classes first) is kept, like `{0: "x", 0: "y"}`. The VM dropped every later name before (`seenVal`); now the dict is filled in order and a later assignment replaces the name. The native backend has no `__var_*__` reflection. Test: `tests/instance_method_on_class.ymm`. Book: `{0 : "y", ...}` in 10.14.5 already shows the last name; no printed output of the book changes.
* **Instance method called on the class** (`Who.me()`): the VM raises `AttributeError: Instance method 'me' of class 'Who' called on the class (no instance)`. "Instance method" = a plain method whose body names `self` (the compiler sets `FunctionObject::usesSelf`; it is stored in bit 1 of the `returnsConst` byte of `.ymc`, and as `.usesSelf` in `.yb`; old files load with 0). A method that uses only `obj` (class-level call, `Who.name()`) runs as before. Checked in `OP_INVOKE` with a class receiver (a call through a method value, `h = Who.me`, is not checked). Overloaded methods are not checked. The strict checker refuses it as `S0039 instance-method-on-class` when every overload names `self` (`src/strict_calls.cpp`, `ymm explain instance-method-on-class`); test `tests/strict/bad_instance_method_on_class`. `tests/strict/native/class_value_obj_self` lost its `println(Who.me())` line (it printed None). Left for the native-backend owner: `strict_emit.cpp` still has the `return self` -> `nullptr` special case for `Who.me()`; the checker now refuses before it is reached, so it is dead code. Book: 9.5 (`docs/book/s9_5.html`, `println(Who.me())` printing `None`; BOOK.md ~33625) must change to show the error.
* **Library ABI stamp**: see `docs/library-abi.md`. `ylang_abi_stamp` (version and object sizes) is exported by every library; ymm checks it at `import`.
## Libraries 1 (branch `strict/libs1`, from `feature-transpiler`, 2026-12-19)

Owner decisions 2026-12-19: one `ylib.json` manifest for C++ and pure `.ymm` libraries, a GitHub index repo for submitting, strict native code calls C++ libraries through the VM value bridge first, language side first. This is step 1; the manual is `docs/libraries.md`.

* Checker (`src/strict_libs.cpp`, rows in `src/strict_sigs.cpp`): `import X` finds `liby-x.so` where the VM's loader does (`./`, `build/`, `~/.yenv/lib`, name as written then lower case) and reads `<Module>.json` (what the kit writes with `YMM_LIB_DESCRIBE`), `<module>.json`, `<module>.ylib.json`, or a `ylib.json` of that module, from the same folder. The `sig` rows go through the parser of the built-in tables; library classes are opaque class types named `Module.Class` (like `file`), a class with a `parent` passes where the parent is asked and has its methods, enums are `int`, a bare `list` / `dict` / `function` parameter is any list / dict / function. A `ylib.json` carries rows in a `signatures` array (an instance method without the `@`) plus `classes` / `enums` / `values` for what a row cannot say. Without the file: `S0027` with the folder and the file name it looked for.
* Syntax: `let b: KitTest.Buffer` (a type name may now be `Module.Class`; the VM compares the last part against the class name, and finds `Module.Enum` through the module namespace for the enum membership test).
* Native: a library class is a `K::RG` handle (`ys::V` holding the VM's instance); calls, constructors (`OP_CALL` on the class value), static functions, class and module constants, enum members and the enum functions (`names()`, `name()`, ...) go through `ys::call_mod` / `get_mod`, which now load an external library once into the interpreter's globals (before: a scratch environment on each call, re-running `YlangLoadModule`). Methods call the class's own native function (`call_method` on an instance). A function value passed to a `function` parameter is the existing `ys::vfn` callable the kit's `Caller` runs. `__destruct__` runs through the VM at the last reference, the survivors at program end (`run_exit_destructors` now ends with the VM's own `runExitDestructors`, always when a library is used). `list[Library.Class]` is the VM's list held as a `ys::V` (literal, index, `for`, `length`, argument, result). A `dict` argument may hold lists (`vof` of an `OrdMap` now converts the values with `vof`).
* Public headers: every header with a GCC builtin / `__attribute__` includes `msvc_compat.hpp` itself, now by its own directory (works whatever `-I` the library uses); `msvc_compat.hpp` includes `int128.hpp` the same way. `tests/strict/libs/run.sh` checks this and fails when a new header spells a builtin without the include.
* Real libraries (built from copies in /tmp, nothing in the repos touched): `y-lib-qrgen` (checker, VM and native identical on a strict program using classes, statics, enums, constants, lists of objects, callbacks-free); `y-lib-json` needs one line changed to build against the current headers (`std::unordered_map` for a dict became `ValueMap`, see the report), then runs identically for `version`, `is_valid`, `stringify`, `parse` (result `any`), `Pointer`, `to_binary` / `from_binary`, `diff`.

### Left, with reasons

* `any` results (`Json.parse`, `Apply`) have no strict type: shown or passed on is fine, a variable of that type is refused natively (`variable type <error>`). Needs either typed results in the libraries or a strict `any` / `json` type: owner decision.
* Properties of library objects (`q.version`, `q.size` of qrgen, `Pt.origin().x`) are not in the description; a library that wants strict users has to list them (request to the kit).
* Static functions defined with `method(...)` instead of `staticFn(...)` look like instance methods in the description.
* A library object as a class field, a closure capture, a dict value, `delete`, `$x`, `@x`; `@` reference parameters (the kit cannot declare them).

## Long tail 8L (branch `strict/lt8l`, from `feature-transpiler`, 2026-12-19)

Rows moved (`done (8L)`): `ch10/enum2`, `ch01/p6/x8`, `ch01/p5/j6`, `ch06/b28_edit`, `ch15/p7/d/c42`, `ch07/p7/g09`, `ch07/b02`, `ch07/switch_int_keys`, `ch08/counterdict`, `ch13/scope_c`, `ch06/k03_comp_flatten`, `ch06/e10_key_types`, `ch01/p7/b43`, `ch10/refl9`, `ch10/refl1`, `A/float_formatting`, `A/dictionaries`, `A/magic_methods_containers`, `A/ranges_and_vectors`, `A/state_machine`, `A/linked_list`, `A/files_and_os`. Left the strict set by owner ruling: `ch09/ex39`, `ch09/ex55`, `ch10/ovl2`, `ch04/const_listcopy`, `ch05/ex/const_copy_inner`, `ch05/p6/b17`. Open: `ch05/p7/b26`, `ch08/spreaddict`, `A/cached_functions_and_lambdas` (designs below).

### Checker (owner rulings 2026-12-19)

* `S0040 override-result`: an override must keep the result type of the method it overrides (no covariance: `-> int` over `-> None`, `-> float` over `-> int`, `-> int` over `-> int | float` are errors). Test `bad_override_result`. Ported tests that relied on it (`classes_inheritance_super`, `port_classesinh`) now declare `-> int | float` on the overrides; `lt2_override_float` (a native refusal) is gone.
* `S0041 unnarrowed-object`: a field read or method call on an `object()` that was not narrowed (`if o is C as v:`). Dunder reflection names stay allowed. Test `bad_unnarrowed_object`.
* A write into an inner value (list or string element) of a copy of a `let const` list / dict (`let m = c`, not `$c` and not `list(c)`) is `S0026 const-write` at compile time (the VM raises ConstError at run time). Test `bad_const_copy_inner`; the refused-native tests `h15_alias_of_const_list` is gone.

### VM

* `self.__super__` inside a method is lexical: the parent of the class that wrote the method (like `super()`), not of the object's run-time class. Elsewhere (`D().__super__`, `D.__super__`, `obj.__super__`) it is the parent of the object's class as before. Book outputs that change: none (tests/run.sh and the corpus are unchanged).
* A union type has one fixed member order (the checker's: int, float, bool, str, bigint, None, then collections) whatever the written order, so a store error lists the members the same way and an int is never taken by an earlier `float` member. Only unions of scalars, bigint, None and collections are reordered (a class, fixed-width kind or `any` member keeps the written order).

### Native

* Float and mixed enums: `items()` and `values()` on the class go through the VM list; members of such an enum stay refused.
* `list[None]` (a `map` whose function returns nothing) is the VM list held as a `ys::V`; `cond & exit(n)` / `& println(...)` (a `bool | None` result) and the truth of a None call; a list literal with `None` elements (`list[T | None]`, optional cells, read back from the VM).
* `sum([int expression that can overflow ...])` sums the BigInt list on the spot (`ys::sum_vi`); `reverse()` of a list of cells when printed or dropped; `x.flatten()` re-binds a local list of flat lists to the flat list (later uses may only print it).
* Unions with a `bigint` member: a `ys::Num` alternative (printing, `===` with the int of the same value, truthiness, read back from the VM); `switch` on a union of scalars (`===` per member). A small int goes to the `int` member when there is one, else to the `bigint` member.
* Dict keyed by a union of scalar kinds and tuples (`std::variant` key: equal only within one alternative, hashed with its index); the VM's own dict methods on a dict of scalar unions (`merge`, `has_value`, `sorted_keys`, ... on a copy, read back; the result of a discarded mutating call is dropped).
* A tuple holding a list and a fresh dict of scalars (`tuple[int, list[int], dict[int, int]]`, the VM tuple in a `ys::V`); a function whose every `return` is a dict literal of at most one entry (re-inserting the keys of one entry cannot reorder); calls in a module's top-level initialisers (same order rules as the main file, checked against the module's own definitions); `float.clamp(0, 3)` with int bounds when printed at once (the VM method, its int result formatted by the VM); `file | str` library results as the VM value; a `let const` global dict; `list(variadic)`, `Cls(*list)` into a variadic constructor, `list(obj)` of a `__traverse__` that returns a list; `list()` of `range.reverse()`.
* `self.__super__.f()` and `X().__super__`: the static target (lexical `__super__`). `__function_names__` / `__variable_names__`: compile-time tables (sorted names merged over the MRO, by access level, instance fields from the constructor's top-level `let self.x`) for a class nothing derives from or a fresh instance; the table is a function-local `static`, so a list taken out of it and changed would show the change in the next read (no row does that).

### Left open, with a design and an estimate

* `ch05/p7/b26` (`let r: bigint = @l[0]` into a `list[bigint | int]`): the element is a `ys::Num` cell; a typed bigint reference needs a variable that is a live alias of that cell with the VM's locked-variable rules for stores. Design: a `ys::NumRef` (a `Cp<Num>` plus the sink) used where `IOwn` is used now, with `+=`, `=`, reads and `println` going through its `.i`; the reference dies with the slot like `NRef`. About two days: every operator emitted for a `typedBig` variable has an IOwn assumption.
* `ch08/spreaddict` (`box(**dims)` with `dims: dict[str, int]` a variable; the result `list[int | dict[str, int]]`): two blockers. The spread binds keys to parameters at run time, with the VM's `UnknownArgumentError` / missing / repeated texts: emit, per callee, a binder `bind_kw(dict, {names, defaults}, **rest)` over `ys::Dict<std::string, V>` that raises those errors (the texts are probed in docs/strict-mode-log-s7.md); about one day. A list element that is a union with a dict alternative needs a dict member in `ys::Un` (a `Cp<Dict>` like the list members); about one day.
* `A/cached_functions_and_lambdas` (`dict[str, function[(int) -> int]]`, `table[name](6)`): the dict values are `Cp<ys::Fn<...>>` cells (like a list of closures) and a call whose callee is an index expression; `kindOf(Dict)` and `dictCell` take function values, `callValue` takes an `IndexExpr` callee. About one day.

## Fixes 9 (branch `strict/fix9`, from `feature-transpiler`, 2026-12-19)

* **Object hash (VM)**: `s.add(cell)` of a grid of cells that point at each other (direct fields `left`, `right`, `up`, `down`) hung: `ValueHash` of an instance hashed every field value, so each path through the grid was walked (depth limit 32, four fields: exponential). Now an object met inside the hash of another object contributes only its class name; equal objects still hash alike (equality keeps its own pair guard for cycles). `tests/set_cyclic_objects`. The native `ys_vhash` only exists for classes with scalar fields, so it needs no change. NOT a hash problem: a set stores a `$` copy of what is added, so a set of cells of a connected grid with a chain of 1000 or more links still raises `RecursionError` (`Maximum nesting depth exceeded`) from the deep copy (the documented nesting limit, also in `ys::NestGuard`); `maze_gen` keeps its tuple keys. A dict of cells (as in `maze_gen`) is not walked by the hash at all.
* **ray_caster**: `//` on vector items gives ints, so tuple keys of block positions are fine (checked: `{(3, 3): 1}[tuple(r[0] // 2, 3)]`); the KeyError was the demo. The first frame (window start-up) can last about a second, so the enemy stepped through walls to a block that is not in the path graph; `MoveToPlayer` now clamps `dt` to 0.05 and returns when the key is missing. Not run with a window here (no Raylib display): the fix is by reading.
* **`A/cached_functions_and_lambdas` native**: no cell needed: a function value is immutable and `ys::Fn` carries its identity, so `kindOf(dict[K, function[...]])` is `K::D` with `ys::Fn` values; a call whose callee is `table[name]` already went through the dict index; `sorted_keys` allowed on such a dict. Test `tests/strict/native/dict_of_functions`. Manifest: native 2,431, problems 0.
* Left open: `ch05/p7/b26`, `ch08/spreaddict`.

## Long tail 8M (branch `strict/lt8m`, from `feature-transpiler`, 2026-12-19)

Rows moved (`done (8M)`): `ch08/spreaddict`, `ch05/p7/b26`. Manifest: strict 2,446, native 2,433, problems 0. No open (a) rows are left.

### Native

* `**dict` into a call: a dict literal whose keys are string literals that name no parameter stays bound at compile time. Any other `**dict` (a variable, or a literal that names a parameter or repeats a key) is bound at run time: `ys::kw_check` (repeated key with a named argument: `Argument 'k' given twice`; key that names no parameter and no `**kwargs`: `Unknown keyword argument 'k' for 'f'`), then per parameter in order `ys::kw_nodup` (`... given twice (by position and by keyword)`) or `ys::kw_find` with the default or `Missing required argument 'p'`; with a `**kwargs` parameter, `ys::kw_rest` adds the keys that name no parameter. Order and texts are those of `vm_ops.cpp` (probed, test `spread_dict_runtime`). Limits (the file falls back): one spread per call, no named argument after it, no `omit`, no variadic callee, no method, a dict of `int` / `float` / `bool` / `str` whose value type is the type of every parameter, defaults that are literals, arguments without effects.
* A `dict[str, int | float | bool | str]` member of a union is a shared `ys::Cp<Dict>` cell, like a flat list member (`list[int | dict[str, int]]` result; printing, truthiness, `std::get` narrowing). A local or by-value dict is put into a list literal only in a `return [..., d]` (it dies with the call, so the list may own it; shortcut: a dict put in a list anywhere else still falls back). Test `union_dict_member`.
* `let r: bigint = @l[i]` of a `list[bigint | int]`: `r` is the element's `ys::Num` cell (held by a copy of the `Cp`, so it cannot die) seen as an owning int (`ys::num_iown`; `IOwn` adds nothing to `I`), so `+=`, `=`, reads and `println` are the existing typed-bigint operations. A store into the list (`l[i] = ...`, which replaces the cell) makes the file fall back, as do the other changes of the list that `@l[i]` of a list already refuses. Test `bigint_ref_elem`.

## Rulings 6 (branch `strict/rulings6`, from `feature-transpiler`, 2026-12-19)

### Sets share objects

* VM: `setAdd` (`include/ylang/objects.hpp`) runs its `deepCopy` under `ShareInstancesScope`, as `list * n` does: a class instance stays the instance itself, other values (strings, lists in tuples ...) are copied as before. It is the one call every insert goes through: the literal (`OP_BUILD_SET`), `OP_SET_ADD` (comprehension), `s.add(o)`, `set(list)`, the set operators. `s.add($o)` / `{$o}` copy, as `[$o]` does. Equality and the hash stay structural (class name and fields; an object met inside an object hashes by its class only). Mutating an element after it went in changes its hash: the set is then unreliable (a lookup by an equal object can miss, a second `add` of an equal object can keep both). This is Python's rule and is not prevented.
* Dict keys were looked at: only a list, set or bytes key is copied (and made const) on insert, an object key never was (`vm.cpp` OP_SET_INDEX, `vm_ops.cpp`, `interpreter.cpp`, the `get_default` method). It is not the `setAdd` call path, so dicts are unchanged: an object key is the object itself.
* Native: a set literal of objects (`ys::OKey<C>`) inserts the object (`conv`, no `ys::dp`); the dict side already kept the key object. Test `set_dict_objects` (the prints that relied on a copy are gone: after `a.x = 9` the set holds `a`, `p is a` is true).
* Tests: `tests/set_share_objects` (VM, literal / add / `$` / set(list)), `tests/strict/native/set_dict_objects`.
* Output changes in the book (not edited): `ylang-book-work/chapters/ch06.md` section 6.4.2, the `Box` example ("A set stores its own copy of an object element"): the output `5` / `1` becomes `5` / `5`, and the two paragraphs around it (the copy, the `__destruct__` running for the temporary and again for the stored copy) are no longer true. Row `ch06/d02b_set_object_copy` of `docs/native-gap.md` prints the new output. No other book example puts an object in a set (grep of the chapters and `strict_examples_check`).

### The `json` type

See `docs/json-type.md`.

* Checker: `TK::Json` (a leaf type). `strictAssignable(x, json)` is `strictJsonFits(x)`: None, bool, int, bigint, float, str, `list[T]` / `dict[str, T]` of such, unions of such, enums by their int / str. A list or dict literal where json is expected is typed `list[json]` / `dict[str, json]`, so its elements are checked against json one by one. `json | X` is `json`. Narrowing: only the `as` binding (`narrowedBy` with `asTest`): the members of {None, bool, int, bigint, float, str, `list[json]`, `dict[str, json]`} the test picks (`is int` picks int and bigint, hence `int | bigint`). Errors on a json value used as a number, index, collection or object carry a help line about `is ... as`.
* Parser: `json` in a type position is a `TypeSpec` with `isJson` and the VM's top-level alternatives (None, bool, int, bigint, float, str, list, dict), so the VM checks the top level of a typed `let` / parameter / result and `str()` prints `json` back for `.ymc` / `.yb`. A class named `json` wins over the type.
* Library rows: `json` is accepted in rows (`RowParser`); the kit (`y-lib-kit`, `ymmlib.hpp`) checks a `json` parameter deeply (`jsonShaped`). `tests/strict/libs/kittest` has `JsonEcho`; tests `ok_json`, `bad_json`.
* Native: `kindOf` of `json`, `list[json]`, `dict[str, json]` is `K::RG` (the VM's value, `ys::V`). Literals fill `ys::V::newlist` / `newdict`; a store into json converts any JSON-shaped native value with `vOf`; `ys::json_kind` backs the type tests and `as` bindings (`fromV` reads scalars out, `int | bigint` as an owning int); `=== None`, `typeof`, `repr`, index reads, `for` over a narrowed list / dict, `length`. Refused (old backend): fields, captures, in-place changes, methods, reference loops, `as @n`. Tests `tests/strict/native/json_basic`, `json_more`; checker tests `ok_json_narrow`, `ok_json_mutate`, `bad_json_misuse`.
* `scripts/strict_soundness.py` knows that a static `json` is any of the JSON `typeof` names.
* y-lib-json 0.1.2 (local commit on `dev`): the nine results that were `any` are `json` (`parse`, `read_file`, `patch`, `merge_patch`, `from_flat_dict`, `from_binary`, pointer `get` / `set` / `remove`); `m.version("0.1.2")`; `ylib.json` and `docs/` regenerated. y-lib-kit (local commit on `dev`): `json` parameter type.

## Strict long tail 1 (branch `strict/slt1`, from `feature-transpiler`, 2026-12-19)

Plan and per-row table: `docs/strict-gap.md`. Manifest before: strict 2,446 / native 2,433 / failed 178 / dynamic-by-purpose 1,189 / skip 25 / library 32 (3,870 rows). After: strict 2,504 / native 2,459 / failed 27 / dynamic-by-purpose 1,281 / skip 26 / library 32; `strict_manifest_native.py`: problems 0.

* Classification of the 176 failed rows (2 more had converted already): g 22, b 34, d 92, o 27, skip 1. After the work all g and b rows are `strict`, the d rows are `dynamic-by-purpose` (`OVERRIDES.tsv`), `ch05/u01` (prints wall-clock times) is `skip`, the 27 o rows stay `failed` with the owner questions in `docs/strict-gap.md`.
* E0033 `Too many typed declarations in one function`: the limit is 256 type specs per function chunk (one-byte operand of `OP_CHECK_TYPE`). `emitTypeCheck` now shares identical specs, so 305 typed `+=` on one `int` variable need one. Raising the operand width would change the `.ymc` / `.yb` format and was not needed. 3 rows strict; `ch01/p6/many_args` is a different limit (300 parameter names, the original does not compile) and became dynamic-by-purpose.
* Checker: mirrored comparison (`1 < t` -> `__greater__`), unary minus through `__r_minus__`, `str + None`, empty collections as print arguments, `list(7)` / `list(a, b)` / `set(a, b)` / `tuple(a, b)` / `string()`, `range(obj)` / `vector(obj)` hooks, functional methods on set / dict / str, `reverse(false, f)`, slice assignment from a tuple, `super().__construct__()` without a parent constructor, `vector * vector`, `-vector`, a typed global lambda that calls itself. A checker crash (SIGSEGV) on `__traverse__` returning `self` is fixed (`ch10/iter5`). Tests: `ok_many_typed_decls`, `ok_cmp_mirror`, `ok_neg_rminus`, `ok_str_plus_none`, `ok_empty_print_args`, `ok_iter_self`, `ok_conv_hooks`, `ok_functional_more`, `ok_slice_assign_tuple`, `ok_super_no_ctor`, `ok_vector_dot_neg`, `ok_lambda_self_ref`.
* Converter (`scripts/to_strict.py`): writes the union the checker names for a `let` it will not infer (`int | None`, `file | None`: 5 rows) and types an empty `list()` stored with `:=`.
* Hand copies (`HAND.txt`): 30 rows (bare `list` / `dict` / `vector` types, `function[...]` types, `-> int | None`, `Fraction` operator hooks, `wordle`, `list_functional_methods`, ...). Trap found: `let copy := v` of a vector shares it (ruling 11), `=` copies, so a converter that writes `:=` changes the output (`ch06/f05_vector_index`).
* VM: nothing but the shared type specs.
* Not done: the 27 o rows (built-ins / library functions / bound methods as values, `pair` and `dict(...)`, reflection values, union member access, a `slice` type, bigint-that-fits, generics).

## Constant membership

Owner-approved optimisation (D149): `x is in [constants]` / `x is not in [constants]` no longer rebuilds the list on every test. Branch `strict/isin` from `feature-transpiler`.

* The rule: the right operand is a list, set or tuple literal whose elements are all int / float / str / bool literals (negative numbers and folded constants such as `2 * 1` count; `None`, names, calls, nested literals and suffixed fixed-width literals do not). Such a literal is a temporary nobody can observe or mutate, so it is always hoisted, no proof needed. A name bound to a constant list (`let const xs = [...]`) is NOT covered: not done in the VM (the name could be shadowed or the const flag differs from "never mutated" in the VM's eyes) and not in native (the strict native path only sees the literal); say so if it is wanted.
* VM: new opcode `OP_IS_IN_CONST hi lo neg` (after `OP_BIND_ALIAS`; 3 operand bytes). The compiler puts the list / tuple / set into the chunk's constant pool once and the instruction reads it in place (an `OP_CONSTANT` of a list deep-copies it each time, which is why the first attempt, a plain constant, was slower than before). Up to 8 elements: linear `strictEquals` scan, exactly as `OP_IS_IN`. More than 8 elements that are all ints or all strings: a per-chunk hash set built the first time the instruction runs (`Chunk::isInSets`); a value of another kind is never found, which is what `strictEquals` says too (`1.0 is in [1, 2]` is false, `2 is in [1.0, 2.0]` is false, as before). A mixed list, or a reference as the item, takes the linear path. A set literal uses the set's own `count` as before. The left operand is still evaluated first. `.ymc` / `.yb` files with the new instruction need this ymm (older files are unchanged).
* Strict native: a plain-constant list / set literal on the right of `is in` becomes `([]() -> const auto & { static const auto c_ = <literal>; return c_; }())` (one construction per call site, then `ys::list_has` / `ys::shas` / `ys::dhas` on a `static const`). No native hash set: a linear `std::find` on a static vector of 20 ints is already within noise of the hand-written loop. `YS_NO_PROOFS=1` turns it off.
* Old native backend (`ymm -t` on a non-strict file): the same literals are built once into a `static const Value`.
* Literal arguments (owner extension): native only. When the callee's parameter is already taken as `const &` (the existing `cref` rule: a list or string the callee only reads) and the argument is a plain-constant list literal, the call site uses the same function-local static instead of building the vector per call. A callee that writes the parameter, keeps it, boxes it or takes it by value is not a `cref` parameter and is unchanged (each call sees a fresh `[1, 2, 3]`: test `const_arg_hoist`). Methods and string literals are not hoisted (a short std::string does not allocate). VM: not done. The VM copies every list argument (`shallowCopy` in the call) and an `OP_CONSTANT` of a list deep-copies it, so a hoisted literal would still be copied once per call; saving that copy needs a "frozen constant" flag and a skip of the copy for a `const` parameter whose body is proven not to keep it, which the single-pass compiler cannot prove (the callee may be defined later or in another module).
* Tests: VM `tests/is_in_const` (also run as `.ymc` / `.yb` by `tests/run.sh`), old backend `tests/transpile/is_in_const`, strict native `is_in_const` and `const_arg_hoist`; benchmarks `isin_const` and `const_arg` in `tests/transpile/bench/strict`.

Timings (this machine, best of 3 natively, one run of the VM; before = `feature-transpiler` / `YS_NO_PROOFS=1`):

| program | VM before | VM after | native before | native after | hand C++ |
|---|---:|---:|---:|---:|---:|
| `isin_const` (20M tests against 20 int literals) | 11.4 s | 1.26 s | 0.383 s | 0.102 s | 0.125 s |
| `const_arg` (10M `foo([1, 2, 3])`, read-only foo) | 9.4 s | 9.4 s (unchanged, not hoisted) | 0.076 s | 0.038 s | 0.073 s (builds the vector per call) |

## Rulings 7 (branch `strict/rulings7`, from `feature-transpiler`, 2026-12-19)

Owner rulings 2026-12-19 on the o rows of `docs/strict-gap.md` (state per row there). Manifest before: strict 2,504 / native 2,459 / failed 27 / dynamic-by-purpose 1,281 / skip 26. After: strict 2,522 / native 2,472 / failed 1 / dynamic-by-purpose 1,284 / skip 27 (`strict_manifest_native.py`: problems 0).

1. Built-ins and library functions as values: allowed when the function has one signature after dropping rows that only add optional parameters (`exit`, `length`, `Math.Sqrt`, `Floor`, `Hypot`); typed from the row (`num` parameters are `int | float`, `length` takes any sized value). A context that wants a function type still picks the fitting row (`apply(abs, x)`). Several signatures (`abs`, `print`, `println`, `Math.Abs`) or a variadic row: refused with a hint to wrap it in a lambda. Native: a lambda over the VM's function; `typeof` / printing say "native function" (`ys::fn_id_native`). Rows `q11`, `asvalue`, `fncompare`, `n7` test `print` / `Abs` as values and are dynamic-by-purpose.
2. Method values: `t.get` is a function bound to t (VM: `bound method`), `T.get` takes the instance first (VM: plain `function`; always, also for a method that does not use `self`). Overloaded methods and functions: refused with a lambda hint. Native: a lambda built in the emitter that captures the receiver variable (receiver must be a variable, not `self`); `typeof` and printing match (`ys::mark_bound`). `book/ch09/ex97` calls `T.get` with no argument on purpose: dynamic-by-purpose.
3. `pair[K, V]`: opaque (the VM gives a pair no members: any `p.name` is a junk native function). `pair(cont[K], cont[V])` takes list / set / tuple / range, not a str (VM TypeError). `dict(pair, ...)` merges pairs. `dict("a": 1, a: 2)` is typed like the literal. `pair[K, V]` is also a written type; the VM checks its keys and values (`fitSpec`, new case). Native: the VM's own object (`ys::V`). Printing a pair shows an address, so `ch13/p4` is `skip`.
4. Reflection: `__var_values__`, `__var_pairs__`, `__var_reverse_pairs__` are `json`; `__variable_pairs__` is `dict[str, dict[str, json]]`. Owner assumed `Math.__function_names__` is a list: the VM gives a dict (`{"public": [], ...}`), so it has the class type `dict[str, list[str]]`. Native: only `Math.__function_names__`; value reflection stays on the old backend (VM order of private / inherited members is not modelled).
5. Union field read: allowed when every member is a user class with that field (not static, accessible) with one type, no None, reads only. Method calls on a union still need narrowing. Native: `std::visit` over the variant (scalar fields).
6. `slice`: a built-in opaque type (parser name, `TK::Slice`). `g[1:3]`, `g[::2]` hand the VM's slice object to `__at__(s: slice)`; `g[1..3]` hands a RANGE (VM), so that form needs `__at__(r: range)`. The VM gives a slice no `start` / `stop` / `step` (junk), so none is typed. Native: `ys::V::slice`.
7. bigint where int is wanted: refused (index, slice bound, argument, store) with the hint to write `int(x)`. Found: `int(x)` of a value that does not fit stays a bigint and the store into an `int` is a TypeError, not an OverflowError (hint text fixed). Found: `===` between a typed bigint and an int is false at run time even for equal small values (`let r: bigint = 0` holds a BigInt object): the hand copy of `base_conversion` compares with `<` / `>`.
8. Generics: design only, `docs/generics-design.md`. `errors_try_catch_finally` needed no generics: two overloads on the container type (hand copy).

Tests: `ok_` / `bad_` pairs and `tests/strict/native` programs `fn_values_one_sig`, `bound_method_values`, `pair_dict`, `reflection_math_names`, `union_common_field`, `slice_at`, `bigint_cast_int`. VM change: only `fitSpec` for `pair[K, V]` and the parser names `pair` / `slice`. Left: `stack_and_queue` (needs generic classes), native for value reflection, native for `length` etc. when a lib value is called with non-scalar arguments, method calls on a union of classes.

## Perf 1

Owner-approved perf round (D151), branch `strict/perf1` from `feature-transpiler`. Full notes, profile and timings: `docs/perf-1.md`.

* Profile first: the VM's cost is the dispatch loop (38%), the operand stack `push_back` (5%), `callValue` (5%), `fitAlt` (3.6%); native is already at hand-C++ level (geomean time 0.93, instructions 0.835), its slow spots were the boxed `ys::I` comprehensions.
* VM: `OP_FLOOR_DIV` int fast path (`collatz` 3.43 s -> 2.45 s); `fitAlt` answers a plain value without copying it; new opcode `OP_BUILD_LIST_CONST hi lo` (after `OP_IS_IN_CONST`, 2 operand bytes): a list literal of 2 or more ints / floats / bools is built from one constant of the chunk (8-element literal 0.57 s -> 0.36 s). `.ymc` / `.yb` files with the new instruction need this ymm. The constant is pushed with `constants.push_back`, not `addConstant` (which would merge `[0.0]` and `[-0.0]`). A literal with a marked operand literal (`lit`, FW_LITERAL) and string elements keep the old code.
* Strict native: an int comprehension whose expression can overflow (`[x * 2 for x in xs]`) fills a reserved `std::vector<ys::i64>` with the checked arithmetic of a typed `int * int` (sink `S_COMP`); the first overflow throws `ys::CompOvf` and the same loops run again with BigInts, so the TypeError text of the VM stays. Only when the comprehension is bound / returned (the places that already accepted an overflowing comprehension) and has no call, lambda, method call or increment (so running it twice is invisible). `YS_NO_PROOFS=1` turns it off. `reserve(n)` for comprehensions without a filter over a list variable or an `a..b` range; `list + list` reserves once.
* `--emit-cpp` only: readable names (`count_` for `v_count` when free), `ys::i64`, brace-depth indentation. `-t` compiles the unchanged text.
* Not done (measured or argued in `docs/perf-1.md`): native function-local `static const` for `let const` literals (0.18 s -> 0.21 s, slower), VM frozen constants, more constant folding (already complete), more superinstructions (already quickened), re-validation of typed collection arguments per call (owner decision), C++ standard stays 17.
* Tests: VM `tests/list_literal_const`; strict native `comp_typed_fast`, `const_lit_local`.

## Leftovers 1 (branch `strict/left1`, from `feature-transpiler`, 2026-12-19)

1. Flaky `tests/strict/run.sh` (one failure in a few runs, reruns pass). 15 runs, logs in /tmp/left1: the one failing "test" is the sub-suite `tests/strict/native/run.sh` (counted as one). Runs 13 and 14 failed with `vm_skip ... checker error OSError(28, 'No space left on device')` for 7 to 48 programs: the shared RAM temp dir (7.8 GB tmpfs, shared with every other check on the machine) was full for a moment. Causes found: `scripts/transpile_check.py` never removed its per-folder templates (a copy of the whole program folder per run, 95 leftovers seen, 2 GB peak with 12 jobs). Fix: templates removed at exit and on SIGTERM / SIGINT; `tests/strict/native/run.sh` now says "INFRASTRUCTURE ERROR: scratch disk full: <dir>" and exits 2 instead of listing the programs as failed. (Run 1 of the loop failed because of an edit of mine in that folder while it ran, not a flake.)
2. Fixed `/tmp` paths in examples (`/tmp/ymm_ch13e`, ...): `scripts/strict_examples_check.py` `run()` takes a machine-wide `flock` (`/tmp/ymm_fixed_tmp.lock`) around every run of a program whose text contains `/tmp/`. The original and its strict copy, and different examples that share a folder, never overlap, also across processes. `strict_manifest_native.py` and `strict_examples_run.py` use the same `run`. `transpile_check.py` (originals only) is not covered. Example text unchanged.
3. `x is in xs` with `let const xs = [constants]` (extends D149, "Constant membership"):
   * VM: a `let const` local without a type, bound to a list / set / tuple literal of constants, remembers the constant (`Local::constColl`); a use of that local on the right of `is in` / `is not in` in the same function emits `OP_IS_IN_CONST` with it. Const values cannot change, the name is resolved through the compiler's own scope list (shadowing correct), a typed const (`let const xs: list[float] = [1, 2]` converts its elements) and globals / parameters / nested-function captures are not hoisted. `YMM_NO_FOLD=1` turns it off.
   * Strict native: a local `let const` bound to a plain-constant literal records its C++ initialiser (`VarInfo::constLit`); the use site uses the `static const` of D149. Not for globals (already built once), boxed or closure-captured variables. `YS_NO_PROOFS=1` turns it off.
   * Tests: `tests/is_in_const_name`, `tests/strict/native/is_in_const_name`; benchmark `tests/transpile/bench/strict/isin_const_name` (5M calls of a function with a 20-element const list).
   * Timings: VM 2.6 s with `YMM_NO_FOLD=1` to 1.17 s. Native: no measurable gain (2.64 s to 2.52 s for 200M calls: g++ -O3 already removes the vector allocation of the local), the change keeps both paths the same.
## Fixes 12 (branch `strict/fixes12`, from Rulings 7 / D150, 2026-12-19)

Owner rulings 2026-12-19.

1. **`===` / `!==` between a bigint and an int compares by value.** A BigInt that holds a small value exists (`let r: bigint = 0`, `bigint(5)`, a `bigint` parameter); `r === 0` used to be false (different types), so `example programs/base_conversion` (`n === 0`, `from_base(...) === value`) gave a silently wrong answer in strict mode and its strict copy used `<` / `>` as a workaround (restored: `strict_examples/examples/base_conversion.ymm` and `tests/strict/ported/base_conversion.ymm` use `===` / `!==` again; the checker already accepted bigint vs int).
   * `Value::strictEquals` (`src/objects.cpp`): INT vs BIGINT is equal when the BigInt fits 64 bits (`BigIntObject::fitsInt64`) and has the same value. This one function serves `===`, `!==`, `is in`, `list.index` / `count` / `contains` ..., dict and set lookup. The strict native runtime goes through the VM's `valBin` for boxed values, so it follows; `ys::list_has_big` (`x is in list[int]`) now compares the value of a small boxed bigint (`ys::big_small`). The old native backend calls the VM operators and needed no change.
   * **Hashing decision:** `ValueHash` had no BIGINT case (every BigInt hashed to one constant, so large bigint keys all collided). Now a BigInt that fits 64 bits hashes exactly like the int of the same value (`hash(bigint v) === hash(int v)`, same combine as the INT fast path), a larger one hashes its sign and limbs. So `{5: "a"}[bigint(5)]` finds the key, `d[big5] = x` overwrites key 5, a set holds one 5. The hash set of `OP_IS_IN_CONST` (list of more than 8 ints) converts a fitting BigInt item to its int first.
   * **Floats:** unchanged. `1 === 1.0` is false in y-- (types differ, `docs/strict-mode-design.md`), so a bigint is never `===` to a float either (`2 ** 70 === 2.0 ** 70` is false). The "exact int / float" rule of `docs/vm-rulings-2026-12-03.md` is for `<`, `<=`, `>`, `>=` and `is in vector`, which already handle BigInt. `==` (truthiness), sorting and ordering are untouched.
2. **`int(x)` of a bigint raises OverflowError past 64 bits.** `int(big)` returns an int when the value fits, else `OverflowError: int overflow: int(V) (N bits) needs M bits, int holds 64 (signed: 63+sign)` (`fwBigToIntMsg`, `src/fixed.cpp`, same form as `fwOverflowDetail`; a value of more than 128 bits shows `...` for V). One text for the VM (`src/stdlib/builtins.cpp`), the strict native runtime (`ys::int_of` calls the VM's `int`) and the old native backend (calls the VM's `int`). `bigint(x)` is unchanged (a bigint passes through). The strict-checker hint (4 places: `strict_types.cpp`, `strict_calls.cpp`, `strict_expr.cpp`) now says `int(x)` "raises OverflowError when the value does not fit 64 bits".
   * Not changed: `int(1e30)` and `int("123456789012345678901234567890")` still return a bigint (the ruling names a bigint argument). `int(uint64(x))` above 2**63 - 1 is a bigint argument and now raises (`tests/fixed_width_basic` used `int(uint64(18446744073709551615))`; it now uses 2**63 - 1).
3. Tests: `tests/fixes12_bigint_eq` (VM: `===`, `!==`, 64-bit edge, negatives, `is in` short / long / set / tuple, dict and set keys mixing 5 and bigint 5 and 2**70, `list.count` / `index`, `==`, `int()` errors), the same file in `tests/transpile` (old backend equals VM), `tests/strict/native/fixes12_bigint_eq` (strict native equals VM; `===`, `is in`, `int()`), `bigint_cast_int` and `ok_bigint_cast_int` now expect OverflowError, `bad_bigint_for_int` the new hint, `ported/base_conversion` back to `===`.
4. Book (`../ylang-book-work`, not edited): the only example of 3,907 that changed (run with bigint / `**` / `int(`) is `examples/ch04/conv_int.ymm`: `int(2 ** 80)` was `1208925819614629174706176` and is now an OverflowError (chapter `ch04.md` line 967, output at 977). `int("123...890")` on the same line keeps printing a bigint. The strict-mode text of the old hint ("stays a bigint ...") is not in a chapter.
5. Follow-ups found by the checks: `bigint(x)` of a uint64 above 2**63 - 1 stays a bigint (it must not go through `int()`); 41 native fixtures (mostly `fuzzb_11_*`, `s9_bigint_basic`) and 3 old-backend fixtures (`r16_bigint_basic`, `r16_return_bigint`, `r16_return_type`) had the old `false` / bigint-passes-through results recorded and were regenerated from the VM (native equal to VM); the fuzz programs now stop at their first `int(huge bigint)` (the generator in `scripts/strict_fuzz.py` still emits it: a follow-up could avoid it). `int(widen(1))` of a small BigInt is now a plain int. Final checks (2 jobs): `tests/run.sh` 340/0, `tests/strict/run.sh` 250/0, strict examples 3866 rows 0 verification failures (strict 2522, native 2472), sanitizer run clean 997, fuzz 300/300, native suite all pass.

## Generics 1

Owner-approved generics version 1 (D153), branch `strict/generics1` from `feature-transpiler`. User text: `docs/generics.md`; design record: `docs/generics-design.md`.

* Syntax: `define function first[T](...)`, `define class Stack[T]`, `[K, V]`; `Stack[int]()`, `first[int](xs)`, `let s: Stack[int] = Stack()`; `inherits Stack[int]` / `Base[T]`. No constraints, no narrowing of `T`, `Stack[int]` invariant (a subclass of an instance fits).
* Parser: `typeParams` and `gsrc` (the declaration's tokens) on `FuncStmt` / `ClassStmt`, `tvar` and `typeArgs` on `TypeSpec`, `typeArgs` on `VarExpr` / `CallExpr`, `parentArgs`. A generic name in an expression is found by a token prescan (`define class X[`), so `fns[0](x)` stays an index. `Parser::instantiate` parses the tokens again with `T` bound to a written type: no AST cloner.
* VM: erased. `T` is a `NoType` spec, `Stack[int]` checks the class only; `.ymc` / `.yb` unchanged. Test `tests/generics_erased`.
* Checker (`src/strict_generic.cpp`): an instance is an ordinary class / function named `Stack_int` / `first_int` (shown as `Stack[int]` in messages through `gStrictClassDisplay` and `gen::fixText`). The generic body is checked once as the instance whose arguments are the opaque `TK::Var` types; calls infer with `gen::unify` over the Var instance's signature, then call the concrete instance through the normal overload path. Instances are made between passes: a pass that asks for a missing instance returns Invalid and its messages are dropped; `strictTypeCheck` repeats until no instance is pending (cap 60 passes / 400 instances: S0046). New codes S0042 generic-arity, S0043 generic-operation, S0044 generic-conflict, S0045 generic-narrow, S0046 generic-unsupported.
* Native: `StrictOptions::mono` makes the checker rewrite the AST (call and type names to the instance names) and return the program to emit (generic declarations replaced by their non-checking instances); only `yrun.cpp` asks for it, after the VM chunk is compiled, so the VM and the old backend never see the rewrite. Run-time names go through `dn()` in the emitter (`ys_cname`, class ids, `<Stack instance>`, field sinks, keyword-argument errors): they show `Stack`.
* `stack_and_queue`: the strict copy (`strict_examples/examples/stack_and_queue.ymm`, `tests/strict/ported`) uses `Stack[T]` / `Queue[T]`; manifest row failed -> strict, native yes.
* Tests: `tests/generics_erased` (VM), `tests/strict/ok_generic_basic`, `bad_generic_ops` / `_narrow` / `_calls` / `_classes` / `_unsupported`, native `generic_basic`, `generic_nested` (`Stack[list[int]]`, `Pair[K, V]`, recursion, an uncaught error inside an instance), `generic_objects` (classes held, `inherits Queue[int]`, a subclass passed for `Queue[T]`), `generic_compose` (generics calling generics).
* Found: the native backend's rule "return of a string or list shared with a list" applies to each instance: a generic method returning an element (`first[str]`) keeps the program on the old backend when an instance for `str` / a list type exists, as the hand-written `list[str]` version would. Every method of a class instance is compiled, used or not.
* Book request list (book not edited): 4.5 Typed declarations (a `[T]` in a non-strict file is accepted and ignored), 8.5 Typed parameters and 8.8 Overloading (generic functions next to overloads), 9.8 Inheritance (`inherits Stack[int]`), 9.10 Designing with classes (the Stack / Queue example as `Stack[T]`), appendix E grammar (type parameter lists, type arguments in expressions), the strict-mode chapter or section when written (S0042-S0046), appendix D if it lists the S codes.
* Not done (version 2): constraints (`[T: int | float]`, `[T: Shape]`), methods with their own type parameters and explicit type arguments on method calls, inference of class type arguments from constructor arguments (`Box(1)`), generics across `import`, variance, narrowing a `T` by a test, an overloaded generic.
* Manifest before: strict 2,522 / native 2,472 / failed 1 / dynamic-by-purpose 1,284 / skip 27. After: strict 2,523 / native 2,473 / failed 0 (`strict_manifest_native.py`: problems 0). Checks: `tests/run.sh` 341/0, `tests/strict/run.sh` 256/0 (native 2,000+ programs all pass), examples 3,866 rows 0 verification failures, sanitizer clean 1,002.

## Generics 2

Owner GO 2026-12-20, branch `strict/generics2` from `feature-transpiler`. User text: `docs/generics.md` ("Version 2", "v2 decisions"); design record `docs/generics-design.md`.

* Constraints: `[T: int | float]`, `[T: Shape]` (parser `typeBounds`, `TypeSpec::tbound`; a constrained `T` is `TK::Var` with the allowed types in `args`, `varBound()`). Inside the body the checker sees the constraint (`StrictTc::unbound`) for operators, members, methods, conditions; `T op T` stays `T`; `strictAssignable` lets a constrained `T` go where its constraint fits. Call sites check the constraint (`checkBounds`, `checkBoundsOf`): S0047 generic-bound (`ymm explain S0047`). A literal never fits `T`.
* Generic methods: the method is checked once with its own parameters opaque; a call infers (`inferGeneric`, shared with functions and constructors) and, without `mono`, is checked against the signature with the parameters replaced; with `mono` it requests a method instance (`gen::requestMethod`, `map_str`) that is parsed from the method's tokens with the class and method parameters bound and added to the owning class between passes; the emitter gets the class without the generic methods (`withoutGenericMethods`). `obj.m[int](...)` parses as type arguments only for a name declared `define function m[` in the file or an imported module. `yrun.cpp` runs the mono check also for a program that has only a generic method or an import of a `.ymm` module.
* Constructor inference: `Box(1)` through the self (checking) instance's `__construct__` signature when exactly one constructor fits and binds every parameter.
* Across import: `import first, Stack from "m.ymm"`: the parser probes the module file for `define class|function X[` (so `first[int](...)` parses), the checker registers the module's generics in the importing file (`gen::addImported`), instances are made there and placed after the `import` statement in the program. A module with generics of its own is checked with its own registry (`gen::save` / `restore`) and its emission program has its instances. Diagnostics inside an instance of an imported generic are folded into one S0046 at the import line (positions would be the module's). The native emitter: an instance of a generic is "main-only", so `allRisky` (modules present) does not apply to it.
* Native sharing rule (item 3): `riskyResults` no longer counts `let v := f()` and `v = f()` of a plain variable (measured on the VM: a `let` / plain assignment copies the result, so a later change of `v` does not reach the list the result came from); list elements, receivers, index bases, returned calls, field / element targets still count. `first[str]` and `first[list[int]]` instances are native; the cases that need real sharing (`[first(xs), 1]`, `first(xs).append(3)`) still fall back.
* Tests: `tests/generics2_erased` (VM), `tests/strict/ok_generic_bounds`, `ok_generic_methods`, `ok_generic_import` (+ `mod_generics`, `mod_generics_helper`), `bad_generic_bounds`, `bad_generic_methods`, `bad_generic_import`, native `generic_bounds`, `generic_methods`, `generic_infer_ctor`, `generic_first`, `generic_import` (+ `mod_generics`). `bad_generic_classes` lost its two v1 refusals that now work (method type parameters, `Box(1)`).
* Found: a typed field / list of a type parameter that is `float` keeps an int on the VM (erased) and widens on the native backend (`Box[float](1)`); not changed (documented). A generic method name in the reflection lists exists only on the native backend.
* Not done: variance, a trait-like constraint (`has __plus__`), narrowing of `T`, overloaded generics, generics through the namespace import form, imported-instance names in error traces.

## Generics 3

Owner GO 2026-12-20 ("generics v3"), branch `strict/generics3` from `feature-transpiler`. User text `docs/generics.md` ("Version 3", "v3 decisions"); design record `docs/generics-design.md`.

* Variance: analysed and not implemented (mutable shared collections and fields, monomorphised unrelated native classes, `Box[int]` as `Box[float]`); the use cases are written with `[S: Shape]` (`ok_generic_views`). The full argument is in `docs/generics.md`.
* Narrowing of `T`: `x is int [as i]`, `is None`, `is Circle`, `typeof(x) === "string"`, `and`/`or`/`not` on a `T` value narrow in the true branch (`StrictTc::narrowedBy` gives a `TK::Var` the tested type, `genericTestType` probes int/float/bool/str/None or the class). In an instance (`StrictTc::genInst`: a decl with `genericOrigin`) `decideTest` decides the test from the concrete types; `pruneDeadBranches` and the `elif` loop of `StmtType::IF` drop the dead branches from the instance AST (`if true` replaces a chain whose branch is always taken; `terminates` / `alwaysLeaves` know `if true`), `binary` replaces the dead right side of `and`/`or` with `false`. Union arguments stay run-time tests. S0045 stays for collection / fixed-width tests and for downcasts (`decideTest` -2, reported in the instance).
* Overloaded generics: `gen::State::decls` is keyed by a registry key (`name`, `name#2`, ...; `GenericDecl::userName`), `gen::overloads(name)`; `fixText` shows `f#2` as `f`. `call()` goes to `genericOverloadCall` when several generic functions (or a generic and a plain one) share a name: every generic that infers (or has the written number of type arguments), satisfies its bounds and has an instance contributes its instance FuncInfo, plain functions join, `strictUserCall` resolves (most exact wins, tie = S0028). Generic methods: the same in `genericMethodCall` (instance names `map_int`, `map_int_2`; `requestMethod` keys include the declaration position). Imported generics: the second generic of a name in a module gets `name#k` too.
* The VM erases type parameters, so overloads must be told apart there (`gen::overloadsOverlap`: arity, or a definite different kind at a position, class vs non-class); otherwise S0046 at the later definition. Measured on the VM: `g[T](x: T)` + `g(x: float)` calls the float one for `g(1)` (typed beats erased even with a conversion); `h[T](x: list[T])` + `h(x: list[int])` is a run-time ambiguity; the checker's "most exact wins" would pick differently, hence the rule.
* `Box[float](1)`: `ParamSpec::viaTvar` / `TypeSpec::fromTvar` mark an instance parameter written `T`; `strictUserCall` wraps an int argument for such a float parameter in `float(...)` (VM and native then agree). Fields, literals and results are not covered.
* Tests: `tests/generics3_erased` (VM), `ok_generic_narrow`, `ok_generic_overloads`, `ok_generic_overload_methods`, `ok_generic_views`, `bad_generic_narrow`, `bad_generic_overloads`, native `generic_narrow`, `generic_overloads`, `generic_overload_methods`, `generic_views`, `generic_float_arg`. `bad_generic_bounds` lost its narrowing refusal (now allowed), `bad_generic_methods` / `_unsupported` changed (overload messages).
* Not done: trait-like constraints (`has __plus__`), downcast narrowing, narrowing a collection from `T`, `while x is int` pruning in instances, int stored into a `T` field / list literal of a `Box[float]`.

## Typed arguments

- Measured (docs/perf-typed-args.md): `enforceType` validates a typed collection argument on every call with two O(n) passes (`fitSpec`, then `attachSpec` -> `attachElements`); typed `list[int]` of 1000 elements cost 3.4x an untyped call (`xs[i]` body), +55% for a summing body.
- Not done: a "validated" flag/version cache. There is no mutation choke point (about 130 direct writes to the public `elements` / `items` containers), inner-collection mutation cannot reach the outer cache, and the argument is a fresh copy per call.
- Done instead: single-pass validation for collections of one plain scalar element type (and plain dict sides), no cached state. 1000-element `list[int]`: 0.055 -> 0.020 s per 3000 calls (untyped 0.017). Test `tests/typed_args_flat`.
- Open: a typed list argument is still shallow-copied on each call (about 55% of what is left); untyped read-only parameters are not. A ruling on that copy is the next lever.

## Leftovers 2 (branch `strict/left2`, from `feature-transpiler`, 2026-12-20)

1. Method call on a union of classes without narrowing (extends Rulings 7 ruling 5, which did field reads): allowed when no member is None and every class has exactly one method of that name (not generic, accessible) with the same parameters (names, types, defaults, kinds) and result; the call is checked against the first class. Native: one call per alternative of the variant (`std::get<i>`, the last one unconditional), the receiver evaluated once; a union whose classes are related (not an `isClassUnion`) stays refused. Different signatures, a missing method, a private one: the old "narrow it first" error. Tests: `tests/strict/ok_union_common_method`, `bad_union_method`, `tests/strict/native/union_common_method`.
2. Native value reflection: `__var_values__`, `__var_pairs__`, `__var_reverse_pairs__` (json, a `ys::V` list / dict) and `__variable_pairs__` (`dict[str, dict[str, json]]`, now `jsonT`, held as the VM's own dict). The VM's order, modelled: instance fields base classes first (reverse MRO), each class in the order its constructor declares them (a field redeclared by a subclass keeps the base position), then class variables in MRO order. Quirks kept: `__var_*` decide access with the receiver's OWN class table, so a private / protected field inherited from a base is listed as public; `__variable_pairs__` uses the nearest declaring class (correct). `__variable_pairs__` values are const references (`typeof` says Reference, strings print without quotes): `ys::reflect_ref`. Refused (stays on the old backend): receiver with derived classes (not a fresh `C(...)`), several constructors in a class, a field made in a method or in the class body (`let self.x` there is unranked, sorted by name), more than one class variable of one access level in a class (the VM walks an `unordered_map`), non-scalar field types, bigint fields. Test: `tests/strict/native/reflect_values_order` (private, inherited, redeclared, class variables, class receiver). `__var_names__` / `__ordered_var_names__` are still not native.
3. Old backend corpus diffs. `ch09/super_lexical`: `self.__super__` in a method is lexical in the VM (the running method's class, only when the object is the frame's self); the old backend ran the op with `self` = None, so it used the object's class. The site now passes its self (`__y_get_super`). `ch04/generic_first`: no diff on this base once the build is complete (a dynamic copy through `-t` equals the VM); guarded by `tests/transpile/generic_first_dynamic`. Test: `tests/transpile/super_lexical` (also `other.__super__` with another object).
4. `book/ch14/filestream_meta` flaky: not a locking problem. `FileStream.modified_time()` converted the file clock with two `now()` reads per call, so the result was `1000000000.0` or `1000000000.0000001` (6 of 25 runs). One offset is now read once per process (`src/stdlib/filestream.cpp`). Also the fixed-`/tmp` flock of `strict_examples_check.py` lives at `/tmp/ymm_fixed_tmp.lock` instead of `$TMPDIR` (callers with another TMPDIR had separate locks). 10 runs of the row: 0 failures. Not a regression of the 2026-12-20 merges: `filestream.cpp` did not change since generics 2, and the unfixed library at 665c3e52 gives `1000000000.0000001` in about 10% of runs of the strict file AND of the dynamic original (4 of 40, 1 of 40); load makes it more frequent. Also: `modified_time` is built from whole seconds and nanoseconds, `set_modified_time` rounds to the nearest nanosecond; test `tests/strict/native/filestream_mtime_exact` (int and float arguments, `.5`, `.25`, `.75`).

## Fixes 13 (branch `strict/fixes13`, from `feature-transpiler`, 2026-12-20, D159)

Owner rulings 2026-12-20.

1. **Typed collection parameters the body only reads are not copied (VM).** A call used to shallow-copy every list / set / dict argument (`applyMode` in `callValue`) and then `enforceType` it (fit pass, attach pass). The compiler now proves, per parameter, that the body only reads it and marks `ParamSpec::readOnly` (`src/readonly_param.hpp`, set in `emitFunction`; `YMM_NO_READONLY_ARGS=1` turns it off). The call then passes the caller's object as it is and only validates it (`checkFitOnly`: the `fitSpec` check, nothing attached to the caller's object).
   * Proof rules (anything else keeps the copy): a plain function (no method, no capture list, not generic, not `cached`, no `-> @`); parameter typed `list[T]`, `set[T]` or `dict[K, V]` with `T`, `K`, `V` each `int`, `str` or `bool` (no `float` / fixed-width / class / union / `const` / nested: those widen or tag elements, or hand out inner objects that a copy shares); parameter plain (not `@`, `$`, variadic, kwargs). Every use of the name in the body must be one of: `xs[i]` read (not an assignment / `del` / `++` target), `for x in xs` (not `for @`), a comprehension source, an operand of a binary operator except `is` / `is not` (identity), a plain argument of `length` / `print` / `println` / `sum` / `min` / `max` / `str`. Not allowed: `return xs`, `let y = xs`, `[xs]`, f-string, method call on it, any `@` expression in the body (`return @xs[0]`, found by book example `ch05/p5/a31`), assignment, a nested function / lambda / class / import / spread in the body. The body may call nothing but those built-ins and may call no method (so nothing can change the caller's list while the function runs). Passing `xs` to another user function is not allowed either, so that function gets its own copy as before (a call to a function that is itself read-only is not an exception: the rule is "keep copying").
   * Residual limit: an operator overload or `__str__` that runs implicitly on an object elsewhere in the body could change the caller's list through a global. The rule cannot see types in a single pass.
   * Not copied means: no `elemSpec` attached to the caller's list by the call (it was attached to the copy before, so the caller never saw it either).
   * Untyped parameters: the ruling text says they are not copied. The code copies them too (`p.mode == SHALLOW` in `inlineCall` / `callValue`); not changed here (no proof for untyped elements, and `D156` measured the typed case).
   * Tests: `tests/typed_args_readonly` (also `.ymc` / `.yb`, and old native `tests/transpile/typed_args_readonly`): wrong elements still raise, a global that stores the list gets a copy, return / mutation inside / `is` / pass-on / recursion / float widening / methods / `@` / set / comprehension, caller mutation between calls. The output is identical with `YMM_NO_READONLY_ARGS=1`.
   * Timings (Release, wall clock, whole process; before = `YMM_NO_READONLY_ARGS=1`, body `length(xs)` unless noted):

| program | before | after |
|---|---:|---:|
| `list[int]` n=10, 200000 calls | 0.302 s | 0.147 s |
| `list[int]` n=1000, 3000 calls | 0.059 s | 0.023 s |
| `list[int]` n=100000, 30 calls | 0.083 s | 0.039 s |
| `list[str]` n=1000, 3000 calls | 0.048 s | 0.021 s |
| `dict[str,int]` n=1000, 3000 calls | 0.145 s | 0.121 s |
| `dict[str,int]` n=100000, 30 calls | 0.618 s | 0.463 s |
| summing body, n=1000, 3000 calls | 0.168 s | 0.161 s |
| mixed (`xs[i]` 30000x, sum 3000x, dict `length` 30000x) | 0.98 s | 0.42 s |

   The dict rows stay high because the key / value validation (`fitSpec` per entry) is still run on each call.
2. **`__construct__(...) -> None`.** The VM raised `TypeError: Return type mismatch in '__construct__': expected None, got object()`. A constructor's result is the instance; when the declared result is `None` the VM no longer checks it (`ctorNone` in `OP_RETURN`). Any other declared type is checked as before. The strict checker already accepted it; the strict native backend and the old native backend already ignored the declared type, so all four agree (test `ctor_return_none` in `tests`, `tests/transpile`, `tests/strict/native`). Book examples with a `-> None` constructor (`ylang-book-work/examples/ch04`): `strict_unnarrowed_object`, `strict_protected_ctor`, `strict_instance_on_class`; all three are strict error examples that stop at the checker (S0041, S0021, S0039), so they were not affected at run time. The book was not edited.

## Concurrency phases 0-1

- Owner GO 2026-12-20 for phases 0 and 1 of `docs/concurrency-proposal.md`; the 14 answers are recorded there (section 8; Q5 changed the plan: `Mutex[T]` and `Atomic[T]` are in 1.0). Results: section 9.
- Phase 0: `tests/concurrency/` has 35 spec programs with `.expected` files, pending until phase 2 (the runner `tests/concurrency/run.sh` reports them as PENDING, never failing), plus `state_guards` which runs today. Wired into `scripts/checks_for_change.sh` and `portability.yml`. The `TransferError`/`DeadlockError`/`TaskFailedError` texts the design does not spell out, the seed of `deterministic_lost_update` and the interleaving in `deterministic_same_seed` are provisional.
- Phase 1: the hidden VM state (collector list, recursion guards, destructor and warning state, random generator, `activeVMs`) is in `TaskHot` (`g_hot`, constant-initialised, no indirection) and `TaskCtx` (containers, `taskCtx()`); no behaviour change, instruction counts identical on 11 of the 17 VM benchmarks, within 0.25% on 5. ABI is now 2: libraries built before must be rebuilt.
- Found: the VM's `shared_ptr` counts are non-atomic only while the process is single-threaded (`__libc_single_threaded`); with any thread they cost 15-42% on object-heavy benchmarks. Section 2.7's claim that the VM already pays for atomic counts was wrong. A multi-worker VM is therefore expensive; I/O and timers must not use a helper thread in the VM.
- Found: the loop back-edge budget counter (`-DYLANG_BACKEDGE_BUDGET`, off by default) costs +1.5-3.6% instructions, about +1% cycles, on the tightest loops.
- Left (phase 2): code-object caches, class epoch / env shape stamps, destructor registry, native `strict_rt` thread-locals, a tick on calls (loops only now).
- Checks (merged with feature-transpiler 7793a9f4): `tests/run.sh` 343/0 + strict 255/0 (the first run hit "Disk quota exceeded" in two native builds; re-run clean), `tests/strict/native/run.sh` all pass, `strict_examples_check --all` 3989 rows 0 verification failures, `strict_native_all` 2515 programs 0 runtime_diff (1 compiler timeout on a 1.3 MB program that times out on the base too), fuzz 300 programs clean, corpus 3958 programs with 2 runtime_diff (`ch04/generic_first`, `ch09/super_lexical`: the same on a plain `feature-transpiler` build, not from this change), `strict_sanitize` 1004 clean.

## Native task runtime

Branch `conc/native-rt`. Runtime foundation only (`docs/concurrency-proposal.md` section 8); the emitter does not use it yet.

- Linux x86-64 only. arm64 `.S` is assembled with clang but never run and not in CMake. MSVC, macOS: header errors on purpose, CMake skips the target.
- Guard pages only for the first 20000 live stacks (VMA limit 65530); beyond that the emitter must call `ys::stack_check()` in function prologues.
- A slot keeps what a deep task touched until more than 1024 slots are free (then `madvise`).
- `Cancelled` thrown while a destructor runs during unwinding terminates; blocking in destructors is not supported yet (shielded cleanup is a later design item).
- The runtime's own error texts (`DeadlockError`, `ClosedError`) are placeholders until the language names them.
- Multi-worker: the scheduler globals (`S`, `g_budget`, `g_stack_limit`) become per-worker; tasks, wait lists and join states do not change. The accessors need the compiler barrier from the prototype trap 2 then.
- Not measured: arm64, an idle machine, 1M simultaneously blocked tasks (4 GB).

## Concurrency phase 2

Owner GO 2026-12-20 for version 1.0 on one worker in the VM. User documentation: `docs/concurrency.md`. Branch `conc/phase2` (on top of `conc/phase01`).

- Done: tasks as coroutines (ucontext on POSIX, fibers on Windows: untested), own value stack (64 KB) and C stack (1 MB virtual) per task; scheduler with FIFO ready queue, timers (waited in the worker: no thread), `g_hot`/`g_taskCtx` switched with the C++ exception globals; one heap and one collector list for all tasks (the collector marks from every task's roots, runs only while no task sits in a nested VM); `spawn f(x)` / `spawn<<caps>>: {}` / `Task` (`join done cancel cancelled`) / scope-exit join by handle death / `AggregateError` in spawn order; `Channel[T]` (capacity 0 = rendezvous, `try_send`, timeouts, `close`, `for v in ch`), `select` (`when ch.recv() as x`, `when ch.send(v)`, `after`, `else`; parsed into calls on a hidden select object), `Mutex[T]` (guard = reference, handed to the first waiter), `Atomic[T]`, sticky `CancelledError` with a shielded cleanup (compiler adds `__shield_end()` at the end of `finally` and `catch CancelledError`), `DeadlockError` (join and lock cycles, quiescence), `--deterministic=SEED[..SEED2]` (seeded switches at every sync op, virtual clock, seeded select/Random), `--task-stack`, `--task-budget`, `--cleanup-grace`; transfer rules (`TransferError` texts, `__copy__` once in the sender, a value nothing else holds is moved, frozen graphs shared, FileStream task-local, `TaskFailedError`).
- All 40 programs of `tests/concurrency/` pass (35 spec programs, `state_guards`, 4 runtime programs). Seed-dependent and provisional expected files were regenerated from real runs and reviewed; the `pending` lines are gone. Test programs were made lint-clean (`const` parameters, `_name` for unused handles) and two spec details changed because the language differs from the design text: the guard is bound with `let n = m.lock()` (there is no `let @n`), and a write to an `@const` capture is a compile-time error of the capture checker (so `capture_const_shared` reads only).
- Back-edge budget: a global flag `g_concActive` (set at the first spawn) guards the counter, so programs that never spawn pay one load and one branch per loop turn and call: instructions +0.1..+1.4% (mean about +0.5%) on the 17 benchmarks, cycles within the +-3% layout noise (a base-versus-copy-of-base run shows -2.8..+13% on the same binary). Under the owner's 2% rule for instructions.
- Strict files: the new built-ins have strict signatures with erased element types (`Task`, `Channel`, `Mutex`, `Atomic` are opaque classes; `recv`, `join`, `load` ... give `any`); a `spawn<<>>` block that returns a value cannot be written in a strict file (use `spawn f(x)`); `-t` (native) refuses concurrency with the reason "VM-only for now". NOT done: `Task[T]` / `Channel[T]` with element types in the checker, S-codes for compile-time transfer errors (`@x` of a list), `-> T` inference of a task body.
- Known gaps: I/O does not yield (`input`, files, sockets block every task; only sleep, channels, joins, locks do); a scope that exits by an error cancels its tasks but drops their errors (the design lists them in the aggregate); `return`/`break` past unjoined tasks joins without cancelling (design: cancel); `Channel[T]`'s `T` is recorded, not enforced; `cancel_after`, `RwLock`, `Task.each/map/fold`, priorities, `Thread.start`, detached tasks are 1.1; no ASan/TSan run of the VM yet; Windows fibers and macOS ucontext never ran; the 10M-task leak run and the `--trace-transfer` counters of the phase 0 list are not written.


## Concurrency phase 3

Branch `conc/phase3` (on `feature-transpiler` after phase 2). User documentation: `docs/concurrency.md` (sections "Strict files", "I/O", "Compiled files").

- **Strict typing** (`src/strict_conc.cpp`, rows in `src/strict_sigs.cpp`): `Task[R]`, `Channel[T]`, `Mutex[T]`, `Atomic[T]` are class types with one argument (invariant; a bare `Task` / `Channel` is `[any]`). `spawn f(x)` is checked as a plain call of `f` (generics, overloads, defaults) and is a `Task[R]`; `spawn<<>>: {}` that returns a value gets the type of its `return`s (`LambdaExpr::spawnBody`, no `-> T` needed); `join`, `recv`, `try_recv`, `lock`, `try_lock` (`T | None`), `load`, `add`... are typed; `Channel[T](n)`, `Mutex[T](v)`, `Atomic[T](v)` check their arguments (the element type can come from the declared type: `let c: Channel[int] = Channel(4)`); `for v in ch` gives `T`; `ch.send(v, timeout: 0.5)` / `recv(timeout:)` take the named argument; select arms: the parser now writes `__selN.value(i)` and the checker remembers the element type of case `i`. `AggregateError.errors: list[Error]`. S0048 transfer-reference, S0049 transfer-file, S0050 transfer-closure (`ymm explain NAME`). Not provable, so still run time: a value of type `any`, a closure kept in a variable, `ch.send(@x)` (no check of `@` in sends), a plain `x` written in a spawn block (it is the task's own copy: allowed, no S-code for "a non-const capture written in a spawn block").
- **VM enforcement**: `Channel[T]` keeps `T` (`ChanRec::espec`, parsed from the marker text at construction) and `send` / `try_send` / `select` send cases check it with the VM's own `enforceType` (a `TypeError` in the sender, an int on a `Channel[float]` becomes a float; objects are only checked: `__copy__` still runs once, in the transfer). `Atomic[T]` was already typed at run time, `Mutex[T]` records no element type.
- **I/O that yields**: `input()` and `FileStream.read_line` on a FIFO / terminal (`src/conc.cpp` `concWaitFd`, `pollIo`): the task parks in `Sched::io`; the worker polls the descriptors when it has no ready task (timeout = next timer) and at every scheduling decision (poll with timeout 0). No thread. stdin bytes already in the C buffer are seen (glibc only; elsewhere a second `input()` after a burst of lines may wait for more data). Not covered: regular files (never wait), other FileStream reads on pipes (they use `tellg`/size and are for files), writes that block, sockets (no Socket module), Windows (blocking as before), `--deterministic` (blocking).
- **Errors in an erroring scope / early exits**: a task that failed while its scope unwinds an error joins that error in one `AggregateError` (`g_concMergeUnwound` at the handler of `VM::run`; the scope's error first, then the tasks in spawn order; without task errors the error is unchanged). `return`, `break` and `continue` that drop task handles cancel the tasks, then join them: in a process that parsed a `spawn` the compiler brackets the pops with `OP_BREAK` .. `OP_CONTINUE` (break, continue) and emits `OP_SKIP` before `OP_RETURN` (the three opcodes were unused placeholders); `g_hot.earlyExit` is read by the handle destructor. A program without `spawn` has none of these opcodes. Limit: only functions of a process that contains `spawn` text; a handle returned from a helper in a program that never spawns text-wise is not cancelled by `return`.
- **Sanitizers**: ASan + UBSan build (`-DYLANG_SANITIZE=ON`): the 44 conformance programs, 82 ch17 examples (strict copies and book originals) and a stress program (20k channel sends, 5000 tasks, a scope that errors with a sleeping task) report nothing after one fix: `__sanitizer_start_switch_fiber` / `__sanitizer_finish_switch_fiber` around the ucontext switch (`YL_ASAN_FIBERS`); before, every exception thrown on a task stack was reported as a stack-buffer-overflow. LeakSanitizer reports only the AST nodes the process never frees (parser, and the synthesized call of `spawn` in the checker). TSan is not meaningful: one worker thread, no second thread exists.
- **Compiled files**: bytecode format 3 / 4 (see `docs/concurrency.md`): per-chunk capture names; `.yb` has `.capture NAME` lines. Versions 1 / 2 still load, an older ymm refuses 3 / 4 with its recompile message. Written only for programs with `spawn` or closure captures.
- **Cost for programs that never spawn** (VM benchmarks, instructions, phase 3 against the start of phase 3): -0.04..+0.18% (call_loop +0.13, general_fib +0.18, the 11 others within 0.1%); cycles within the +-4% layout noise (loop_while +3.8% one run, -1.0..+0.6% the rest). A first version with the early-exit handlers inline in the main loop cost +0.8..+1.9% instructions on loops and calls; the handlers now share the cold "unimplemented opcode" block.
- **ch17 examples**: the 44 book examples of chapter 17: 0 failed rows in `strict_examples/MANIFEST.tsv` (`atomic_ops`, `transfer_ref`, `aggregate_order` ... classified by the runner; `copy_hook`, `deadlock_lock`, `many_tasks`, `task_failed_error` have hand strict copies listed in `HAND.txt`: the converter inferred `-> str` for `main` from a spawn block, left `__copy__` untyped, and could not name `list[Task[int]]`). `scripts/strict_examples_run.py` knows S0048-S0050 as deliberate errors.
- Next: native tasks through `include/ylang/task_rt.hpp` (the checker already gives every concurrency value a static type, which the emitter needs); `Task.each/map/fold`, `RwLock`, `cancel_after`, detached tasks, priorities (1.1); Windows fibers / macOS ucontext have still never run; epoll for the poll list when it grows large; sockets (when the module exists) use `concWaitFd`.

## Native tasks

Branch `conc/native-tasks` (on `feature-transpiler` after the native task runtime and concurrency phase 3). Owner GO 2026-12-20, one worker (1.0); user documentation: `docs/concurrency.md` ("Native tasks").

- **What is native**: strict files only (`#mode=strict`), Linux x86-64 only (`kNativeTasks` in `src/transpiler/strict_emit.cpp`; elsewhere the strict backend refuses with "concurrency ... is VM-only on this platform" and `ymm -t` keeps the old refusal for dynamic files, so the MSVC / macOS / msys2 jobs see no change). A program that spawns builds with `ymm -t` like any other and links nothing extra: `src/task_rt.cpp`, `src/ctx_switch_x86_64.S` and `src/strict_task_rt.cpp` are sources of `libylang_core` on Linux x86-64 (CMake `enable_language(ASM)` moved before the library; the `ylang_task_rt` target stays for `tests/native_rt`).
- **Emitter** (`src/transpiler/strict_emit.cpp`, everything in `conc*Emit` members and a few hooks): a new kind `K::HD` for the handle types (`ys::tk::Task<R>`, `TaskH` for a bare `Task`, `Channel<T>`, `Mutex<T>`, `Atomic<T>`, `Select`); a list of tasks is a list of cells of handles. `spawn f(a, b)` is emitted from the plain call the checker resolved (`CallExpr::spawnInner`, set in `src/strict_conc.cpp`): the arguments are evaluated in the parent into init-captures, the call runs inside the closure; `spawn<<caps>>: {}` goes through `lambdaExpr` with `spawnLam` (captures are copies, a handle or a `let const` value is shared, a list of lists / strings is deep-copied). The parser's select desugaring (`__select_new`, `recv`, `send`, `wait`, `value`) is matched back into `ys::tk::Select`. `let n = m.lock()` declares a `ys::tk::Guard` and a reference. A program that uses tasks includes `ylang/strict_task.hpp` and starts with `ys::tk::run_main` (the scheduler; the main program runs as the root task on a 1 GB region, tasks on 64 KB stacks). A program that never uses tasks emits byte-identical C++ (checked on the 43 strict benchmark programs against the pre-change `ymm`).
- **Runtime changes in `task_rt`**: `block_on_until` (a wait with a deadline: select `after`, channel timeouts, `sleep`), shield (`set_shield`: a cancelled task in a `finally` is not cancelled again), `ContextHooks` (strict_rt's call depth, stack floor, try registrations and the scope mark are saved and restored at every switch, so each task has its own), a quiescence hook (the VM's `DeadlockError` text and victim: main if blocked, else the lowest task id), `run(root, slot, bytes)` (the main program keeps its big stack), 16 KB of headroom above the guard page (the unwinder needs about 12 KB: without it a `RecursionError` raised on a full 64 KB task stack crashed on the guard page).
- **Budget ticks**: `ys::tk::tick()` (`--g_budget < 0` then a slow path) is the first statement of every loop body (the shared `wrapBody`) when the source mentions `spawn`; the slow path returns at once when nothing else could run, so the counter matters only while more than one task is alive. No tick in calls (a recursion without a loop never yields; the VM counts calls too).
- **Scope rules**: the handle (`ys::tk::Task`, intrusive count) joins when its last reference dies, so the C++ destructor is the scope exit; it is `noexcept(false)` and rethrows the task's failure (the VM raises it at the next safe point). A block that declares a handle gets a `ys::tk::ScopeMark`; `return` / `break` / `continue` set `early` on the marks they leave, and the handles die by cancel then join. A scope that unwinds an error cancels (`std::uncaught_exceptions`) and drops the tasks' outcomes.
- **Not done / differences** (also in `docs/concurrency.md`): `AggregateError` and `e.errors` (a scope with several failures raises the first, a program reading `.errors` is refused), `TaskFailedError`, class instances / dicts / sets / tuples / closures as task values, `input()` (not native in strict files at all), `strict_rt`'s `thread_local`s (copy-hook bookkeeping) are not per task, no tick in calls, macOS / Windows / arm64 (the arm64 switch file assembles but never ran).
- **Determinism**: `--deterministic=SEED` is baked into the program (`ys::set_deterministic` of the runtime: seeded run queue, virtual clock, the 1/4 switch chance at sync points, a seeded `select`). The same seed gives the same output on every run of the executable, but not the interleaving of the VM: the generators and the scheduling points differ (the VM picks from its ready list with its own generator, the runtime with a xorshift step over its run queue). Making them equal would mean the runtime copying the VM's scheduler step by step; not done. The programs of the ch17 lane do not depend on a seeded interleaving, so the lane compares them byte for byte; `tests/concurrency/*` programs that race on purpose (`deterministic_lost_update`) are VM-only natively.
- **Tests**: `tests/concurrency/native.sh` (also `run.sh --native`): the strict ports `strict_examples/book/ch17/*` run by the VM and as `ymm -t` programs, same output; 31 of the 38 build natively and print what the VM prints, 7 are refused at build time with the reason (`aggregate_order` `.errors`, `capture_const` / `copy_hook` / `select_send` objects with hooks, `deadlock_join` a `Channel[Task[any]]`, `lambda_transfer` a closure value through a channel, `task_failed_error` `TaskFailedError`). `scripts/checks_for_change.sh` runs the lane and `tests/native_rt` when the runtime changes. Manifest: the ch17 strict rows were 0 native of 38, now 31 (`strict_examples/MANIFEST.tsv`, problems 0, 2553 native rows of 2623 strict).
- **Cost without tasks**: none by construction (same C++, same header); `scripts/strict_bench.py` on collatz / errors / fib / float_kernel, 5 runs: instructions 210 / 5217 / 100 / 251 Mi against 210 / 5202 / 100 / 251 Mi before (errors +0.3%: `Error::is` has one more compare), time geomean 0.98 (noise).

## FFI 1

Branch `ffi/core` (from `feature-transpiler` at `9baea0b4`, 2026-12-20, D167). User documentation: `docs/ffi.md`; design and the owner's rulings: `docs/ffi-proposal.md` ("Decided 2026-12-20").

- **Declarations**: the parser rewrites `extern "lib" | "alt" [as Name]: { define function f(...) -> T [errno] [as "sym"] }` and `extern struct` into ordinary tokens (`src/parser_extern.cpp`); a function carries `FuncStmt::ffiKey`, a struct class `ClassStmt::ffiKey` (text keys, `include/ylang/ffi.hpp`, `src/ffi_sig.cpp`). `ptr` is a new fixed kind (`FW_PTR`, no arithmetic); `c_int c_long c_size ...` are type aliases everywhere.
- **Checker**: S0051 `ffi-type`, S0052 `ffi-plain-number`, S0053 `ffi-callback` (also a bare function for a `retained` parameter), S0054 `ffi-struct`, S0055 `ffi-unavailable-platform` (WASM guard), S0056 `ffi-call`; W0047 `ffi-raw-pointer`; error type `FFIError` (E0072, appended at the end of the table so no code moved). Rows for the `Ffi` module in `src/strict_sigs.cpp`; the body of an extern function is not checked.
- **VM** (`src/ffi_call.cpp`, libffi optional: `-DYLANG_FFI=AUTO|ON|OFF`): scalars, bool, str in and out (NUL, UTF-8 and NULL errors), `owned_str` with a free function, bytes by reference, `list[scalar]` by copy, `@T` out-parameters, ptr, varargs (`ffi_prep_cif_var`), errno, structs by value / by address / nested / arrays / packed (a packed struct only by address), callbacks (libffi closures; synchronous ones freed on return, `retained` ones through `Ffi.callback`; errors raised in a callback are re-raised by the foreign call; a callback on another thread aborts), the `Ffi` module (alloc with bounds checks, read/write per kind, read_struct, ...). Missing library or symbol: `ImportError` when the block runs.
- **Native** (`strict_emit.cpp`, small functions `ffiPrepare` / `ffiTop` / `ffiBody` at the end of the file; `strict_rt.hpp` `ys::fx::Ptr`, `ys::ffi_rt`): direct calls through function pointers resolved at program start for scalars, bool, str, `str | None`, `owned_str`, ptr and `@scalar`; the `Ffi` module goes through the VM's own code. Library lookup and the error texts are shared with the VM (`ffi::resolveSymbol`, `ffi::msg*`). Structs, callbacks, bytes, lists, varargs and `ptr | None` make `ymm -t` refuse with the reason (left); `--ffi=link` is not built (left).
- **Also fixed**: `.ymc` / `.yb` refused a `bytes` parameter or result type ("bad parameter type": the range check stopped at `FIXED`; `BYTES` was added after it).
- **Cost for programs that never use `extern`**: the 17 VM benchmarks, best of 3, base against this branch, two rounds: all within noise (-0.07 .. +0.05 s, no column moves the same way twice). One extern call (`cos`, VM, through the generated wrapper and libffi) costs about 0.75 us including the loop.
- **Tests** (`tests/ffi/run.sh`, builds `ffitest.c`): `dyn_scalars`, `dyn_structs`, `dyn_callbacks`, `dyn_errors`, `dyn_namespace_varargs`, `dyn_thread_callback`, `strict_basic` (VM and native must print the same), `bad_types`, `bad_ptr_retained`; the dynamic ones also run as `.ymc` and `.yb`. Skipped without libffi or a C compiler.
- Left: native structs / callbacks / bytes / lists / varargs, `--ffi=link`, `ptr[T]` element checking, MSVC (FFI disabled without a vcpkg libffi), `unsafe` blocks (ruled out), the header tool `y-ffi-gen` (another task).


## Concurrency 1.1 API

Branch `conc/api11` (on `feature-transpiler` after the 1.1 design merge). Owner GO 2026-12-20: API features first, at one worker, in the VM. User documentation: `docs/concurrency.md` "Concurrency 1.1 API"; owner answers: `docs/concurrency-1.1-design.md` "Decided 2026-12-20".

- **`RwLock[T]`** (`src/conc.cpp`: `RwRec`, `rwAcquire`, `rwPump`, `rwRelease`, guard `RwGuardRef`): state is the writer, the list of readers and one wait queue of (task, write). Writer preference: a reader enters only when no writer holds and the queue is empty; releases pump the queue (a writer, or every reader up to the next writer). Guards are RefObjects like the `Mutex` guard; the read guard points at `constView` (the value with the const flag, refreshed at each read grant), so a write is the VM's own `ConstError`. `read()` while holding write, `write()` while holding a read guard (no upgrade), or twice, is `DeadlockError`; `try_read`/`try_write` return `None` instead of raising. A cancelled or timed-out waiter leaves the queue and pumps it (readers behind a cancelled writer enter); a grant that arrives in the same turn as a cancel is given back. `Mutex` and `join` deadlock detection moved to one depth-first walk over `waitTargets` (join: the joined task, Mutex: the current holder, RwLock: the writer or the readers), which also fixes the old stale `waitOn` of the second waiter of a Mutex.
- **`cancel_after`** (`Sched::dls`, `TaskRec::dlIt/hasDl/deadlineHit`): a second timer map with the task as target; `fireDue` (real clock at every scheduling decision and budget turn, virtual clock when everything is blocked) cancels the task like `cancel()` but sets `deadlineHit`, so `throwCancelled` raises `DeadlineError`. A pending deadline counts as a timer for quiescence. `DeadlineError` (-3590000) is the last entry of the error table (no code shifts); `errorTypeMatches` and the VM's `catch Error` rule treat the whole `CancelledError` family as "not an Error"; the compiler adds the cancellation shield also to `catch DeadlineError`; the linter no longer calls `catch CancelledError` after `catch Error` unreachable (it was a false warning). The 1.1 design named it `TimeoutError`; that name is the ordinary Channel timeout error, so it is `DeadlineError`.
- **Priorities**: parser `spawn f(x) at low` / `spawn<<caps>> at high: {}` (`Parser::parseSpawnPriority`; `at` is a plain identifier, only after a spawn) produces `__spawn_at(level, ...)` / `__spawn_block_at(level, lam)`; levels 0/1/2 in `TaskRec::basePrio/effPrio`; the ready queue is three deques (`Sched::pushReady/popReady`, aging every 61st pick, `--deterministic` picks at random inside the highest non-empty level). Inheritance: `prioRaise` when a task parks (called from `park`), `prioRecompute` when a wait ends (park exit), at lock release and hand-off; only when `Sched::prioUsed`. The ready deque erase for a boosted task is linear (priorities are rare; the common case is untouched).
- **`Task.each/map/fold`**: static methods of the `Task` class (`g_taskCls->methods`, receiver slot None, arguments from index 2). One loop in the caller, element by element with `checkCancel` + `syncPoint`, each call in a fresh nested `VM` (`callFn`, the pattern of `tryCastDunder`). `items`: `let const` or all-scalar list/tuple as is, else `transferOut` once; elements get the const flag.
- **`Thread.start`**: `g_threadCls`, `spawnImpl(..., thread=true)`: a task whose handle is a `Thread` and named `thread N`; the same methods as `Task` (`addBoth`); `Thread.start<<caps>>: {}` is parsed like a spawn block into `__thread_block`. FFI pinning: TODO comment in `spawnImpl`.
- **Native**: `yrun.cpp` refuses `RwLock[...]`, `Task.` and `Thread.` (unless the file defines its own class of that name) with the VM-only reason, besides the old list.
- **Strict** (`src/strict_conc.cpp`, rows in `src/strict_sigs.cpp`): `RwLock[T]`, `Thread[R]`, `task.cancel_after(num | None)`, `timed_out()`, `__spawn_at` / `__spawn_block_at` / `__thread_block`, `concStatic` for `Task.each/map/fold` (rows `@Task.*`, lambda captures checked like spawn's) and `Thread.start`; a `let` initialised by `rw.read()` is const and a `readGuard` (`VarInfo::readGuard`), the const-write diagnostics on it become S0057 `read-guard-write` (`StrictTc::lastConstWasGuard`, set by `isConstTarget`, used in `err`). Not done: the "items is deeply copied" note, a check that `fold`'s combine function matches, S-codes for `ThreadAffinityError`.
- **Read-path audit** (table in `docs/concurrency.md`): fixed `ClassObject::copyState` / `destructState` (relaxed atomics, one store with the final answer; the header change rebuilds everything); open: cached-function memo tables, `OverloadObject::signatureCache`, the per-chunk inline caches and quickening, `DictObject::refreshModule`, collector marks (needs per-worker design), non-atomic `shared_ptr` counts (design 2.6).
- Tests: `tests/concurrency` `rwlock_basic`, `rwlock_writer_pref`, `rwlock_deadlock`, `cancel_after_basic`, `cancel_after_busy`, `cancel_after_det`, `priority_order`, `priority_det`, `priority_inherit_lock`, `priority_inherit_join`, `task_map_each_fold`, `thread_start`; `tests/strict` `ok_conc_api11`, `bad_conc_api11`.
- Not done / next: a real parallel `Task.each` (needs the native workers), `Thread` as an OS thread (VM refuses: +15-42% on object-heavy code for any thread), priority-ordered hand-off of locks, `Task.effective_priority()` under `--debug-sched`, native runtime parity (`conc/native-tasks` branch handles spawn/Channel natively; RwLock, priorities, cancel_after, Task.each, Thread are not there), TaskLocal.


## y-ffi-gen

Branch `ffi/gen` (from `feature-transpiler` at `6f8c9acf`, 2026-12-20, D171). User documentation: `docs/ffi.md` "Generating declarations: y-ffi-gen". Owner idea: write the header tool in y-- strict mode as a real-world dogfood.

- **Tool**: `tools/y-ffi-gen/y-ffi-gen.ymm`, one strict file (`--release` clean, no warnings): `Source` (reads the `cc -E -dD` text: line markers give the file of every token, `#define` / `#undef` build the macro table), `lexLine`, `ExprEval` (integer constants, precedence climbing), `Parser` (declaration specifiers, declarators with the nested `(*f)(...)` trick, struct / enum bodies, per-declaration error recovery: a `SkipError` drops the broken declaration and the parse goes on), `Gen` (C model to y-- text, struct emission in dependency order, handle detection, `--only` / `--prefix`). It builds natively (`ymm -t`) and prints the same as the VM; 0.07 s for a small header, 0.25 s for `<stdlib.h>`.
- **Runs the preprocessor** through `Os.Exec` (popen, stdout only): `printf '#include <x.h>\n' | cc -E -dD -x c - ...`; the compiler's own errors are fetched with a second run when the output is empty.
- **Not done**: no libclang, so no `sizeof` in constants, no `_Static_assert`, no bit-field or union layout (opaque), no C++ headers, no macros that call functions; a POSIX shell is needed (Windows needs msys2); `#pragma pack` is only reported; integer constants stop at 63 bits; the output is for human review, not for blind use (the `ptr` vs array vs out-parameter choice is a guess that is marked).
- **Language and library gaps found by writing it** (for the owner; none fixed here): see `report.md` "y-ffi-gen (D171)".
- **Tests**: `tests/ffi_gen/run.sh`.

## strictify

`ymm strictify file.ymm` (docs/strictify.md): dynamic `.ymm` to `#mode=strict`, written in strict y-- (`tools/strictify/strictify.ymm`, about 1700 lines, `--release` clean, builds natively with `ymm -t`).

- **Method**: a probed copy of the program (parameters, returns, lets, appends, index assignments, plain assignments report the type they saw) runs on the VM; the types go into the source; `ymm -c` errors drive a repair loop (candidate types, `T | None`, widening); a final run of original and result compares the output and widens variables that changed type at run time. What stays red is marked `~ strictify: review: ...`, guesses are marked `guessed ...`, exit status 1. No new ymm flag was needed: the diagnostics (`error[Sxxxx name]: msg` plus `--> file:line:col`) carry everything the repair loop uses (`--dump-types` exists but was not needed).
- **Corpus** (`tests/strictify/corpus.py`: the 2562 strict rows of `strict_examples/MANIFEST.tsv` that are not in HAND.txt, output compared with the original): 2498 pass = 97.5% (to_strict.py's committed versions pass by construction: 100%). On a random 120-row sample the fresh runs are equal: strictify 119, to_strict.py 119. Failures: 22 S0017 (a name that holds `None` or a node, then another type; cyclic structures in the GC chapter), 20 S0004 (parameters of functions the run never calls: library modules, higher-order function parameters), 12 output differs (bigint / int-width details, `b11`-style programs), 4 S0023 (`set()` / nested `{}` never filled), 3 S0005, 1 S0007, 1 S0032, 1 timeout (a 100000-line file: the scan runs on the VM; the native build is much faster).
- **Could it replace to_strict.py?** For the pipeline not yet: to_strict.py is 2.5 points higher on the hard rows (function-typed parameters, typed callers, `Type mismatch` widening of more kinds, element types of nested containers, importers of modules). For users yes: it is a shipped tool, needs no Python, keeps comments, and marks what it cannot do. Closing the gap is mostly function types (`function[(int) -> int]` from the arguments at the call sites) and running importers for modules.
- **Native**: `ymm -t tools/strictify/strictify.ymm` builds (about 70 s) and prints the same; `ymm strictify` uses a native `ymm-strictify` next to `ymm` first.
- **Tests**: `tests/strictify/run.sh <ymm>`.


## Fixes 14

Branch `strict/fixes14` (from `feature-transpiler` at `676382be`, 2026-12-20, D172). Eleven owner rulings, from the gaps found by writing `tools/y-ffi-gen` in strict y--. User documentation: `docs/std-streams.md` (streams, `Os.Run`, str twins), `docs/ffi.md` (varargs).

1. **Strict extern varargs.** `src/parser_extern.cpp` declares the `...` of an extern function as `*args: int8 | int16 | int32 | int64 | uint8 | uint16 | uint32 | uint64 | float32 | float64 | bool | str | ptr` in a `#mode=strict` file (the parser has `strictFile`, set next to `checkFallOff`); dynamic files keep the untyped `*args`. A plain `int` argument is refused statically (a literal that fits `int32(7)`-style types is taken as the width the union gives it; `docs/ffi.md`: variadic arguments need a fixed-width type). `y-ffi-gen` emits varargs functions in strict output (the skipped-comment workaround is gone); `tests/ffi_gen` cases and `e2e_vm` updated, `tests/ffi/strict_varargs` (no-native: the native backend still refuses FFI varargs).
2. **"Program finished successfully ..." on stderr.** `src/yrun.cpp`: stdout is flushed, then the line goes to stderr. `--quiet` / `-q` or `YMM_QUIET=1` drops it. Exit codes are unchanged. Tests that merge `2>&1` (`tests/run.sh`, `tests/strict/run.sh`, ffi) see it where they saw it before (the flush keeps the order); `example programs/run_examples.sh` runs with `--quiet` (it demands an empty stderr).
3. **More than 256 names and constants in one function.** New instruction `OP_WIDE hi, <instruction>`: the name operand (a constant index) of the next instruction is `hi*256 + operand` (GET/SET/DEFINE/REF_VAR, GET/SET/REF/INC_PROPERTY, INVOKE, DEBUG_NAME, CLASS_FIELD, CHECK_TYPE); limit now 65536. The compiler emits it only when an index passes 255, so smaller programs are byte-identical. `.ymc` / `.yb` format versions 5 (= 3) and 6 (= 4) are written only for such a program (`g_ymcNeedsWide`); readers accept 1-6; the verifier (`src/assembler.cpp`) and the instruction-length table know the prefix. Found while testing: two fused compare instructions (`while i < N`, `for ... i < N`) wrote their constant index unchecked (now not fused past 255 constants), and more than 256 locals (temporaries count) in one function silently wrapped a slot onto another variable: now `E0033 RangeError` naming the first local over the limit (`tests/locals_limit`). `tests/wide_names` runs source, `.ymc` and `.yb`. The typed-declarations limit (E0033, 256 different types) is unchanged.
4. **`skip` in while / do-while / counting for.** A plain `skip` (or `skip 1`) is `continue` there; `skip n` with n > 1 stays `E0003 ControlFlowError` (no iterator to move). VM (`src/compiler.cpp`), old native backend (`statements.cpp`), strict native (`strict_emit.cpp`). `tests/skip_in_while`, `tests/strict/native/skip_while`.
5. **`import f from "m.ymm"` next to the importing file.** Lookup order: the folder of the importing file (the main program counts: `vm.moduleDir` is set to the script's folder, a module's to its own), then the working directory, then installed libraries. The strict checker already did this. The old native backend bakes the source folder into the generated import (`transpiled_vm.moduleDir`), the strict native backend embeds modules at build time. `tests/run.sh` runs a plain and a strict program, and a `.ymc`, from another folder.
6. **Backticks inside a block comment.** A fence of three or more backticks closes at the next run of at least as many (`` ``` a ` b ``` ``); one or two backticks keep the old meaning (so `` `` `` is still an empty comment). Both scanners (`lexer.cpp`: the tokenizer and the `#mode` pragma scan). `tests/comment_fence`.
7. **`c_char('a')` / `c_char(97)`**: a native constructor giving an `int8` (a one-byte string gives its byte, a number goes through the same checked conversion as `int8(x)`); strict signature `c_char(any) -> int8`; strict native runs it. `tests/c_char_ctor`, `tests/strict/native/c_char_ctor`, `tests/ffi/strict_varargs`.
8. **Standard streams.** `System.stdin` / `stdout` / `stderr` (native `InStream` / `OutStream` objects), `Os.Run(command) -> (out, err, code)`. Strict types `InStream` / `OutStream`, native strict and old native backend run it. Details and the decisions (no `sync`, `Os.Exec` unchanged, a tuple result) in `docs/std-streams.md`. `tests/std_streams`, `tests/stdin_streams` (piped input, run by `tests/run.sh`), `tests/strict/native/std_streams`.
9. **Const safety.** (a) `W0044 never-changed` (`ConstLint`): `if st.fields[0] is Field as g: { g.mark() }` changes the object that `st` holds; `st` was reported as only read and `ymm fix` made it `const`, then the run raised ConstError. An `as` binding now records the name it came from; the name counts as changed when the binding is (a `$` binding is a copy and does not). (b) The strict checker refuses a method that provably writes to `self` (a store into `self.x`, `self.x[i]`, `self.x++`, `delete self.x`, a mutating list/set/dict method on a field, a call of another such method of the same object or of a field's class) when the receiver is const or reached through a const name (`for const f in xs: { f.mark() }`): `S0026 const-write`, the whole chain is followed through `self.method()` calls (`StrictTc::methodMutatesSelf`). Not covered: a mutation through a function argument (`touch(f)` binds a copy), a method that writes only under a condition is still refused (the checker does not run the code). `tests/lint_never_changed_as`, `tests/strict/bad_const_derived`, `ok_const_methods`.
10. **Lint `W0048 dropped-mutation`.** A list / set / dict parameter (untyped or typed as one) that the function only changes (`.append` ..., `p[i] = v`, `delete p[i]`) and otherwise never mentions is a copy: the change is lost. Silent when the name is used in any other way (read, returned, stored, passed on, captured by a lambda, reassigned), for `@p` and `const p` parameters, and for method names that a user class defines. Four existing tests that show copy semantics got the new warning in their expected files. `tests/lint_dropped_mutation`.
11. **Str twins.** 42 methods (`upper` -> `uppered` ... `resize` -> `resized`), the table in `include/ylang/str_twins.hpp`, documented in `docs/std-streams.md`. Runtime: `Resolve_methods` runs the original on a copy. Strict: the checker rewrites the twin call to `($s).upper()`; a mutating str method on a const string is `S0026` with the twin named in the hint. `tests/str_twins`, `tests/strict/native/str_twins`, `tests/strict/bad_const_str_mutating`.

Not done: native strict programs that use FFI varargs (still refused); `System.stdout` as a seekable FileStream; a flow-sensitive version of the const-method check.

## Concurrency 1.2

Done (branch `conc/v12`, D175): the 1.1 API in strict native programs (RwLock, cancel_after / DeadlineError, `at` levels with inheritance, Task.each/map/fold, Thread.start), Linux arm64 and macOS backends of the native task runtime, per-task depth counters, a TSan target for the runtime tests. Details: `docs/concurrency.md`, "Concurrency 1.2".

Open, in the order the owner ruled (concurrency 1.1 rulings, 2026-12-20):
* **Multi-worker native runtime** (workers = hardware threads, `--workers N` / environment override, `--deterministic` forces one worker, work stealing or one shared queue), real OS threads for `Thread.start`, thread-safe `Channel`, `Mutex`, `RwLock`, `Atomic` (today they are plain data under one worker). Not started. What it has to change, found while reading the code: `src/task_rt.cpp` keeps one global `Sched S` (run queues, timers, epoll, stack pool, live list) and `g_budget` / `g_stack_limit` as plain globals; `strict_rt.hpp` has per-program globals that every worker would need its own copy of (`depth`, `stack_floor`, `try_regs`, `g_pend`, the `disp_depth` and `nest_depth` counters, the GC and the node pools that `op` / `sp` assume single threaded); `ys::tk::Ref` and `RcBase` counts are plain ints; `ys::sp` is `std::__shared_ptr<T, _S_single>` on libstdc++ by design.
* **Refcount options to measure first** (owner: measure, then a shared-bit count; all-atomic only as an internal milestone): not measured here because there is no second worker to make the numbers mean anything; the plan is a counter whose low bit marks "shared between workers" (set when a value crosses to another worker: channel send, task argument, `@const` capture), plain increments on unshared values, atomic ones on shared.
* **RwLock audit with TSan**: the VM table in `docs/concurrency.md` ("Read paths and hidden mutation") still lists open rows (cached-function memo tables, overload signature cache, chunk inline caches, module-dict refresh). The native read path (`ReadGuard`) hands out `const T&`; reading a flat value writes nothing.
* **FFI handles pinned to the opening thread** (`ThreadAffinityError`): needs real threads.
* **Windows**: fibers (`CreateFiber`, `SwitchToFiber`) for the switch and `WaitForMultipleObjects` / waitable timers for the waits behind the `YS_CTX_*` / `YS_IO_*` switches in `include/ylang/task_platform.hpp`; `ymm -t` refuses concurrency there until then.
* arm64 and macOS need a CI run (`tests/native_rt/run.sh`, `tests/concurrency/run.sh --native`): the code was written without a machine of either kind.
* `RwLock.try_read/try_write` natively (a `T | None` result needs the strict backend's optional of a handle value), native `Task.map` of a `list[str]` result, `Task.each/map/fold` over `list[str]` items, `RwLock[T]` of a dict or object.
## Generics v4

Branch `generics/v4`, user text `docs/generics.md` ("Version 4", "v4 decisions"), report entry "Generics v4 (D174)".

- Code: `src/strict_generic.cpp` (`has` operator constraints: `hasMissing`, `hasOperation`; test narrowing in `genericTestType` / `decideTest`; `withoutGenericMethods` records `erasedMethods`), `src/strict_calls.cpp` (`widenErased`, variance message, namespace generic calls), `src/strict_types.cpp` (field `viaTvar`, `has` in `resolveSpec`, `hiddenFuncs` for helper functions, `mismatch` variance), `src/strict_expr.cpp`, `src/parser.cpp` (`parseTypeBound`, namespace-import probe), `src/transpiler/strict_emit.cpp` (names through `dn`, `__function_count__`, namespace call), `src/yrun.cpp` (`hasGenerics` also for the namespace form).
- New code S0058 generic-variance (positional table in `src/strict_check.cpp`, text in `src/explain_text.cpp`); S0045 now only for tests the checker cannot read.
- Tests: `ok_generic_has` / `_tests` / `_float_slots` / `_names` / `_namespace` / `_import_helper`, `bad_generic_has` / `_variance`, native twins `generic_has` / `_tests` / `_float_slots` / `_names` / `_namespace` / `_import_helper` (module `mod_gen_helper.ymm`); `bad_generic_narrow.expected` changed (the collection and downcast cases are accepted).
- Perf: only the checker and the emitter changed; the VM and the compiler are untouched (see the numbers in the final report of the task).
- Not done: see the report entry (5a, helper classes, namespaced generic classes as types).

## Generics v4.1 and modules

Branch `generics/v41` from `feature-transpiler`, user texts `docs/modules.md` and `docs/generics.md` ("Version 4.1"), report entry "Generics v4.1 and modules (D178)".

- `#module` pragma: `scanPragma` (`src/lexer.cpp`, `PragmaInfo::module`), checks in `moduleDiagnostics` (`src/strict_check.cpp`: S0060 module-main, S0061 module-name), refusal of run / build in `src/yrun.cpp` (ModuleError E0074), the `.ymc` flag bit 4 / `.yb` line `.module` (`src/serialization.cpp`, `src/assembler.cpp`, same format version), no `missing-main` lint (`lintModuleFile`).
- Access sections: the parser (`Parser::parseStmtRecovering`, top level only) sets `privateNames`; the VM module loader keeps them in `ModuleInfo::privateNames` (export dictionary, `import *`, `import x from`, `m.x`, `m.x()` all refuse or skip); the checker keeps them in `StrictModule::privateNames` and `StrictModuleSource` (S0062, `m.keys()` natively).
- `m.Stack[int]`: parser (`parseTypeSpec` drops a module qualifier), checker (`strict_calls.cpp`, the module method-call branch builds a constructor call of the generic class), emitter (`methodCall`: a `Resolved::Constructor` result on a module value is the constructor of the instance). `gen::isImportedOrigin` makes the helper lookup work for namespace-form instances.
- None-first `T` field: `TypeSpec::strictTvar` and the two lock-bit sites of `src/compiler.cpp`.
- Tools: `tools/y-ffi-gen` (`#module`, `#public:`), `tools/strictify` (`#module` first line, no probe run).
- Not done: 5a (cell-returning generic instances, see `docs/generics.md` "5a is still open").
- Tests: `tests/module_*.ymm` (VM), `tests/run.sh` driver checks (module run / -c / .ymc / -t refusals, main, name, plain-file sections), `tests/strict/ok_module_private`, `bad_private_*`, `bad_module_main`, `bad_access_section_plain`, native twins `generic_ns_class`, `generic_none_field`, `tests/strictify/cases/module_sections`, regenerated `tests/ffi_gen/cases/*.expected`.


## Generics v5

Branch `generics/v5` from `feature-transpiler` (e5971820), user text `docs/generics.md` ("Version 5", "v5 decisions"), report entry "Generics v5 (D180)". The VM, the compiler and the runtime are untouched.

- 5a (cell twin): `src/transpiler/strict_emit.cpp`. `FnInfo::cellTwin` is decided after the plain functions are prepared (`twinShared`: an element of a list of cells, a boxed variable, or another twin's result; the name must be in `riskyResults`; generic instances that are plain functions only, repeated until nothing changes). `emitFunc` emits the body twice, the second time with `cellMode` (name `<cpp>__cell`, result `ys::Cp<T>`: the shared return is the cell of `ys::at` (the text of the value read without its `ys::dr(...)`), a boxed variable's cell, another twin call, any other value `ys::mkc<T>(value)`). The use sites call `twinCell` (the same `bindCall`, another name): `handle()` (list element), `methodCall` and `indexExpr` through `withTwinRecv` (the call is made once into a named cell, the receiver is a synthetic variable `__twN` bound to `*cell`, the original node is swapped back afterwards), `assign()` for `first(xs)[0] = v`. `twinKept` (filled by `computeRisky`: list elements, receivers, index bases, `?:` branches, comprehension elements, `and` / `or` operands, returned and stored values) makes `callExpr` refuse (never copy) a twin call that no site took; `twinOk` lets the value version of a twin return another twin's value.
- Helper classes: `StrictTc::hideModuleClasses` (`hiddenClasses`, looked up first by `findClass` while `inImported`, plus `hiddenFuncs` entries of kind Class so `Node(1)` resolves). Namespace-form bare names: `gen::bareAlias` (`State::bare`, filled by `addImported` with an alias), used by the call path in `strict_calls.cpp`.
- Defaults: `typeDefaults` on `FuncStmt` / `ClassStmt` (parser, both loops; a default may name an earlier parameter: `tvars` grows while the list is parsed), `GenericDecl::defaults` / `minArgs()`, `StrictTc::defaultArg` / `completeTypeArgs`, used by the type position (`resolveSpec`), `genericValue`, `genericCall`, `genericOverloadCall`, `genericParents` and `inferGeneric` (an unbound parameter takes its default).
- Named constraints: `Parser::parseConstraintLine` / `parseConstraintBody` / `parseTypeBound` (`constraintDefs`, found by a pre-scan in the constructor and copied into `GenericSrc` so an instance parses `[T: Num]` again). A duplicate or a clashing name is recorded in `errors` (not thrown: the line is already consumed).
- No new E- or S-code (S0042, S0046, S0047 and E0008 carry the new messages).
- Tests: `ok_generic_cell`, `ok_generic_v5_ns` / `_named` / `_clash` / `_private` / `_defaults` / `_constraints`, `bad_generic_v5_private` / `_defaults` / `_default_order` / `_constraints` / `_constraint_names` / `_method_default`, `refused/generic_cell_returned`, native twins `generic_cell`, `generic_v5_ns` / `_named` / `_defaults` / `_constraints` (module `mod_gen_v5.ymm`, `mod_v5_private.ymm`).
- Not done: twin for methods of generic classes (the `retFld` path would be the place), `m.g()` of a module inside itself, defaults for generic methods, `f[int]` as a value for a bare name inside an instance of the namespace form.


## Stdlib 2

Branch `stdlib/v2` (D176), owner request 2026-12-20. User text in `docs/stdlib-2.md`.

1. **Regex on PCRE2.** `src/stdlib/regex_pcre.cpp` replaces `std::regex` for every backend (the VM module, strict native and the old native backend all call `ylt::Regex*` in `libylang_core`). PCRE2 was chosen over RE2 (needs abseil, no back-references or lookaround, a much heavier build) and a hand-written engine (a backtracking engine without JIT would still be 5 to 20 times slower than PCRE2-JIT and would have to be maintained). CMake uses a system `libpcre2-8` when there is one, else fetches PCRE2 10.44 and builds it static with JIT (`YLANG_FETCH_PCRE2=ON` forces the fetch). It is linked privately into `libylang_core`, like replxx, so native programs need nothing more on Linux and macOS; where `libylang_core` is a static library (Windows) the PCRE2 library must be next to it, as replxx is. Patterns are compiled once per thread and cached (512). Matches are searched with `PCRE2_NOTEMPTY_ATSTART` after an empty match, which gives the same empty-match results as before (`tests/transpile` and the book programs are unchanged). Differences from the ECMAScript flavour are listed in `docs/stdlib-2.md`; the one old test that expected `(?i)` to be an error now uses another bad pattern (`tests/bugfix4_runtime_errors`).
2. **New Regex functions:** `span`, `spans`, `find_iter`, `named`, `count`, `split`, `replace_with` (callback through `callFunctionFromNative`, a small wrapper added at the end of `src/conc.cpp`), `escape`; `replace` gained `$&`, `` $` ``, `$'`, `$<name>`, `$$`.
3. **Gaps of D171 / D173:** `Os.Exists(path)`, `Os.Remove(path, missing_ok)`, `System.Argv()`; `Os.Run` (D172) already returns the exit status. `str.join` was not added (the form is `list.join(sep)`).
4. **New modules** (`src/stdlib/stdlib2.cpp`, `src/stdlib/json.cpp`): `Process`, `Hash`, `Encoding`, `Csv`, `Json`, `Itertools`, `Collections`; plus `Os.Walk/Glob/MTime`, `Time.Parse`, `Random.Seed`, `Math.Isqrt`. They are plain functions over str / list / dict / tuple, so no new checker type was needed; the strict signatures are in `src/strict_sigs.cpp` ("Stdlib 2" block) and the strict native backend reaches them through the boxed `ys::call_mod` path.
5. **Speed:** `formatNumber` (float to text: `string(x)`, `println(x)`) now builds the text straight from `std::to_chars` (no `snprintf`/`strtod` round trips). Identical to the old function on 11 million doubles and float32 values, including every power of two (powers of two still take the old loop, where the interval below is narrower). `scripts/bench/stdlib_bench.ymm` has the micro benchmarks.
6. **Tests:** `tests/stdlib2_regex`, `tests/strict/native/sl2_regex_gaps`, `sl2_modules`, `sl2_extras`, `sl2_json` (VM output equals the native output).

Not done: Process handles (spawn without waiting, pipes, kill), `Deque` / `DefaultDict`, datetime objects, seeded generator objects, a buffered FileStream write (every `write` flushes, which other readers of the file depend on), `str.join`. Windows: `Process.run` has a `CreateProcess` path that was not compiled here; the PCRE2 link for a static `libylang_core` is not tested.


## Concurrency workers

Done (branch `conc/workers`, D177): the native multi-worker task runtime (`docs/concurrency-workers.md`): workers = hardware threads, `--workers=N` / `YMM_WORKERS`, `--deterministic` one worker, pinned tasks with stealing of unstarted tasks, one scheduler lock, atomic handle counts, thread-local `strict_rt` globals, TSan/ASan stress runner, benchmarks.

Open:
* **Speed of communication.** One global scheduler lock: message and lock bound programs are slower than with one worker (`pipeline` 0.58x, `mutex_contention` 0.02x on 12 workers). Per-object locks for channels and mutexes, a worker-local fast path for a channel whose two ends run on one worker, `spawn`+`join` placement on the parent's worker, a lighter `spawn`.
* **Programs that stay on one worker** (`mtUnsafeCode`): the VM bridge (dict, set, unions, vectors, bytes, FileStream, json), big ints, classes with destructors or cycles (their registries and the collector are global), `input()`, `exit()`, FFI. Each one needs per-worker or locked state (the `DReg`/`CReg` registries per worker with an atomic sequence number is the plan) before the gate can drop it. FFI affinity (`ThreadAffinityError`) is trivially true while FFI programs run one worker.
* **Started tasks do not migrate.** A worker with a long queue of started tasks cannot give them away. Only a measured need justifies migration (it makes every `thread_local` access in inlined code suspect).
* `Task.each/map/fold` are still plain loops; a parallel version over the workers (chunks as tasks) is straightforward now. `@const` captures of flat lists are copies per task (shared-bit sharing is the follow-up for huge constants).
* Priorities are per worker queue; a global ordering across workers is not built. `Thread.start` is a task (no OS thread of its own).
* A failing task joined by two tasks at the same moment rethrows one `ys::Error` object in two threads (the error payload `sp` count is non-atomic): rare, not fixed.
* arm64 and macOS: the multi-worker code is platform independent but has only run on Linux x86-64 (and `portable` mode); the CI jobs have to confirm it.

## Concurrency 1.3

Done (branch `conc/v13`, D181): detached tasks (`spawn detached<<f(x)>>`, VM and native), the library wait hook `concWaitFdFor` / `concCanYield` and `SocketError` (E-code), the `ymm strictify` hint in the VM-only native refusal, `--workers N` accepted by the VM (still one worker), the shared-error race fix.
The `Socket` library (repository `y-lib-httplib`, branch dev) yields inside tasks, resolves names on a helper thread, has `read`, `read_line`, `write`, per-call `timeout`, `connect_tls`. User text: `docs/concurrency.md` "Concurrency 1.3".

Open (not built in 1.3):
* **VM with several workers (`--workers N`).** Still not started (owner ruling: the VM default stays one worker at today's speed; the flag is accepted and ignored). To do, in this order: atomic counts only while a second VM thread exists (a second thread makes every `std::shared_ptr` atomic, 15 to 42 % on object code, so it must stay behind the flag); then the open rows of "Read paths and hidden mutation" in `docs/concurrency.md` (function memo caches, `OverloadObject::signatureCache`, `Chunk` attr / global caches and quickening, `DictObject::refreshModule`, the collector's lists, `InstanceObject::fields`); the interpreter's one-per-process state (the module loader, the C-stack depth counters, `concSchedulerState`); one VM stack per worker. The native runtime's pinned-task design (`docs/concurrency-workers.md`) is the template. No subset was landed: two VM threads are not safe with part of it.
* **Windows native tasks**: written in 1.3 (fibers, WSAPoll, vectored exception handler, `-DYLANG_WIN_FIBERS=ON`, job `.github/workflows/windows-tasks.yml`), **untested until that job is green**. To do when it runs: fix what CI shows; `wait_fd` on a non-socket handle (pipes, console) would need `WaitForMultipleObjects` or IOCP; MSVC support (the backend needs GNU `thread_local` and `cxxabi.h`); decide whether to turn `YLANG_WIN_FIBERS` on by default once green.
* **Worker performance**: placement and stealing were redone (`docs/concurrency-workers.md` section 11): `pipeline` 0.58x to 0.90x, `mutex_contention` 0.02x to 0.50x, `spawn_only` 0.83x to 0.91x, `par_map` 4.15x kept. Not built: per-object channel and mutex locks and a same-worker channel fast path (the remaining cost is the uncontended global lock, about 40 ns per operation, taken as soon as several workers run); a "one worker until the first steal" mode (needs the lock scopes of parked tasks to survive the flip). The goal "no worse than 1 worker" holds for `no_spawn` only.
* **Parallel `Task.each/map/fold`**: native, done for lambdas with no captures (4.8x on 12 workers) and, since 1.4, for lambdas that capture only scalars; closures that capture a list, dict, object, cell or `@x` keep the plain loop. The VM keeps the plain loop.
* **Checker note "items is deeply copied"**: done as the typed warning W0049 `copied-task-items` (`StrictOptions::warnings`; shown by `ymm file.ymm`, not by `ymm lint`; native builds with flat lists never trigger it).
* **FFI handle pinning** (`ThreadAffinityError`): done in 1.4 for the VM (the thread identity of a task, `src/conc.cpp`, checked in `callForeign`, `src/ffi_call.cpp`); natively nothing can be pinned (`extern` blocks are top level).
* `Socket` inside tasks is VM only: a native program reaches a library through the VM bridge, where no task exists. `select` polls in 2 ms steps while it yields. Windows: the calls block (no waiting list).
* `spawn detached<<...>> at low` (a level for a detached task) is not a form yet.

## Concurrency 1.4

Done (branch `conc/v14`, D185): per-object locks (`Channel` lock, lock-free uncontended `Mutex`, a private wake list for tasks of one worker), a spin scheduler lock, batch stealing from the front and only when tasks outlast a hand-off, O(1) removal of a finished task from its scope (`spawn_only` 2.0 s to 0.27 s on one worker),
parallel native `Task.each/map/fold` for lambdas that capture scalars (and a fix of the fold split), OS threads for native `Thread.start`, `ThreadAffinityError` (VM), the `ffi` run flag. Details: `docs/concurrency-workers.md` sections 12 to 14, user text in `docs/concurrency.md` and `docs/ffi.md`.

Open:
* **(1.4.1, D192: solved by a lazy pool, `docs/concurrency-workers.md` section 15: 0.97x.) `spawn_only` was 0.5x to 0.8x on 12 workers against 1 worker** (100,000 tiny tasks): every thread-safe operation costs (atomic handle counts, libstdc++'s atomic `shared_ptr` once a second thread exists, the scheduler lock around spawn / finish / pick), about 0.3 us per task, and the tiny tasks are not worth stealing. A per-worker run queue lock (the scheduler lock is still taken by spawn, task end and every scheduling decision) and a "one worker until the first useful steal" mode are the way to close it.
* **`RwLock` and `join` keep the scheduler lock** (their state is read by the deadlock search and the cancel logic under it); a per-object `RwLock` would need those readers to take the object's lock too.
* **VM threads**: `Thread.start` in the VM is a task, so the VM cannot show two threads at once; `ThreadAffinityError` is decided from the task's thread identity there.
* **Nested `extern` in the native backend** (a block inside a function) is refused, so natively no FFI handle can be opened inside a thread; when it is supported the thread identity of a native task is its OS thread (`Sched::solo`).
* **Pool tasks of a thread's children**: the tasks a `Thread.start` thread spawns stay on the thread (they are not stolen); a thread that wants parallel chunks has to start threads.

## Concurrency 1.4.1

Done (D192): the pool and the scheduler lock start only when tasks outlast a hand-off (section 15); `child.close(grace)`.
Open:
* **A per-worker run-queue lock** (the ruling asked for one) is not built: with the lazy pool nothing measures a gain (spawn, task end and scheduling take no lock in a program of tiny tasks, and one lock hold per task is under 1 % of a task that outlasts a hand-off). It would touch `steal`, `kick_idle`, `nudge`, the deadlock search and `all_quiet`.
* **Two workers, tasks that never tick** (`Task.map` over 2 chunks): the pool starts when the first chunk ends, so 2 workers give 1.0x (D185 had 1.28x). An asynchronous start would need a safe point inside worker 0's running task.
* **`mutex_heavy`** (one hot mutex) stays below 1 worker (0.26x), by ruling.

## Concurrency 1.5

Done (D195): file I/O on helper threads (VM and native), the library wait hook for native tasks (`wait_fd_for`), nested `extern` in native programs and native `ThreadAffinityError`, stealable children of `Thread.start` threads. Details: `docs/concurrency.md` "Concurrency 1.5", `docs/concurrency-workers.md` section 16.
Open:
* **A native program that uses a library (`ys::V`) still runs on one worker.** The hook parks the task, so sockets and files no longer block the program, but the bridge is not safe for two workers. Needs: a bridge lock around every entry that touches `boot()` / a library instance, dropped while a task parks (the hook knows where), an audit of the `V` helpers and of `run_exit_destructors` / `DReg`, and a rule for library callbacks into y--. Then `mtUnsafeCode` can stop counting `V` for programs whose V use is library objects only.
* **`RwLock` per-object lock and `join` off the scheduler lock.** The holders of a `RwLock` (`writer`, `readers`) are read by the deadlock search and priority code under the scheduler lock. The plan: an `ObjLock` for the queue and a small leaf spin lock (`hold_mu`) for the holders that `targets()` takes (order: scheduler lock, then `hold_mu`; the object lock may take `hold_mu` too, never the reverse), `Waiter::wl.olk` pointing at the object lock as `Channel` does; join keeps the handle state in `JoinState` and its cancel/deadline logic under the lock. Nothing measures a gain (no benchmark uses a `RwLock`), so it was not built blind.
* A native task cannot hold a library object (only int, float, bool, str, flat lists): a server that hands a connection to a worker task needs a handle table or a channel of ints. A library *property* (`addr.port`) is refused natively.
* `FileStream` reads of pipes other than `read_line`, and `Os.ListNames` of a file, `Process` pipes: still blocking.

