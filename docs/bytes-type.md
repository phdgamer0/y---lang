# The `bytes` type (owner ruling 2026-12-14)

Branch `vm/bytes`, from `285bf91` (feature-transpiler). A new built-in value type: a packed, mutable array of bytes, one byte per element,
like Python's `bytearray`. Before it, `list[uint8]` cost 32 bytes per element (every `Value` is 32 bytes) and `read_bytes` returned a list of ints.

## Design

- `ValueType::BYTES` (appended after `FIXED`; nothing orders by tag), object `BytesObject : HeapObject { std::vector<uint8_t> data; }`
  (`include/ylang/objects.hpp`). It has no children, so the cycle collector marks it and stops. `Value::Bytes(data)` makes one.
- Text forms and the UTF-8 check live in `include/ylang/bytes_kit.hpp` (no `Value`), shared by the VM and the strict native runtime.
- Elements read as `byte` (= `uint8`, the fixed-width kind). A store (`b[i] = v`, `append`, `insert`, `bytes(list)`, slice assignment, `extend`) takes an int
  0..255 or an integer fixed-width value that fits (`uint16(200)` is accepted, `uint16(300)` is not). Anything outside the range raises
  `OverflowError` (`uint8(300) does not fit uint8 (0 to 255)`, the fixed-width text); a float, bool, string, None raises `TypeError`
  (`a bytes element must be an int from 0 to 255, got float()`). A whole-operation store (`extend`, `bytes(list)`, a slice assignment) checks every
  element before it changes anything.
- Constructors (builtin `bytes`): `bytes()`, `bytes(n)` (n zeros; negative `ValueError`, more than 500M `MemoryError`), `bytes(list|tuple|set|range|vector|bytes)`,
  `bytes(str)` (the UTF-8 bytes). `list(b)` gives `list[byte]`; `tuple(b)`, `set(b)` likewise. `sum(b)` is a plain int (it does not stop at 255);
  `min`, `max`, `sorted`, `reversed`, `enumerate`, `zip`, `any`, `all` work through the shared iterable conversion (`iterToVec`).
- Printing: `bytes([1, 2, 255])` (`print`, `println`, `string()`, f-strings, inside other containers). `typeof(b)` is `"bytes"`, `b is bytes` is true.
- Operators: `b[i]` (negative counts from the end), `b[a:b:s]` and `b[a..c]` give a new bytes, `b[a:b] = list_or_bytes` replaces a part (step 1 only, as for lists),
  `length(b)`, `for x in b`, `x is in b` (a byte value, or a bytes as a sub-sequence), `b + b2`, `b * n` / `n * b`, `===` / `!==` (same bytes), `<` `<=` `>` `>=`
  (byte by byte, a prefix is smaller). Truthiness: non-empty. `for @x in b` raises `TypeError` (the items are not stored places, as for strings) and
  `@b[i]` is refused; `b[i]++` is not supported (it is not for `list[uint8]` either).
- Copies: a plain binding, `$b` and `shallowCopy` copy the bytes (nothing inside can be shared); `@b` is a reference. A `bytes` used as a dict key is copied and made
  const, like a list. `const`ness is honoured (`ConstError` on a store or a mutating method).
- Methods (`src/methods_bytes.cpp`, dispatched first through `extDispatch`): `append`, `extend`, `insert`, `remove`, `pop([i])`, `clear`, `find`, `index` (-1 when absent, like
  `list.index`), `count`, `reverse([modify_original])`, `sort([reverse_sort, modify_original])`, `hex()`, `to_str()` / `decode()` (UTF-8; `ValueError` naming the first bad
  byte index). `find`/`index`/`count` take a byte or a bytes.
- Annotations: `bytes` in `let x: bytes`, parameters, results and `list[bytes]`; `x is bytes`. No arguments.
- `FileStream`: `read_bytes([n])` returns a `bytes`; `write_bytes(x)` takes a `bytes`, a list/tuple of ints 0..255 or a string (the list form is unchanged).
- No literal syntax was added. A `bytes` value never appears in a compiled constant table, so `.ymc` / `.yb` need no new record; the serializer still refuses
  an unknown constant type loudly (it would be a compile error, not a corrupt file).

## Memory and speed

`/usr/bin/time -v`, 10,000,000 elements, `let b = bytes(10000000); b[5] = 7` against `let l: list[uint8] = list(bytes(10000000)); l[5] = 7`:

| | max RSS |
|---|---:|
| empty program (baseline) | 12.5 MB |
| `bytes` (10M) | 31.3 MB (10 MB of data; the peak holds the temporary and its binding copy, 2 x 10 MB) |
| `list[uint8]` (10M) | 646.7 MB (320 MB of Values, plus the vector's growth and the source) |

About 21x lower at the peak, 32x for the data itself.

Existing benchmarks (`perf stat -e instructions:u`, `tests/transpile/bench`, base `285bf91` build against this branch):

| bench | base | new | change |
|---|---:|---:|---:|
| fib_untyped | 3,991,241,934 | 3,991,623,691 | +0.01% |
| method_calls | 2,725,722,044 | 2,735,060,096 | +0.34% |
| loop_sum_untyped | 3,525,114,837 | 3,525,439,766 | +0.01% |
| n_queens | 3,671,956,339 | 3,681,563,005 | +0.26% |
| b_listops | 2,138,318,287 | 2,141,501,730 | +0.15% |

No fast path was touched (the new branches sit behind the existing list / int tests); the difference is code layout.

## Strict mode

- The checker has `TK::Bytes` (no arguments, written `bytes`). Element type `uint8` (`b[i]`, iteration), slices give `bytes`, `+` (two bytes), `*` (by an int), `is in`,
  `===`, ordering, `length`, `sum(b) -> int`, `min/max(b) -> uint8`, `bytes(...)` (`()`, `int`, `str`, `bytes`, `iter[uint8]`, `iter[int]`), `list(b)`, narrowing with `is bytes`.
  A store takes a `uint8` or an int literal (`b[0] = 5`); a plain int *variable* is `S0017` (the fixed-width rule). Method rows: see `bytes.` in `src/strict_sigs.cpp`.
  `file.read_bytes() -> bytes`, `file.write_bytes(bytes)`.

## Native status

- **Strict native backend** (typed representation, longtail batch 3): a `bytes` is the VM's own `BytesObject` held in a `ys::Bytes` (a `ys::V` whose C++ copy makes a new object, as `ys::Vec`
  does for vectors): a plain binding, a by-value parameter, a result and a copy capture copy the bytes, `@` is a C++ reference, so the VM's sharing rules hold. Stores (`b[i] = v`, `b[i] += v`,
  `b[a:b] = x`), the in-place methods (`append extend insert remove pop clear reverse sort`, as statements; `remove` / `append` / ... that return `self` only as a statement), `for x in b` (reads the live
  object by position, like the VM), `x is in b`, `bool(b)` / conditions, bytes fields, globals, `b"..."` literals, closures (a copy capture persists across calls like a list, `@` captures
  are references or boxes) all go through the VM's own checks and error texts (`ys::bytes_store`, `bytes_slice_store`, `bytes_has`, `call_method`). Tests: `bytes_read`, `bytes_flow`, `bytes_store`, `bytes_capture`.
- **Refused with a reason**: `for @x in b`, `@b[i]`, compound store into a slice, a store into a bytes that is not a variable or field, an in-place method on a temporary or whose `self` result is
  used as a value, `bytes` inside `list[...]`, `dict[...]`, `tuple[...]`, `bytes | None`, `enumerate` / `zip` / `max` ... of a bytes (only `length`, `typeof`, `list`, `sorted`, `sum`, `bytes`, `repr`, `string` take one).
- **Old native backend** (`ymm -t` on a file that is not strict): refused with a reason on the tokens `bytes(`, `: bytes`, `-> bytes` and `read_bytes`
  (`src/yrun.cpp`); its shared runtime has no object for the type and would raise a wrong `MutationError` on a store. A program that only has a variable called `bytes`
  is not affected.

## What changed for existing programs

`read_bytes` returns a `bytes`, no longer a list of ints: `println` shows `bytes([111, 110, 101])` instead of `[111, 110, 101]`, `typeof` says `"bytes"`, `list(b)` gives the old list
(of `uint8`, not plain ints), element reads are `uint8` (so `x + 1` against an int variable is the fixed-width mixed warning), and `b === [1, 2]` is false. Updated: see "Checks" for the
list of files.

## Owner questions

1. `b[i]` reads a `uint8`, so `total = total + b[i]` with `let total = 0` raises the fixed-width `OverflowError` at 255 (the same as for `list[uint8]`). Python gives ints. I kept the
   fixed-width rule (the ruling said "indexing gives a `byte`"); `sum(b)` and `int(b[i])` are the ways to get an int. Should indexing a `bytes` give a plain int instead?
2. `y-lib-httplib` has its own `ResponseStream.read_bytes` that returns `list[int]`; it is a separate library and I left it. It could return `bytes` too.
3. No literal (`b"..."` or `0x[01 02 ff]`); add one? It would also need a `.ymc` / `.yb` constant record.
4. A binding copies the bytes, so `let b = bytes(10_000_000)` has a 2 x peak. A move of a temporary would remove it; left out (same as lists).
5. `for x in b` / stores in the strict native backend: a typed `std::vector<uint8_t>` representation would allow them; the boxed form was chosen to match the VM exactly.

## Checks

`scripts/checks_for_change.sh 285bf91` (vm + checker + native + strict tests changed):

| check | result |
|---|---|
| `tests/run.sh` (source, `.ymc`, `.yb`, plus the strict suites it calls) | 287 programs: 0 failures (the first run found two stale expectations of `read_bytes` output, `tests/filestream_handle.expected` and `tests/strict/ok_filestream_proto.expected`, fixed) |
| `tests/transpile/run.sh` | 190 + 11 programs, 0 differences |
| `tests/strict/run.sh` | 199 programs, 0 failures |
| `tests/strict/native/run.sh` | all programs pass (new: `bytes_read`, `bytes_flow`; `s22_filestream_enums.expected` updated for `read_bytes`) |
| `scripts/strict_examples_check.py --all` | 3870 rows, 0 verification failures |
| `scripts/strict_native_all.py` | 0 differences (the listed skips are stdin readers, non-deterministic and timeout programs, as before) |
| fuzz (`strict_fuzz.py`, plain / classes / errors / dicts / tuples, 60 each) | 300 programs, 0 differences |
| corpus (`transpile_check.py`, example programs + book examples) | 3734 pass, 0 differences, 89 vm_skip, 30 module, 22 by_nature, 1 unsupported (the new book example `ch13/bytes_file.ymm`: the old backend refuses `bytes` by design) |

Sanitizers: the three VM programs `bytes_basic`, `bytes_files`, `filestream_handle` and the probe programs run clean on an ASan + UBSan build of `ymm` (`-DYLANG_SANITIZE=ON`);
`scripts/strict_sanitize.py` on `bytes_read.ymm` and `bytes_flow.ymm` (native, the VM library itself not instrumented): clean.

### Files that changed for existing programs

`read_bytes` output: `tests/filestream_handle.expected` (3 lines + the `write_bytes` TypeError text, now `needs a bytes, a list of ints or a string`),
`tests/strict/native/s22_filestream_enums.expected`, `tests/strict/ok_filestream_proto.expected`. No example program or book example read a `read_bytes` result.
Documentation: `Documentations/LibDoc/FileStream/filestream.txt` / `.man`, new `Documentations/ValueTypeDoc/bytes/`.

Book (`../ylang-book-work`, backup `../ylang-book-work-backup-bytes-2026-12-14.tgz`): new section 13.10.5 with the example `examples/ch13/bytes_file.ymm` (output pasted from a run),
a line in 13.4.4, the `bytes()` row of the type-name table in 4.5.2 and `"bytes"` in the type grammar of chapter 14. `BOOK.md` got the same edits by hand (it is older than the chapters, so it
was not reassembled).

New tests: `tests/bytes_basic.ymm`, `tests/bytes_files.ymm`, `tests/strict/native/bytes_read.ymm`, `tests/strict/native/bytes_flow.ymm`.
