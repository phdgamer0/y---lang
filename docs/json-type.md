# The `json` type

Owner ruling 2026-12-19. `json` is a built-in type for JSON-shaped data: a value that is

* `None`, `bool`, `int`, `bigint`, `float` or `str`, or
* a `list` of json values, or
* a `dict` with `str` keys and json values.

The VM has no new value: a json value is an ordinary VM value (a dict, a list, an int ...). `json` is a type of the
strict checker and of the strict native backend. A non-strict file may write `json` as a type too: the VM then checks the
top level only (`None | bool | int | bigint | float | str | list | dict`), not the nesting.

## Writing it

```
let v: json = Json.parse(text)              # a library result (y-lib-json 0.1.2 and later)
let w: json = {"a": [1, 2.5, "x", None]}    # a literal: lists and dicts inside are json too
let l: list[json] = [1, "a", [2]]
let d: dict[str, json] = {"k": 1, "j": [1]}
define function f(const x: json) -> json: { return x }
```

Assignable to `json`: `None`, `bool`, `int`, `bigint`, `float`, `str`, a `list[T]` and a `dict[str, T]` whose element type is
assignable to json (so `list[int]` and `dict[str, list[str]]` fit), a union of such types, and `json` itself. Not
assignable: a tuple, a set, a vector, a range, `bytes`, an object, a function, a `dict` with other keys. `json | None` is
`json`. A `json` value is assignable to nothing else (not even `any`-like places): it has to be narrowed first.

## Reading it: narrowing

A json value has no members: `v["a"]`, `v + 1`, `length(v)`, `for x in v`, `v.keys()` are errors. Print it, compare it
with `None`, ask `typeof(v)`, pass it on, or narrow it with `is ... as`:

| test | the binding has the type |
|---|---|
| `v is dict as d` | `dict[str, json]` |
| `v is list as l` | `list[json]` |
| `v is str as s` | `str` |
| `v is float as f` | `float` |
| `v is bool as b` | `bool` |
| `v is int as n` | `int \| bigint` (the VM's `int` test is true for both; write `int(n)` for a plain int, which raises `OverflowError` when it does not fit, or test `n is bigint`) |
| `v is bigint as n` | `bigint` |
| `v is None` / `v === None` | (no binding; the test is an ordinary condition) |

`typeof(v)` reports the run-time type as always (`"dictionary"`, `"list"`, `"integer"`, `"float"`, `"string"`, `"boolean"`, `"None"`).
Only the `as` form narrows json. The plain test `if v is dict:` leaves `v` as json (nothing guards the reads below it
from another write to `v`), and the `else` branch of a test does not narrow either. A read out of a narrowed
container is json again: `d["a"]` of a `dict[str, json]` is json, to be narrowed in its turn (`if d["a"] is int as n:`).

```
define function show(const v: json) -> None: {
   if v is dict as const d: {
      for const k in d do: { println(k, typeof(d[k])) }
   } elif v is list as const l: {
      println(length(l))
   } elif v is int as const n: {
      println(n + 1)
   } else: {
      println(typeof(v))
   }
}
```

## Libraries

A library row may write `json` as a parameter or result type (`@Json.parse(str, bool?, function?) -> json`; docs/libraries.md).
A parameter typed json refuses a tuple, a set, an object or a dict with a non-str key in the checker and, in a
library written with the kit, at run time (deeply). y-lib-json 0.1.2 returns `json` from `parse`, `read_file`, `patch`,
`merge_patch`, `from_flat_dict`, `from_binary` and the pointer's `get`, `set`, `remove`.

## Native backend

A json value (and a `list[json]`, `dict[str, json]` made by narrowing) is the VM's own value held as a `ys::V`.
Native code supports: `let` / assignment / parameters / results of json, literals (`ys::V::newlist` / `newdict`
filled in order), library calls, `is T as x` (`ys::json_kind` tells the kind; scalars are read out with `as_b` / `as_f` /
`as_s` / `as_I`), `=== None`, `typeof`, `string`, `repr`, `println`, `length` of a narrowed container, an index read of a
narrowed list or dict, and a `for` loop over a narrowed list (its elements) or dict (its keys).
Not native (the program falls back to the old backend, which may refuse too; `YMM_STRICT_REPORT=1` shows the reason):
a json field of a class, a json value captured by a closure, an in-place change of a json container (`l.append(x)`,
`d[k] = x`), a method call on one, a reference loop, `as @n` / `as $n` of a json value.
A json value is shared when it is assigned (`let w: json = v` is the same VM value): natively nothing changes a json
container in place, so this cannot be seen; a library that changes its argument in place would show it.

## Limits

* The nesting of a json value is not checked at run time (the VM sees a dict or a list). A `list[json]` that was filled
  through a typed list of another kind is still a list of JSON-shaped values: the checker only lets such values in.
* `json` has no `bigint`-free form: a JSON integer too big for an int is a bigint, hence `int | bigint` after `is int`.
