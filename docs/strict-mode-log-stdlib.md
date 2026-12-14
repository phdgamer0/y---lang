# Strict mode: stdlib typing and native library calls (2026-12-14)

Branch `stdlib/typing` (from feature-transpiler c00d088). Owner go-ahead: "stdlib typing + native library calls".

## Sweep

The VM registers ten built-in modules: Math, Random, Time, Os, System, Regex, FileStream, Vector, Events, Serial. A name-by-name
comparison of every `define("...")` in `src/stdlib/` with the `@Module.name` rows of `src/strict_sigs.cpp` found:

- Math, Random, Time, Os, System, Regex, FileStream: every function the VM defines already has a row. No gap.
- Vector: the nine own methods had rows; the generic functional methods a vector also answers (`All_Of`, `Any_Of`, `None_Of`,
  `One_Of`, `find`, `select`, `reject`, `partition`, `map`; handled in `methods.cpp` for a VECTOR target) had none. Gap.
- Events, Serial: no rows, the whole library was refused ("the library 'Events' has no strict signatures yet"). Gap.
- Raylib, OpenNN, FFI, Socket: external or optional libraries, not built into the VM. Left refused.
- No library function takes or returns a fixed-width type: `read_bytes` returns plain `list[int]`, `Serial.read/write` use `str`/`int`.
  Nothing to type as int8..uint64 / byte / float32 now (packed `bytes` and fixed-width native are later stages).

## Signatures added

Events (8, all `-> None`): `key_down(int)`, `key_up(int)`, `key_press(int)`, `mouse_move(int, int)`, `mouse_down(int)`,
`mouse_up(int)`, `mouse_click(int)`, `mouse_click_every(int, int, int)`.

Serial (4): `Serial.open(str, int) -> serial`, `serial.read(int) -> str`, `serial.write(str) -> int`, `serial.close() -> None`.
`serial` is a new opaque handle class (like `file`, `path`, `permission`); it is written `Serial` in annotations
(`let s: Serial = Serial.open(...)`), a user class named `Serial` wins.

Vector (11): `All_Of/Any_Of/None_Of/One_Of(function[(T) -> bool]) -> bool`, `find -> T | None`, `select/reject -> vector[T]`,
`partition -> list[vector[T]]`, and `map`: a function returning int gives `vector[int]`, float gives `vector[float]`, any other
type gives `list[U]` (the VM builds a vector only when every result is a number; probed with bool and str results).

Totals: Events +8, Serial +4 (+1 type), Vector +11.

## Native

Native library calls already go through the S21 mechanism (typed `ylt::` entry point when the arguments are scalars, else
`ys::call_mod` into the VM's module). Events and Serial use `ys::call_mod`/`ys::call_method`; no new mechanism.

- `Events`, `Serial` added to the import whitelists of the emitter; a `serial` handle is held as a `ys::V` (kind RG, like a file).
- `typeof(<library module>)` is native now (`"class"`, what the VM prints for every module).
- Vector functional methods (`select`, `map`, ...): refused natively with "vector method select" (a native lambda cannot be called
  by the VM's method code; a native loop over `ys::Vec` is a separate piece of work). The checker accepts them.

New native programs: `tests/strict/native/stdlib_events`, `stdlib_serial` (opens `/dev/null`: "Error from tcgetattr", and a missing
port: "Failed to open port"). Checker tests: `tests/strict/bad_stdlib_events_serial`, `tests/strict/ok_stdlib_vector_functional`.

## Manifest (strict_examples/MANIFEST.tsv)

Seven `library` rows are now `strict` with a strict file: ch13 `i4`, `vc`, `vd` (Vector), `o_Events`, `events_import` (Events),
`o_Serial`, `sr` (Serial). The old reason for i4/vc/vd ("'vector' of the library 'Vector' has no strict signature yet") was stale.
Native after refresh: `i4`, `o_Events`, `events_import`, `o_Serial`, `sr` yes; `vc` (const vector) and `vd` (in-place vector method
whose result is used) stay refused by the existing vector limits.
Four rows became `dynamic-by-purpose` (deliberate errors the checker refuses): ch06 `t3`, ch13 `events_args`, `serial_fail`,
`example programs/serial_module`.
Strict rows: 2299 -> 2306. Native: 2070 -> 2075.

## Left refused, with reasons

- Raylib (10 example programs, `o_Raylib`, `raylib_missing`), OpenNN, FFI, Socket: external optional libraries; "the library X has
  no strict signatures yet". They need their own typed signature tables when they ship with the VM.
- Deliberately missing names (`Nope`, `Mth`, `Math.Sqrtt`, `Math.Nope`, `Nada`, `Pow`, `math`, `pure`) stay refused: the VM raises
  an error for them and the checker says so.
- `Os.Getenv` (ch01/p7/b41): the library has `Os.Env`, not `Getenv`; the VM raises AttributeError. Stays refused.

## Bugs found

None in VM behaviour; no VM or stdlib behaviour changed, the book is untouched.

## Owner questions

- `vector.map` returns a `list` when the function returns bool or str but a `vector` for int/float: intended? Typed as the VM
  behaves (overloads int, float, other).
- `Events` keys are X11 keysyms on Linux but virtual-key codes on Windows (`wVk`): the signature is `int` either way; a typed
  key-code Enum would be a library design decision.

## Checks

strict suite 199 passed 0 failed; native suite all pass; strict_examples_check --all 3870 rows, 0 failures; strict_native_all 2075 programs, rc 0, 0 differences; fuzz 0.
