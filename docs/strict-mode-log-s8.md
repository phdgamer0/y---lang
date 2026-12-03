# Strict mode, stage S8: log (lists of tuples, lambdas, `int | float`, comprehensions, sets; stage PARTLY done)

Branch `strict/s8`, base `8eae7d6`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `scripts/strict_fuzz.py` (`--s8`),
tests in `tests/strict/native/` (`tuple_list`, `lambda_*`, `num_*`, `dict_comp`, `set_ops`, `port_*`, `fuzzn_*`), benchmarks in `tests/transpile/bench/strict/` (`lambda_apply`, `list_tuples`).

RESULTS_PLACEHOLDER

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

