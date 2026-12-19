# Libraries in strict mode

External libraries (the C++ ones built with the library kit, `liby-<name>.so`) are usable from a `#mode=strict` file
when they come with their signatures. The checker types their calls, and the strict native backend (`ymm -t`) runs them.

## The signature file

The kit writes it: run any program that imports the library with `YMM_LIB_DESCRIBE=<folder>` and the library writes
`<Module>.json` into the folder (the module name as the library spells it: `KitTest.json`, `Raylib.json`). Install it
next to the library file. The checker looks where `import` looks for the library, in the same order:

1. `./liby-<name>.so`, `build/liby-<name>.so`, `~/.yenv/lib/liby-<name>.so` (the name as written, then lower case);
2. in the folder of the first one found, the first existing file of: `<Module>.json`, `<module>.json`,
   `<module>.ylib.json`, `ylib.json` (only when its `module` or `name` is this module).

No library file found, or no signature file next to it: `S0027 no-signature` with the reason as a help line.

### Format

A JSON object. The kit writes these keys; every one is optional:

| key | content |
| --- | --- |
| `module` | the module name |
| `functions` | `[{"name", "sig", ...}]` module functions |
| `values` | `[{"name", "type"}]` constants of the module (`KitTest.ANSWER`) |
| `enums` | `[{"name", "members": [["DARK", 0], ["MID", 5]]}]` |
| `classes` | `[{"name", "parent", "constructor": {sig}, "methods": [{sig}], "statics": [{sig}], "constants": [{"name", "type"}]}]` |
| `signatures` | `["row", ...]`: rows in the same notation, see below (this is what a `ylib.json` manifest carries) |

Only `sig` (a row), the names, the enum members and the constant types are read; the other keys (`params`, `doc`, ...) are
for the language server and the manual.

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

Types: `int float num str bool bigint None any bytes`, `list[T] set[T] dict[K, V] tuple[...]`, unions `A | B`, the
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
- A class constant (`Pt.LIMIT`) and a module value (`ANSWER`) have the type written in the file.

### The manifest form

A `ylib.json` next to the library may carry the same rows in a `signatures` array, with `classes`, `enums` and `values`
as above for what is not a row (class names and parents, constants, enum members). One manifest for the C++ and the
pure `.ymm` libraries is planned; this is the part the strict checker reads. See `tests/strict/libs/ylib.json`.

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

- a library object as a class field, in a closure capture, in a list or dict, or compared;
- `delete`, `$obj` (copy) and `@obj` on a library object;
- `any` results used for anything but showing;
- `@x` reference out-parameters (the kit's signatures cannot declare a reference parameter);
- fields of library objects (`Pt.origin().x`): the signature file does not list them.

## Tests

`tests/strict/libs/run.sh` builds a kit-based test library (`kittest/`, with a copy of `ymmlib.hpp`), has it describe
itself, and checks: the VM output, the native output, the diagnostics for wrong calls, the missing-file message, and the
`ylib.json` form.
