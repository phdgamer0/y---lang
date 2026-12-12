# FileStream redesign: prototype

Branch `proto/filestream` (base `153b600`, merged with `b7c75dc`). Prototype for the owner to review; not for merge without approval.
Round 2 (2026-12-12) applies the owner's answers: section 0 lists the decisions, the rest of the text is updated to match.
Code: `src/stdlib/filestream.cpp` (new), `include/ylang/objects.hpp` (`FileObject`), `src/methods.cpp` (permission
checks of the old methods), `src/strict_sigs.cpp` (strict rows). Tests: `tests/filestream_{flags,path,handle}.ymm`,
`tests/strict/ok_filestream_proto.ymm`.

## 0. Owner decisions of 2026-12-12 (applied in round 2)

1. **`safe_open(path, fail, *flags)`**: the failure value comes first, then the flags. Same for `Path.safe_open(fail, *flags)`.
   `fail` is optional (default `None`). The "leftover argument" rule of round 1 is gone, so any value, a flag number included,
   can be the failure value.
2. **`write(x)` writes at the current position**, like other languages, and a handle opened with `Direction.APPEND` still appends.
   What the old `Write` did: `Write(x)` cleared the stream state, moved to the end of the file, wrote and flushed, so it
   **always appended**, wherever earlier reads had left the position; `Write(x, true)` first emptied the file (reopen with
   `trunc`) and then wrote. A handle from the one-argument `Open` has no append flag, and its position starts at 0. To keep the
   behaviour of programs that never seek, a handle has a `positioned` mark: until `seek()` or `rewind()` is called, `write`
   appends exactly as before; after the first `seek` or `rewind` it writes at the current position (`write(x, true)` still
   replaces everything and writes at 0). `Direction.APPEND` always appends. Consequence to know: `read_line()` / `read_bytes()`
   do not set the mark, so `read_line()` followed by `write()` still appends (old behaviour). `write_bytes` is unchanged from
   round 1: it always writes at the position (0 on a fresh handle) unless `APPEND`.
3. **PascalCase names removed, no aliases.** `Open`, `SafeOpen`, `IsOpen`, `Write`, `Clear`, `Read`, `ReadLines`, `Close` raise an
   `AttributeError` (a module member, a method) or `InvalidImportError` (`import Open from FileStream`) whose help line says
   `'Open' was renamed 'open'`. A new lint `removed-file-name` (`W0045`) reports `FileStream.Open/SafeOpen` and the old method
   names on variables bound straight from `FileStream.open/safe_open`, and `ymm fix` renames them; `ymm explain removed-file-name`
   describes it. The lint follows only `let x = FileStream.open(...)`: a handle that comes from a function or a list has no lint, only the
   runtime message (a user class with a `Read` method is never reported, so `ymm fix` cannot damage it). Every user of the old names in the repository was
   updated and the book too.
4. **`Permission` is an object**, not an int (section 2, "Permission"). Range `0..0o777`: the owner said it fits a `uint8`, but
   `0o777` is 511 and needs 9 bits, so the value is validated (`ValueError` outside the range) and stored as a plain int for
   now. A fixed-width `uint16` type is being prototyped separately (branch `proto/fixed-width`) and is the natural storage type
   later. The setuid, setgid and sticky bits (`0o7000`) are no longer representable: `SETUID`, `SETGID`, `STICKY` were removed.
5. **Bytes type: not in this round** (`proto/fixed-width` covers `byte` and packed bytes). `read_bytes` and `read_raw` are unchanged.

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
   println(f.permissions() === 0o644, f.permissions(), f.modified_time())   ~ rw-r--r--
   ~ no f.close() needed: the handle closes when the last reference dies
}
```

Flags are separate enum arguments (`open(path, *flags)`): `open(p, D.READ, M.BINARY)`. No `|` operator on enums is
involved (the VM has no new operator support; `||` on ints is the language's old bitwise or).

## 2. API

Owner ruling: **snake_case** everywhere (module functions, handle methods, Path methods); enum members stay UPPER_CASE.
`Path`, `Permission` and the enum classes keep their class names. The old PascalCase names (`Open`, `SafeOpen`, `IsOpen`,
`Write`, `Clear`, `Read`, `ReadLines`, `Close`) are **removed**; the new ones are `open`, `safe_open`, `is_open`, `write`, `clear`,
`read`, `read_lines`, `close`.

### Module `FileStream`

| Name | Meaning |
|---|---|
| `open(path, *flags)` | `path` is a str or a `Path`. No flags: the old behaviour exactly (read/write an existing file, binary stream, `FileNotFoundError`). With flags see section 3. |
| `safe_open(path, fail, *flags)` | Same, but a failure that comes from the disk (missing, permission, exists, is a directory) returns `fail` (default None). Wrong flags still raise. `fail` comes first, then the flags. |
| `Path(part...)` | A `Path` object. No part: `.` |
| `Mode`, `Direction`, `PathOption`, `Whence` | enum classes (inherit `Enum`, so `name`, `value`, `names`... work) |
| `Permission(bits = 0)` | a `Permission` object, see below |

### Enums

| Enum | Members (value) |
|---|---|
| `Mode` | `TEXT` 256, `BINARY` 512 |
| `Direction` | `READ` 1024, `WRITE` 2048, `READ_WRITE` 3072 (= READ \|\| WRITE), `APPEND` 4096, `CREATE` 8192, `TRUNCATE` 16384, `EXCLUSIVE` 32768 |
| `PathOption` | `FOLLOW_SYMLINKS` 65536, `NO_FOLLOW` 131072, `CREATE_PARENTS` 262144 |
| `Whence` | `START` 0, `CURRENT` 1, `END` 2 (not flags) |

### `Permission` (an object, immutable)

`FileStream.Permission(0o644)`: the argument is an int from `0` to `0o777` (default 0); another number is a `ValueError`, a
non-int a `TypeError`. The class carries constants that are themselves `Permission` objects: `OWNER_READ` 0o400,
`OWNER_WRITE` 0o200, `OWNER_EXEC` 0o100, `OWNER_ALL`, `GROUP_READ/WRITE/EXEC/ALL`, `OTHERS_READ/WRITE/EXEC/ALL`, `ALL` 0o777, `NONE` 0.

| Method | Result |
|---|---|
| `owner_can_read()`, `owner_can_write()`, `owner_can_exec()`, and `group_...`, `others_...` | bool |
| `has(*p)` | every bit of every argument is set |
| `add(*p)`, `remove(*p)` | a **new** `Permission` (the constants are shared, so nothing changes in place) |
| `to_int()`, `to_octal()`, `to_string()` | `420`, `"0o644"`, `"rw-r--r--"` |
| `println(p)`, `string(p)` | `rw-r--r--`; `inspect` gives `Permission(0o644)` |
| `p === q`, `p == q`, `!==`, `!=` | compare with a `Permission` or an int: `p === 0o644`. `==` here is exact equality too (the class defines `__equals__`), unlike `==` on plain ints (truthiness); write `===` as always |

`set_permissions`, `add_permissions`, `remove_permissions` take `*flags` of `Permission` objects or octal ints (also several
constants), or-ed together; ints outside `0..0o777` raise `ValueError`, other types `TypeError`. `f.permissions()` and
`p.permissions()` return a `Permission` (the nine bits; setuid/setgid/sticky are masked off). `P.OWNER_READ.add(P.OWNER_WRITE)` replaces
the old `P.OWNER_READ || P.OWNER_WRITE`: the constants are objects now, so `||` (an int operator) is not defined on them.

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
| `open(*flags)`, `safe_open(fail, *flags)` | same as the module functions |
| `size()`, `permissions()`, `set_permissions(*flags)`, `add_permissions(*flags)`, `remove_permissions(*flags)`, `modified_time()`, `set_modified_time(secs)`, `copy_to(dest[, overwrite])`, `move_to(dest)`, `remove()` | same as the handle's, without opening |

`CopyTo` and `MoveTo` into an existing directory keep the file name; they return the new `Path`.

### Handle (new methods; `is_open`, `read`, `read_lines`, `write`, `clear`, `close` are the old methods under their snake_case names; only `write` changed, see section 0)

| Method | Result |
|---|---|
| `seek(offset[, whence])` | new position. Before the start is a `ValueError`. |
| `tell()`, `rewind()`, `eof()`, `flush()` | |
| `size()`, `length(f)` | size in bytes (flushes first) |
| `read_line([keep])` | next line, `None` at the end. `\r` dropped unless binary. |
| `for line in f` | the lines from the current position to the end (a list is built first) |
| `read_bytes([n])` | `list[int]`, at most `n` bytes (default: the rest) |
| `read_raw([n])` | `str` holding the raw bytes: the fast path (section 5) |
| `write_bytes(x)` | `x` is a `list`/`tuple` of ints 0..255 or a `str`; returns the byte count. Writes at the current position (at the end with `APPEND`). Not flushed until `flush`, `close` or the handle dies. |
| `truncate([n])` | cut to `n` bytes (default 0) |
| `permissions()` | a `Permission` |
| `set_permissions(*flags)`, `add_permissions(*flags)`, `remove_permissions(*flags)` | `flags` are `Permission` objects or octal ints, or-ed together |
| `modified_time()`, `set_modified_time(secs)` | float seconds since 1970 |
| `copy_to(dest[, overwrite])`, `move_to(dest)`, `remove()` | `move_to` updates the handle's path; `remove` closes the handle, then deletes |
| `path()`, `is_binary()`, `flags()` (the open flags as one int) | metadata (still answer after `close`) |

## 3. Flag semantics

* Nothing, or a handle opened the old way: read and write, the file must exist, binary stream, `\r` dropped by the
  line functions. `write(x)` appends until the first `seek`/`rewind`, then writes at the position; `write(x, true)` replaces.
* No `READ`/`WRITE` named (only `Mode`, `APPEND`, `CREATE`, ...): read and write.
* `READ` alone: read only; `APPEND`, `TRUNCATE`, `CREATE`, `EXCLUSIVE` with it are a `ValueError`.
* `WRITE` alone: write only. `read`, `read_lines`, `read_line`, `read_bytes`, `eof`, `for` raise `PermissionError`; so does a write on a `READ` handle.
* `CREATE`: make the file when it is missing. `EXCLUSIVE` (needs `CREATE`): fail when it exists. `TRUNCATE`: empty it on open. `APPEND`: `WriteBytes` goes to the end. `CREATE_PARENTS` (needs `CREATE`): make missing folders. `NO_FOLLOW`: refuse a symbolic link. `FOLLOW_SYMLINKS` is the default and only documents intent.
* `TEXT` with `BINARY`, `FOLLOW_SYMLINKS` with `NO_FOLLOW`, an unknown number, a non-int: `ValueError` / `TypeError`, also from `safe_open`.
* A directory: `IOError`. A missing file without `CREATE`: `FileNotFoundError` (same text as before).

## 4. How the flags work in the VM (smallest sound design)

* Flags are **variadic enum arguments**, as in the library kit: `open(path, *flags)`. The module ORs them. Nothing was
  added to the VM's operators; `||` on ints is the old bitwise or, and a test still uses it to compare `flags()`.
* Enum members are plain ints in this VM (`docs/enum-types.md`). **Every member of Mode, Direction and PathOption owns
  its own bit, all at 1 << 8 or above**, so the OR of several members can be taken apart again, and a member passed
  inside a combined int still works.
* `safe_open(path, fail, *flags)`: the language gives a native no keyword arguments, so the failure value goes first (owner's choice of
  round 2) and the rest are flags. No guessing, no ambiguity: a failure value may be any value, even `1024`.
* Cost: nothing outside `FileStream`. The enum classes are built natively (`makeEnum`), with `Enum` as parent.

Not covered: the VM cannot tell `Direction.READ` from the number 1024 (the untagged-enum caveat), and
`Enum.name(a || b)` raises `KeyError` unless the combination is itself a member (`READ_WRITE` is). `Permission` is no longer an enum (it is an object), so it has no `name`.

## 5. Bytes

The language has no bytes type. `str` holds raw bytes (a `length(s)` is the byte count; NUL and 0xFF survive; `Read()`
on any file returns the raw bytes). Measured on a 50 MB random file (`-O2` build, this machine):

| Way | Time | Peak memory |
|---|---|---|
| `f.read()` (a str, existing) | 0.04 s | 165 MB |
| `f.read_raw()` (new, a str) | 0.03 s | 114 MB |
| `f.read_raw(65536)` in a loop | 0.01 s | 12 MB |
| `f.read_bytes(65536)` in a loop (list[int]) | 1.4-1.5 s | 16 MB |
| `f.read_bytes()` whole file | refused: `MemoryError` (50 M ints x 32 bytes = 1.6 GB, over the 500 M-byte cap) |
| `f.read_bytes()` on 15 MB | 0.40 s | 964 MB |
| `f.read()` on 15 MB | 0.01 s | 56 MB |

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
* **Permissions as an object** (section 0, item 4): a native class like `Path`, an `InstanceObject` with one field `bits`, native
  methods, the constants as static fields, and `__equals__`/`__identical__` against an int or another `Permission`.
  `set_permissions(0o640)` equals `set_permissions(P.OWNER_READ, P.OWNER_WRITE, P.GROUP_READ)`.
  `add_permissions`/`remove_permissions` keep the other bits. On Windows only the read-only bit is real.
* **Errors reuse existing types**: `FileNotFoundError`, `PermissionError`, `IOError`, `FileClosedError`, `ValueError`,
  `TypeError`. No new error class, so no new `ymm explain` page; the `PermissionError` and `FileClosedError` pages got a
  paragraph.
* **Strict mode.** Rows for everything in `src/strict_sigs.cpp`. `Path` is the opaque class `path` and `Permission` the opaque class `permission` (like `file`); `/`
  on paths is typed; `for line in f` yields `str`; `length(f)` is accepted. The enum members of Mode, Direction, PathOption and Whence are typed `int`, the `Permission` constants `permission`
  (`FileStream.Direction.READ` resolves through a nested module table). `strict_emit.cpp` and `strict_rt.hpp` are untouched:
  a strict program using the new API transpiles and the native executable runs it through the VM's own objects (checked
  with `ymm -t` on `ok_filestream_proto.ymm`); there is no native fast path yet.

## 7. Open questions for the owner

Decided in round 2: naming (snake_case, no aliases, helpful error and lint), `safe_open(path, fail, *flags)`, `write` at the position,
`Permission` as an object, no bytes type now.

1. **`write` before the first `seek`.** It still appends (so that no old program changes). Should a fresh handle instead start
   in "write at the position" mode for new-style opens (any open with flags), leaving only the flagless `open(path)` on the old
   append rule? That would match other languages more closely, at the price of two rules.
2. **`write_bytes` and `write` differ before a seek**: `write_bytes` writes at the position (0 on a fresh handle), `write` appends. Unify
   on the new rule for `write_bytes` only, or give `write_bytes` the same `positioned` rule?
3. **Permission storage.** An int field today; move it to `uint16` once `proto/fixed-width` lands (`0o777` needs 9 bits, not 8).
   Setuid, setgid and sticky are gone from `Permission`; say if they should return as a separate `SpecialBits` object.
4. **`Permission` and `||`.** The constants are objects, so `P.A || P.B` is not defined; use `P.A.add(P.B)` or the variadic
   `*flags`. A `__bit_or__` could give `||` back if wanted.
5. **Lint reach.** `removed-file-name` follows only variables bound by `let x = FileStream.open/safe_open(...)`. Handles that
   come from functions get the runtime message only. Fine, or run the lint on any receiver named in a `.Read(`-style call (risk: user classes)?
6. **`for line in f`** builds the list of the remaining lines first (50 MB of text = one big list). A lazy iterator needs
   an iterator protocol for natives.
7. **`Path` and `Permission` as type names.** In strict mode there is no way to write the type of a `Path` or `Permission` parameter yet
   (`file` has a keyword). Inference works.
8. **`length(f)`** flushes and asks the file system each call; a file that another process grows gives the new size.
9. Path options only exist for `open`. `exists` and friends on `Path` follow symlinks; `is_symlink` does not.
10. **Bytes type**: `read_raw` (str) stays; the real `byte` / packed bytes are the other prototype (`proto/fixed-width`).

## 8. Not done

* Windows (not built or run; `NO_FOLLOW`, permissions, `SetModifiedTime` and rename-while-open are POSIX-tested only).
* Native strict backend support (`strict_emit.cpp`): runs through the VM's objects.
* A `bytes` type; lazy line iteration; file locking; `mmap`; async; `Os` module functions are not changed or deprecated
  (`Os.Copy`, `Os.Rename`, `Os.ListNames` overlap with `Path`).
* Strict rows list parameter types only, so the variadic parameter is not named `flags` there; the diagnostics print the row text.
* The repository copy `BOOK.md` and `docs/book/*.html`: `BOOK.md` got the renames only (no new 13.10.4 section, no W0045 text); the generated html was not rebuilt (no mdbook run).
* `LibDoc` (`Documentations/LibDoc/FileStream`), `ValueTypeDoc/file` and the book in `ylang-book-work` are updated.
