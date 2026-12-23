# Native integration N8 (D204): built-in methods without the VM bridge

Before N8 a strict native program took almost every method of `str`, `list[int]`, `list[float]`, `list[str]`, `dict` and `set` through `ys::mcall`: the receiver became a `ys::V`, the VM's method ran under the bridge lock, the result was converted back. After N8 the common methods are plain C++ (`include/ylang/strict_rt_methods.hpp`, `src/strict_rt_methods.cpp`, emitter `src/transpiler/strict_emit_methods.cpp`). The runtime reuses the VM's own code where it exists (`include/ylang/pystring.h` is shared: `upper_inplace`, `lower_inplace`, `strip`, `count`, `index`, `chars`, `ljust` ... are the VM's functions) and mirrors `src/methods.cpp` / `src/methods_ext*.cpp` line by line elsewhere. **Errors are raised by the VM's own method** on the same value (`vm_raise`, `lraise`, `draise`, `sraise`), so type, text, line and column are the VM's by construction; only the success path is native.

Switch: `YMM_NO_METHODS=1` makes the emitter write the old bridge code (A/B for benchmarks and fuzzing). A program that calls none of these methods emits the same C++ as before (the header is included only when `ys::sm::` is used).

## Inventory

State = how the method is emitted now. "native" = plain C++ (no `ys::mcall`, no lock, no `V`). "bridge" = `ys::mcall` / `call_func` / `call_method`. Corpus numbers: programs (of the 3 778 `.ymm` files under `strict_examples/` and `tests/strict/native/`, 3 717 native) that still contain a bridged call of that name, measured with `YMM_NO_METHODS=1` (before) and without (after). 426 programs had a bridged method before, 178 after.

### str (receiver `str`, any place: variable, element, field of the shapes the old code took)

| methods | state |
|---|---|
| `split()`, `split(str)`, `lines`, `words`, `chars(...)`, `find(str[, int])`, `rfind`, `index`, `count(str[, int, int])`, `startswith`/`starts_with`, `endswith`/`ends_with`, `contains`, `isalpha is_alpha isalnum is_alnum isdigit is_digit isspace is_space isupper is_upper islower is_lower isdecimal isnumeric is_numeric`, `partition`, `rpartition` | native (before: bridge; corpus 0 after) |
| `upper lower capitalize casefold` (with or without a literal `false`/`true`), `title`, `swapcase`, `strip lstrip rstrip` (chars, literal bool), `trim trim_left trim_right`, `ljust rjust center` (fill, literal bool), `pad_left pad_right`, `zfill`, `repeat`, `replace replace_first replace_last`, `remove_prefix remove_suffix`, and every twin (`uppered`, `trimmed`, `replaced` ... : the checker already rewrites them to `($s).upper()`) | native |
| `join` on `list[str]` and `list[int]` | native |
| `reverse sort insert remove append truncate indent dedent wrap squeeze snake_case kebab_case camel_case slug escape unescape between before after to_int to_float split_at char_codes bytes ascii levenshtein is_palindrome common_prefix resize reserve`; a `modify_original` flag that is not a literal; a width / count beyond 500 000 000 | bridge |

### list[int], list[float], list[str] (the element types the backend holds natively; `K::LI`, `K::LF`, `K::G` of `str`)

| methods | state |
|---|---|
| `first last sorted([rev]) reversed index count min max` | native (`reversed` / `sorted` of `list[str]` were already) |
| `sum average` (`list[int]`, `list[float]`; int overflow goes to the VM's BigInt) | native (N9: the VM returns `0.0` for an empty typed `list[float]`) |
| `insert remove pop(i) extend reverse unique sort([rev])` as a statement on a variable | native |
| `map select reject find fold sort_by` with a lambda or function value | native: the callback is a direct C++ call; the walk is over a snapshot, as in the VM |
| `enumerate zip pairs take drop transpose windows chunk flatten partition group_by count_by max_by min_by sorted_by binary_search diff cumsum compact dedup rotate swap fill shuffle sample scan flat_map reduce any all (functions) heaps`, in-place methods used as a value (`let b := xs.sort()`), `sort(rev, mod, cmp)` | bridge |
| lists of other elements (tuples, lists, objects, bool, bigint, unions): `first last sorted map ...` | bridge (the one that remains: "the element type is not native") |

### dict, set

| methods | state |
|---|---|
| dict `get keys values items sorted_keys sorted_by_value clear` | native before N8 |
| dict `has_key has_value is_empty update merge pop pop(k) get_or_insert find_key copy` (`dict[int \| str, int \| float \| str]`) | native |
| dict `get_default select reject partition map filter_keys filter_values map_keys map_values merge_with invert key_of_max key_of_min count all any to_list` | bridge |
| set `add remove discard pop clear union ... is_empty join copy` | native before N8 |
| set `min max sum select reject find any all All_Of Any_Of None_Of One_Of` (`set[int]`, `set[str]`) | native |
| set `map partition count fold reduce average`, `add_all remove_all filter` | bridge |

### built-in functions, conversions, Math

| call | state |
|---|---|
| `sum(xs)` of a `list[int]`; `max(xs)`, `min(xs)` of `list[int]`, `list[float]`, `list[str]` | native |
| `length`, `string(x)` of scalars, `print`/`println` of scalars and lists, f-strings of scalars, arithmetic, `abs`, ranges | native before N8 |
| `sorted`, `reversed`, `enumerate`, `zip` of `list[int]`, `list[float]`, `list[str]`; `sum` of floats; `int(str)`, `float(str)`, `round(float)`, `round(float, n)` (literal n), f-string format specs of int / float / str / bool, `Math.Floor/Ceil/Trunc` | native (N9) |
| `max(a, b)`, `min(a, b)`, `round` of an int or a non-literal digit count, format specs of BigInt / other kinds, `sorted` and friends of lists of tuples, lists or objects, `Math.*` not in the typed table | bridge |

Found on the way: the VM's `sum()` of an empty `list[float]` (method and function) is the int `0`, the checker says `float`, so `println(fs.sum())` prints `0` on the VM and the native backend printed `0.0` before and after N8 (the bridged path converted with `as_f`). N9 (owner decision): the VM now returns `0.0` when the list carries a float element type (`ListObject::elemSpec`); an untyped empty list keeps `0`.

## Measured (non-LTO Release build; `tests/bench_native/n8_run.sh`; same machine state, one run each)

| program | before (bridge) | after | gain |
|---|---:|---:|---:|
| `n8_str_rounds` 3 million rounds of concatenation + split (VM: 8.05 s) | 4.91 s | 0.58 s | 8.5x |
| `n8_str_methods` split / join / replace / find / upper / trim, 500 000 rounds of a short string, 200 of a 20 000 word string | 5.67 s | 0.71 s | 8x |
| `n8_list_methods` sorted / map / select / fold / sum / index on 10 elements (300 000 rounds) and 100 000 elements (30 rounds) | 25.24 s | 0.28 s | 90x |
| `n8_str_tasks` four tasks of string work, 1 worker | 15.85 s | 1.36 s | 11.7x |
| the same, 2 workers | 27.43 s | 0.73 s | 37x (scales 1.9x) |
| the same, 4 workers | 31.34 s | 0.41 s | 76x (scales 3.3x) |

Before N8 more workers made the four-task program slower (1 / 2 / 4 workers: 15.9 / 27.4 / 31.3 s): every call took the one bridge lock. After: 1.36 / 0.73 / 0.41 s.

## Tests

* `tests/strict/native/n8_*_methods*.ymm` (str x2, list x2, dict, set): random receivers and arguments, errors printed with message, line and column; expected output is the VM's.
* `scripts/n8_fuzz.py` (+ `scripts/n8_fuzz_more.py`): `--kind str|list|dict|set`; run `scripts/transpile_check.py --ymm build/release/ymm --strict -j 3 DIR` on the output (VM against native). Programs the checker rejects are renamed `.rejected` and listed.

# Native integration N5 (D202): which refused programs `ymm -t` may still build

When the strict backend refuses a `#mode=strict` program, the old backend builds it, and the old backend copies where the VM shares. N1 stopped `-t` for three refusal reasons; that list was too short (found by `scripts/strict_fuzz.py --share`: a list / dict / set / object travels through a source route into a sink route, one alias changes, all are printed; the VM against `-t`). The class, measured on the old backend alone (`--poison` makes the strict backend refuse every program):

| what differs | example |
|---|---|
| a container inside a container is copied and an inner one changed in place (the VM's copy shares the inner ones, the old backend copies deeply) | `list[dict[str, int]]`, `list[list[int]]`, `dict[str, list[int]]` through `let b := a`, a by-value argument, a return, `<<v>>` |
| a list / dict / set that a field holds, handed out by a method, and put somewhere the VM shares it | `[o.get()]`, `(o.get(), 1)`, `d["k"] = o.get()`, `o.get() if c else x`, `x or o.get()` (set and dict fields are no cells natively) |
| a list / dict / set held by a name stored into a field | `o.items = xs` |
| flat lists, dicts, sets and objects through names, elements, parameters, closures, loop variables, `?:`, and/or | built equal by the old backend: not an error |

Rule (src/transpiler/strict_share_scan.cpp, called from src/yrun.cpp when the strict backend said no): the fallback is decided **from the program**, not from the refusal reason. `ymm -t` stops with `error[unsupported]` (the construct, its line, and "run it with `ymm file.ymm`") when the program has a route of the first three rows: a value handed out by a field or a method (a method whose `return` is a field, another handing-out call, `get` / `pop` ... of one) put into a list / set / tuple / dict literal, an `append`-like call, an element or a field, or chosen by `?:` / and / or; a list held by a name stored into a field; a nested container copied (a `let`, an argument, a return, an assignment, a closure body) while the program also changes an inner one in place (`a[i][j] = v`, `a[i].append(x)`, a reference loop). Every other refused program is built by the old backend as before.

Corpus (`scripts/strict_fallback_check.py`, the 64 strict rows the strict backend refuses; `-t` against the VM): see report D202.
# Native integration N6 (D203): the long tail, inventory at 566a5e7d and what changed

Refused rows outside N5 (shared lists / dicts, `let x: T` without a value, `None` variables, vector rows, dict fields) and N7 (tasks, `__copy__` / `__destruct__` with lambdas). Effort: L low, M medium, H high.

| rows | cause (one line) | effort | state after N6 |
|---|---|---|---|
| `ch14/logbook`, `ch14/logtools` | `function returning a dict`: the refusal said the VM folds a call with constant arguments and re-inserts the keys. The compiler no longer folds a call whose result holds a dict or set (`holdsReference`, commit 504e6c2f), so it was stale | L | **done** (refusal removed; `YMM_NO_FOLD` equal) |
| `ch11p3/ex046`, `ch11x/finally_return_loop` | `return n` (a number) inside `try ... finally` of a function returning `int \| None`: refused because the value is a union | L | **done**: a value whose static type is int / float / bool / None (or a union of them) cannot change in the `finally`; containers and strings still refuse |
| `ch06/j03_functional_types`, `ch06/d05c_set_bulk` (first refusal), `set any/all/select/reject/map/find` | no native set method with a function argument | L | **done**: the VM's own method on a set rebuilt in table order (`viaVm`); `partition` returns `list[set[int]]` (not a native kind), so `d05c_set_bulk` stays refused |
| `s.add(<int expression>)` | `set element of this kind`: any int expression that may overflow was refused | L | **done** (`conv` checks, like `append`) |
| `ch06/a03_convert`, `p16`, `p23`, `ch13/collection_builders` | `set()` / `{,}` / `dict()` / `{}` typed `set[None]` / `dict[None, None]` | L | **done**: kind `K::RG` (the VM's own empty value, like `list[None]`) |
| `ch06/d01_set_basics` | set of a mixed union (`set[tuple \| int \| float \| str]`) | L | **done** (`keyUnion` elements, a std::variant hashed like a dict key); `x is in s` on such a set still refuses |
| `ch06/i04_slice_assign` | `xs[a:b] = ys` | L | **done** for a local list of scalars (list or tuple of scalars on the right, no step, side-effect-free bounds); other lists still refuse |
| `example programs/wordle` | `call in a top-level initialiser` (a built-in method such as `.chars()`) and a `set` method with a global `let const` receiver | L | **done** |
| `ch09/ex131` | `super().__construct__()` when no parent has a constructor (unresolved; the VM does nothing) | L | **done** |
| `ch14/logbook` (module `return found[1]`) | `allRisky`: every module function returning an element counted as shared, "a module's callers are unknown"; the native program is closed, so all callers are scanned | L | **done** (`allRisky` is off; `riskyResults` already holds every caller by name) |
| `and` / `or` yielding a list, dict or set operand (no row) | `\`and\`/\`or\` that yields an operand of this type` | L | **done** where the result is copied: `let`, `return`, `println` argument; elsewhere (list element, receiver, argument) still refuses, the VM shares the operand there |
| `ch06/set_bar_ops` | `5 \| a` types as `int \| set[int]`, a union with a set is no native kind | M | open |
| `ch06/d05c_set_bulk` | `t.partition(f)` is `list[set[int]]` | M | open |
| `ch08/returnconst` | in-place method on the result of a function returning `const list`: the VM raises ConstError (the result is the very object) | M | open |
| `ch10/comp1` | a field of type `dict[tuple \| str, ...]` (N5: dict fields) | | N5 |
| `ch09/ex94` | `obj.name()` / `Circle.describe()` (call of an instance method on the class, `obj`) | M | open, exotic |
| `ch09/super_lexical`, `ch10/info1`, `ch10/mro1` | `.__super__`, `.__var_count__` and friends, static field in a multiple-inheritance family | M each | open, exotic |
| `ch10/conv3`, `ch10/vec1`, `ch10/vec2` | magic methods `__to_range__`, `__to_vector__` (conversions dispatch to a user method) | M | open |
| `ch10/sl2` | parameter type `int \| slice \| str` | M | open |
| `ch05/p4/a23`, `ch05/p5/a29` | reference (`@o`) to a variable of type `int \| None` | M | open |
| `ch04/generic_bound` | a const list of lists copied (the VM marks inner values const) | H | open |
| `ch15/capt_top` | capture list on a top-level function | M | open |
| `list_functional_methods` | library result `dict[str, list[str]]` | M | open |
| `ch06/f03_vector_arith`, `f05_vector_index`, `ch05/ex/vector_param` | vector rows | | N5 |
| virtual / family methods returning a field (D186, D194, D196 twins), `@` / `$` / spread / named arguments on them, a call through a function value | the field is not a cell for virtual methods | H | open (no corpus row; refused with a reason; programs of that shape take the old backend rule) |
| Path / file values in `dict[K, Path]`, sets, tuples, `list[Path]` in-place changes, a lambda capturing one (D199) | `ys::V` values are not hashable / copyable natively | H | open |
| `ch01/lap4`, `lap5` | reads stdin until EOF | | **by nature** (the test cannot run unattended) |
| `ch06/b19b_resize_catch`, `ch11x/reserve` | `resize` / `reserve` raise a Warning the program can catch | | **by nature** until a native Warning channel exists |
| `ch12/z05`, `z06`, `ch13/cycle_main`, `odd`, `scope_leaky`, `l7` | the imported module is a *dynamic* file (`errmod.ymm`, `even.ymm`, `leaky.ymm`) or not a `.ymm` file (`BOOK.md`): not a strict module, so there is nothing to compile; the old message said "not available or named two files" | | **by nature** (dynamic modules run on the VM only) |

# Native integration N1 (D196): inventory at 859e5755 (manifest strict 2623, native yes 2553, 70 refused)

Old backend vs VM was measured for every refused row (`ymm -t` build vs `ymm`): **0 of the 70 rows differ** (the refused rows are either right on the old backend or refused there too). The wrong-output cases are the programs of `tests/strict/refused/`: 7 differed (list_field_shared x4, list_elem_call_shared, union_field_shared, r2_vector_alias). N1 made `list_elem_call_shared` native and makes `ymm -t` fail with a clear error for the others (reasons "assigned a list that something else holds", "`:=` of a vector variable", "handed out by a method").

| family | rows | reason (manifest) | effort | state |
|---|---|---|---|---|
| Path / FileStream types (Path variable, parameter, field, list element, library result, `file \| bool`, `Permission` result, `for` over a stream) | 14 | variable type Path, library result of type Path / file \| bool, ... | high (Path via VM bridge) | **done N3** (11 strict rows native: `ch13/f2`, `ch14/filestream_meta`, `filestream_path_names`, `filestream_read_forms`, `filestream_strict`, `fs_flags_perm`, `fs_new`, `fs_safeopen`, `fs_types`, `os_lines_env`, `os_make_truncates`; the other 3 manifest rows of the family are not `strict` rows); Path, Permission and file values are the VM's own objects held as `ys::V` (`K::RG`); still refused: `dict[K, Path]` / `tuple[Path, ...]` / `set` of them, an in-place method (`append`, element assignment) of a `list[Path]` / `list[file]`, methods like `map` / `sorted` on such a list, a Path captured by a lambda, a type test between two library types of a union |
| modules the harness cannot find / cyclic imports (`even.ymm`, `errmod.ymm`, `leaky.ymm`, BOOK.md) | 6 | import of X (module not available or named two files) | medium | open |
| sets: `set[None]` results and literals, `add_all`, `select`, set `and=`/`or=`, big union element set | 8 | set[None] ... | medium | open |
| vectors: parameter, product, `list(vector)`, `__to_vector__` | 5 | vector or list-tuple parameter ... | medium | open |
| unary minus on a class without `__negative__` (the VM runs `0 - x`, i.e. `__r_minus__(0)`) | 2 | unary minus on this type | low | **done N1** (`ch10/un6`, `ch10/fraction`: native yes 2553 -> 2555) |
| declaration without a value (`let x: int`), variable type None | 4 | declaration without a value / variable type None | low | open |
| nested dicts of depth 3, `list[dict]`, dict field of tuples | 4 | variable type ... | medium | open |
| by nature (stdin `int(input())`, VM Warning on resize/reserve, VM re-inserts dict keys of a folded function call, `finally` returns the very object) | 9 | conversion to int, resize, function returning a dict, return in try/finally | none | stays refused, old backend equal to VM |
| conc: `Task[<error>]`, `Channel[Task[any]]`, spawn of a function value, `.errors` of an aggregate error | 4 programs | see tests/concurrency/native.sh | medium | **done N4** (ch17 programs; no manifest row used them) |
| conc (N10): bytes, `int \| float`, unions, vectors, Path / library objects as task values; `Task.each/map/fold` over cell lists; select send copy outside the locks; a task's result freed with its handle | no manifest row | tasks refused these kinds | medium | **done N10** (D207; closures and bigints as task values still refused, reasons in docs/concurrency.md) |
| conc: objects with `__copy__` / `__destruct__` crossing tasks (`capture_const`, `copy_hook`, `select_send`) | 3 programs | objects are not task values or captures at all (concCopiedKind) | high | **done N7** (D201): objects, nested lists, dicts, sets, tuples, optionals cross by `ys::xfer`; the three programs are native with the VM's output |
| single shapes: slice assignment, `__to_range__`, `__super__`, `.__var_count__`, static field in a multiple-inheritance family, unresolved method call, method call kind, call in a top-level initialiser, `int \| slice \| str` parameter, reference of this type | 12 | one row each | low to medium each | open |
| **cell-backed list fields** (a method returns `self.items` into a list element / dict value / `?:` / and-or) | 0 rows (shape found in tests/book) | a field of an object (not a shared cell) returned by a method | medium | **done N1** for list fields (`ys::FCell`); dict fields refused (below) |


Real reasons of the 7 programs that were refused before N4 and N7 (since N7 the lane has 0 refused; the table is what they were, kept for the history):

| program | reason |
|---|---|
| aggregate_order | error attribute `.errors` (AggregateError) |
| capture_const | `__destruct__` outside the matched shapes: a lambda in the file |
| copy_hook | `__copy__` outside the matched shapes: a lambda in a file with `__copy__` |
| deadlock_join | variable type `Channel[Task[any]]` |
| lambda_transfer | spawn of a function value held in a variable |
| select_send | `__copy__` outside the matched shapes: an object with the hook passed to a built-in, a function value or a constructor without a body |
| task_failed_error | variable type `Task[<error>]` |

N1 cell-backed fields: `ys::FCell<V>` (include/ylang/strict_rt.hpp) is a field that owns a `Cp` cell. The decision is by field name and kind (`Emitter::cellFieldNames`): a field returned by `return self.F` from a non-family, non-virtual method of cell kind (list kinds and `list[str]`, not a string) is cell-backed; its method gets the cell twin (`m__cell` returns `this->f_F.cell()`) instead of the reference twin. Every access appends `.r()` (`fsfx`); a whole-field store keeps the cell when nobody else holds it and makes a new cell otherwise (the old holders keep the old list, like the VM); the object copy (`omk`, `$x`) makes a new cell. A method returning a dict is native now (the VM folds only plain function calls).

Still refused natively (and, where the old backend differs, `-t` fails): dict fields handed out by a method put in a collection (dict is not a cell kind: `isCellKind` would need K::D), a list field assigned a list held by a local variable or another field, union fields, virtual / family methods returning a field.

# Native gap: strict rows without a native program

Summary after long tail 8M (manifest: strict 2,446, native 2,433; before: strict 2,446, native 2,431): (a) done 8M: 2 rows (`ch05/p7/b26`, `ch08/spreaddict`); (a) done 8L: 29 rows (including `A/cached_functions_and_lambdas`, done in fixes 9); (a) left open: 0; rows that left the strict set by owner ruling: 6 (`ch09/ex39`, `ch09/ex55`, `ch10/ovl2`, `ch04/const_listcopy`, `ch05/ex/const_copy_inner`, `ch05/p6/b17`); (b) by nature: 13 (unchanged); (c): 0.


Rows of `strict_examples/MANIFEST.tsv` with status `strict` and native `no` at the start of long tail 7: 175 (strict 2463, native 2288).

Buckets: **(a)** fixable in the native backend, **(b)** by nature impossible or pointless natively, **(c)** checker bug (the checker should have refused it). "100%" = every (a) and (c) row done.

Counts at the start: a=153, b=13, c=9. Done in long tail 7: a=18, c=0. Open: a=135, b=13, c=9. Long tail 8C: c done 6 (+5 rows found that were not in this table: `ch02/order`, `ch04/scope_order_bad`, `ch12/y07`, `ch15/lints2`, `ch01/p6/c2`, native yes but a NameError on the VM), 3 moved to (a) (`ch09/ex39`, `ex55`, `ex92`): open a=138, c=0.
Counts at the start: a=153, b=13, c=9. Done in long tail 7: a=18, c=0. Open: a=135, b=13, c=9.
Long tail 8B: 21 (a) rows done (state `done (8B)`).
Long tail 8E: 19 (a) rows done (state `done (8E)`): native 2,331 -> 2,350 of 2,452.
Long tail 8F: 7 reference / class-value rows done (state `done (8F)`: a29, a46, c02, c17, b13, q07, ex92) plus overloaded, variadic and default-taking constructors in a class value call (no row).
Long tail 8H: 10 (a) rows done (state `done (8H)`: e02, c12, conv_int_err, vc, vd, f08, clone1, deep_tuple, p11, insp1).
Counts at the start: a=153, b=13, c=9. Done in long tail 7: a=18, c=0. Open: a=135, b=13, c=9. Long tail 8C: c done 6 (+5 rows found that were not in this table: `ch02/order`, `ch04/scope_order_bad`, `ch12/y07`, `ch15/lints2`, `ch01/p6/c2`, native yes but a NameError on the VM), 3 moved to (a) (`ch09/ex39`, `ex55`, `ex92`): open a=138, c=0. Long tail 8D: 14 more rows done (13 reference rows, `ch10/isop2` through the bare `class`): manifest native 2,301 -> 2,323 (the refresh also records the eight rows of long tail 8A; `ch05/ex/param_swap`, `ch05/p4/b24`, `ch05/p6/b25`, `ch05/r01` came for free with the element-reference argument relaxation).

Reason column: the manifest's reason (the shape the backend refused), or the bucket reason for (b) and (c).

| row | bucket | state | reason / shape |
|---|---|---|---|
| ch01/lap4 | b | open | reads stdin (input() loop until EOFError); a test on /dev/null is pointless natively |
| ch01/lap5 | b | open | reads stdin (input() loop until EOFError); a test on /dev/null is pointless natively |
| ch01/p5/j6 | a | done (8L) | `cond & exit(n)` (bool | None result) and the truth of a None-yielding call |
| ch01/p6/x8 | a | done (8L) | a list of None (a map whose function returns nothing) is the VM list held as a V |
| ch01/p7/b43 | a | done (8L) | a tuple holding a list and a fresh dict of scalars: the VM tuple (V) |
| ch01/p7/b64 | a | done (8K) | __destruct__ outside the matched shapes: a derived class at 4:7 |
| ch01/p7/b71 | a | done (8E) | delete of this target at 11:2 |
| ch02/gc2 | a | done (8B) | variable type list[list[int \| list[int]]] at 3:4 |
| ch02/global_fnval | c | DONE (long tail 8C) | S0018 unknown-name: a function used before its `define` at the top level; the row left the strict set (dynamic-by-purpose) |
| ch02/nested_scope | c | DONE (long tail 8C) | S0018 unknown-name: a nested function no longer leaks into the global scope; the row left the strict set (dynamic-by-purpose) |
| ch03/log4 | a | done (8E) | `and`/`or` that yields an operand of this type at 10:18 |
| ch04/const_listcopy | a | done (8L) | checker refuses the write into an inner value of a const copy (S0026); row left the strict set (dynamic-by-purpose) |
| ch04/conv_int_err | a | done (8H) | int() of this type at 4:19 |
| ch05/ex/const_copy_inner | a | done (8L) | checker refuses the write into an inner value of a const copy (S0026); row left the strict set (dynamic-by-purpose) |
| ch05/ex/deep_tuple | a | done (8H) | a list variable put in a tuple that the function also changes (the VM shares the list) at 4:37 |
| ch05/ex/nested_alias | a | done (8B) | variable type list[int \| list[int]] at 4:4 |
| ch05/p11 | a | done (8H) | a list variable put in a tuple that the function also changes (the VM shares the list) at 14:38 |
| ch05/p12 | a | done (8B) | __copy__ outside the matched shapes: an object with the hook passed to a parameter that is variadic, `@` or `$` at 22:6 |
| ch05/p4/b13 | a | done (8J) | parameter type int \| list[int] at 1:14 |
| ch05/p4/c16 | a | DONE (long tail 8D) | reference loop over a list that the body changes in a way the generation counter cannot follow at 2:53 |
| ch05/p4/d08 | a | DONE (long tail 8A) | reference argument that is not a variable at 3:100 |
| ch05/p4/e02 | a | done (8H) | string method on a dict value (the VM changes the stored string in place; S15 n16) at 2:132 |
| ch05/p4/f03 | a | DONE (long tail 7) | reference of this type at 2:66 |
| ch05/p4/g07 | a | done (8E) | swap of this variable at 2:75 |
| ch05/p5/a31 | a | DONE (long tail 8D) | function returning a reference at 2:1 |
| ch05/p5/b43 | a | DONE (long tail 8D) | reference loop over a list that is reassigned or passed by reference in the function at 2:53 |
| ch05/p5/b44 | a | DONE (long tail 8A) | reference expression at 2:64 |
| ch05/p6/a20 | a | DONE (long tail 7) | reference to this variable at 5:1 |
| ch05/p6/a29 | a | done (8F) | reference expression at 4:1 |
| ch05/p6/a46 | a | done (8F) | reference variable that is assigned a reference again at 6:2 |
| ch05/p6/b11 | a | DONE (long tail 7) | reference of this type at 4:1 |
| ch05/p6/b17 | a | done (8L) | checker refuses the write into an inner value of a const copy (S0026); row left the strict set (dynamic-by-purpose) |
| ch05/p6/c02 | a | done (8F) | reference expression at 12:3 |
| ch05/p6/c12 | a | done (8H) | dict literal whose list or dict value is not a fresh list or dict (the VM shares it) at 4:30 |
| ch05/p6/c17 | a | done (8F) | reference into this list at 11:1 |
| ch05/p6/c18 | a | DONE (long tail 8D) | reference into this list at 11:1 |
| ch05/p6/c19 | a | DONE (long tail 8D) | reference to a field of this object at 11:1 |
| ch05/p6/c26 | a | DONE (long tail 8D) | reference of this type at 4:1 |
| ch05/p6/k07 | a | DONE (long tail 8D) | reference into a list that the function changes, passes on or reassigns at 3:1 |
| ch05/p7/b13 | a | done (8F) | reference to a dict entry of this type at 4:4 |
| ch05/p7/b26 | a | done (8M) | a typed `bigint` reference `@l[i]` into a `list[bigint \| int]` is the element's `ys::Num` cell seen as an owning int (the cell is kept alive; a store into the list makes the file fall back) |
| ch05/p7/b31 | a | DONE (long tail 8D) | reference loop over a dict that the body mentions at 4:4 |
| ch05/p7/b58 | a | done (8J) | unpacking of this value at 4:4 |
| ch05/p7/c104 | a | DONE (long tail 7) | reference to this variable at 6:4 |
| ch05/q07 | a | done (8F) | reference to a dict entry of this type at 4:4 |
| ch06/b19b_resize_catch | b | open | VM decides from std::vector::capacity() and raises a Warning; native capacity differs |
| ch06/b28_edit | a | done (8L) | a `[1, None, 2]` literal (list of `T | None`: optional cells, read back from the VM) |
| ch06/c05_tuple_keys | a | DONE (long tail 7) | variable type dict[tuple[int, int], str] at 3:4 |
| ch06/d02b_set_object_copy | a | done (8J) | variable type set[Box] at 12:4 |
| ch06/d07_set_uses | a | DONE (long tail 7) | set literal of type set[int] at 10:26 |
| ch06/e10_key_types | a | done (8L) | a dict keyed by a union of scalars and tuples: a std::variant key (equal within one alternative) |
| ch06/f08_vector_functional | a | done (8H) | vector method select at 3:13 |
| ch06/k01b_comp_dict_dup | a | done (8E) | dict loop variable that is put in a list at 4:12 |
| ch06/k03_comp_flatten | a | done (8L) | `x.flatten()` re-binds a local list of flat lists to the flat list; later uses may only print it |
| ch06/n01_bfs | a | DONE (long tail 7) | parameter type set[tuple[int, int]] at 12:1 |
| ch07/b02 | a | done (8L) | bigint member of a union: a ys::Num alternative; switch on a union |
| ch07/f06 | a | DONE (long tail 7) | skip outside a range/list loop at 6:9 |
| ch07/foreach_pairs | a | done (8B) | function result type list[int] \| None at 2:1 |
| ch07/p7/d06 | a | DONE (long tail 7) | __to_bool__ that does not return a bool at 5:7 |
| ch07/p7/g09 | a | done (8L) | bigint member of a union: a ys::Num alternative |
| ch07/p7/g10 | a | done (8B) | magic method __equal__ at 5:7 |
| ch07/p7/k04 | a | DONE (long tail 8A) | for with a reference variable at 10:2 |
| ch07/p7/m02 | a | DONE (long tail 8D) | for with a reference variable at 4:1 |
| ch07/p7/m12 | a | done (8E) | loop over a string the body changes at 4:1 |
| ch07/r02 | a | done (8B) | bigint into a union of scalars at 3:38 |
| ch07/switch_int_keys | a | done (8L) | bigint member of a union: a ys::Num alternative; switch on a union |
| ch07/switch_strings | a | done (8B) | bigint into a union of scalars at 3:38 |
| ch08/both | a | done (8B) | parameter type int \| str \| list[int] at 1:14 |
| ch08/cachelist | a | done (8B) | cached function with a parameter of type list[int] at 4:1 |
| ch08/cachetypes | a | done (8B) | cached function with a parameter of type int \| float \| bool \| str at 3:1 |
| ch08/counterdict | a | done (8L) | a function whose every return is a dict literal of at most one entry (re-inserting keys cannot reorder one) |
| ch08/fibcached | a | done (8B) | function result type int \| bigint at 2:1 |
| ch08/logging | a | done (8B) | variadic parameter of type int \| str at 1:14 |
| ch08/nested_scope | c | DONE (long tail 8C) | S0018 unknown-name: a nested function no longer leaks into the global scope; the row left the strict set (dynamic-by-purpose) |
| ch08/overload | a | done (8B) | parameter type list[int] \| None at 5:1 |
| ch08/refdict | a | DONE (long tail 8A) | reference into this list at 9:4 |
| ch08/spreaddict | a | done (8M) | `**dict` of a variable (or a literal that names a parameter) is bound at run time with the VM's errors (`ys::kw_check`); a `dict[str, scalar]` member of a union is a shared cell |
| ch08/starkwargs | a | done (8B) | variadic parameter of type int \| bool \| str at 2:1 |
| ch08/starlist | a | done (8B) | parameter type int \| list[int] at 1:14 |
| ch09/ex07 | a | DONE (long tail 8A) | variable type class[Point] at 10:4 |
| ch09/ex109 | c | DONE (long tail 8C) | S0021 access-violation: `cannot create C: its constructor is protected`; the row left the strict set (dynamic-by-purpose) |
| ch09/ex11 | a | done (8G) | static field of this type or without a type at 4:7 |
| ch09/ex114 | a | done (8J) | variable type tuple[Box, int] at 15:4 |
| ch09/ex115 | a | DONE (long tail 8A) | parameter type class[Animal] at 4:1 |
| ch09/ex132 | a | done (8J) | list method index on a list of objects at 10:15 |
| ch09/ex33 | a | done (8G) | field of this type at 7:18 |
| ch09/ex39 | a | done (8L) | checker now refuses an override with another result type (S0039); row left the strict set (dynamic-by-purpose) |
| ch09/ex45 | a | done (8G) | field n redeclared in a derived class at 19:10 |
| ch09/ex47 | c | DONE (long tail 8C) | S0018 unknown-name: a parent class defined later in the file; the row left the strict set (dynamic-by-purpose) |
| ch09/ex55 | a | done (8L) | checker now refuses an override with another result type (S0039); row left the strict set (dynamic-by-purpose) |
| ch09/ex76 | a | done (8G) | a method whose override has another default value for a parameter at 15:62 |
| ch09/ex78 | a | done (8G) | constructor of NoSuper that does not call super().__construct__ as a statement at 21:7 |
| ch09/ex81 | a | done (8G) | field of type None at 4:52 |
| ch09/ex86 | a | done (8G) | static field of this type or without a type at 4:7 |
| ch09/ex92 | a (was c) | done (8F) | the VM runs it; `-> class` is fine for the checker (only the native emitter prints it as `<error>`). `Who.me()` (an instance method called on the class) now raises (Rulings 5) |
| ch10/bit2 | a | DONE (long tail 7) | compound assignment on an object at 16:6 |
| ch10/bitassign | a | DONE (long tail 7) | magic method __and_equals__ at 5:7 |
| ch10/clone1 | a | done (8H) | `is` on this type at 39:27 |
| ch10/cmp2 | a | DONE (long tail 7) | comparison derived from another method (__less__) at 13:14 |
| ch10/cmp3 | a | DONE (long tail 7) | comparison of these types at 13:14 |
| ch10/cont2 | a | done (8E) | operator method outside the file at 39:16 |
| ch10/cont3 | a | DONE (long tail 7) | magic method __missing__ at 4:7 |
| ch10/conv1 | a | done (8E) | magic method __to_list__ at 8:7 |
| ch10/copy1 | a | done (8B) | __copy__ outside the matched shapes: `@` of an object with a hook in a let at 22:18 |
| ch10/copy2 | a | done (8B) | __copy__ outside the matched shapes: `@` of an object with a hook in a let at 24:18 |
| ch10/copy5 | a | done (8G) | __copy__ outside the matched shapes: __copy__ that does not return its own class at 4:7 |
| ch10/del2 | a | DONE (long tail 7) | delete of this target at 8:10 |
| ch10/disp4 | a | done (8B) | __display__ / __to_string__ that does not return a string at 4:7 |
| ch10/dtor7 | a | done (8K) | __destruct__ outside the matched shapes: self used as a value at 7:23 |
| ch10/dtor8 | a | done (8I) | __destruct__ outside the matched shapes: a class with a derived class at 5:7 |
| ch10/enum2 | a | done (8L) | float / mixed enum: items() and values() on the class go through the VM list (V); members of such an enum stay refused |
| ch10/enum7 | a | done (8E) | enum with a private or protected member (the VM hides it from names() / count() and refuses access) at 2:1 |
| ch10/enum8 | a | done (8E) | enum member __mro__ at 20:17 |
| ch10/inc4 | a | done (8G) | __copy__ outside the matched shapes: an object of this form bound by a let at 15:19 |
| ch10/inh1 | a | done (8K) | comparison derived from another method (__less__) at 37:28 |
| ch10/insp1 | a | done (8H) | tuple literal of type tuple[Card, Card] at 17:12 |
| ch10/insp2 | a | done (8B) | __display__ / __to_string__ that does not return a string at 10:7 |
| ch10/isop2 | a | DONE (long tail 8D) | name 'Dog' at 23:12 |
| ch10/iter2 | a | done (8E) | loop over an object whose __traverse__ is not `return self.field` or a body that returns a fresh list at 10:4 |
| ch10/iter6 | a | done (8J) | for over several collections of this type at 10:4 |
| ch10/logic6 | a | done (8K) | `and`/`or` that yields an operand of an object and an int at 10:60 (the xor/nand/nor/nxor part is native since 8E) |
| ch10/ops1 | a | done (8B) | field of type int \| float at 4:10 |
| ch10/ovl2 | a | done (8L) | checker now refuses a member of an unnarrowed `object()` (S0040); row left the strict set (dynamic-by-purpose) |
| ch10/refl1 | a | done (8L) | `__function_names__` / `__variable_names__`: compile-time tables (sorted, merged over the MRO, by access level) for a class nothing derives from or a fresh instance |
| ch10/refl9 | a | done (8L) | VM: `self.__super__` inside a method is lexical (the parent of the class that wrote the method); native uses the static target |
| ch10/sup2 | a | DONE (long tail 8A) | field of type class[B] at 20:13 |
| ch10/text3 | a | done (8K) | printing a union of objects at 0:0 |
| ch11p3/ex018 | a | done (8G) | two methods named f with the same signature in one class (the VM keeps the last) at 4:7 |
| ch11x/reserve | b | open | VM decides from std::vector::capacity() and raises a Warning; native capacity differs |
| ch12/k17 | a | done (8G) | constructor of Dog that does not call super().__construct__ as a statement at 12:7 |
| ch12/t14 | a | done (8E) | a name declared twice in one scope: 'a' at 2:4 |
| ch12/y03c | c | DONE (long tail 8C) | S0034 duplicate-overload: a class defined twice (the check ran too early to see it); the row left the strict set (dynamic-by-purpose) |
| ch12/z05 | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch12/z06 | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/cycle_main | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/import_file | a | done (8K) | name 'geometry' at 5:12 |
| ch13/import_star_file | a | done (8E) | import of the variable counter (a copy taken at import time; only constants are native) at 1:14 |
| ch13/j1 | a | done (8K) | name 'geometry' at 4:12 |
| ch13/j3 | a | done (8E) | import of the variable counter (a copy taken at import time; only constants are native) at 1:14 |
| ch13/j6 | a | done (8I) | namespace member that is not a variable of the module at 3:20 |
| ch13/k4 | a | done (8E) | import of the variable count (a copy taken at import time; only constants are native) at 1:14 |
| ch13/l7 | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/lockedname | a | done (8E) | a name imported from a library and defined by the file at 4:1 |
| ch14/logbook | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/module_catch | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/module_trace | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/n6 | a | done (8E) | a name imported from a library and defined by the file at 2:1 |
| ch13/odd | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/scope_c | a | done (8L) | a call in a module top-level initialiser: same order rules as the main file (checked against the module's own definitions) |
| ch13/scope_leaky | b | open | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/scope_snapshot | a | done (8I) | name 'counter' at 7:12 |
| ch13/star_collision | a | done (8E) | import of the variable count (a copy taken at import time; only constants are native) at 6:1 |
| ch13/vc | a | done (8H) | const vector at 4:4 |
| ch13/vd | a | done (8H) | in-place vector method whose result is used at 7:24 |
| ch15/prec4 | a | DONE (long tail 7) | compound assignment operator at 14:8 |
| ch15/proj/stage1 | a | done (8J) | argument of this type for a library call at 68:33 |
| ch16/bugs/top_level_ref_index | a | DONE (long tail 8D) | reference expression at the top level at 5:1 |
| ch16/deflt | a | DONE (long tail 7) | a default return value that is not a literal of the result type at 1:14 |
| ch16/p4/d/d01 | a | done (8B) | variable type dict[str, int \| list[int]] at 3:5 |
| ch16/p4/d/e16 | a | done (8I) | list method sort on a list of lists or strings (the VM keeps the element objects) at 4:7 |
| ch16/p5/rich2 | a | DONE (long tail 8A) | reference into a list that the function changes, passes on or reassigns at 6:3 |
| ch16/p7/d/c04 | a | done (8E) | variable type dict[str, tuple[int, int] \| list[int]] at 5:5 |
| ch16/p7/d/c06 | a | DONE (long tail 7) | list method sort on a list of objects at 12:7 |
| ch16/p7/d/c42 | a | done (8L) | `sum([int expr that can overflow ...])` sums the BigInt list on the spot; reverse() of a list of cells printed or dropped |
| ch16/tour/t_args | a | done (8J) | spread argument at 11:5 |
| A/cached_functions_and_lambdas | a | done (fixes 9) | done (fixes 9): `dict[str, function[...]]` holds `ys::Fn` values (immutable, identity kept), `table[name](6)` is a call through an index, `sorted_keys` works |
| A/dictionaries | a | done (8L) | the VM dict methods on a dict of scalar unions (merge, has_value, sorted_keys ...), on a copy read back |
| A/files_and_os | a | done (8L) | `file | str` (a library fallback result) held as the VM value (V), printed |
| A/float_formatting | a | done (8L) | float.clamp with an int bound, printed at once: the VM method, its result formatted by the VM |
| A/linked_list | a | done (8L) | list(obj) of a __traverse__ that returns a list (the call, then a copy) |
| A/magic_methods_containers | a | done (8L) | `list(songs)` of a variadic, `Cls(*list)` into a variadic constructor, `list(obj)` of a __traverse__ that returns a list |
| A/ranges_and_vectors | a | done (8L) | list() of a reversed range (the bounds' type is kept) |
| A/references_and_copies | a | DONE (long tail 8D) | a `$` parameter that holds objects or shared cells (the VM copies the argument, with its __clone__ hook) at 14:1 |
| A/state_machine | a | done (8L) | a `let const` global dict (nothing can change it) |
| A/tuples_and_sets | a | done (8E) | variable type dict[tuple[int, int], str] at 18:4 |


## N3 (D199): Path, Permission and file values

Representation: `Path`, `Permission` and `file` are the VM's own instances (`InstanceObject`, `FileObject`), held as `ys::V` (kind `K::RG`, `libValT(t)`); `file | None`, `file | bool`, `Path | None`, `file | T` (T a scalar) are one `ys::V` too (`fileUnionT`), tested with `ys::V::tag`. Semantics, error texts and RAII closing therefore are the VM's: the handle closes when the last `V` drops, at the C++ scope exit like the VM's. `list[file]` / `list[Path]` is the existing `libList` V list (reads, `+`, `for`, index). Operators: `path / part` and `===` / `!==` of Path and Permission call the VM's `__divide__` / `__identical__` (`ys::obj_op`, include/ylang/strict_rt_files.hpp); `for line in f` is `read_lines()`; a list of objects prints by `__inspect__` (`ys::show_in_list`, src/strict_rt_files.cpp). Tests: `tests/strict/native/n3_*.ymm`.

Cost: (Lead, after merging N2:) these values live behind the VM bridge, whose calls take one lock, but a program that uses them keeps all its workers: two CPU-bound tasks next to an open file take 1.45 s on one worker and 0.72 s on two. A native Path (std::filesystem value type) would remove that; not done because every method, error text and the Permission / enum semantics would have to be copied from src/stdlib/filestream.cpp.


## D208: no cycle collector natively, weak fields

The strict native backend no longer has a cycle collector (`ys::CReg`, `gc_tick`, `gc_poll`, `gc_collect` are gone, one worker included); the old backend lost `__y_gc_poll` / `__y_gc_cycles` too. A circle of objects is freed when the program ends, where the survivors' destructors run (newest first, as before). The VM keeps its collector. What the native backend refused for the collector's sake is accepted now (a class in a cycle of objects with a destructor that is part of a hierarchy, has a derived class, or has a field typed as a dict, tuple or union): see `report.md` D208 for the programs that became native. Weak fields (`let weak self.parent: Node | None`) and the compile-time warning W0050 are described in `docs/weak-fields.md`. Non-strict files have no class table: a native build of one frees circles at exit and warns about nothing.

## N9 (D206)

Built-ins on plain C++ with the VM's own rules (`include/ylang/conv_parse.hpp`, `applyFormatSpec`, `roundHalfAway`). Still on the bridge: methods on lists of tuples, lists or objects (`last first take map select max_by sort_by sorted transpose zip`): not started in N9, their element sharing needs a per-method probe.
