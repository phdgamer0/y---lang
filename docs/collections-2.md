# Collections round 2 (D179)

New containers and library objects, written once in y-- (`src/stdymm/*.ymm`, embedded in `libylang_core`) and used from strict and from dynamic
files. The VM and the strict native backend (`ymm -t`) run the same text, so their output is the same by construction; where the native backend
cannot take an instance it says why (section "Refused natively"). The pieces that need the C++ runtime (process handles, the buffered file flag)
are native functions with strict signatures.

## How a module is found

`import Deque from Collections`, `import Date, TimeDelta from Time`, `Collections.Deque[int]()`, `Time.Date(2026, 12, 21)`, `Random.Generator(7)` and
`Process.start([...])` are rewritten by the lexer (`src/std_ymm.cpp`) into an import of an embedded strict module. The module text is written once to
`<temp>/ymm-std-<hash>/<file>.ymm` (named after the content, written atomically) and read like any `import "file.ymm"`. Rules:

* A whole file is imported when one of its names is: `Time.Date` brings `DateTime`, `TimeDelta` and the helper functions of `datetime.ymm`, `Process.start` brings `Process.Child`.
* `import Collections` stays for the old functions (`counter`, `most_common`, `bisect_*`); an `import Collections` whose every use was a class we moved is dropped (no "unused import" warning), and so are the warnings for the injected names.
* A class has the owner's rules for classes (`__copy__` on binding, `__count__`, `__at__`, `__put__`, `__has__`, `__traverse__`, operator dunders), so `d[i]`, `d[i] = x`, `length(d)`, `x is in d`, `for x in d`, `println(d)` and the comparison operators work.

## Collections

| class | what | notes |
|---|---|---|
| `Deque[T](maxlen = 0)` | double-ended queue; `maxlen > 0` makes it a ring buffer | `push_back push_front pop_back pop_front peek_back peek_front extend clear rotate(n) to_list is_empty is_full`, `d[i]`, `d[i] = x`, `length(d)`, `x is in d`, `for x in d`. Two lists with a cursor at the bottom of each: every end operation is amortised O(1), `d[i]` O(1). A push at one end of a full ring drops the element at the other end. `IndexError` when empty or out of range |
| `DefaultDict[K, V](factory)` | a dict whose missing keys are made by `factory()` | `d[k]` on a missing key stores and returns `factory()`; `d[k] = v`, `get(k, fallback)` (does not store), `remove(k)` (`KeyError`), `keys() values() clear`, `k is in d`, `for k in d`, `length(d)`. Insertion order |
| `OrderedMap[K, V]` | map sorted by key (C++ `std::map`) | `K` is `int`, `float` or `str` (a `nan` key is a `ValueError`). `m[k]` (`KeyError`), `m[k] = v`, `get remove keys values items first_key last_key pop_first pop_last has_lower_bound lower_bound(k) range(lo, hi)` (the pairs with `lo <= key < hi`). Two sorted lists and a binary search: lookup O(log n), insert and delete O(n) (a memmove). Use `dict` unless the order matters |
| `CappedList[T](capacity)` | a list that cannot grow past `capacity` | `append insert extend` past the capacity: `OverflowError`, nothing changes. `pop pop_at clear to_list is_full is_empty capacity`, indexing, `for` |
| `BitSet(n)` | `n` bits (n >= 1), 32 to a word | `b[i]`, `b[i] = bool`, `set reset flip flip_all count any all none size copy`, the operators `&& || ^^ !! << >>` between equal sizes (`ValueError` otherwise; a shift drops the bits that leave), `to_int`/`set_int` (up to 62 bits, else `OverflowError`), `===`. Prints `0b00010110`, bit 0 on the right |
| `FixedArray[T](n, fill)` | exactly `n` elements, never grows | copies when bound (`let b := a`, by-value parameter, return: its `__copy__`), so it has the value semantics of the design's `stack_array`; `a[i]`, `a[i] = x`, `fill set_all reverse to_list copy`, `===`. `IndexError` out of range |

```
import Deque, DefaultDict, BitSet from Collections
let d := Collections.Deque[int](3)            ~ the namespace form works too
```

### What is not the design's syntax

`docs/strict-native-types-design.md` describes the types `stack_array[T, N]`, `span[T]`, `bitset[N]`, `ordered_map[K, V]` with a compile-time `N`, inline
storage and checker rules (S0105 .. S0113). They need a new `TypeSpec` field, a new kind in the checker, a resize-free analysis for `span` and an
emitter that writes `std::array` / a `y::Span`. This round delivers the *behaviour* as library classes instead and leaves the types for a later round:

* `stack_array[T, N]` -> `FixedArray[T](n, fill)`: same value semantics, same `IndexError`, no growth; **not** done: the compile-time size, constant-index errors, inline storage, the element-type restriction, `stack_array` of `stack_array`.
* `bitset[N]` -> `BitSet(n)`: same operations and printing; `N` is a run-time value, so `bitset[64]` as a type is not there.
* `ordered_map[K, V]` -> `OrderedMap[K, V]`: sorted by key as the design says (`first_key`, `last_key`, `pop_first`, `pop_last`, `lower_bound`, `range`); `lower_bound` raises `KeyError` instead of returning `K | None` (a `K | None` result does not check inside a generic class; `has_lower_bound` is the test); iteration gives the keys (`m.items()` gives the pairs).
* fixed-capacity list -> `CappedList[T](capacity)`; deque / ring buffer -> `Deque`.
* `span[T]`: **refused, not built.** A read-only view is already `@const xs: list[T]` (a reference, no copy) and a writable one `@xs: list[T]`; what `span` adds is "one parameter type for a `list` and a `stack_array`" and the view of a slice (`@xs[a:b]`), which needs the checker rule of section 6.4 (no resizing of foreign lists during the call). A slice view of a list would have to alias storage that the VM copies (`l[1:3]` copies today). Not worth a half version.

## Time: Date, DateTime, TimeDelta

Proleptic Gregorian calendar, microsecond resolution (a `DateTime` has a fixed UTC offset since D188, see "Offsets and local time"), built on integers (the algorithms of H. Hinnant), so every platform and both backends print the same.

| name | |
|---|---|
| `TimeDelta(days = 0, hours = 0, minutes = 0, seconds = 0, millis = 0, micros = 0)` | a length of time; `total_seconds() total_micros() days_part() seconds_part() micros_part() abs()`, `+ - -x * int`, the comparisons, prints `1 day, 2:03:04` |
| `Date(year = 1970, month = 1, day = 1)` | `ValueError` for a day that does not exist. `to_days()` (since 1970-01-01), `weekday()` (Monday = 0), `day_of_year() is_leap() plus_days(n) plus_months(n)` (the day is cut to the month: Jan 31 + 1 month = Feb 28/29), `iso() format(fmt)`, `date - date` is a `TimeDelta`, `date + delta` moves whole days, the comparisons, prints `2026-12-21` |
| `DateTime(year, month, day, hour = 0, minute = 0, second = 0, micro = 0, offset = 0)` | `offset` is minutes east of UTC. `to_micros() to_epoch()` (the instant, seconds as `Time.Now()`), `date() weekday() plus(delta)`, `iso()` (`2026-12-21T13:05:09.000250`), `format(fmt)`, `dt - dt`, `dt + delta`, the comparisons (all on the instant); offsets: next section |
| `date_from_days(n)`, `date_today()`, `datetime_at(secs, offset = 0)`, `datetime_from_micros(us, offset = 0)`, `datetime_now()`, `datetime_local_now()`, `datetime_parse(text, fmt)`, `datetime_parse_iso(text)` | constructors; `datetime_parse` is `Time.Parse` (UTC, `ValueError` on a mismatch) turned into a `DateTime`; `datetime_parse_iso` reads ISO 8601 with an offset |

`format(fmt)` knows `%Y %y %m %d %e %H %I %M %S %f %p %j %a %A %b %B %z %%` (English names; anything else stays as written). `Time.Format` is not used: it formats in local time, these classes are UTC.
Not done: named time zones (no tz database), a time-of-day class without a date, week numbers, `strptime` of names (`%b`). The module `Time` keeps its functions (`Now`, `Format`, `Parse`, ...).

### Offsets and local time (D188)

A `DateTime` is an instant plus a fixed offset: the fields (`year` .. `micro`) are the wall clock of that offset, `offset` is minutes east of UTC (`-1439 .. 1439`, else `ValueError`). Everything that compares or subtracts works on the instant, so `DateTime(2026, 12, 21, 13, 0, 0, 0, 180) === DateTime(2026, 12, 21, 10, 0, 0)` is `true` and `a - b` is `0:00:00`.

| | |
|---|---|
| `utc_offset_minutes() -> int`, `utc_offset() -> TimeDelta` | the offset |
| `with_offset(minutes)`, `to_utc()` | the same instant shown on another clock |
| `local()` | the same instant on the machine's local clock: its UTC offset at that instant (DST included, rounded to the minute). The `TZ` variable decides (it is read at every call); POSIX rule strings such as `XYZ-3` (3 hours east) work without a database |
| `plus(delta)`, `dt + delta` | move the instant, keep the offset |
| `iso()` | as before for UTC (no suffix), `...+03:00` for another offset; `iso_offset()` always has it (`...Z` for UTC); `iso_local()` never |
| `format(fmt)` | `%z` gives `+0300` |
| `datetime_parse_iso(text)` | `YYYY-MM-DDTHH:MM:SS[.f..][Z or +hh:mm or -hh:mm or +hhmm or +hh]` (a space may stand for `T`; 1 to 6 fraction digits; no suffix means UTC). Anything else is a `ValueError` |
| `datetime_local_now()`, `datetime_at(secs, offset)` | local now; an epoch time shown with an offset |

`Time.UtcOffset(timestamp) -> int` (native, `src/stdlib/time.cpp`) is the machine's offset in seconds at an epoch time. Weekday, `date()` and `%j` follow the wall clock. A date-only `Date` is unchanged.
Not done: named zones and a tz database; seconds in an offset (the local offset is rounded to the minute).
The test `tests/strict/native/stdlib_datetime_offset` sets `TZ` itself with `Os.SetEnv`, so it does not depend on the machine's zone.

## Random.Generator

`Random.Generator(seed = 0)`: its own state, apart from the global `Random.Seed`. xoshiro128** on four 32-bit words kept inside `int` (no overflow), seeded from the 64-bit seed by a mixer, so the sequence is the same on every platform, on the VM and natively.
`next_u32()`, `next_float()` (53 bits, `[0, 1)`), `below(n)` (`0 .. n-1`, no modulo bias, `n` up to 2**53, `ValueError` otherwise), `randint(lo, hi)` (both included), `uniform(lo, hi)`, `permutation(n)` (a random order of `0 .. n-1`), `reseed(seed)`, `copy()` (the same numbers from here on), `seed_value`.
There is no `choice` / `shuffle`: a generic method does not compile natively. Use `xs[g.below(length(xs))]` and `[xs[i] for i in g.permutation(length(xs))]`. Not for cryptography.

## Process handles

`Process.start(args, cwd = "", env = [])` returns a `Process.Child` (also `Process.Child(args, cwd, env)`); no shell, `args[0]` on `PATH`; `FileNotFoundError` / `IOError` as `Process.run`. POSIX (Linux, macOS) and Windows. **The Windows side (`CreateProcess` + anonymous pipes + `PeekNamedPipe`) was written without a Windows machine: untested until CI** (the job `Windows native tasks` runs `tests/windows/process_child.ymm`). On Windows `kill` ignores the signal number (`TerminateProcess`, exit status 1).

| method | |
|---|---|
| `pid()`, `is_running()`, `poll() -> int \| None` | the exit status (`-n` when signal `n` ended it) or `None` while it runs |
| `wait(timeout = 0.0) -> int` | blocks; `timeout > 0` raises `TimeoutError`, the child keeps running |
| `kill(signal = 15)` | no effect when it has ended |
| `write(text)`, `close_stdin()` | to its stdin |
| `read(block = false) -> str`, `read_err(block = false)` | what it wrote since the last read; `block = true` waits for some output or the end of the stream |
| `read_line() -> str`, `has_output()` | one stdout line without the newline (waits); `has_output()` tells the end of the output from a blank line |
| `finish() -> (out, err, status)` | waits and collects everything |
| `close(grace = 0.5)` | closes the pipes, and **ends a child that still runs and reaps it**, so no orphan or zombie is left (D188): SIGTERM first, then up to `grace` seconds for it to exit (a child that traps TERM can clean up), then SIGKILL; `close(0.0)` kills at once. It always returns (D192). On Windows (untested until CI): the pipes are closed, the grace passes, then `TerminateProcess`. A destructor would do it, but the native backend takes no `__destruct__` in a module: a child you never `close()` lives until the program ends. Grandchildren it started are not touched. Calling `close()` twice is fine |

The C++ side (`src/stdlib/stdlib2.cpp`): `Process.spawn(args, cwd, env) -> int` and `pid poll wait kill write close_stdin read stream_open free`, all taking the handle (an int). Output is pumped into per-child buffers whenever the program looks at the child (poll, wait, read, write), so a child that writes a lot does not block on a full pipe while the program waits for it.

## FileStream: Mode.BUFFERED

`FileStream.Mode.BUFFERED` (value 524288) is an OR-able flag like `Mode.BINARY`. By default every `write()` flushes (a second reader of the file sees the data at once, as before); with `BUFFERED` the text stays in the stream buffer until `flush()`, a read through the same handle, `close()` or the end of the handle. Many small writes become far cheaper. Other readers (`Os.FileSize`, another handle, `Hash.sha256_file`) see the data only after the flush. `write_bytes` never flushed per call and is unchanged.

## Refused natively (strict native backend says why, the VM runs it)

The native emitter has name-based sharing rules (`docs/native-gap.md`) that fire inside the instance of a generic class:

* `DefaultDict[K, list[...]]` and `Deque[list[...]]` with an in-place change of the element read back (`groups[1].append("x")`): "return of a string or list that is shared with a list" - the VM returns the very list, native values cannot share it.
* `DefaultDict[K, list[V]]`: `list method pop on a list of lists or strings` (its `remove`).
* `OrderedMap[K, V]` with `V` a list or str where the program keeps the result of `m[k]` / `get`: the same sharing message; `OrderedMap` with int/float values is native.
* The tuple results (`items`, `range`, `pop_first`) with a list `V`: "method result type list[tuple[...]]".
* A generic method of the class (`choice[T]`, `shuffle[T]`) is "method result type T": left out of `Generator`.
* `__destruct__` inside an imported module is refused: `Process.Child` has `close()` and no destructor.

The tests: `tests/strict/native/collections2_*.ymm`, `stdlib_generator`, `stdlib_datetime`, `stdlib_process_child`, `stdlib_process_close`, `stdlib_datetime_offset`, `filestream_buffered` (VM = native); `tests/strict/ok_collections2_vm.ymm` (VM only).
