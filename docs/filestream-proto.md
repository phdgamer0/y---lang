# FileStream redesign: prototype

Branch `proto/filestream` (base `153b600`). Prototype for the owner to review; not for merge without approval.
Code: `src/stdlib/filestream.cpp` (new), `include/ylang/objects.hpp` (`FileObject`), `src/methods.cpp` (permission
checks of the old methods), `src/strict_sigs.cpp` (strict rows). Tests: `tests/filestream_{flags,path,handle}.ymm`,
`tests/strict/ok_filestream_proto.ymm`.

## 1. What it looks like

```
import FileStream
define function main(): {
   let D = FileStream.Direction
   let p = FileStream.Path("logs") / "today.log"          ~ Path object, `/` joins
   p.parent().make_dir()
   let f = FileStream.open(p, D.CREATE, D.APPEND, FileStream.Mode.BINARY)
   f.write_bytes("started\n")
   println(length(f), f.tell(), p.size())                 ~ length(f) is the size in bytes
   f.seek(0)
   for line in f do: { println(line) }                    ~ iteration: lines from the current position
   println(f.permissions() === 0o644, f.modified_time())
   ~ no f.close() needed: the handle closes when the last reference dies
}
```

Flags are separate enum arguments (`open(path, *flags)`): `open(p, D.READ, M.BINARY)`. No `|` operator on enums is
involved (the VM has no new operator support; `||` on ints is the language's old bitwise or).

## 2. API

Owner ruling: **snake_case** everywhere (module functions, handle methods, Path methods); enum members stay UPPER_CASE.
`Path` and the enum classes keep their class names. The old PascalCase names keep working as aliases and print the same:
`Open`, `safe_open`, and the handle's `IsOpen`, `Write`, `Clear`, `Read`, `ReadLines`, `Close` (new `is_open`, `write`,
`clear`, `read`, `read_lines`, `close`). They are documented as old names; no PascalCase names exist for the new methods.

### Module `FileStream`

| Name | Meaning |
|---|---|
| `open(path, *flags)` | `path` is a str or a `Path`. No flags: the old behaviour exactly (read/write an existing file, binary stream, `FileNotFoundError`). With flags see section 3. |
| `safe_open(path, *flags, fail)` | Same, but a failure that comes from the disk (missing, permission, exists, is a directory) returns `fail` (default None). Wrong flags still raise. `fail` is optional and comes after the flags (see section 4). |
| `Path(part...)` | A `Path` object. No part: `.` |
| `Mode`, `Direction`, `PathOption`, `Whence`, `Permission` | enum classes (inherit `Enum`, so `name`, `value`, `names`... work) |

### Enums

| Enum | Members (value) |
|---|---|
| `Mode` | `TEXT` 256, `BINARY` 512 |
| `Direction` | `READ` 1024, `WRITE` 2048, `READ_WRITE` 3072 (= READ \|\| WRITE), `APPEND` 4096, `CREATE` 8192, `TRUNCATE` 16384, `EXCLUSIVE` 32768 |
| `PathOption` | `FOLLOW_SYMLINKS` 65536, `NO_FOLLOW` 131072, `CREATE_PARENTS` 262144 |
| `Whence` | `START` 0, `CURRENT` 1, `END` 2 (not flags) |
| `Permission` | `OWNER_READ` 0o400, `OWNER_WRITE` 0o200, `OWNER_EXEC` 0o100, `OWNER_ALL`, `GROUP_*`, `OTHERS_*`, `ALL` 0o777, `SETUID`, `SETGID`, `STICKY` |

### `Path` (an object; `p / "x"`, `"x" / p`, `p / q` give a new Path; `===` compares after tidying `a/./b`)

| Method | Result |
|---|---|
| `text()`, `string(p)`, `println(p)` | the text |
| `parent()`, `name()`, `stem()`, `extension()`, `parts()` | pieces (`Parent` of `a` is `.`) |
| `join(part...)`, `with_name(s)`, `with_extension(s)`, `relative(base)` | new Path |
| `is_absolute()`, `absolute()`, `normalize()` (text only), `canonical()` (follows links, must exist) | |
| `exists()`, `is_file()`, `is_dir()`, `is_symlink()` | bool |
| `list()` | the entries of a directory as Paths, sorted by name |
| `make_dir()` | like `mkdir -p` |
| `open(*flags)`, `safe_open(*flags, fail)` | same as the module functions |
| `size()`, `permissions()`, `set_permissions(*flags)`, `add_permissions(*flags)`, `remove_permissions(*flags)`, `modified_time()`, `set_modified_time(secs)`, `copy_to(dest[, overwrite])`, `move_to(dest)`, `remove()` | same as the handle's, without opening |

`CopyTo` and `MoveTo` into an existing directory keep the file name; they return the new `Path`.

### Handle (new methods; `is_open`, `read`, `read_lines`, `write`, `clear`, `close` are the old methods, behaviour unchanged)

| Method | Result |
|---|---|
| `seek(offset[, whence])` | new position. Before the start is a `ValueError`. |
| `tell()`, `rewind()`, `eof()`, `flush()` | |
| `size()`, `length(f)` | size in bytes (flushes first) |
| `read_line([keep])` | next line, `None` at the end. `\r` dropped unless binary. |
| `for line in f` | the lines from the current position to the end (a list is built first) |
| `read_bytes([n])` | `list[int]`, at most `n` bytes (default: the rest) |
| `read_raw([n])` | `str` holding the raw bytes: the fast path (section 5) |
| `write_bytes(x)` | `x` is a `list`/`tuple` of ints 0..255 or a `str`; returns the byte count. Writes at the current position (at the end with `APPEND`). Not flushed until `Flush`, `Close` or the handle dies. |
| `truncate([n])` | cut to `n` bytes (default 0) |
| `permissions()` | int, the low 12 bits (`0o644`) |
| `set_permissions(*flags)`, `add_permissions(*flags)`, `remove_permissions(*flags)` | `flags` are `Permission` members (or octal ints), or-ed together |
| `modified_time()`, `set_modified_time(secs)` | float seconds since 1970 |
| `copy_to(dest[, overwrite])`, `move_to(dest)`, `remove()` | `move_to` updates the handle's path; `remove` closes the handle, then deletes |
| `path()`, `is_binary()`, `flags()` (the open flags as one int) | metadata (still answer after `close`) |

## 3. Flag semantics

* Nothing, or a handle opened the old way: read and write, the file must exist, binary stream, `\r` dropped by the
  line functions. `write(x)` always appends, `write(x, true)` replaces.
* No `READ`/`WRITE` named (only `Mode`, `APPEND`, `CREATE`, ...): read and write.
* `READ` alone: read only; `APPEND`, `TRUNCATE`, `CREATE`, `EXCLUSIVE` with it are a `ValueError`.
* `WRITE` alone: write only. `Read`, `ReadLines`, `ReadLine`, `ReadBytes`, `Eof`, `for` raise `PermissionError`; so does a write on a `READ` handle.
* `CREATE`: make the file when it is missing. `EXCLUSIVE` (needs `CREATE`): fail when it exists. `TRUNCATE`: empty it on open. `APPEND`: `WriteBytes` goes to the end. `CREATE_PARENTS` (needs `CREATE`): make missing folders. `NO_FOLLOW`: refuse a symbolic link. `FOLLOW_SYMLINKS` is the default and only documents intent.
* `TEXT` with `BINARY`, `FOLLOW_SYMLINKS` with `NO_FOLLOW`, an unknown number, a non-int: `ValueError` / `TypeError`, also from `safe_open`.
* A directory: `IOError`. A missing file without `CREATE`: `FileNotFoundError` (same text as before).

## 4. How the flags work in the VM (smallest sound design)

* Flags are **variadic enum arguments**, as in the library kit: `open(path, *flags)`. The module ORs them. Nothing was
  added to the VM's operators; `||` on ints is the old bitwise or, and a test still uses it to compare `flags()`.
* Enum members are plain ints in this VM (`docs/enum-types.md`). **Every member of Mode, Direction and PathOption owns
  its own bit, all at 1 << 8 or above**, so the OR of several members can be taken apart again, and a member passed
  inside a combined int still works.
* `safe_open(path, *flags, fail)`: the language gives a native no keyword arguments, and a failure value is any value.
  Choice: **the leading arguments that are flag ints are the flags; at most one argument is left over, and it is
  `fail`.** Starting at bit 8 keeps ordinary failure values (`0`, `-1`, `1`, `7`...) from being mistaken for flags, so
  `safe_open(p, 7)` behaves as `SafeOpen(p, 7)` always did. Cost of the rule: a failure value that is exactly a flag
  number cannot be used, and in strict mode `safe_open(p, int)` is typed `file | None | int` (use
  `safe_open(p, D.READ, None)` to get `file | None`). Alternatives in the open questions.
* Cost: nothing outside `FileStream`. The enum classes are built natively (`makeEnum`), with `Enum` as parent.

Not covered: the VM cannot tell `Direction.READ` from the number 1024 (the untagged-enum caveat), and
`Enum.name(a || b)` raises `KeyError` unless the combination is itself a member (`READ_WRITE` is).

## 5. Bytes

The language has no bytes type. `str` holds raw bytes (a `length(s)` is the byte count; NUL and 0xFF survive; `Read()`
on any file returns the raw bytes). Measured on a 50 MB random file (`-O2` build, this machine):

| Way | Time | Peak memory |
|---|---|---|
| `f.Read()` (a str, existing) | 0.04 s | 165 MB |
| `f.read_raw()` (new, a str) | 0.03 s | 114 MB |
| `f.read_raw(65536)` in a loop | 0.01 s | 12 MB |
| `f.read_bytes(65536)` in a loop (list[int]) | 1.4-1.5 s | 16 MB |
| `f.read_bytes()` whole file | refused: `MemoryError` (50 M ints x 32 bytes = 1.6 GB, over the 500 M-byte cap) |
| `f.read_bytes()` on 15 MB | 0.40 s | 964 MB |
| `f.Read()` on 15 MB | 0.01 s | 56 MB |

`list[int]` is ~35 times slower and ~60 times larger per byte than the string. Prototype decision: keep `ReadBytes`
(clean ints, fine for headers and small chunks) and add `ReadRaw` (str of raw bytes) as the fast path. `WriteBytes`
takes either. What a real `bytes` value would add over `ReadRaw` is *indexing to an int* (`b[i]` is an int, not a
one-char str), slicing without copies, `==`, being a dict key, and a type the strict mode can name. Those are worth a
new `ValueType::BYTES` (a `std::string` inside, like `StringObject`) only if programs do real binary work. Not built.

## 6. Design choices

* **Enums, not strings or booleans**, as asked. Plain ints, one bit each (section 4).
* **RAII already existed.** `FileObject` owns an `fstream`; when the last `Value` dies it closes and flushes. Verified by
  a test (a function opens, writes with `write_bytes`, never closes; the data is on disk afterwards). `close()` stays;
  using a handle after it raises `FileClosedError: Cannot perform operation on closed file` (unchanged text; old
  programs print the same). `ymm explain FileClosedError` now says that `close` is optional.
* **`Path` is a class with native methods** (like `Serial`): an instance holding a string. `/` is `__divide__` /
  `__r_divide__`. No new `ValueType`, so nothing else in the VM changed. `std::filesystem` does the work.
* **Permissions as one int** (the low 12 bits), plus a `Permission` enum with the same values as the octal bits.
  Both forms are the same number: `set_permissions(0o640)` equals `set_permissions(P.OWNER_READ, P.OWNER_WRITE, P.GROUP_READ)`.
  `Add`/`Remove` keep the other bits. On Windows only the read-only bit is real.
* **Errors reuse existing types**: `FileNotFoundError`, `PermissionError`, `IOError`, `FileClosedError`, `ValueError`,
  `TypeError`. No new error class, so no new `ymm explain` page; the `PermissionError` and `FileClosedError` pages got a
  paragraph.
* **Strict mode.** Rows for everything in `src/strict_sigs.cpp`. `Path` is the opaque class `path` (like `file`); `/`
  on paths is typed; `for line in f` yields `str`; `length(f)` is accepted. The enum members are typed `int`
  (`FileStream.Direction.READ` resolves through a nested module table). `strict_emit.cpp` and `strict_rt.hpp` are untouched:
  a strict program using the new API transpiles and the native executable runs it through the VM's own objects (checked
  with `ymm -t` on `ok_filestream_proto.ymm`); there is no native fast path yet.

## 7. Open questions for the owner

1. **Naming case: decided** (snake_case, old names kept as aliases). Open: should the old PascalCase names print a
   deprecation lint, or stay silent forever?
2. **safe_open and the failure value.** The rule in section 4 (leading flag ints are flags, the one value left over is `fail`)
   is a guess at the cleanest option the language allows. Alternatives: (a) a real `flags` value type (tagged ints;
   `typeof` and printing change); (b) `safe_open(path, fail, *flags)`, which has no ambiguity but reads backwards;
   (c) keep `safe_open` flagless and only give `Path.safe_open` the flags.
3. **Permissions form.** One int (octal-compatible) plus the `Permission` enum; or an object? Octal ints are simplest.
4. **Bytes type.** `ReadRaw` (str) now; a real `bytes` value later if indexing/slicing of binary data matters (section 5).
5. **`write(x)` always appends,** also after `seek`. `write_bytes` writes at the position. Should `write` honour the position too
   (a behaviour change for old programs, so not done)?
6. **`for line in f`** builds the list of the remaining lines first (50 MB of text = one big list). A lazy iterator needs
   an iterator protocol for natives.
7. **`Path` as a type name.** In strict mode there is no way to write the type of a `Path` parameter yet (`file` has a keyword,
   `Path` is a module member). Inference works.
8. **`length(f)`** flushes and asks the file system each call; a file that another process grows gives the new size.
9. Path options only exist for `open`. `exists` and friends on `Path` follow symlinks; `is_symlink` does not.

## 8. Not done

* Windows (not built or run; `NO_FOLLOW`, permissions, `SetModifiedTime` and rename-while-open are POSIX-tested only).
* Native strict backend support (`strict_emit.cpp`): runs through the VM's objects.
* A `bytes` type; lazy line iteration; file locking; `mmap`; async; `Os` module functions are not changed or deprecated
  (`Os.Copy`, `Os.Rename`, `Os.ListNames` overlap with `Path`).
* Strict rows list parameter types only, so the variadic parameter is not named `flags` there; the diagnostics print the row text.
* `LibDoc` (`Documentations/LibDoc/FileStream`) and the book are not updated.
