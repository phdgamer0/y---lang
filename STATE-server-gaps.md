# STATE server gaps (branch native/server-gaps)

## Done
- Item 1 (unions): one general form. `isGenUnion` (strict_emit_types.cpp): a union of members that each have a C++ type (fixed-width numbers, bytes,
  functions, task / channel / lock handles, user classes, any list / dict / set as a shared cell `ys::Cp`, tuples, a library object as `ys::V`, bigint as `ys::Num`)
  is one `std::variant`, kind `K::U`. `flatListT` now means "any container held as a cell". Matrix (union_matrix.py, RUN=1 builds and compares with the VM): 102 -> 291 native and equal to the VM.
- Item 2: handles (Mutex, RwLock, Atomic, Channel, Task) as fields; `dict[str, Mutex[Room]]`, `list[Task[int]]`, `list[Channel[str]]`. `feq` for handles (VM: two locks / channels are `===`, tasks by identity).
- Item 3: `<<@hub>>` of an `@` parameter / alias that holds an object or a handle and is never rebound: the closure keeps the same handle.
- Item 4 (part): `Http.WebSocketMessage | None`, `Http.ServerEvent | None` (lib class + None is the VM value, `fileUnionT`); lib object + other members: `ys::V` alternative.

## Decisions
- Small bigint value in a `bigint | X` union: `is bigint` is false for it (VM), `bigint | float` stores a small value as the float (VM).
- A small bigint that the checker narrowed away becomes the None member in `un_narrow` (matches what the VM's following tests see).
- Enums in unions (`Level | int`): not done (VM: an enum member is a plain int/str, `is Level` is always false).
- Printing a union that has a function or handle member is refused at emit time.

- Item 5 (apps): arena, kvd and plotd are strict native and give the VM's output on every line of their `cases`. Library-side and emitter changes: dicts of library objects, `dict[str, json]` methods,
  `d.pop(k)` with the result dropped, a list comprehension over task handles, `===` of two library objects, `<<@self>>` captures, an `@` argument of a plain object, a property the library file does not list, `x is in d` with a key that may be a bigint.
  The apps needed small source edits where a deep refusal remains (see Open): a `let const` for the lock guard, `up: int = -self.width`, a typed key, a hoisted operand, `enumerate` over a json list.
- S0030 for a library that is not installed says so and names `yenv install NAME`.
- NATIVE-GAPS-2 item 5 (strFrozen): an `@s: str` parameter no longer turns the whole-program analysis off; only a call that hands it a cell something else can hold does (or a use of the function as a value).

## Open
- `tickets` cannot be tried: the libraries QRgen and Tui are in no yenv I may use (~/.yenv is read only).
- Tuple with an element that may overflow (`[(Move.UP, -self.width)]`) is refused; and the VM / native differ for `let xs := [(1, -w)]` with w = INT64_MIN (VM raises a type mismatch, native prints the big number) - this predates my work (installed ymm does the same).
- `x.lock().field.method()` (a lock guard used as a temporary) is refused by the const-mark analysis; `enumerate(json list)` and a dict literal with a call operand that changes text are refused.
- Enums in unions (`Level | int`).
- NATIVE-GAPS-2 items 1-4, 6 (rest), 7-13 not started.
