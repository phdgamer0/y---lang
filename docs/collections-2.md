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
| `timedelta_parse(text)`, `td.to_text()` | duration text, see "Durations as text" |
| `date_from_days(n)`, `date_today()`, `datetime_at(secs, offset = 0)`, `datetime_from_micros(us, offset = 0)`, `datetime_now()`, `datetime_local_now()`, `datetime_parse(text, fmt)`, `datetime_parse_iso(text)` | constructors; `datetime_parse` is `Time.Parse` (UTC, `ValueError` on a mismatch) turned into a `DateTime`; `datetime_parse_iso` reads ISO 8601 with an offset |

`format(fmt)` knows `%Y %y %m %d %e %H %I %M %S %f %p %j %a %A %b %B %z %%` (English names; anything else stays as written). `Time.Format` is not used: it formats in local time, these classes are UTC.
Named zones: section "Named time zones". Not done: a time-of-day class without a date, week numbers, `strptime` of names (`%b`). The module `Time` keeps its functions (`Now`, `Format`, `Parse`, ...).

### Offsets and local time (D188)

A `DateTime` is an instant plus a fixed offset: the fields (`year` .. `micro`) are the wall clock of that offset, `offset` is minutes east of UTC (`-1439 .. 1439`, else `ValueError`). Everything that compares or subtracts works on the instant, so `DateTime(2026, 12, 21, 13, 0, 0, 0, 180) === DateTime(2026, 12, 21, 10, 0, 0)` is `true` and `a - b` is `0:00:00`.

| | |
|---|---|
| `utc_offset_minutes() -> int`, `utc_offset() -> TimeDelta` | the offset |
| `with_offset(minutes)`, `to_utc()` | the same instant shown on another clock |
| `local()` | the same instant on the machine's local clock: its UTC offset at that instant (DST included, rounded to the minute). The `TZ` variable decides (it is read at every call); POSIX rule strings such as `XYZ-3` (3 hours east) work without a database |
| `plus(delta)`, `dt + delta` | move the instant, keep the offset |
| `iso()` | as before for UTC (no suffix), `...+03:00` for another offset; `iso_offset()` always has it (`...Z` for UTC); `iso_local()` never |
| `format(fmt)` | `%z` gives `+0300`, `%Z` the zone abbreviation of a zoned value (empty for a fixed offset) |
| `datetime_parse_iso(text)` | `YYYY-MM-DDTHH:MM:SS[.f..][Z or +hh:mm or -hh:mm or +hhmm or +hh]` (a space may stand for `T`; 1 to 6 fraction digits; no suffix means UTC). Anything else is a `ValueError` |
| `datetime_local_now()`, `datetime_at(secs, offset)` | local now; an epoch time shown with an offset |

`Time.UtcOffset(timestamp) -> int` (native, `src/stdlib/time.cpp`) is the machine's offset in seconds at an epoch time. Weekday, `date()` and `%j` follow the wall clock. A date-only `Date` is unchanged.
A `DateTime` of a named zone keeps its offset in seconds (`utc_offset()` is exact; `utc_offset_minutes()` is rounded). `local()` still rounds the machine's offset to the minute.
The test `tests/strict/native/stdlib_datetime_offset` sets `TZ` itself with `Os.SetEnv`, so it does not depend on the machine's zone.

### Durations as text

`Time.timedelta_parse(text) -> TimeDelta` and `td.to_text() -> str` are `absl::ParseDuration` / `FormatDuration` at microsecond resolution (`println(td)` keeps the long form `1 day, 2:03:04`).
Text: an optional sign for the whole value, then one or more numbers (optional fraction) each followed by `ns us ms s m h`, in any order: `1h30m`, `250ms`, `-1.5s`, `2h45m`, `0`. No spaces, no `inf` (a `TimeDelta` has no infinity), no days.
A part of a microsecond is rounded to the nearest microsecond, half away from zero (`1500ns` is `2us`); at most 9 fraction digits count. `ValueError` for any other text and for a value above the range of a `TimeDelta` (about 292,000 years).
`to_text()`: `0`; below 1 s the unit is `ms` or `us` (`250ms`, `1.5ms`, `17us`); from 1 s `[N h][N m][N[.f] s]` with zero parts left out and hours not split into days (`72h3m0.5s`, `1h`). The texts were compared with Abseil on 1,500 random strings and 3,000 random values (ranges beyond Abseil's 292 years excepted: it saturates there, a `TimeDelta` does not).
Test: `tests/strict/native/stdlib_timedelta_text`.

### Named time zones

`Time.Zone(name)` reads the TZif file `name` (v1, v2+ with the POSIX rule at its end, so dates after the table work to any year) from `TZDIR` if set, then `/usr/share/zoneinfo`,
`/usr/share/lib/zoneinfo`, `/usr/lib/zoneinfo`; `"UTC"` needs no file. Written in y-- (`src/stdymm/datetime.ymm`), so the VM and the native backend agree. Leap-second tables ("right/") are skipped. Each `Zone(...)` reads the file again (no cache).
Compared with python's `zoneinfo` on all 598 zone names of tzdata (230,711 instants from 1868 to 2100, among them both sides of every offset change since 1884, 714,779 wall clock times around the transitions; the script is not committed): same offset and abbreviation, same wall-to-instant results. The daylight flag was compared too, except for the zones with negative daylight time (Dublin, Casablanca, El Aaiun, Windhoek).

| | |
|---|---|
| `Zone(name)`, `zone_utc()`, `zone_local()`, `zone_posix(rule)` | `zone_local()`: `TZ` (a zone name or the full path of a zone file, with or without a leading `:`, or a POSIX rule; empty = UTC), else `/etc/localtime`; `ValueError` if neither works. `zone_posix("CET-1CEST,M3.5.0,M10.5.0/3")` is a zone made of a rule alone; `zone_dirs()` lists the folders searched |
| `z.name()`, `z.info_at(us) -> (offset seconds, abbreviation, is_dst)`, `z.offset_at(us)`, `z.abbreviation_at(us)`, `z.is_dst_at(us)` | the instant `us` is in microseconds since the epoch; an offset is seconds east of UTC |
| `dt.in_zone(z)` | the same instant on the clock of `z`; the value keeps `z`: `dt.zone_name()`, `dt.abbreviation()`, `dt.is_dst()`, `utc_offset()` (exact seconds) |
| `datetime_zoned(z, year, month, day, hour = 0, minute = 0, second = 0, micro = 0, pick = 0)` | from a wall clock time to an instant, see below |
| `dt + delta`, `dt.plus(delta)` | elapsed time (as `absl::Time + Duration`): the new instant shown in the same zone, so the offset may change. A fixed-offset value keeps its offset |

A wall clock time can have no instant (the clock skipped it: 02:30 on the night clocks jump from 02:00 to 03:00) or two (the clock ran it twice). `z.kind_of(wall_us)` says which (0 = once, 1 = skipped, 2 = twice);
`z.instant_of(wall_us, pick)` and `datetime_zoned(..., pick)` choose with the Enum `Time.Pick` (pass its number; native code needs a constant default):

| `pick` | time that exists twice | time that does not exist |
|---|---|---|
| `Pick.EARLIER` (0, default) | the first pass (summer time) | read with the offset from before the change: 02:30 becomes 03:30 (Abseil `pre`, python `fold=0`) |
| `Pick.LATER` (1) | the second pass | read with the offset from after the change: 02:30 becomes 01:30 (`post`, `fold=1`) |
| `Pick.TRANSITION` (2) | the instant of the change | the instant of the change (03:00) (`trans`) |
| `Pick.STRICT` (3) | `ValueError` | `ValueError` |

A name with `..`, a leading `/` or `\`, or a `:` is a `ValueError` (the file system is never asked). A name no folder has: `ValueError` that lists the folders searched (on Windows there are none unless `TZDIR` is set). A damaged file (bad magic, counts that do not fit the file, unordered transitions, a type or abbreviation out of range, an unreadable footer) is a `ValueError`; every read is bounds-checked, nothing loops on file data.
Limits: `candidates` looks at the offsets one day either side of a wall time, so two changes within 48 hours may be mis-read; a v2 file without a footer is accepted and uses its last transition forever; `datetime_parse_iso` reads minutes only (a zone of the 19th century with seconds prints `+00:09:21`).
Tests: `tests/strict/native/stdlib_zone` (a fixture embedded as hex, damaged variants of every byte range, real zones on settled dates), `tests/time_zone_fixture` (the zic output in `tests/modules_data/tzdata`, source `fixture.zi`).

## Random.Generator

`Random.Generator(seed = 0)`: its own state, apart from the global `Random.Seed`. xoshiro128** on four 32-bit words kept inside `int` (no overflow), seeded from the 64-bit seed by a mixer, so the sequence is the same on every platform, on the VM and natively.
`next_u32()`, `next_float()` (53 bits, `[0, 1)`), `below(n)` (`0 .. n-1`, no modulo bias, `n` up to 2**53, `ValueError` otherwise), `randint(lo, hi)` (both included), `uniform(lo, hi)`, `permutation(n)` (a random order of `0 .. n-1`), `reseed(seed)`, `copy()` (the same numbers from here on), `seed_value`.
More laws and helpers (all in y--, VM and native alike):

| | |
|---|---|
| `normal(mean = 0.0, sd = 1.0)` | Marsaglia's polar method; every second call returns the spare of the first (`reseed` drops it, `copy()` keeps it). `sd < 0` is `ValueError` |
| `exponential(rate = 1.0)` | mean `1 / rate`; `rate <= 0` is `ValueError` |
| `bernoulli(p)` | `true` with probability `p` in `0 .. 1` |
| `poisson(lam)` | `0 <= lam <= 10 million`; Knuth's product method on parts of at most 20 that are added, so the work grows with `lam` |
| `weighted_index(weights: list[float])` | index `i` with chance `weights[i] / sum`; `ValueError` for no weights, a negative or NaN weight, a sum that is zero or infinite |
| `sample_indices(n, k)` | `k` different numbers of `0 .. n-1`, random order (Floyd: `k` draws, no list of `n`) |
| `Random.shuffle(g, @xs)`, `Random.choice(g, xs)`, `Random.sample(g, xs, k)` | generic functions with the generator as first argument (`import shuffle, choice, sample from Random`; a generic *method* of a module class does not compile natively). `shuffle` is in place with the swaps of `permutation(length(xs))`; `sample` leaves `xs` alone |
| float range | `uniform(lo, hi)` (already there) |

Same numbers everywhere: the laws use only `+ - * /` and `Math.Sqrt` (correctly rounded by IEEE 754) and an `ln` / `exp` written with those operations (a series after range reduction; relative error about 1e-16 against `math.log`), never libm `log`, `exp` or `cos`, whose last bit can differ between platforms.
Test: `tests/strict/native/stdlib_generator_dist` (fixed numbers; the first normals equal an independent python implementation of the same algorithm digit for digit; means, variances and probabilities within 5 sigma of the exact values). During development 100,000 draws per law were checked with a KS test (normal, exponential) and chi-square (Poisson 0.5 .. 300), and shuffle / sample were uniform.
Not for cryptography.

## Strings (module `Strings`)

Functions for what `str` has no method for, written in y-- (`src/stdymm/strings.ymm`): `import replace_many, split_any from Strings` or `Strings.replace_many(...)`. They are functions, not `str` methods, so the checker and both native backends needed no change; they work on characters like the `str` methods.

| | |
|---|---|
| `replace_many(text, {"old": "new", ...}) -> str` | all replacements in one pass (`absl::StrReplaceAll`): read left to right, the longest key that matches at a place wins, a replacement is never searched again (`{"a": "b", "b": "a"}` swaps), an empty key is ignored (Abseil aborts on one). 1,500 random cases gave Abseil's text |
| `split_any(text, seps, skip_empty = false) -> list[str]` | cut at every character of `seps`; `skip_empty = true` drops the empty parts (`absl::SkipEmpty`) |
| `split_nonempty(text, sep) -> list[str]` | `text.split(sep)` without the empty parts |
| `longest_common_prefix(items) / longest_common_suffix(items) -> str` | of a whole list (`""` for an empty list); `s.common_prefix(t)` stays for two strings |

Test: `tests/strict/native/stdlib_strings`. Not done: a `common_suffix` method on `str`, `StrJoin` / `StrCat` / `Substitute` (the language has `join`, `+` and f-strings).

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
* A generic method of the class (`choice[T]`, `shuffle[T]`) does not compile natively once the class is imported from a module ("parameter type list[T]"): they are the functions `Random.choice/shuffle/sample(g, ...)`.
* `__destruct__` inside an imported module is refused: `Process.Child` has `close()` and no destructor.

The tests: `tests/strict/native/collections2_*.ymm`, `stdlib_generator`, `stdlib_datetime`, `stdlib_process_child`, `stdlib_process_close`, `stdlib_datetime_offset`, `filestream_buffered` (VM = native); `tests/strict/ok_collections2_vm.ymm` (VM only).
