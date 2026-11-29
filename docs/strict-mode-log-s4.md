# Strict mode, stage S4: log (SNAPSHOT, stage unfinished)

Branch `strict/s4`, base `e5f96db`. Baselines at start: `tests/run.sh` 227 passed, `tests/strict/run.sh` 123 passed.

## State of items 0 to 6

| item | state |
|---|---|
| 0 S2 corrections | not started |
| 1 `list[str]`, nested lists | started, working: literals, `let`/`:=`, parameters, index read and write (incl. `+=`), `for`, `+`, `*`, `is in`, `===`, `$`, printing, `append insert clear reverse sort(str) extend pop sorted(str) copy`, other non-mutating methods through the boxed bridge. Not done: list slices, `length` of these lists, `reversed`, tests under `tests/strict/native/` |
| 2 comprehensions | not started (design below) |
| 3 `T \| None` | not started |
| 4 classes | not started |
| 5 function values | not started |
| 6 bigint, cached, imports | not started |

No new tests added to `tests/strict/native/`, no fuzz, no sanitizer run, no benchmarks, no `--emit-cpp` regression set made. The existing 123 strict tests and the native folder pass after the item 1 commit (native run: all pass). Coverage of the 29 strict programs is unchanged (2 native); `word_frequency` now stops at `length` of a `list[str]`, `game_of_life`/`caesar_cipher`/`prime_sieve` at comprehensions, `sorting_algorithms` at a list slice.

Exact next step: (1) accept `K::G` in `length` (`callExpr`, builtin `length`); (2) list slices `xs[a..b]`, `xs[a...b]`, `xs[..b]` sharing elements (see table); (3) comprehensions (below); (4) copy `/tmp` probes a1 to a5 (they are in this log's table) into `tests/strict/native/` with `--update`.

## Aliasing table (probed on the VM, programs a1 to a5 of this session)

Model: a name holds a rebindable handle to an object. In-place methods (`upper()`, `append`, `sort`...) change the object. `x = v`, `x += v`, `l[i] = v`, `l[i] += v` rebind the name or slot (other holders keep the old object).

Shares (same object): list literal elements `[t]`, `[r, r]`; `append(t)`, `insert(i, t)`; `l[i] = t`; slices `sl[0..2]`; `l.sorted()`; `l.copy()` (shallow); `let b := l` (container copied, ELEMENTS shared); `l + [..]`; a plain parameter (container copied, elements shared; `@` shares all); a function returning an element or a shared variable (`return m[0]`, then `let r := f(m)` shares); comprehension loop variable and comprehension element expression (`[t for i in 0..2]` holds t twice, `[row for row in m]` shares the rows).

Copies: `$x` (deep); `let x := l[i]`; `let x: T = l[i]`; `for s in l` variable; `l * n` (elements copied); `extend(o)` (elements copied); `first()`, `last()`, `pop()`, `get()` results; `let r := f()` of a fresh value.

Representation chosen: `str` and flat lists stay plain values (`std::string`, `std::vector<scalar>`). An element that is a string or list is `std::shared_ptr<T>` (`list[str]` = `vector<shared_ptr<string>>`, `list[list[int]]` = `vector<shared_ptr<vector<long long>>>`), so copying a container is the VM's shallow copy. A string or list VARIABLE that appears where the VM shares it (`computeBoxed`: list literal element, `append`/`insert` argument, `l[i] = v`) is held as `std::shared_ptr<T>` too (rebinding assigns a new cell). `return` of a boxed variable or of an element falls back (sharing with the caller is not modelled). Mutating bridged methods on lists of cells fall back (read-back would break object identity); non-mutating ones go through the bridge (results are fresh copies, correct for first/last/get/join/count/index).

## Design notes for comprehensions (not implemented)

Comprehension loop variables over a list of cells are NOT copies: bind `auto v = l[i]` (boxed alias). Element expression that is a variable or element shares it (`handle()`; add the comprehension element VAR to `computeBoxed`). Emit as a statement expression `({ T r; loops...; r; })`; reuse `Emitter::forEach` with a synthetic `ForEachStmt` and a body callback; `if` clauses wrap the next clause. Note `!=` in a filter is truthiness (probe c7/c8 gave `[]`). Slices: `a..b` exclusive, `a...b` inclusive, `..b` allowed, no open end `a..`, negative step is an IndexError, empty range slice is an error for `4..0..-1` ("A range used as an index must be a non-empty integer range with a positive step") but `0..0` gives `[]`.

## Files changed so far

`src/transpiler/strict_emit.cpp` (kind `K::G`, `cppT`, `VarInfo::boxed`, `handle`, `isPlace`, `computeBoxed`), `include/ylang/strict_rt.hpp` (`mkc dr deep cellcopy list_rep_c list_extend_c deq dhas list_insert list_reverse list_sort_str vof fmt_g from cv`), `src/strict_rt.cpp` (`V::newlist push len at str`).

## Not verified

`list_insert` clamping, `sort()` order of strings and `pop` on an empty list error text against the VM; `-O3`, sanitizers, leaks, fuzz: all unrun for the new code.
