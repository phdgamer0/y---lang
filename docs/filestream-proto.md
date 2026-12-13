# FileStream redesign: prototype

Branch `proto/filestream` (base `153b600`, merged with `b7c75dc`). Prototype for the owner to review; not for merge without approval.
Round 2 (2026-12-12) applied the owner's first answers, round 3 (2026-12-13) the second ones, round 4 (2026-12-13) the third: section 0 lists the decisions, the rest of the text is updated to match.

## 00. Owner decision of 2026-12-13 (applied in round 4)

**Every read starts at the current position**, like `write`: `read()` and `read_lines()` no longer rewind to 0 first. `read_line`, `read_bytes`, `read_raw` and `for line in f` already did. A fresh `open` starts at 0 (so a program that reads a handle once is unchanged); `rewind()` or `seek(0)` reads again. `read()` leaves the position at the end, so `write` after it appends as before. Section 9b lists the programs it changed. W0045 is unchanged. Also: the strict native backend now takes library enums nested in a module (`FileStream.Direction.APPEND`, `FileStream.Mode.BINARY`, `FileStream.Whence.END`): `ys::get_mod` accepts a dotted module name and looks the member up in the same enum objects the VM uses (`src/strict_rt.cpp`); test `tests/strict/native/s22_filestream_enums.ymm`.
Code: `src/stdlib/filestream.cpp` (new), `include/ylang/objects.hpp` (`FileObject`), `src/methods.cpp` (permission
checks of the old methods), `src/strict_sigs.cpp` (strict rows). Tests: `tests/filestream_{flags,path,handle}.ymm`,
`tests/strict/ok_filestream_proto.ymm`.

## 0. Owner decisions of 2026-12-13 (applied in round 3)

1. **`open` starts at position 0 unless `Direction.APPEND` is given; the "positioned" mark is gone.** `write(x)` always writes at the
   current position. A handle with `APPEND` starts at the end of the file and always writes at the end (`seek` moves the read
   position only; the next write goes to the end again). Everything else, including the one-argument `open(path)`, starts at 0. A read
   moves the position (round 4: reads start at the position, see section 00): `read()` and `read_lines()` leave it at the end, so `read()` followed by `write(x)` still appends, but a fresh
   handle that writes without a read or a `seek` now overwrites from the start. `write(x, true)` still empties the file and writes at 0.
   This **changes old programs** that opened an existing file and wrote without seeking (they appended). Section 9 lists every
   program of the repository and the book that was affected and what was done.
2. **`write` and `write_bytes` follow the same rule**, always: one writes a value, the other bytes, both at the current position
   (`APPEND`: at the end). They share one position with the reads.
3. **Special bits.** `Permission` now covers `0..0o7777`: new constants `SETUID` (0o4000), `SETGID` (0o2000), `STICKY` (0o1000). `to_string()`
   and printing show them like `ls -l` does (`rwsr-xr-x`, `rwSr--r--`, `rwxrwxrwt`, `--S--S--T`: lower case when the execute bit is also set,
   upper case when it is not); `to_octal()` gives four digits when a special bit is set (`0o4755`). `f.permissions()` / `p.permissions()` return all
   twelve bits. New `owner_id()` and `group_id()` on handles and on `Path`: the numeric uid / gid as plain `int` (they become `uint32` when
   the fixed-width types land); and `set_owner(uid[, gid])` (without `gid` the group stays; needs the right to `chown`, so a normal user can only
   give a file to themself). **Windows:** `owner_id()` and `group_id()` return `-1`; `set_owner()` raises `IOError` ("is not supported on Windows"). Untested there (not built).
4. **Several arguments to combine permission constants stays** (`f.set_permissions(P.OWNER_READ, P.OWNER_WRITE)`, `p.add(P.A, P.B)`); there is no `|` operator.
5. **`removed-file-name` (W0045) follows the type, never the name.** It fires only when the receiver's static type, inferred by the
   strict checker (it also types plain files), is exactly `file`: a handle from `FileStream.open`, from a function (annotated `-> file`, or
   unannotated with every `return` a file), from a list element, a loop variable over a list of files, or a typed field. It is silent for a
   user class with `Read` / `Write` / `Open`, for a value of unknown type (the runtime `AttributeError` and its help line still tell), and
   for a whole file that has a real type problem (the types are then no promise about the run). The old rule (a variable bound by
   `let x = FileStream.open(...)`, matched by name) is gone, so the lint no longer confuses two variables of the same name in different scopes.
6. **`file`, `Path` and `Permission` are writable types in strict mode**: `define function f(p: Path) -> Permission`, `list[file]`,
   `let const q: Permission = ...`, fields. The spelling is `file` (as before, a keyword type), `Path` and `Permission` (the class
   names as the program sees them after `import FileStream`; the dotted form `FileStream.Path` is not a type name because type names are single
   words). A user class with the same name wins. Diagnostics print `Path` / `Permission`.

## 0b. Owner decisions of 2026-12-12 (applied in round 2)

1. **`safe_open(path, fail, *flags)`**: the failure value comes first, then the flags. Same for `Path.safe_open(fail, *flags)`.
   `fail` is optional (default `None`). The "leftover argument" rule of round 1 is gone, so any value, a flag number included,
   can be the failure value.
2. (superseded by the 2026-12-13 decisions above: no `positioned` mark any more) **`write(x)` writes at the current position**, like other languages, and a handle opened with `Direction.APPEND` still appends.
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
4. **`Permission` is an object**, not an int (section 2, "Permission"). Range `0..0o777` (extended to `0o7777` on 2026-12-13, see above): the owner said it fits a `uint8`, but
   `0o777` is 511 and needs 9 bits, so the value is validated (`ValueError` outside the range) and stored as a plain int for
   now. A fixed-width `uint16` type is being prototyped separately (branch `proto/fixed-width`) and is the natural storage type
   later. The setuid, setgid and sticky bits were removed in round 2 and came back in round 3.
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

`FileStream.Permission(0o644)`: the argument is an int from `0` to `0o7777` (default 0); another number is a `ValueError`, a
non-int a `TypeError`. The class carries constants that are themselves `Permission` objects: `OWNER_READ` 0o400,
`OWNER_WRITE` 0o200, `OWNER_EXEC` 0o100, `OWNER_ALL`, `GROUP_READ/WRITE/EXEC/ALL`, `OTHERS_READ/WRITE/EXEC/ALL`, `ALL` 0o777, `SETUID` 0o4000, `SETGID` 0o2000, `STICKY` 0o1000, `NONE` 0.

| Method | Result |
|---|---|
| `owner_can_read()`, `owner_can_write()`, `owner_can_exec()`, and `group_...`, `others_...` | bool |
| `has(*p)` | every bit of every argument is set |
| `add(*p)`, `remove(*p)` | a **new** `Permission` (the constants are shared, so nothing changes in place) |
| `to_int()`, `to_octal()`, `to_string()` | `420`, `"0o644"`, `"rw-r--r--"`; with special bits `"0o4755"`, `"rwsr-xr-x"` |
| `println(p)`, `string(p)` | `rw-r--r--`; `inspect` gives `Permission(0o644)` |
| `p === q`, `p == q`, `!==`, `!=` | compare with a `Permission` or an int: `p === 0o644`. `==` here is exact equality too (the class defines `__equals__`), unlike `==` on plain ints (truthiness); write `===` as always |

`set_permissions`, `add_permissions`, `remove_permissions` take `*flags` of `Permission` objects or octal ints (also several
constants), or-ed together; ints outside `0..0o7777` raise `ValueError`, other types `TypeError`. `f.permissions()` and
`p.permissions()` return a `Permission` (all twelve bits). `P.OWNER_READ.add(P.OWNER_WRITE)` replaces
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
| `size()`, `permissions()`, `set_permissions(*flags)`, `add_permissions(*flags)`, `remove_permissions(*flags)`, `owner_id()`, `group_id()`, `set_owner(uid[, gid])`, `modified_time()`, `set_modified_time(secs)`, `copy_to(dest[, overwrite])`, `move_to(dest)`, `remove()` | same as the handle's, without opening |

`CopyTo` and `MoveTo` into an existing directory keep the file name; they return the new `Path`.

### Handle (new methods; `is_open`, `read`, `read_lines`, `write`, `clear`, `close` are the old methods under their snake_case names; only `write` changed, see section 0)

| Method | Result |
|---|---|
| `seek(offset[, whence])` | new position. Before the start is a `ValueError`. |
| `tell()`, `rewind()`, `eof()`, `flush()` | |
| `size()`, `length(f)` | size in bytes (flushes first) |
| `read()`, `read_lines([keep])` | the rest of the file from the current position (round 4: no rewind to 0 first); they leave the position at the end |
| `read_line([keep])` | next line, `None` at the end. `\r` dropped unless binary. |
| `for line in f` | the lines from the current position to the end (a list is built first) |
| `read_bytes([n])` | `list[int]`, at most `n` bytes (default: the rest) |
| `read_raw([n])` | `str` holding the raw bytes: the fast path (section 5) |
| `write(x[, replace])` | the old method: writes `str(x)` at the current position (at the end with `APPEND`); `write(x, true)` empties the file first. Flushed at once. |
| `write_bytes(x)` | `x` is a `list`/`tuple` of ints 0..255 or a `str`; returns the byte count. Same position rule as `write`. Not flushed until `flush`, `close` or the handle dies. |
| `truncate([n])` | cut to `n` bytes (default 0) |
| `permissions()` | a `Permission` |
| `set_permissions(*flags)`, `add_permissions(*flags)`, `remove_permissions(*flags)` | `flags` are `Permission` objects or octal ints, or-ed together |
| `owner_id()`, `group_id()`, `set_owner(uid[, gid])` | numeric uid / gid as plain ints (`uint32` later); `-1` on Windows, `set_owner` raises `IOError` there |
| `modified_time()`, `set_modified_time(secs)` | float seconds since 1970 |
| `copy_to(dest[, overwrite])`, `move_to(dest)`, `remove()` | `move_to` updates the handle's path; `remove` closes the handle, then deletes |
| `path()`, `is_binary()`, `flags()` (the open flags as one int) | metadata (still answer after `close`) |

## 3. Flag semantics

* Nothing, or a handle opened the old way: read and write, the file must exist, binary stream, `\r` dropped by the
  line functions. The position starts at 0; `write(x)` writes at the position; `write(x, true)` replaces everything.
* No `READ`/`WRITE` named (only `Mode`, `APPEND`, `CREATE`, ...): read and write.
* `READ` alone: read only; `APPEND`, `TRUNCATE`, `CREATE`, `EXCLUSIVE` with it are a `ValueError`.
* `WRITE` alone: write only. `read`, `read_lines`, `read_line`, `read_bytes`, `eof`, `for` raise `PermissionError`; so does a write on a `READ` handle.
* `CREATE`: make the file when it is missing. `EXCLUSIVE` (needs `CREATE`): fail when it exists. `TRUNCATE`: empty it on open. `APPEND`: the position starts at the end and every `write` / `write_bytes` goes to the end. `CREATE_PARENTS` (needs `CREATE`): make missing folders. `NO_FOLLOW`: refuse a symbolic link. `FOLLOW_SYMLINKS` is the default and only documents intent.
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
* **Strict mode.** Rows for everything in `src/strict_sigs.cpp`. `Path` is the opaque class `path` and `Permission` the opaque class `permission` (like `file`), written `file`, `Path`, `Permission` as types (round 3); `/`
  on paths is typed; `for line in f` yields `str`; `length(f)` is accepted. The enum members of Mode, Direction, PathOption and Whence are typed `int`, the `Permission` constants `permission`
  (`FileStream.Direction.READ` resolves through a nested module table). `strict_emit.cpp` and `strict_rt.hpp` are untouched:
  a strict program using the new API transpiles and the native executable runs it through the VM's own objects (checked
  with `ymm -t` on `ok_filestream_proto.ymm`); there is no native fast path yet.

## 7. Open questions for the owner

Decided in round 2: naming (snake_case, no aliases, helpful error and lint), `safe_open(path, fail, *flags)`, `write` at the position,
`Permission` as an object, no bytes type now. Decided in round 3: the position rule, special bits and ids, the combined-constants rule, the lint's reach, the type names.

1. **`Permission` storage.** An int field today; move it to `uint16` once `proto/fixed-width` lands (`0o7777` needs 12 bits). `owner_id()` / `group_id()` become `uint32` then.
2. **Typed `read` after `write`.** Decided in round 4: `read()` and `read_lines()` start at the position like every other read. `Regex.*(pattern, file)` still reads the file from 0 (it takes the handle as a subject, not as a stream) and leaves the position at the end; say if it should follow the position too.
3. **Lint gate.** W0045 stays silent for a file with any real strict type problem (a heterogeneous list, a variable that changes type, a wrong call). That is deliberate (no false positive), but a program with such a problem gets no `ymm fix` rename; the runtime message still names the new name.
4. **`for line in f`** builds the list of the remaining lines first (50 MB of text = one big list). A lazy iterator needs an iterator protocol for natives.
5. **`length(f)`** flushes and asks the file system each call; a file that another process grows gives the new size.
6. Path options only exist for `open`. `exists` and friends on `Path` follow symlinks; `is_symlink` does not.
7. **Bytes type**: `read_raw` (str) stays; the real `byte` / packed bytes are the other prototype (`proto/fixed-width`).
8. **Dotted type names** (`FileStream.Path` in an annotation) are not supported: the type parser reads single words. `Path` needs no import of the name to be written as a type (the checker knows it); at run time an annotation with a name that is not a class in scope is the VM's business as before.

## 8. Not done

* Windows (not built or run; `NO_FOLLOW`, permissions, `SetModifiedTime` and rename-while-open are POSIX-tested only).
* Native strict backend: runs through the VM's objects (round 4 added the nested library enums).
* A `bytes` type; lazy line iteration; file locking; `mmap`; async; `Os` module functions are not changed or deprecated
  (`Os.Copy`, `Os.Rename`, `Os.ListNames` overlap with `Path`).
* Strict rows list parameter types only, so the variadic parameter is not named `flags` there; the diagnostics print the row text.
* The repository copy `BOOK.md` and `docs/book/*.html`: `BOOK.md` got the renames only (no new 13.10.4 section, no W0045 text); the generated html was not rebuilt (no mdbook run). The book in `ylang-book-work` has the round-3 text.
* Windows: `owner_id` / `group_id` / `set_owner` and the special bits (only the read-only attribute is real there) are not run.
* `LibDoc` (`Documentations/LibDoc/FileStream`), `ValueTypeDoc/file` and the book in `ylang-book-work` are updated.

## 9. Programs affected by the position rule (round 3)

How it was found: every `.ymm` under the repository (`example programs/`, `tests/`, `strict_examples/`) and the book (`examples/`, and
every `ymm` block of `chapters/`) that uses `FileStream` and `write` / `write_bytes` was run twice in a scratch folder, once with the old
rule (append until the first `seek`, switched on by a temporary environment variable that is not in the commit) and once with the new one;
standard output, exit code and the md5 of every file left behind were compared (23 repository programs, 13 book example files, 7 book blocks).

Changed: only `tests/strict/native/s22_filestream.ymm`: `scoped()` opened an existing file and wrote without a seek (it used to append). It now calls `seek(0, 2)` first (a native-strict test: the native backend cannot take the nested name `FileStream.Direction.APPEND`; `Direction.APPEND` is the usual fix),
so the expected output is unchanged. `tests/filestream_handle.ymm` changed on purpose (new cases for the position rule,
special bits and owner ids; `0o1000` is a valid permission now, the range test uses `0o10000`).

Unchanged on purpose: programs that open an existing file, then call `read()`, `read_lines()` (they leave the position at the end) or `seek` before
they write, and programs that open with `CREATE`/`TRUNCATE`/`APPEND` or write to a fresh empty file: same output and same files. The book
prose that described the old rule (ch13: the `write` table row, the walk-through of the first example, the "opening an existing file" paragraph and
its example, the position paragraph of 13.10.4, the summary list) was rewritten; the "13.10.2" example's output is the same (it reads before it writes), a new example
shows the overwrite.

## 9b. Programs affected by "reads start at the position" (round 4)

Found like round 3: every `.ymm` that uses `FileStream` under `example programs/`, `tests/`, `strict_examples/` and the book (`examples/` and the `ymm` blocks of `chapters/`) was run twice in a scratch copy of its folder, with the old rule (a temporary environment variable, removed before the commit) and the new one; stdout (the timing line and temp paths masked), exit code and the md5 of every file left behind were compared. Every case was a handle that wrote and then read, or read twice, without a `seek`. Each got a `rewind()` before the read, so the output is unchanged:

* tests: `filestream_flags`, `filestream_handle`, `bugfix_stdlib_args`, `bugfix2_modules_io`, `strict/ok_s19_libs`, `strict/native/s22_filestream` (the nested-enum native case now uses `Direction.APPEND` in `scoped()` instead of `seek(0, 2)`).
* strict_examples/book/ch13: `f1`, `fs1`, `fs2`, `fs_append`, `fs_methods`, `fs_truncate`.
* book: `examples/ch13` `f1`, `fs1`, `fs2`, `fs_append`, `fs_existing`, `fs_flags_perm`, `fs_methods`, `fs_new`, `fs_truncate`; the matching blocks in `chapters/ch13.md` and their prose (the method table, the walk-through, the "two more behaviours" paragraph, the position paragraph, two exercises). Outputs are unchanged and were re-run.
* `example programs/` and `examples/ch14/proj*`: no change (`proj_old/stage6,7` differ only in the printed milliseconds).
