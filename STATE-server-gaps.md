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

## Open
- `m.data` on a `Http.WebSocketMessage`: checker type is `<error>`, http.json of the library has no `properties` for WebSocketMessage (library side).
- Item 5 and NATIVE-GAPS-2.md not started.
