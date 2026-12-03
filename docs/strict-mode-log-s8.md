# Strict mode, stage S8: log (lists of tuples, lambdas, `int | float`, comprehensions, sets; stage PARTLY done)

Branch `strict/s8`, base `8eae7d6`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `scripts/strict_fuzz.py` (`--s8`),
tests in `tests/strict/native/` (`tuple_list`, `lambda_*`, `num_*`, `dict_comp`, `set_ops`, `port_*`, `fuzzn_*`), benchmarks in `tests/transpile/bench/strict/` (`lambda_apply`, `list_tuples`).

## State of the work items

| item | state |
|---|---|
| 1 `list[tuple]`, tuple loops / unpacking, enum tuples, `dict.items()`, `Color.items()` | DONE (word_frequency, prime_sieve, types_enum native; ok_enum_types still blocked by `dict[Color, str]` and more) |
| 2 lambdas, `function[...]` values | DONE except `cached` (falls back) and function values in lists / fields / dicts |
| 3 `int \| float` | DONE for variables, parameters, results, lists, operators, wide override results; no `x is int` narrowing, no fields |
| 4 dict values that are lists, dicts returned from functions, dicts in fields / lists, `items()`, dict comprehensions | PARTLY: `items()` and dict / set comprehensions done; dict values that are lists, dict results (fold rule not measured), dicts in fields / lists NOT started |
| 5 variadics, `__traverse__`, set `add` / loops, `list \| None` | PARTLY: set `add` / `remove` / `discard` and set loops done; variadics, `__traverse__` (needs `int \| str`), `list \| None` NOT started |

## Coverage (`scratch` loop over `tests/strict/ported/*.ymm`, `ok_*.ymm`, `types_*.ymm`; 33 files, 2 dynamic)

**18 of the 31 strict programs native** (S7: 10; target 18 reached). New: `prime_sieve`, `types_enum`, `word_frequency`, `game_of_life`, `ok_lambda`, `rpn_calculator`, `classes_inheritance_super`, `types_classes`.
First blocker of the 13 still on the old backend (`ok_dynamic_pragma`, `ok_import_from_dynamic` are dynamic files and never native):

| program | first blocker |
|---|---|
| `base_conversion`, `ok_operators`, `types_basic` | `bigint` (fallback by decision) |
| `matrix_multiplication`, `memoized_fibonacci_bigint` | `bigint` results (fallback by decision) |
| `ok_classes_typed` | `__destruct__` (by decision) |
| `ok_imports`, `ok_imports_typed`, `ok_modules` | imports (by decision) |
| `stack_and_queue` | `__traverse__` (and `int \| str` unions) |
| `ok_collections` | `dict[str, list[int]]` (then set methods, `minmax`, ...) |
| `ok_enum_types` | `dict[Color, str]` (then `function[(Color) -> str]`, enum fields) |
| `ok_functions` | variadic parameter (then `cached`, `**kwargs`) |

## Results (final binary, run after the last code change)

* `bash tests/run.sh build/release/ymm`: 229 passed, 0 failed. `bash tests/strict/run.sh build/release/ymm`: 123 passed, 0 failed. `bash tests/strict/native/run.sh build/release/ymm`: all 309 programs pass (251 before); **58 new**, each asserted
  by the runner to report `strict-native: yes`: 18 hand-written (`tuple_list`, `tuple_big`, `lambda_basic`, `lambda_errors`, `lambda_assign`, `lambda_global`, `num_float`, `num_store`, `dict_comp`, `set_ops`, `port_primesieve`, `port_wordfreq`,
  `port_gameoflife`, `port_oklambda`, `port_typesenum`, `port_rpn`, `port_classesinh`, `port_typesclasses`) and 40 `fuzzn_*` kept from the fuzzer.
* Fuzz (`scripts/strict_fuzz.py --s8`, compared with the VM through `scripts/transpile_check.py --strict`, all programs native): seeds 6 to 9, 250 each = **1,000 programs, 0 differences on the final binary**; before the last two small changes seeds 1 to 5
  (40 + 4 x 250 = 1,040) also had 0 differences. The first 40 programs found 16 differences (the BigInt store rule and a dangling element read, both fixed). Total new fuzzed programs equal to the VM: 2,040.
* `-O0` against `-O3` (`scripts/transpile_opt_check.sh`), ALL 309 native tests in 4 chunks: 80 + 78 + 76 + 75 = 309 same, 0 different.
* Sanitizers (`YS_LEAKS=1 scripts/strict_sanitize.py`), ALL 309 native tests: clean 307, reports 2: `int_locked_vars` (the BigInt box of an overflowing `:=` variable, known since S3) and `obj_mutual` (a reference cycle, by decision). Both are older tests, not touched here.
* `ymm --emit-cpp` of the 242 non-strict programs of `example programs` and `tests/transpile`: byte-identical to the output of a copy of the 8eae7d6 binary (`scratch/base`), run after the last change.

### Speed (`scripts/strict_bench.py --runs 3`, machine shared, wall times noisy; instructions in millions)

| program | VM | old backend | new backend | hand C++ | new / hand |
|---|---|---|---|---|---|
| lambda_apply (3M iterations, two lambdas called through a `function[(int) -> int]` parameter) | 1.935s 22195Mi | 5.717s 51851Mi | 0.027s 280Mi | 0.019s 136Mi (`std::function`) | 1.43x time, 2.06x ins |
| list_tuples (200k tuples appended, 20 passes with `for a, b in ps`) | 0.648s 6166Mi | 0.903s 8999Mi | 0.041s 229Mi | 0.022s 74Mi (`vector<tuple>`) | 1.85x time, 3.10x ins |

The list of tuples is a list of `shared_ptr` cells (one allocation per tuple), which is the whole gap to the hand-written vector of values.

## Bugs found
1. (fuzzer) a BigInt stored into an `int | float` place is a float in the VM; the first native version kept the BigInt.
2. (fuzzer) `println(nl[-1], nl.pop())`: the element was bound by reference and the cell freed by `pop`; elements of immutable cells are now read by value.
3. (probe) a conditional of two function values compiled to invalid C++ although reported native (`?` type); now emitted, and a conditional of a list of objects falls back.
4. (probe) `transpile_check.py --strict` does not assert the native backend: a program that silently falls back passes it. `tests/strict/native/run.sh` does assert it (it caught `set_ops`).

## Not verified
* `cached` lambdas / functions (fall back, not measured). Function arguments through a function value that are ints that may outgrow 64 bits fall back (the VM names the lambda's parameter in the error).
* The wording of a VM `TypeError` for a BigInt tuple literal in an argument, list element or untyped `let` (such literals fall back).
* `ys::nbin` of int ** int goes through the VM's constant-folding operator (`EvaluateConstBinary`, as `powf_` does): same result in the 2,040 fuzzed programs, not proven for every exponent.
* Dict order of `items()` after `update` / `pop` (those still fall back), `list[tuple]` equality with NaN elements, `typeof` of an `int | float`.
* The sanitizer does not instrument the VM library; the two leak reports above were not re-run against the base binary.


## What the VM does (probed on the VM before each construct)

### Tuples and lists of tuples
* `dict.items()` is a list of `(key, value)` tuples in the dict's iteration order, `Color.items()` a list of `(name, value)` in declaration order (an enum member is its int / str at run time, so a tuple holding one prints `(1, "b")`).
  `lst.pairs()`, `zip`, `sorted()`, `reversed()`, `copy()`, `take`, `+`, `*`, `is in`, `===` work on lists of tuples as on any list. `for a, b in list_of_tuples` and `for x in tuple` loop as written.
* A tuple is immutable, so a list cell holding one is never observed as shared: `list[tuple[...]]` is a list of cells (`std::shared_ptr<std::tuple<...>>`, the same shape as a list of strings) and an element is read by value.
* An int expression that outgrows 64 bits inside a tuple literal is a `TypeError` whose text depends on the statement: `Type mismatch for the return value of 'f': expected tuple()[int(), str..], got tuple()[bigint(), ..]`
  at the `return`, `Type mismatch for 'w': ...` at a typed `let` (a lambda's name is the empty string); in an argument, an untyped `let` or a list element the text is another one or the value stays a BigInt. Native: the `return` and typed `let` forms are emitted
  (`ys::raise_tuple_big`), any other literal that can overflow falls back.

### Lambdas and function values
* The checker refuses a lambda that names a local of the enclosing function (`S0018 unknown-name`): a strict lambda sees its parameters and the globals only. There is no capture to model. A global is read when the lambda runs.
* A function value prints `<function name>` (named function) or `<function>` (lambda), `typeof` is `function`. A function variable can be reassigned to another function of the same type; a function can return a lambda and take function parameters.
* A lambda that can fall off its end is a checker error, so a lambda with a result type always returns. Errors inside a lambda carry the lambda's own position; the VM prints a `called from` trace (not compared).
* `cached` lambdas and `cached` functions are NOT native (the file falls back): the memo table's key rules were not measured.
* Passing a function value to a library method (`map`, `select`, `sort_by`, `max_by`, `fold`, `find`) runs the VM's own method with a native callable (`ys::V::native`); `map` on a list of objects is native (`ys::list_map`).

### `int | float`
* Held as `ys::Num` (an int, possibly a BigInt held as `ys::I`, or a float). Every operator uses the rule of the VM for the two kinds that meet (`ys::nbin`: the same helpers the typed code uses; int ** int goes through the VM's operator).
* Storing a BigInt into an `int | float` place turns it into a FLOAT: `let x: int | float = m + 1` (m = 2**63 - 1) holds `9.223372036854776e+18`; the same for a parameter, a return value, a list element, `append`, `=` and `+=`. The expression itself
  stays a BigInt (`println(m + 1)` prints `9223372036854775808`). Native: `ys::num_store` at every store, the operators keep the BigInt (found by the fuzzer, 16 of the first 40 programs differed).
* Methods of `int | float` are a checker error. `x ** y` with run-time exponents is allowed here (the typed int path still refuses it).
* An override whose declared result differs from the base (`area() -> int` over `area() -> int | float`) is a `wide` group: the C++ method returns `ys::Num`, the call site narrows it to the declared type.

### Comprehensions, sets
* `{k: v for ...}` and `{x for ...}` fill the container in iteration order with `d[k] = v` / `insert` (the key is evaluated before the value); a literal is filled in reverse (S7). Several variables (`for k, v in d`) work.
* `s.add(x)` is an insert, `discard` an erase, `remove` of a missing element is `KeyError: Element not found in set: x`. A `for` over a set runs over a snapshot in the set's order (an add in the body is not visited).
* A `println` that has an argument reading an element of a list and a later argument that removes it (`println(xs[-1], xs.pop())`) prints the old value: elements of immutable cells are read by value (found by the fuzzer: native read a freed cell).

### Methods of numbers
* `n.is_prime()` and the other VM methods of ints and floats are called through the boxed bridge on a copy of the number.

### Not modelled (the file falls back)
Cached functions and lambdas; function values in lists, fields or dicts; dict values that are lists (`dict[str, list[int]]`); a function returning a dict; a dict in a global, a field or a list; variadic and `**` parameters; `__traverse__`;
`int | str` unions; `list[T] | None`; sets beyond literals, `add`/`remove`/`discard` and loops (`union`, `set()`...); dict keys that are enums; `__destruct__`; imports; `bigint`.

