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
   p.Parent().MakeDir()
   let f = FileStream.Open(p, D.CREATE || D.APPEND || FileStream.Mode.BINARY)
   f.WriteBytes("started\n")
   println(length(f), f.Tell(), p.Size())                 ~ length(f) is the size in bytes
   f.Seek(0)
   for line in f do: { println(line) }                    ~ iteration: lines from the current position
   println(f.Permissions() === 0o644, f.ModifiedTime())
   ~ no f.Close() needed: the handle closes when the last reference dies
}
```

Flags are joined with `||` (the language's bitwise or; a lone `|` is only a union-type operator). Several flag
arguments work too: `Open(p, D.READ, M.BINARY)`.

## 2. API

Names are PascalCase to match the existing module (`Open`, `ReadLines`); see open question 1.

### Module `FileStream`

| Name | Meaning |
|---|---|
| `Open(path[, flags...])` | `path` is a str or a `Path`. No flags: the old behaviour exactly (read/write an existing file, binary stream, `FileNotFoundError`). With flags see section 3. |
| `SafeOpen(path[, flags...][, failure])` | Same, but a failure that comes from the disk (missing, permission, exists, is a directory) returns `failure` (default None). Wrong flags still raise. |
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
| `Str()`, `string(p)`, `println(p)` | the text |
| `Parent()`, `Name()`, `Stem()`, `Extension()`, `Parts()` | pieces (`Parent` of `a` is `.`) |
| `Join(part...)`, `WithName(s)`, `WithExtension(s)`, `Relative(base)` | new Path |
| `IsAbsolute()`, `Absolute()`, `Normalize()` (text only), `Canonical()` (follows links, must exist) | |
| `Exists()`, `IsFile()`, `IsDir()`, `IsSymlink()` | bool |
| `List()` | the entries of a directory as Paths, sorted by name |
| `MakeDir()` | like `mkdir -p` |
| `Open(flags...)`, `SafeOpen(flags..., failure)` | same as the module functions |
| `Size()`, `Permissions()`, `SetPermissions(bits)`, `AddPermissions(bits)`, `RemovePermissions(bits)`, `ModifiedTime()`, `SetModifiedTime(secs)`, `CopyTo(dest[, overwrite])`, `MoveTo(dest)`, `Remove()` | same as the handle's, without opening |

`CopyTo` and `MoveTo` into an existing directory keep the file name; they return the new `Path`.

### Handle (new methods; `IsOpen`, `Read`, `ReadLines`, `Write`, `Clear`, `Close` unchanged)

| Method | Result |
|---|---|
| `Seek(offset[, whence])` | new position. Before the start is a `ValueError`. |
| `Tell()`, `Rewind()`, `Eof()`, `Flush()` | |
| `Size()`, `length(f)` | size in bytes (flushes first) |
| `ReadLine([keep])` | next line, `None` at the end. `\r` dropped unless binary. |
| `for line in f` | the lines from the current position to the end (a list is built first) |
| `ReadBytes([n])` | `list[int]`, at most `n` bytes (default: the rest) |
| `ReadRaw([n])` | `str` holding the raw bytes: the fast path (section 5) |
| `WriteBytes(x)` | `x` is a `list`/`tuple` of ints 0..255 or a `str`; returns the byte count. Writes at the current position (at the end with `APPEND`). Not flushed until `Flush`, `Close` or the handle dies. |
| `Truncate([n])` | cut to `n` bytes (default 0) |
| `Permissions()` | int, the low 12 bits (`0o644`) |
| `SetPermissions(bits)`, `AddPermissions(bits)`, `RemovePermissions(bits)` | bits are `Permission` members joined with `\|\|`, or an octal int |
| `ModifiedTime()`, `SetModifiedTime(secs)` | float seconds since 1970 |
| `CopyTo(dest[, overwrite])`, `MoveTo(dest)`, `Remove()` | `MoveTo` updates the handle's path; `Remove` closes the handle, then deletes |
| `Path()`, `IsBinary()`, `Flags()` | metadata (still answer after `Close`) |

## 3. Flag semantics

* Nothing, or a handle opened the old way: read and write, the file must exist, binary stream, `\r` dropped by the
  line functions. `Write(x)` always appends, `Write(x, true)` replaces.
* No `READ`/`WRITE` named (only `Mode`, `APPEND`, `CREATE`, ...): read and write.
* `READ` alone: read only; `APPEND`, `TRUNCATE`, `CREATE`, `EXCLUSIVE` with it are a `ValueError`.
* `WRITE` alone: write only. `Read`, `ReadLines`, `ReadLine`, `ReadBytes`, `Eof`, `for` raise `PermissionError`; so does a write on a `READ` handle.
* `CREATE`: make the file when it is missing. `EXCLUSIVE` (needs `CREATE`): fail when it exists. `TRUNCATE`: empty it on open. `APPEND`: `WriteBytes` goes to the end. `CREATE_PARENTS` (needs `CREATE`): make missing folders. `NO_FOLLOW`: refuse a symbolic link. `FOLLOW_SYMLINKS` is the default and only documents intent.
* `TEXT` with `BINARY`, `FOLLOW_SYMLINKS` with `NO_FOLLOW`, an unknown number, a non-int: `ValueError` / `TypeError`, also from `SafeOpen`.
* A directory: `IOError`. A missing file without `CREATE`: `FileNotFoundError` (same text as before).

## 4. How the flags work in the VM (smallest sound design)

* Enum members are plain ints in this VM (`docs/enum-types.md`), and `||` / `&&` already do bitwise or/and on ints.
  So no new value type: **every member of Mode, Direction and PathOption owns a different bit, all at 1 << 8 or above**.
  `Direction.READ || Mode.BINARY` is an ordinary int that can be taken apart again; test with `x && Direction.READ`.
* Starting at bit 8 matters for `SafeOpen(path, flags..., failure)`: the failure value is any value, so an int after
  the path is read as flags only if it is a non-zero combination of the flag bits. `0`, `-1`, `1`, `7`... stay failure
  values, so `SafeOpen(p, 7)` behaves as before.
* Cost: nothing outside `FileStream`. The enum classes are built natively (`makeEnum`), with `Enum` as parent.

Not covered: the VM cannot tell `Direction.READ` from the number 1024 (the untagged-enum caveat), and `Enum.name(READ || WRITE)` raises `KeyError` unless the combination is itself a member (`READ_WRITE` is).

## 5. Bytes

The language has no bytes type. `str` holds raw bytes (a `length(s)` is the byte count; NUL and 0xFF survive; `Read()`
on any file returns the raw bytes). Measured on a 50 MB random file (`-O2` build, this machine):

| Way | Time | Peak memory |
|---|---|---|
| `f.Read()` (a str, existing) | 0.04 s | 165 MB |
| `f.ReadRaw()` (new, a str) | 0.03 s | 114 MB |
| `f.ReadRaw(65536)` in a loop | 0.01 s | 12 MB |
| `f.ReadBytes(65536)` in a loop (list[int]) | 1.4-1.5 s | 16 MB |
| `f.ReadBytes()` whole file | refused: `MemoryError` (50 M ints x 32 bytes = 1.6 GB, over the 500 M-byte cap) |
| `f.ReadBytes()` on 15 MB | 0.40 s | 964 MB |
| `f.Read()` on 15 MB | 0.01 s | 56 MB |

`list[int]` is ~35 times slower and ~60 times larger per byte than the string. Prototype decision: keep `ReadBytes`
(clean ints, fine for headers and small chunks) and add `ReadRaw` (str of raw bytes) as the fast path. `WriteBytes`
takes either. What a real `bytes` value would add over `ReadRaw` is *indexing to an int* (`b[i]` is an int, not a
one-char str), slicing without copies, `==`, being a dict key, and a type the strict mode can name. Those are worth a
new `ValueType::BYTES` (a `std::string` inside, like `StringObject`) only if programs do real binary work. Not built.

## 6. Design choices

* **Enums, not strings or booleans**, as asked. Plain ints, one bit each (section 4).
* **RAII already existed.** `FileObject` owns an `fstream`; when the last `Value` dies it closes and flushes. Verified by
  a test (a function opens, writes with `WriteBytes`, never closes; the data is on disk afterwards). `Close()` stays;
  using a handle after it raises `FileClosedError: Cannot perform operation on closed file` (unchanged text; old
  programs print the same). `ymm explain FileClosedError` now says that `Close` is optional.
* **`Path` is a class with native methods** (like `Serial`): an instance holding a string. `/` is `__divide__` /
  `__r_divide__`. No new `ValueType`, so nothing else in the VM changed. `std::filesystem` does the work.
* **Permissions as one int** (the low 12 bits), plus a `Permission` enum with the same values as the octal bits.
  Both forms are the same number: `SetPermissions(0o640)` equals `SetPermissions(P.OWNER_READ || P.OWNER_WRITE || P.GROUP_READ)`.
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

1. **Naming case.** The prototype keeps PascalCase (`Open`, `Seek`, `ReadBytes`, `WriteBytes`) because the module and the
   handle methods are already PascalCase. The newer library rule is snake_case (`read_bytes`). Mixed (`ReadLines` next to
   `read_bytes`) is the worst option. Say which, and I rename (aliases for the old names would keep old programs working).
2. **Flag design.** Plain bit ints joined with `||`. Weak point: an int is an int, so `SafeOpen(p, flags)` cannot be
   told from `SafeOpen(p, failure_int)` except by the "bits at 256 and above" rule, and the strict type of
   `SafeOpen(p, int)` has to be `file | None | int` (so `SafeOpen(p, D.READ, None)` is the way to get `file | None`).
   Alternatives: (a) a real `flags` value type (tagged ints; `typeof` and printing change); (b) keep `SafeOpen` flagless
   and give `Path.SafeOpen` the flags; (c) failure value always first: `SafeOpen(p, fail, flags...)`.
3. **Permissions form.** One int (octal-compatible) plus the `Permission` enum; or an object? Octal ints are simplest.
4. **Bytes type.** `ReadRaw` (str) now; a real `bytes` value later if indexing/slicing of binary data matters (section 5).
5. **`Write(x)` always appends,** also after `Seek`. `WriteBytes` writes at the position. Should `Write` honour the position too
   (a behaviour change for old programs, so not done)?
6. **`for line in f`** builds the list of the remaining lines first (50 MB of text = one big list). A lazy iterator needs
   an iterator protocol for natives.
7. **`Path` as a type name.** In strict mode there is no way to write the type of a `Path` parameter yet (`file` has a keyword,
   `Path` is a module member). Inference works.
8. **`length(f)`** flushes and asks the file system each call; a file that another process grows gives the new size.
9. Path options only exist for `Open`. `Exists` and friends on `Path` follow symlinks; `IsSymlink` does not.

## 8. Not done

* Windows (not built or run; `NO_FOLLOW`, permissions, `SetModifiedTime` and rename-while-open are POSIX-tested only).
* Native strict backend support (`strict_emit.cpp`): runs through the VM's objects.
* A `bytes` type; lazy line iteration; file locking; `mmap`; async; `Os` module functions are not changed or deprecated
  (`Os.Copy`, `Os.Rename`, `Os.ListNames` overlap with `Path`).
* `LibDoc` (`Documentations/LibDoc/FileStream`) and the book are not updated.
