# Strict mode, stage S4: log (stage PARTLY done: items 0 and 2 finished, 1 and 3 to 6 not started)

Branches: `strict/s4` (earlier agent, tip `74744b1`), then `strict/s4b` (this session; merged `feature-transpiler` first, no conflicts). Baselines at start of `s4b`: `tests/run.sh` 228 passed, `tests/strict/run.sh` 123 passed (the earlier agent's commit `8f5a124` broke neither).

## State of items 0 to 6

| item | state |
|---|---|
| 0 `length`, list slices, `reversed`, probe tests, verify untested points | done |
| 1 S2 corrections (a) to (d) | NOT started |
| 2 comprehensions | done (list comprehensions: ranges, `range()`, lists, strings, filters, nested `for`/`if` clauses) |
| 3 `T \| None` | not started |
| 4 classes, enums, switch, magic methods | not started |
| 5 function values, lambdas | not started |
| 6 bigint, `**`, cached, imports | not started |

## Things verified on the VM this session (and fixed)

* `list.insert(i, x)` does NOT clamp: valid `-len..len`, otherwise `IndexError: Index out of bounds`. The earlier agent's `list_insert` clamped (wrong). Fixed (`ys::list_insert` takes line/col).
* `sort()` on `list[str]` is byte order (`["", "A", "B", "a", "aa", "b"]`): the earlier code was right.
* `pop()` of an empty list: `pop from empty list` for lists of ints and of strings: right.
* `reversed()` of a list of lists or strings SHARES the elements (probe: appending through `r[0]` shows in the source list; `upper(true)` on `q[0]` changes `s`). Native: `ys::list_reversed` copies the cell pointers.
* Slices of lists follow the string slice rules: `a..b` exclusive, `a...b` inclusive, `..b` allowed, step `..2`, `4..0..-1` is an IndexError "A range used as an index must be a non-empty integer range with a positive step", step 0 is `range step must not be zero`, out of range bounds clamp, a slice of a list of lists shares the rows.
* Comprehension variables over a list of cells are the element itself (shared; native `auto v = list[i]` when the variable is put in a result, `auto &v = *list[i]` otherwise); over scalars and strings they are values. A comprehension element that is a variable or element shares it (`[t for i in 0..2]` holds `t` twice, `[row for row in m]` shares the rows); `computeBoxed` marks those names.
* `x is in y` evaluates `x` first. Native C++ evaluated function arguments in unspecified order: found by the fuzzer (`fz_2_24`), fixed with the `seq` helper, test `eval_order_is_in`.

## Aliasing table (earlier agent, probed on the VM; extended above)

Model: a name holds a rebindable handle to an object. In-place methods (`upper()`, `append`, `sort`...) change the object. `x = v`, `x += v`, `l[i] = v`, `l[i] += v` rebind the name or slot (other holders keep the old object).

Shares (same object): list literal elements `[t]`, `[r, r]`; `append(t)`, `insert(i, t)`; `l[i] = t`; slices; `l.sorted()`; `l.reversed()`; `l.copy()` (shallow); `let b := l` (container copied, ELEMENTS shared); `l + [..]`; a plain parameter (container copied, elements shared; `@` shares all); a function returning an element or a shared variable; comprehension loop variable and comprehension element expression.

Copies: `$x` (deep); `let x := l[i]`; `let x: T = l[i]`; `for s in l` variable; `l * n` (elements copied; class instances are shared, not copied: owner 2026-12-17); `extend(o)`; `first()`, `last()`, `pop()`, `get()` results; `let r := f()` of a fresh value.

NOT measured (needed before classes): objects in variables, fields, lists; optionals.

## Representation (unchanged from the earlier agent)

`str` and flat lists are plain values (`std::string`, `std::vector<scalar>`). An element that is a string or list is `std::shared_ptr<T>` (`list[str]` = `vector<shared_ptr<string>>`). A string or list variable that appears where the VM shares it is a `std::shared_ptr<T>` too. `return` of a boxed variable or of an element falls back. Mutating bridged methods on lists of cells fall back.

Lowering added this session: slice of a list: `ys::list_slice(base, a, b, inclusive, step, line, col)` (shared `slice_bounds` with `str_slice`); comprehension: statement expression `({ T r; <ForEach loops built by forEach with a callback body>; r; })`, filters as `if (cond)` clauses, elements pushed with the literal rules (int expressions that can leave 64 bits make the file fall back, as for a list literal); a range loop over literal bounds now gives the loop variable the bound `max(|a|, |b|)` so `i * j` over `1...3` is known not to overflow.

## Memory

`int` variables that can hold a BigInt (`:=` of an expression that may overflow) are now `ys::IOwn` (frees the box at scope end); `raise_big` frees the offending box; global ones are reset when `y_top` ends. Remaining leaks (13 of 147 fuzzed programs, 1 native test `int_locked_vars` before the last fix; NOT investigated to the end): a BigInt temporary of an expression that is alive when a later operand raises (generated `ys::I _tN` temporaries are plain values consumed by the operation). They occur only on error paths. The 68 native tests under ASan+UBSan with leaks ON: 67 clean, `int_locked_vars` one 32-byte leak.

## Results

* Tests: `tests/strict/native/` 68 programs (was 63: new `list_slices_length`, `list_insert_sort_pop`, `list_reversed_share`, `comprehensions`, `eval_order_is_in`; fewer than the 60 asked). `tests/run.sh` 228/0, `tests/strict/run.sh` 123/0, native run all pass.
* Fuzz: `scripts/strict_fuzz.py` now generates list slices, comprehensions, `list[str]`/`list[list[int]]` checks. About 1,570 programs through the checker in batches of at most 300 (seeds 1 to 6): after the `is in` fix all pass (seed 2, which found the bug, re-run clean). ASan+UBSan on 147 fuzzed programs: no memory error; 13 leaks (above) before the final global fix.
* `-O0` against `-O3` on all 68 native tests: identical output and status.
* Coverage of the 29 strict programs (16 ported + 13 `ok_`/types): native now: `caesar_cipher`, `n_queens`, `sorting_algorithms`, `ok_header` = 4 (the earlier state was 2). Target 15 not reached. Still falling back: classes/enums/magic methods at the top level (`bank_account_simulation`, `classes_inheritance_super`, `errors_custom_classes`, `magic_methods_operators`, `stack_and_queue`, `ok_classes*`, `ok_enum_types`, `ok_operators`), `T | None` (`ok_basic`), dict (`word_frequency`, `ok_collections`), tuples (`prime_sieve` port), lambdas/function values (`binary_search`, `game_of_life`, `ok_functions`, `ok_lambda`), bigint (`base_conversion`, `matrix_multiplication`, `memoized_fibonacci_bigint`), union `int | float` (`rpn_calculator`), imports.
* Speed (`scripts/strict_bench.py`, best of 3, instructions user-mode; `tests/transpile/bench/strict/`):

| program | VM | old backend | new backend | hand C++ | new / hand |
|---|---|---|---|---|---|
| matrix_nested (120x120 `list[list[int]]`) | 0.183s 2162Mi | 0.277s 2755Mi | 0.026s 86Mi | 0.010s 33Mi | 2.56x time, 2.62x instr |
| string_list (200k `list[str]`, comprehension) | 0.229s 2111Mi | 0.214s 1779Mi | 0.045s 292Mi | 0.021s 102Mi | 2.21x time, 2.87x instr |

Both inside the 3x target. Benchmarks for method calls, object trees, linked lists need classes: not made. `n_queens` is a port test, not benchmarked.

## Not verified / not done

* Item 1 (S2 corrections), items 3 to 6, all class work: not started. No `--emit-cpp` byte-identical regression set was made (the changes are confined to `strict_emit.cpp`, `strict_rt.*`, scripts and tests, which the non-strict backend does not use; this is an argument, not a measurement).
* No mutate-flag table for `str`/`list` methods was generated; the emitter still decides from `m->res->sig[0] == '!'`.
* The design document was not re-read for errors this session.
* `list.insert` clamping error text and position (`ws.insert(10, ...)` error column) were compared on caught errors only, not on an uncaught one.
