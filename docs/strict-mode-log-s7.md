# Strict mode, stage S7: log (dicts, tuples, set literals; stage PARTLY done)

Branch `strict/s7`, base `970ede1`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `scripts/strict_fuzz.py` (`--dicts`, `--tuples`),
tests in `tests/strict/native/` (`dict_*`, `tuple_*`, `set_*`, `port_okbasic`, `fuzzdict_*`, `fuzztup_*`), benchmarks in `tests/transpile/bench/strict/` (`dict_count`, `dict_str_count`, `tuple_step`).

## State of the work items

| item | state |
|---|---|
| 1 dicts `dict[K, V]` | DONE for K in {int, str} and V in {int, float, bool, str}: variables, parameters (copy / `@`), literals, index read / write / compound write, `delete`, `get`, `keys`, `values`, `clear`, `is in`, `length`, `for k in d`, `for k, v in d`, `$d`, printing. NOT done: dicts as results of a function, in a global, in a list or a field, `items()`, `{k: v for ...}`, `dict[str, list[int]]`, enum / float / bool keys, `update`, `pop`, dict equality |
| 2 tuples | DONE for tuples of int, float, bool, str and nested tuples: literals, literal index (also negative), `let a, b = t` unpacking, parameters, results, `===`, `==`, ordering, `length`, printing. NOT done: `list[tuple[...]]`, `Color.items()`, tuples with enum elements, `for x in t`, `is in` a tuple, a non-literal index |
| 3 `int \| float` | not started |
| 4 lambdas, function values | not started |
| 5 sets, `list \| None`, variadics, `__traverse__` | sets: literals of `set[int]` / `set[str]` with `length`, `is in`, printing, copies only (no `add`, no loops, no `set()`); the rest not started |
| 6 `return` / `break` / `continue` in `try` with `finally` | not started |

## What the VM does (probed on the VM before each construct; programs in `tests/strict/native/dict_*`, `tuple_basic`, `set_basic`)

### Dict order: the proof of the typed map

The VM's dict is `std::unordered_map<Value, Value, ValueHash, ValueEqual>`; the hash of an int is `std::hash<long long>(v) + 0x9e3779b9`, of a string `std::hash<std::string>(s) + 0x9e3779b9`. The native
dict is `std::unordered_map<K, V, DH<K>>` with the same two hashes (`ys::Dict`; the functor is not `noexcept`, as `ValueHash`, so libstdc++ caches the codes in both). **Chosen: the typed map for int and str keys**
(D61 allowed it with a proof). Same hash, same libstdc++, same sequence of operations on the container gives the same bucket count and node order, but "same sequence of operations" had to be found out, because
the VM does not insert in source order everywhere. What the fuzzer and the probes found:

| VM operation | what the container sees | native |
|---|---|---|
| dict literal `{a: 1, b: 2}` | `OP_BUILD_DICT` pops the pairs last first: the map is filled in REVERSE source order, a key written again later in the source keeps the position of its last write; the keys and values are evaluated in source order first | `ys::Dict` filled with `try_emplace` in reverse, after all pairs were evaluated into temporaries |
| `d[k] = v` | `items[k] = v` | `d[k] = v` (key first, then the value) |
| `let e := d`, a plain parameter | `shallowCopy`: copy constructor (the order stays) | copy constructor |
| `$d` | `deepCopy`: a fresh map filled in the iteration order of the old one (so the copy can print in another order) | `ys::dcopy`: the same loop |
| `d.clear()` | `auto dying = std::move(d->items); d->items.clear()`: a moved-from libstdc++ map has ONE bucket again, `clear()` alone keeps the bucket count | `ys::dclear`: the same two statements (found by the fuzzer: 11 of 350 programs differed before) |
| a call with constant arguments to a pure function | the compiler runs it at compile time (`tryExtractConstant`) and every load of the result goes through `freshConstant` = `deepCopy`: a dict returned from such a function comes back re-inserted (this is why `a1()` printed its keys in the reverse of what `a2()`, a function with a call in it, printed) | NOT modelled: **a function that returns a dict makes the file fall back** (a call is only folded when it contains no call itself, the exact rule is in `compiler.cpp`, `tryExtractConstant` / `OP_CTLE_TICK`) |
| `for k in d`, `for k, v in d` | a snapshot of the pairs (an insert or a delete in the body is not seen; a deleted key is still visited with its old value) | `ys::dsnap`, a vector of the pairs in iteration order |
| printing | `{"a" : 1, "b" : 2}` (space before the colon), `{:}` when empty, strings quoted and not escaped, floats as `2.0` | `ys::fmt_d` |

Texts and positions: a missing key is `KeyError: Key not found: zz` at the `[`; `delete` of a missing key is `Cannot delete key zz: it is not in the dictionary` at the `delete` keyword; `d[k] += v` of a missing key raises the
read error at the `+=` BEFORE the right-hand side runs; the keys of `d[g()] = f()` are evaluated before the value (`g` then `f`); an int that grew past 64 bits stored as a value is
`TypeError: Cannot put bigint() into dict()[string(), int()] as a value` (`[int(), int()]` for int keys) at the `=` / `+=` and the dict is unchanged; the same overflow inside a dict LITERAL has another text (`Type mismatch for 'x': expected dict()[...]`), so a literal
whose values or keys can overflow falls back; a bigint as a key falls back. `d.get(k)` is `None` for a missing key, `d.get(k, x)` evaluates `x` always. `if d:` is false when empty, `typeof(d)` is `dictionary`.

### Tuples

Printed `(1, "one")`, one element `(5,)`, a float slot holds `2.0` after `let t: tuple[int, float] = (1, 2)`. `==` and `!=` compare truthiness (every tuple is truthy), `===` is structural (`(0.0, 1) === (-0.0, 1)` is true),
`<` `<=` `>` `>=` look at the first element only (`(1, 2) < (1, 3)` is false, `(1, "a") <= (1, "b")` is true, `(1, 9) >= (1, 0)` is true). A literal index outside the tuple is a checker error. An int that grew past 64 bits in a tuple literal has
the text `Type mismatch for 'w': expected tuple()[int(), int()], got tuple()[bigint(), int()]` (falls back).

### Sets

The VM's set is `std::unordered_set<Value, ValueHash, ValueEqual>` with the same hashes; `OP_BUILD_SET` pops the elements last first and `setAdd` is `insert` (after a `deepCopy` of the element): the literal is filled in reverse, as the dict. Printed `{3, 4}`, empty `{,}`. `$s`
re-inserts in iteration order (as the dict).

## Representation

| y-- | C++ |
|---|---|
| `dict[K, V]` (K int or str, V int, float, bool or str) | `ys::Dict<K, V>` = `std::unordered_map<K, V, ys::DH<K>>`, held by value; a parameter that the body does not change is a `const &` |
| `set[int]`, `set[str]` | `ys::Set<K>` |
| `tuple[...]` of scalars and tuples | `std::tuple<...>`; an element is read with `ys::tget<I>` (by value: the tuple may be a temporary) |

## Not modelled (the file falls back)

A function or method that returns a dict (see the table), a dict in a global variable (a function could change it while a caller holds a `const &`), a dict in a list, a field or a tuple, a dict method other than the ones listed, a compound store into a dict element
whose right-hand side calls a user function, dict / set / tuple equality other than the rules above, a conditional expression that yields a dict, set or tuple, `for` over a tuple or a set, a set method, `set()`.

## Bugs found

1. (fuzzer) `d.clear()` kept the bucket count natively; the VM's move-out leaves one bucket. Fixed (`ys::dclear`).
2. (probe) the VM fills a dict literal in reverse source order; the first native version inserted in source order. Fixed.
3. (probe) `$d` re-inserts in iteration order. Fixed (`ys::dcopy`).
4. (probe) a dict returned from a function that the compiler folds at compile time comes back re-inserted: such functions fall back. Not a bug of the VM that this stage can fix.
