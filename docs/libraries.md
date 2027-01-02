# Libraries in strict mode

External libraries (the C++ ones built with the library kit: `liby-<name>.so`, `.dylib`, or `y-<name>.dll` on Windows) are usable from a `#mode=strict` file
when they come with their signatures. The checker types their calls, and the strict native backend (`ymm -t`) runs them.

## The signature file

The kit writes it: run any program that imports the library with `YMM_LIB_DESCRIBE=<folder>` and the library writes
`<Module>.json` into the folder (the module name as the library spells it: `KitTest.json`, `Raylib.json`). Install it
next to the library file. The checker looks where `import` looks for the library, in the same order:

1. `./liby-<name>.so`, `build/liby-<name>.so`, `liby-<name>.so` in the folder of the running program (a native program can be handed on with its
   libraries next to it), `~/.yenv/lib/liby-<name>.so` (the name as written, then lower case; `y-<name>.dll` on Windows);
2. in the folder of the first one found, the first existing file of: `<Module>.json`, `<module>.json`,
   `<module>.ylib.json`, `ylib.json` (only when its `module` or `name` is this module).

An installed library wins over the built-in module of the same name (`Json`, `Csv`, ...): `import Json` loads `liby-json.so` when
one of these files exists, in the VM, the checker and native builds. The names the native backend emits directly (`Math`, `Time`,
`Os`, `FileStream`, `Collections`, ...) are refused there with a reason, and the program is built on the old backend.

No library file found, or no signature file next to it: `S0027 no-signature` with the reason as a help line.

### Format

A JSON object. The kit writes these keys; every one is optional:

| key | content |
| --- | --- |
| `module` | the module name |
| `functions` | `[{"name", "sig", ...}]` module functions |
| `values` | `[{"name", "type"}]` constants of the module (`KitTest.ANSWER`) |
| `enums` | `[{"name", "members": [["DARK", 0], ["MID", 5]]}]` |
| `classes` | `[{"name", "parent", "constructor": {sig}, "methods": [{sig}], "statics": [{sig}], "constants": [{"name", "type"}], "properties": [{"name", "type", "readonly"}]}]` |
| `signatures` | `["row", ...]`: rows in the same notation, see below (this is what a `ylib.json` manifest carries) |

Only `sig` (a row), the names, the enum members, the constant types, the `properties` and the `ref` flag of a parameter
are read; the other keys (`params`, `doc`, ...) are for the language server and the manual.

### Row notation

The notation of the built-in tables (`src/strict_sigs.cpp`):

```
@KitTest.Add(int, int) -> int              a module function
@KitTest.Scale(float, float?) -> float     `T?`: an optional parameter (only at the end)
@KitTest.Combine(int, *Opt | list | int) -> int    `*T`: the last parameter repeats (none included)
@KitTest.Buffer(int) -> Buffer             a constructor: the module name, the class name
@KitTest.Pt.at(int) -> Pt                  a static function of a class
@KitTest.Buffer.size() -> int              a method (in "methods"); in `signatures` written without the '@': KitTest.Buffer.size() -> int
```

Types: `int float num str bool bigint None any json bytes`, `list[T] set[T] dict[K, V] tuple[...]`, unions `A | B`, the
classes and enums of the library by their bare name (`Buffer`) or qualified (`KitTest.Buffer`), and a bare `function`
(any function value). A bare `list`, `dict`, `set`, `tuple`, `vector` is that collection of any element type.

Typing rules in strict code:

- A library class is a type: `let b: KitTest.Buffer = KitTest.Buffer(3)`, or `Buffer` after `import Buffer from KitTest`.
  It is also written `Module.Class` in parameters and results. A class with a `parent` passes where its parent is asked
  and has the parent's methods.
- A library enum is its `int` in strict code: `KitTest.Shade.MID` is an int (5), a parameter typed with an enum takes
  an int, and the checker does not check that the int is a member (the library does, when it runs). `names()`,
  `values()`, `items()`, `count()`, `name(v)`, `value(s)` are typed like those of a user enum, with ints.
- `any` as a result has no strict type: the value can be shown (`println`) or passed on, any other use of it is
  accepted by the checker (an unknown type is compatible with everything) but the native backend refuses it.
- A literal given directly to a parameter of type `any`, or a dict literal given to a bare `dict`, may hold values of
  several types at every level: `Json.stringify({"a": 1, "b": [1, "x"]})`, `Tui.Checkbox("x", false, {"on_change": f})`.
- A property (`properties` of a class, the fields the constructor sets) reads as its type: `q.version`. A `readonly`
  property cannot be assigned (`const-write`). A parent's properties are inherited.
- A parameter with `"ref": true` is a reference out-parameter (`@T` in a row). The call must pass a writable variable
  as `@x` (`KitTest.Divmod(17, 5, @rem)`); a plain value, or a const variable, is refused.
- `json` (2026-12-19, docs/json-type.md) is the built-in type of JSON-shaped data: `None`, `bool`, `int`, `bigint`, `float`,
  `str`, a list of json, a dict of `str` to json. A library result typed `json` is narrowed with `is dict as d`
  (`dict[str, json]`), `is list as l`, `is int as n`, ...; a parameter typed `json` takes any such value (the checker refuses
  a tuple, a set or an object; a kit library checks it deeply at run time). In native code it is the VM's own value held as
  a `ys::V`. A library whose functions returned `any` for such data should return `json` (y-lib-json 0.1.2 does).
- A result written as a union (`dict | list | str | int | float | bool | None`) is a union type: narrow it with `is`.
  A bare `list` or `dict` member has unknown elements, and a union that has one is not checked against the declared
  type it is assigned to (the checker accepts it, the native backend refuses it); a union of scalars is checked.
- A class constant (`Pt.LIMIT`) and a module value (`ANSWER`) have the type written in the file.

### The manifest form

One `ylib.json` describes a library, C++ (kit) or pure y--. The kit writes it (`YMM_LIB_DESCRIBE=<folder>`), `yenv submit`
and `yenv install` read it:

| key | content |
| --- | --- |
| `name`, `version`, `description` | library name (the index name, any case), `x.y.z`, one line |
| `kind` | `cpp` (a `liby-<name>.so`, on Windows `y-<name>.dll`) or `ymm` (`.ymm` files) |
| `entry` | the library file (`liby-json.so`; `mathx.ymm` for a `ymm` library); a library that builds several modules has `modules: [{"module", "entry"}]` instead |
| `abi` | `YLANG_ABI_VERSION` (`include/ylang/abi.hpp`) the library was built for; `yenv install` refuses another one |
| `dependencies` | `{"other": ">=0.1.0"}`, installed first when missing |
| `module`, `functions`, `values`, `enums`, `classes`, `signatures` | the signature part, read by the strict checker as described above. The kit also lists a class's `properties` (fields: name, type, readonly), `"ref": true` on reference out-parameters and `"static": true` on static functions: the checker reads the first two |

A library that builds several modules has `modules: [{"module", "entry", <signature part>}, ...]` and no top-level
signature part; the checker uses the entry of the module it loads.

A `.ymm` library needs no signature part: a file that starts with `#mode=strict` is typed from its source when it is imported.
The checker reads `ylib.json` as before (`<Module>.json`, `<module>.json`, `<module>.ylib.json`, `ylib.json` next to the library file);
`yenv install` writes `<module>.json` and `<module>.ylib.json` into `~/.yenv/lib`. See `tests/strict/libs/ylib.json`.

### Installed `.ymm` libraries

`yenv install <name>` of a `kind: ymm` library copies its files to `~/.yenv/lib/ymm/<name>/`. `import "mathx.ymm"` (and
`import triple from "mathx.ymm"`) looks next to the importing file, then in the working directory, then in
`~/.yenv/lib/ymm/mathx.ymm` and `~/.yenv/lib/ymm/mathx/mathx.ymm` (VM, `ymm -c`, the strict checker and `ymm -t`).
The library's own imports of its other files resolve next to it.

## The strict native backend

A strict program that imports such a library builds natively (`ymm -t`) and links `libylang_core` as always. The
library is loaded at run time by the VM's own loader (same search path as above, relative to the working directory),
and every call goes through the VM's value bridge:

- arguments are converted from the typed native values to VM values, and the result back, by the declared types;
- a library object is the VM's own instance held as a handle (`ys::V`); methods, constructors, static functions,
  enum and constant reads go through the library's own functions;
- an error the library raises is an ordinary error of the program (`try` / `catch` as in the VM);
- a function value (`define function`, a lambda) passed to a `function` parameter is a callable the library's `Caller`
  can call; an error raised in it passes through the library back to the program;
- the library's `__destruct__` runs (on the VM's stand-in object, as the VM does) when the last reference dies, at the
  end of the scope that held it, and the survivors at the end of the program; an object kept in a global lives to the end.

Current limits (the program falls back to the old backend, or is refused with the reason, when it uses them):

- a library object in a list or dict, or compared;
- `delete`, `$obj` (copy) and `@obj` on a library object;
- `any` results used for anything but showing;
- a reference out-parameter of any type but `int`, `float`, `bool`, `str` held in a plain local variable.

## Tests

`tests/strict/libs/run.sh` builds a kit-based test library (`kittest/`, with a copy of `ymmlib.hpp`), has it describe
itself, and checks: the VM output, the native output, the diagnostics for wrong calls, the missing-file message, and the
`ylib.json` form. On Linux it does this twice: with the library built as usual, and with `-DYLANG_LIBRARY -DYLANG_HOST_TABLE`, which is how a
library is built on Windows (`docs/library-abi.md`). On Windows the script builds the library with `cl` (or g++ under MSYS2); the `msvc` workflow runs it.

## Libraries in a native program with several workers (N2, D197)

A native strict program that uses a library keeps all its workers. Calls into the library are serialised by one bridge lock (given back while a call parks on a socket / file wait), so a CPU-bound task never waits for a library call that is blocked, and two tasks can wait in library calls at once. Library authors: see `docs/library-abi.md` ("Version 3"). Library calls themselves do not run in parallel; a program that spends most of its time inside library calls gains nothing from more workers.
