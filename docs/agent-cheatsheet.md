# y-- cheat sheet for AI agents (strict mode first)

One page of syntax, library signatures and traps, for an agent that has to write y-- (`.ymm`) code. Every program block below was run with `ymm`.
Signatures come from `src/strict_sigs.cpp` (the strict checker's tables), the other docs are the long form: `docs/generics.md`, `docs/closures.md`,
`docs/stdlib-2.md`, `docs/std-streams.md`, `docs/strict-mode-design.md`, `docs/book/appendix-e-grammar-summary.html` (grammar).

## Rules that decide everything

1. **Compare with `===` and `!==`. Never `==` / `!=`: they compare truthiness** (`1 == 2` is `true`; the lint W0018 warns). `1 === 1.0` is `false`: convert first.
2. Strict file = first line `#mode=strict`. Every parameter has a type, every function has `-> T` (`-> None` if it returns nothing), every `let` has `:=` or `: T =`.
3. Only `let`, `define` and `import` may stand at the top level. `main()` or `main(args: list[str])` is **called by itself**: never write `main()`.
4. Comments: `~ to end of line` (may contain anything); a backtick pair `` `...` `` is a block/doc comment and **a backtick inside it ends it**, so never quote code in one.
5. `length(x)` is a function, there is no `x.length()`. `string(x)`, `int(x)`, `float(x)`: there is no `str(x)`. `from` is a keyword (not a name).
6. `let x = e` is S0001 in strict code. A bare `[]`, `{}` or `list` needs a type: `let xs: list[int] = []`.
7. Run with `ymm --quiet f.ymm` (no "Program finished" line on stderr). Warnings are loud (W0044 "never changed"): write `const` where it says so.

## Declarations

```ymm
#mode=strict
import Os                                    ~ library module: Os.Exists(...)
import * from Random                         ~ all names; or: import Hypot, Gcd from Math
let const LIMIT: int = 10                    ~ top-level let: type needed, `const` for constants

define class Color: inherits Enum: {         ~ enum: members are ints (or strs with = "x")
   #public:
      let RED
      let GREEN
      let BLUE = 10
   #protected:
   #private:                                 ~ all three tags are required, even if empty
}

define class Animal: {
   #public:
      define function __construct__(name: str) -> object: { let self.name: str = name }
      define function speak() -> str: { return "..." }
   #protected:
   #private:
}
define class Dog: inherits Animal: {
   #public:
      define function __construct__(name: str) -> object: { super().__construct__(name) }
      define function speak() -> str: { return "woof" }       ~ same result type as the parent (no covariance)
   #protected:
   #private:
}

define function area(s: Animal) -> int: {
   if s is Dog as d: { return length(d.name) }                  ~ narrowing: is T / is T as n; also `x is list[int]` (elements checked; an empty list fails)
   return 0
}
define function add(const a: int, b: int = 1) -> int: { return a + b }   ~ const param: read-only; default value
define function bump(@n: int) -> None: { n += 1 }                          ~ @ = by reference; call bump(@k)
define function find(d: dict[str, int], k: str) -> int | None: {
   if k is in d: { return d[k] }
   return None
}
define function first[T](const xs: list[T]) -> T: { return xs[0] }     ~ generic: first([4, 5]) or first[int]([4])
define function size_sum[T: has size() -> int](const xs: list[T]) -> int: {          ~ method constraint: any type with `size() -> int`
   let n: int = 0
   for const x in xs do: { n += x.size() }
   return n
}
define type Num = int | float                  ~ a name for a type (also with parameters: `define type Table[V] = dict[str, list[V]]`); `let a: Num`, `list[Num]`, `[T: Num]`; imported like a function
define function f[T: not int](const x: T) -> None: { }   ~ every type but int; `[T: Number and not float]`, `[T: not (int | float)]`; `import Number from Types` (Integral, Floating, Signed, Unsigned, FixedWidth, Scalar, Hashable, Ordered, Iterable[T], Collection[T])
define function total[T: int | float](const xs: list[T], const z: T) -> T: {
   let acc: T = z
   for const x in xs do: { acc = acc + x }
   return acc
}
define class Stack[T]: {
   #public:
      define function __construct__() -> object: { let self.items: list[T] = [] }
      define function push(const x: T) -> Stack[T]: { self.items.append(x) return self }
      define function pop() -> T: { return self.items.pop() }
   #protected:
   #private:
}
define function counter(start: int) -> function[() -> int]: {
   let n := start
   return define lambda function<<@n>>() -> int: { n += 1 return n }   ~ capture list: @n ref, @const n, $n deep copy, n copy, *
}

define function main() -> None: {
   let a := 5                                ~ := fixes the type from the value (int)
   let b: float = 2.5                        ~ int widens to float, never the reverse
   let const c := "hi"                       ~ const: any later write is S0026
   let xs: list[int] = [1, 2, 3]
   let d: dict[str, int] = {"a": 1}
   let e: set[int] = {1, 2}
   let t: tuple[int, str] = (1, "x")
   let lo, hi := 1, 2                        ~ unpack needs := (not `=`); with types: let x: int, y: int = 3, 4
   let const w, z := 1, 2                    ~ `const` after `let` covers every name (`let a, const b` makes only b const); also `let const a, b = pair`
   let u, v = xs[0:2]                        ~ as many names as elements (else ValueError); each name copies its element, as `let a = xs[0]` does (an object is shared)
   let p: int | None = None                  ~ union; test before use (S0024 otherwise)
   let st := Stack[int]()
   st.push(1).push(2)
   let f := counter(10)
   let sq := define lambda function(x: int) -> int: { return x * x }
   println(a, b, c, xs, d, e, t, lo, hi, p, st.pop(), f(), f(), sq(4), area(Dog("rex")), Color.BLUE, first(xs))
   println(total([1, 2, 3], 0), find(d, "a"), add(1), add(1, 2), Os.Exists("/tmp"))
   let k := 1
   bump(@k)
   println(k)
}
```

**Copy rules** (checked): `let b := a`, `let b: T = a`, a by-value parameter and a return copy the *container* (the elements stay shared; objects are always shared). `@a` shares the variable,
`$a` deep-copies, `[t]` puts `t` itself into the list (shared), `[$t]` a copy. `let copy := v` with `v` another variable makes a new container: append to `copy` and `v` is unchanged.
Fixed-width types `int8`..`uint64`, `float32`, `bigint`, `bytes` exist (`docs/fixed-width-proto.md`, `docs/bytes-type.md`).

## Control flow

```ymm
#mode=strict
define function main() -> None: {
   let xs: list[int] = [1, 2, 3, 4, 5]
   for const x in xs do: { print(x) }                         ~ for const i, x in enumerate(xs); for const k, v in dict; for const a, b, c in rows (rows of any size)
   for const i in 1..4 do: { print(i) }                       ~ 1..4 is half-open: 1 2 3; also range(a, b, step)
   for let j = 0 if j < 3 then j++ do: { print(j) }           ~ C-style loop; an int variable that grows past 64 bits is a TypeError (VM and native alike)
   let n := 0
   while n < 3 do: { n += 1 }
   do: { n += 1 } while n < 5
   if n === 5: { println("five") } elif n > 5: { println("big") } else: { println("small") }
   let word := "yes" if n > 0 else "no"                       ~ ternary
   let sq: list[int] = [x * x for x in xs if x % 2 === 1]     ~ also {k: v for ...}, {x for ...}
   switch n: {
      case 1 then do: { println("one") break }                ~ every case MUST end in break (or return) or it loops forever
      case 5 do: { println("five") break }                    ~ `then do` on all but the last case; last case before default: `do`
      default do: { println("other") break }
   }
   try: {
      let z: int = n // 0
      println(z)
   } catch DivisionByZeroError as e do: {                     ~ several: catch A, B as e do: ; then do: = another catch follows
      println("caught", e.message)
   } finally do: { println("fin") }
   try: { throw ValueError("bad") } catch ValueError as e do: { println(e.message) }
   assert n === 5, "n must be 5"
   println(word, sq, xs[1:3], xs[-1], xs[::2], f"n={n} pi={3.14159:.2f} {"ab":>5}")
}
```

Operators: `and or not`, integer bit ops are `&& || ^^ !! << >>` (`&`, `|`, `^` are *logical*: `6 & 3` is `3`, `6 ^ 3` is `false`), `**`, `//` (int division), `/` (always float), `%`, `x is int`, `x is in d` (key / member), `is not`.
Calls: keyword arguments `f(1, c = 9)`; `*xs` and `**d` spread. Errors: `Error`, `ValueError`, `TypeError`, `IndexError`, `KeyError`, `IOError`, `FileNotFoundError`, `EOFError`, `TimeoutError`, `ConstError`, `OverflowError`, `DivisionByZeroError`; user errors: `define class AppError: inherits Error: {...}`; `ymm explain` lists all.

## Parameters, lambdas and what is fast in a native strict program

```ymm
#mode=strict
import Regex
let const CHARS: list[str] = ["a", "b"]                     ~ a table that never changes: top level, `let const`
define class Log: {
   #public:
      define function __construct__() -> object: { let self.lines: list[str] = [] }
      define function add(const text: str) -> None: { self.lines.append(text) }
   #protected:
   #private:
}
define function total(@const xs: list[int]) -> int: {       ~ reads the list of the caller, no copy
   let sum_of: int = 0                                      ~ `: int` is a plain 64-bit number; `:=` must be able to hold a big integer
   for const x in xs do: { sum_of += x }
   return sum_of
}
define function grow(@xs: list[int]) -> None: { xs.append(9) }   ~ changes the list of the caller
define function note(log: Log) -> None: { log.add("seen") }      ~ an object is always shared; `const log: Log` would raise ConstError in add
define function apply(const f: function[(int) -> int], const n: int) -> int: { return f(n) }
define function main() -> None: {
   let xs: list[int] = [3, 1, 2]
   grow(@xs)
   let log := Log()
   note(log)
   let const k := 10
   let const add_k: function[(int) -> int] = define lambda function<<k>>(const n: int) -> int: { return n + k }   ~ captures stand between << >>
   println(total(@xs), log.lines, apply(add_k, 5), CHARS[1])
   xs.sort(%fn = define lambda function(const a: int, const b: int) -> bool: { return a > b })
   let words := 0
   for const line in "one two\nthree".lines() do: {         ~ cut in place: no list of lines is built
      for const part in Regex.find_all("[a-z]+", line) do: { words += length(part) }
   }
   println(xs, words)
}
```

* **A parameter without `@` and without `const` is the function's own copy** (lists, dicts, texts, bytes): a change is lost for the caller, without a warning. `@x: list[int]` changes the caller's value, `const x` and `@const x: list[int]` only read it. Write `f(@x)` at the call for both `@` forms; a `@const` parameter also takes a `let const` value (`f(@x)`) and, without the `@`, a literal, a sum, a slice or a call (`total(xs[1:5])`). A changing `@x` refuses a slice and an element of a tuple or a text (S0019): put the value in a variable first.
* **`const` on an object reaches everything in it.** Calling a method that changes a field of a `const` object (a logger, a sink, an element of a `const` list) is S0026 when the checker sees it, ConstError at run time otherwise. Give loggers, stores and buffers as plain parameters. A method that only fills a cache in a field counts as a change too.
* **Hot loops: write the type of an integer**, `let y: int = a + b`. `let y := a + b` must be able to become a big integer, so the native program keeps a slower form of it; the same holds for `let const y := a + b`. (For lists, objects and texts `:=` costs nothing.)
* **Loops over an index are checked once in front of the loop** when the compiler can bound every index: `for const i in 0..n do: {`, `for let i = a if i < n then i++ do: {` (no type in the header), `while i < n do: {` with one `i += 1`, and values that a condition bounds on both sides (`while c >= 0 and c < n`, `if x >= 0 and x < w and y >= 0 and y < h`). Write both sides of such a condition. An `append`, a call that changes something and a store into a `bytes` inside the loop keep the checks in it.
* Read a list element or a field once into a `let const` before you use it several times. `for const x in self.items` in a hot method: loop over an index, or pass the list as `@const`.
* A call into a library module written in C++ (Sqlite, Csv, ...) is looked up and checked every time: give it a whole row or text instead of one value per call (`stmt.bind([a, b, c])`, one `execute_script`).
* Direct in native code, no copy: `bytes` (`b[i]`, `b[i] = 7u8`, `append`, `extend`, slices, comparisons), `for const line in text.lines()`, `text[i]` and `text[i] === "a"`, `text += part`, `Regex.find_all` / `count` / `span` (each place in the program keeps its compiled pattern until another pattern comes there, a variable or a field is as good as a literal), `Hash.sha256(x)` for `str | bytes`.
* A `bytes` element is a `byte`, not an `int`: `b[0] === 82` is false, `int(b[0]) === 82` compares. New elements need a fixed literal or conversion (`7u8`, `uint8(n)`); an empty one is `bytes()`.
* `ymm --emit-cpp --strict-report f.ymm -o /dev/null` prints `strict-native: yes`, or `no:` with every refused function and its `file:line:column`. A refused program still builds, on the older and much slower backend: `ymm -t` says so in a `note:` line only.

### Tasks and locks

```ymm
#mode=strict
define class Store: {
   #public:
      define function __construct__() -> object: { let self.hits: int = 0 }
   #protected:
   #private:
}
let const STORE: Mutex[Store] = Mutex(Store())
define function hit() -> int: {
   let s := STORE.lock()                                     ~ held until `s` leaves its function: keep that function small, never lock in main
   s.hits += 1
   return s.hits
}
define function work(const n: int) -> int: {
   sleep(0.001)                                              ~ parks this task; Time.Sleep(ms) would block the whole worker thread
   return hit() * 0 + n
}
define function main() -> None: {
   let const tasks: list[Task[int]] = [spawn work(i) for i in 0..4]
   println([t.join() for t in tasks], hit())
   let ch: Channel[str] = Channel[str](8)
   let const feeder := spawn<<@ch>>: { ch.send("x") ch.close() }
   for const m in ch do: { println(m) }
   feeder.join()
}
```

* `sleep(seconds)` parks the task; **`Time.Sleep(milliseconds)` blocks the worker thread** and every task that waits for it.
* `t.join()` of a cancelled task that has a result raises `TaskFailedError`; a `-> None` task ends quietly. A `spawn f(x)` whose task is not kept in a variable is joined at once.
* A program runs on one worker when it uses `Http.Client`, a top-level `let` that changes, or a method stored as a function value; `YS_WORKERS_NOTE=1 ./prog` prints the reason.

### Reserved words that look like good names

`from`, `default`, `cached`, `delete`, `skip`, `omit`, `in`, `is`, `do`, `then`, `case`, `class`, `public`, `lambda`, `nor`, `nand`. Methods named `length`, `set`, `sum`, `all` or `pair` give W0003, which is an error under `--release`.

## Which methods change the receiver (the biggest trap)

| type | **mutates the receiver** (and returns it) | returns a new value, receiver untouched |
|---|---|---|
| `str` | `upper lower capitalize casefold swapcase title reverse sort trim trim_left trim_right strip lstrip rstrip center ljust rjust pad_left pad_right zfill replace replace_first replace_last remove remove_prefix remove_suffix insert append indent dedent wrap truncate repeat squeeze snake_case kebab_case camel_case slug escape unescape resize` | `split lines words chars find rfind count index contains startswith endswith starts_with ends_with partition before after between to_int to_float is_alpha is_digit is_alnum is_space is_upper is_lower` and **the twins** `uppered lowered trimmed stripped replaced reversed sorted ...` (past participle of each mutating name) |
| `list` | `append insert remove(value) pop pop(i) clear extend sort sort_by reverse shuffle rotate unique dedup fill swap resize retain remove_if remove_all repeat MinHeapPush MinHeapPop ...` | `sorted sorted(true) sorted_by reversed map filter select reject take drop flatten compact copy zip enumerate chunk partition windows first last min max sum average contains index join(sep) find fold` |
| `dict` | `clear update pop merge get_default get_or_insert merge_with` | `get(k) get(k, default) keys values items copy has_key map_values filter_keys sorted_keys invert` |
| `set` | `add remove discard pop clear add_all remove_all` | `union intersection difference symmetric_difference issubset to_list copy` |

`let s: str = "  x "; s.trim()` **changes `s`**. Copy first, `($s).trim()`, or use the twin `s.trimmed()`. A mutating str method on a `const` string is S0026 (use the twin).
No `str.join`: `["a", "b"].join(",")`. `list.sorted()` returns a list, `list.sort()` returns the list but you rarely want it. `dict.get(k)` is `V | None`; `d[k]` raises `KeyError`.

## Library signatures (module name, then `import Name`)

**global functions**: `println(*values, sep: str = " ")`, `print(...)`, `eprintln(...)`, `eprint(...)` (`println(1, 2, %sep = ", ")`; `sep` by name only; the `e` forms write to stderr; one write per line, what stdout holds comes out first), `length(x)`, `input()`, `input(prompt)` (`EOFError` at end of input), `int(x) float(x) bool(x) string(x) bigint(x)`, `range(a[, b[, step]])`, `min max sum abs round(x[, nd])`, `chr ord divmod clamp sorted(xs[, desc]) reversed enumerate(xs[, start]) zip any all typeof repr`.

**System**: `Exit(int?)`, `Args() -> list[str]` (script name first, `--` kept), `Argv() -> list[str]` (the words after the script, `--` dropped), `ProcessId() -> int`, `Platform() -> str`, `ReadKey() -> str` (EOFError at the end of input).
Streams: `System.stdout`, `System.stderr` are `OutStream`: `write(str)`, `write_line(str?)`, `flush()`; `System.stdin` is `InStream`: `read_line() -> str`, `read() -> str`, `lines() -> list[str]` (`read_line` raises `EOFError` at the end, like `input()`).

**Os** (paths are `str`): `Exists(path) -> bool` (also `Exists(dir, name)`), `IsFile IsDir -> bool`, `FileSize -> int`, `MTime -> float`, `Cwd() -> str`, `Cd(path)`, `ListNames(dir) -> list[str]` (names only, directory order), `Walk(dir) -> list[str]` (files below dir, sorted),
`Glob(pattern) -> list[str]` (`* ? **/`, sorted), `Make(dir, name)` (creates an empty file), `MkDir(path)`, `Remove(path, missing_ok = false)` (raises if missing; not for dirs), `RmDir(path, recursive?)`, `Rename(old, new)`, `Copy(from, to)`,
`Env(name) -> str | None`, `SetEnv(name, value)`. Commands: `Exec(cmd) -> str` (stdout only, no status), `Console(cmd) -> int` (output goes to the terminal, returns the exit code), `Run(cmd) -> tuple[str, str, int]` (stdout, stderr, status; through the shell).

**Process** (no shell, no kwargs): `Process.run(args: list[str], input = "", cwd = "", timeout = 0.0, env = []) -> tuple[str, str, int]`, `Process.which(name) -> str | None`.
A running child: `let c := Process.start(args, cwd = "", env = [])` -> `Process.Child`: `c.poll() -> int | None`, `c.is_running()`, `c.wait(timeout = 0.0) -> int`, `c.kill(signal = 15)`, `c.write(text)`, `c.close_stdin()`, `c.read(block = false) -> str`, `c.read_err(block = false)`, `c.read_line() -> str`, `c.has_output()`, `c.finish() -> tuple[str, str, int]`, `c.close(grace = 0.5)` (SIGTERM, up to `grace` s, then SIGKILL and reap a child that still runs; `0.0` = kill at once), `c.pid()`. Windows: untested until CI.

**FileStream** (`import FileStream`): `FileStream.open(path, *flags) -> file`; flags are ints OR-ed by listing them: `FileStream.Direction.READ | WRITE | READ_WRITE | APPEND | CREATE | TRUNCATE | EXCLUSIVE`, `FileStream.Mode.TEXT | BINARY | BUFFERED` (BUFFERED: `write` does not flush per call);
`safe_open(path) -> file | None`. File methods: `read() -> str`, `read_lines() -> list[str]`, `read_line() -> str | None`, `write(any)` (`write(x, true)` empties the file first), `write_bytes`, `read_bytes(n?)`, `seek(n[, whence])`, `tell()`, `rewind()`, `eof()`, `size()`, `flush()`, `close()`, `truncate(n?)`, `path()`, `remove()`.
Write a file: `FileStream.open(p, FileStream.Direction.WRITE, FileStream.Direction.CREATE, FileStream.Direction.TRUNCATE)`; read: `FileStream.open(p, FileStream.Direction.READ)`. Always `close()`.

**Regex** (PCRE2, subject is bytes; `(*UTF)` at the start reads UTF-8; double the backslash in a string: `"\\d+"`): `match(p, s) -> bool` (whole string), `search(p, s) -> list[str]` (match then groups), `find_all(p, s) -> list[str]`, `replace(p, s, text)` (`$1`, `$&`, `$<name>`),
`span(p, s, start = 0) -> list[int]` (`[start0, end0, start1, end1, ...]` byte offsets, `[]` when none), `spans(p, s)`, `find_iter(p, s) -> list[list[str]]`, `named(p, s) -> dict[str, str]`, `count`, `split(p, s, max = 0)`, `escape(text)`, `replace_with(p, s, f: function[(list[str]) -> str])`.

**Time** (`Sleep` takes **milliseconds**): `Now() -> float` (epoch seconds), `Clock() -> float` (monotonic, **milliseconds**), `Sleep(num)`, `Format(secs, "%Y-%m-%d %H:%M:%S") -> str`, `Parse(text, format) -> float` (UTC; `ValueError` on mismatch), `Local(secs) -> dict[str, int]`.
**Random**: `RandFloat() -> float`, `RandChoice(iter[T]) -> T` (a random int: `RandChoice(range(lo, hi))`), `Sample(xs, n)`, `Shuffle(xs) -> copy` (does not shuffle in place), `Seed(int)`.
**Math** (`Math.PI E TAU INF NAN`): `Sqrt Floor Ceil Trunc Sin Cos Tan Arctan Atan2 Log Log2 Log10 Exp Hypot Cbrt Sgn(num)`, `Abs`, `Isqrt(int)`, `Gcd Lcm Factorial Comb Perm Fib IsPrime Clamp(x, lo, hi)`, `Mean Median Variance StdDev Product(iter)`. `Floor` and `Ceil` return `int`, `Sqrt` a `float`.
**Strings** (`import replace_many, split_any, split_nonempty, longest_common_prefix, longest_common_suffix from Strings`): `replace_many(text, {old: new})` one pass, longest key first (swap works); `split_any(text, seps, skip_empty = false)`; `split_nonempty(text, sep)`; the longest common prefix / suffix of a `list[str]`.
**Hash**: `sha256 sha1 md5(text)` hex, `crc32 fast(text) -> int`, `sha256_file md5_file(path)`. **Encoding**: `base64_encode(text, url_safe?) base64_decode hex_encode hex_decode url_encode url_decode` (`ValueError` on bad input).
**Csv**: `parse(text, sep = ",") -> list[list[str]]`, `stringify(rows, sep?)`. **Json**: `parse(str) -> json`, `stringify(json, indent?)`. **Itertools**: `chain product zip_longest combinations(xs, k) permutations windows(xs, n) group_runs`. **Collections**: `counter(xs) -> dict[T, int]`, `most_common(d, n?) -> list[tuple[T, int]]`, `bisect_left bisect_right`; classes (docs/collections-2.md; `import Deque, DefaultDict from Collections` or `Collections.Deque[int]()`): `Deque[T](maxlen = 0)` (`push_back push_front pop_back pop_front peek_back peek_front extend rotate clear to_list`, `d[i]`, `length(d)`, `x is in d`), `DefaultDict[K, V](factory)`, `OrderedMap[K: int | float | str, V]` (sorted; `first_key last_key pop_first pop_last lower_bound range items`), `CappedList[T](capacity)`, `BitSet(n)` (`&& || ^^ !! << >>`), `FixedArray[T](n, fill)` (copies when bound).
**Time classes**: `import Date, DateTime, TimeDelta, datetime_now, datetime_at, datetime_parse from Time` (microseconds; a `DateTime` has a fixed UTC offset in minutes: `DateTime(y, m, d, h, mi, s, us, 180)`, `.local()`, `.to_utc()`, `.with_offset(m)`, `.iso_offset()`, `datetime_parse_iso("2026-12-21T13:05:09+03:00")`; comparison and `-` use the instant; named zones: `import Zone, Pick, datetime_zoned, zone_local from Time`, `Zone("Europe/Istanbul")`, `dt.in_zone(z)`, `dt.abbreviation()`, `datetime_zoned(z, y, mo, d, h, mi, s, us, pick)` (`pick`: `Pick.EARLIER` 0 / `LATER` / `TRANSITION` / `STRICT` for a time the clock skipped or ran twice), `z.info_at(us)`; `timedelta_parse("1h30m")` / `td.to_text()` (`ns us ms s m h`); `d2 - d1` is a `TimeDelta`, `dt + delta`, `iso()`, `format("%Y-%m-%d %H:%M:%S")`, `weekday()` Monday = 0). **Random.Generator(seed)**: `next_u32() next_float() below(n) randint(lo, hi) uniform(lo, hi) permutation(n) copy() normal(mean, sd) exponential(rate) bernoulli(p) poisson(lam) weighted_index(weights: list[float]) sample_indices(n, k)`, same sequence for a seed everywhere; `import shuffle, choice, sample from Random`: `shuffle(g, @xs)`, `choice(g, xs)`, `sample(g, xs, k)`.

```ymm
#mode=strict
import System
import Os
import FileStream
import Regex
import Process

define function main() -> None: {
   let dir := "agent_tmp_dir"
   if not Os.Exists(dir): { Os.MkDir(dir) }
   let const w := FileStream.open(dir + "/a.txt", FileStream.Direction.WRITE, FileStream.Direction.CREATE, FileStream.Direction.TRUNCATE)
   w.write("line1\nline2\n")
   w.close()
   let const r := FileStream.open(dir + "/a.txt", FileStream.Direction.READ)
   let const text: str = r.read()
   r.close()
   println(text.lines(), Os.Walk(dir), Os.Glob(dir + "/*.txt"))
   Os.Remove(dir + "/a.txt")
   Os.Remove(dir + "/a.txt", true)               ~ missing_ok
   Os.RmDir(dir)
   let out, err, code = Os.Run("echo out; echo err 1>&2; exit 3")
   println(out.trim(), err.trim(), code)
   let po, pe, pc = Process.run(["sh", "-c", "echo $0"], "", "", 0.0, [])
   println(po.trim(), pc, Regex.span("(\\d+)-(\\d+)", "tel 12-34"), Regex.named("(?<y>\\d{4})-(?<m>\\d\\d)", "2026-12-20"))
   System.stdout.write_line("to stdout")
   System.stderr.write_line("to stderr")
   System.Exit(0)
}
```

## Native container types (strict files only; `docs/native-types.md`)

```ymm
let const N: int = 4                                   ~ the size must be a literal or a `let const` (S0063)
define function total(@const xs: span[int]) -> int: {   ~ span: a view of a list OR a stack_array, parameters only, written with @
   let s: int = 0
   for const x in xs do: { s += x }
   return s
}
define function main() -> None: {
   let a: stack_array[int, N] = [1, 2, 3, 4]            ~ exactly N elements; `[0] * N` also; inline storage, copied on `let b = a`
   a[0] = 9                                             ~ a constant index outside 0..N-1 is S0065; others raise IndexError like a list
   println(a, length(a), total(@a), a.to_list())        ~ call a span parameter with `@x` (the list or array variable)
}
```

* `stack_array[T, N]`: T is int, float, bool, int8 .. uint64, float32, float64 (not str, objects, collections: S0064). Methods: `fill reverse sort swap to_list copy`. No `append`, `+`, `*`, slice (S0066). `stack_array[T, N](a_list)` copies a list (ValueError when the length is not N). A matrix is `stack_array[stack_array[float, 3], 3]` (inline, `m[i][j]`, rows copy with it; elements may also be stack_arrays). `typeof` says `"stack_array"` / `"span"` / `"bitset"` / `"ordered_map"`. Not an element of a list/set/dict/tuple (S0069). Not a `list[T]` (type mismatch): `a.to_list()` for the library functions (`sum`, `sorted`, ...). Local at most 64 KiB (S0067).
* `span[T]`: only a parameter type (S0071), written `@xs: span[T]` (elements writable) or `@const xs: span[T]`. It may not resize any list it did not create, directly or through the functions it calls (S0072). No slices (`@xs[a:b]` and `s.sub(a, b)` are S0071: the VM copies slices; see native-types.md "Span slices").
* `bitset[N]`: N bits inline, copied on assignment. `bitset[N]()` (zero), `bitset[N].from_uint64(x)`; `b[i]`, `b[i] = true`, `&& || ^^ !! << >> === !==` (same N only), `set reset flip flip_all count any all none copy to_uint64`; prints `0b...`. A constant index outside the set is S0065.
* `ordered_map[K, V]`: sorted by key (int, float, str keys; int, float, bool, str values), `ordered_map[K, V]()`, `m[k]`, `m[k] = v`, `k is in m`, `for k in m`, `for k, v in m`, `m === n`, `delete m[k]`, `get keys values items first_key last_key lower_bound upper_bound range pop_first pop_last remove clear copy`. Key rule S0068. A dict is faster when the order does not matter.
* Both copy on assignment, are not collection elements (S0069) and are not `list` / `dict` (S0017). In a dynamic file all four are a syntax error.

## Named arguments (`docs/named-arguments.md`)

`%name = value` names a parameter in **every** call: your functions, constructors, methods, lambdas, `spawn f(%n = 1)`, `super().__construct__(%x = 1)`, built-ins (`round(x, %digits = 1)`, `s.replace(%old = ",", %new = ";")`, `s.strip(%mutate = false)`), module functions (`Json.stringify(d, %indent = 2)`) and library functions (also the settings of an options dict: `Tui.Input("", "name", %password = true)` when the library declares them). They may follow positional arguments in any order and skip optional parameters. `f(a %b)` is still the modulo. The bare `f(a = 1)` still names a parameter of your own functions (warning W0051, `ymm fix` rewrites it) but is a pair for a built-in. The names of every built-in parameter are in `docs/named-arguments.md`.

## Limits and quirks

* At most **256 locals plus temporaries in one function** (RangeError E0033): a 300-element list literal inside a function fails; build long tables with `append` in a loop or split them over several functions.
* A strict program may not call itself `main()` at top level (E0008, with a hint; the dynamic mode gives the same error); `ymm strictify` blanks such a line, a hand-written file must leave it out. Global flags may come before a subcommand and are passed on to it: `ymm --quiet strictify f.ymm`. A name bound or assigned from a const object keeps the object const (rebinding the name is fine, `best.n = 1` is S0026).
* `#mode=strict` must come before any code (S0016); only comments may precede it; `ymm strictify --keep-lines` keeps line numbers when it adds the pragma.
* Imported files (`import "f.ymm"`, `import a, B from "f.ymm"`, called as `f.a()`) must be strict too (S0030). Imported functions are const and an import is scoped to its block (owner rules, not re-run for this sheet). After `import "f.ymm"` only `f.name` works (`f.Stack[int]`), the bare name is an error.
* `ymm file.ymm` prints `Program finished ...` to **stderr** unless `--quiet`; diagnostics have the form `error[S0017 type-mismatch]: msg` then `--> file:line:col`.
* A `switch` case without `break`/`return` repeats forever: that is the design (book 7.9: the switch evaluates itself again until `break` or `return`; W0010 `switch-without-exit` warns about a body that cannot leave); `then do` is only a parser marker.
* `k: int64`: `k % 5 === 0` is always false (`===` needs equal kinds, a plain literal is an `int`): compare with `int64(0)` or convert with `int(...)`.
* Run-time type errors for typed variables come in several message formats; only some name the variable.
* `str.join` does not exist. A generic container instance whose element is a `str` or `list` that the program changes in place after reading it back (`groups[k].append(x)`) runs on the VM; `ymm -t` refuses it and says why.
* Concurrency (`docs/concurrency.md`): `ymm -t` runs tasks on all hardware threads; `Thread.start` is a real OS thread there (a task in the VM); a `Task.fold` that is split needs `combine(init, init) === init` (else it runs as a plain loop, same result); a program of very many tiny tasks or one hot `Mutex` is faster with `YMM_WORKERS=1`.
* **No garbage collector in native programs** (`ymm -t`, D208): objects that hold each other (a child with a `parent` field and a parent with a `kids` list) are freed only when the program ends (the destructors of the survivors run then, newest first). The VM still collects them. Make the back reference weak: `let weak self.parent: Node | None = None` (the type must be one class and None; it reads None once the parent is gone, also in `$` copies of a tree, which get weak parents that are the copied parents). Mark a field that never closes a circle `let acyclic self.next: Node | None = None`. `ymm -t` warns W0050 `reference-cycle` for a class that can reach itself (an error with `--release`); the VM run never warns. `docs/weak-fields.md`.
* `let const` names are matched by name over the whole native program: a `let const r` of a list or str anywhere can refuse an unrelated `return r` (observed; `docs/collections-2.md`).

## Common errors and fixes

| code | meaning | fix |
|---|---|---|
| S0001 | `let x = 5` has no type | `let x := 5` or `let x: int = 5` |
| S0004 / S0005 | parameter without a type / function without `-> T` | write them; `-> None` for no result |
| S0007 / S0023 | bare `list` / `[]` | `let xs: list[int] = []` |
| S0017 | value does not fit (found str, expected int ...) | convert (`int(s)`), or widen the declared type: `int \| str` |
| S0024 | `T \| None` used as `T` (`m + 1`, `m.x`) | `if m is int: { ... }` or `if m !== None: { ... }` |
| S0023 | type of `let r := f()` cannot be inferred (a union) | write it: `let r: int \| None = f()` |
| S0020 | no such method/field (`xs.length()`, `s.size()`) | check the tables above; `length(xs)` |
| S0026 | write to a const (variable, parameter, mutating str method on a const, or a property write / mutating method through a variable that was bound or assigned from a const object) | drop `const`, or `($s).m()` / the twin method |
| S0027 | library function without a strict signature | use another function, or the library has no strict description yet |
| S0030 | import of a file that is not strict | add `#mode=strict` there |
| E0008 | syntax: a top-level statement, `main()` called at top level, `from` as a name, `let a, b = ...` with a typed or const name (use `:=`) | move it into `main`, rename, use `:=` |
| W0044 | variable/parameter never changed | `const` (`ymm fix f.ymm` applies it; it can cause a ConstError if the lint is wrong) |

## How to check, run, ship

```
ymm --quiet prog.ymm [args]         run on the VM (strict files are checked first; errors stop the run)
ymm -c prog.ymm                     compile only: runs the whole strict check, writes prog.ymc in the current folder (run it in a scratch folder)
ymm --release -c prog.ymm           every warning is an error (use before you hand code over)
ymm -t prog.ymm -o prog             native build through C++ (about 6 s for a small file); also --emit-cpp, --strict-report
ymm strictify prog.ymm              dynamic program -> strict (runs it with empty stdin to learn types; --check, --in-place, -o out; see docs/strictify.md)
ymm fix prog.ymm                    apply the suggestions of the diagnostics (--dry-run to look)
ymm explain S0017                   long text for an error code or lint; ymm explain lists them all
ymm tests: tests/strict/run.sh      strict checker/VM suite; scripts/checks_for_change.sh <base> picks the checks a change needs
```

Quiet error view of a long diagnostic dump: `ymm -c prog.ymm 2>&1 | grep -A3 '^error'`. Fix errors top to bottom (later ones are often consequences).

Before the test suites in a fresh worktree: run one `ymm -t` on a tiny file and wait for it. The first `-t` of a checkout compiles the whole core
library (minutes on a busy machine); tests that start meanwhile wait for its lock and fail on their own time limits. Do not touch `src/` or `include/`
while suites run, for the same reason.
