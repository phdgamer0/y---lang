# Standard library 2

New and extended library modules (D176). Every function has a strict signature, so strict files check it, and the VM, the strict native backend
and the old native backend (`ymm -t`) all run the same code. A function that needs a callback (`Regex.replace_with`) runs it in a nested VM, as `Task.each` does.

## Regex: the PCRE2 engine

The module now runs on PCRE2 (with its JIT compiler where the platform has one) instead of `std::regex`. Patterns are compiled once per thread and cached
(512 patterns), so `Regex.match(p, s)` in a loop no longer compiles `p` each time. `match`, `search`, `find_all`, `replace` keep their meaning.

New functions (`subject` is a `str`, or a `file` as before):

| function | result |
|---|---|
| `Regex.span(pattern, subject, start = 0)` | `list[int]`: `[start0, end0, start1, end1, ...]` of the first match at or after `start` (byte offsets; a group that did not take part gives `-1, -1`); `[]` when nothing matches |
| `Regex.spans(pattern, subject)` | `list[list[int]]`: the spans of every match |
| `Regex.find_iter(pattern, subject)` | `list[list[str]]`: for every match, the match followed by its groups |
| `Regex.named(pattern, subject)` | `dict[str, str]`: the named groups `(?<name>...)` of the first match, in pattern order (`{}` when nothing matches) |
| `Regex.count(pattern, subject)` | number of matches |
| `Regex.split(pattern, subject, max_splits = 0)` | the pieces between matches; captured groups stay in the result (as in Python); an empty match at either end splits nothing |
| `Regex.replace_with(pattern, subject, f)` | every match replaced by `f(groups)`, `groups` = `list[str]` (the match, then its groups); `f` returns a `str` |
| `Regex.escape(text)` | `text` with every special character escaped |

```
let const m := Regex.span("(\\d+)-(\\d+)", "tel 12-34")      ~ [4, 9, 4, 6, 7, 9]
let const d := Regex.named("(?<y>\\d{4})-(?<m>\\d\\d)", "2026-12-20")   ~ {"y" : "2026", "m" : "12"}
let const s := Regex.replace_with("\\d+", "a1b22", double_it)           ~ a11b2222
```

`Regex.replace(pattern, subject, text)`: in `text`, `$1`..`$99` are groups, `$&` the match, `` $` `` and `$'` the text before and after, `$<name>` a named group,
`$$` a dollar sign. A `$` that starts none of these stays as written (as before). That includes `$0` (there is no group 0: write `$&` for the whole match) and `$5` when the pattern has fewer than five groups: both stay as the two characters `$0`, `$5`. (Checked in Fixes 15: intended, not a bug; the old ECMAScript engine replaced `$5` by nothing and `$0` by the match.)

### Differences from the old (ECMAScript) flavour

Subjects are still bytes: `.` matches one byte, `\w` is ASCII. Start a pattern with `(*UTF)` to read the subject as UTF-8 (then `.` is one character, and offsets are still bytes).

* New: inline flags `(?i) (?s) (?m) (?x)`, lookbehind `(?<=...)`, named groups `(?<n>...)`, atomic groups, possessive quantifiers, `\A \z \b \B \h \R`, unicode classes under `(*UCP)`.
* A back-reference to a group that did not take part fails to match (ECMAScript matched the empty text).
* An unknown letter escape (`\y`) is a pattern error (ECMAScript took it as `y`).
* `\s` also matches vertical tab, `.` also matches `\r` (it never matches `\n`).
* Error texts come from PCRE2: `Regex error: missing closing parenthesis at position 2 of '(a'`. Nothing-to-repeat (`*`) keeps its old text.
* `^` and `$` match only at the ends of the text unless the pattern starts with `(?m)`.

### Speed

`scripts/bench/regex_bench.ymm` (y--, VM) against `scripts/bench/regex_std.cpp` (the old `std::regex`), 1.5 MB log, patterns found in the whole text (milliseconds):

| pattern | std::regex | PCRE2 via ymm |
|---|---:|---:|
| literal `ERROR` | 52 | 0.4 |
| `\d+` (220000 matches) | 117 | 82 |
| email `[a-z0-9]+@[a-z]+\.com` | 138 | 10 |
| date-time `\d{4}-\d\d-\d\d \d\d:\d\d:\d\d` | 59 | 7 |
| alternation `GET\|POST\|PUT\|DELETE` | 150 | 7 |
| groups `(\w+)@(\w+)\.com` | 189 | 10 |
| `replace` of `\d+ms` over the whole text | 93 | 5 |
| 20000 `match` calls with one pattern | 73 (compiled each call) | 27 (VM loop included) |

The `\d+` row is dominated by building 220000 result strings.

## Os, System, Time, Random, Math additions

* `Os.Exists(path)`: a file or a directory (`Os.Exists(dir, name)` as before).
* `Os.Remove(path, missing_ok = false)`: with `true` a missing file is fine.
* `Os.Walk(dir)`: every file below `dir` (not the directories), as paths that start with `dir`, sorted.
* `Os.Glob(pattern)`: `*` (not across `/`), `?`, `**/` (any folders, also none); sorted; paths start as the pattern does.
* `Os.MTime(path)`: modification time in seconds since the epoch, like `Time.Now()`.
* `System.Argv()`: the words after the script, without the script name and without a `--` right after it. `System.Args()` is unchanged.
* `Time.Parse(text, format)`: seconds since the epoch (UTC), format as `Time.Format` (`%Y %m %d %H %M %S ...`); `ValueError` when the text does not match.
* `Random.Seed(n)`: a reproducible sequence in the current task.
* `Math.Isqrt(n)`: the exact integer square root.
* A process with its exit status: `Os.Run(command)` (shell, D172) and `Process.run` below (no shell). `str.join` is not added: use `list.join(sep)` (`words.join(", ")`).

## Process

`Process.run(args, input = "", cwd = "", timeout = 0.0, env = [])` -> `(out, err, status)`. Runs `args[0]` (searched on `PATH`) with `args[1..]` as arguments, **no shell**,
so nothing is quoted or expanded. `input` is written to its stdin; `cwd` is the folder it runs in; `env` is a list of `"NAME=value"` added to the environment;
`timeout > 0` kills it after that many seconds and raises `TimeoutError`. `status` is the exit code (`-n` when signal `n` ended it). A program that cannot start raises
`FileNotFoundError` (not found) or `IOError`. `Process.which(name)` -> the path or `None`.
Handles for a running child (`Process.start`, `Process.Child`; POSIX, and Windows untested until CI since D188) were added in D179: see `docs/collections-2.md`. `child.close(grace = 0.5)` sends SIGTERM to a child that still runs, waits up to `grace` seconds, then SIGKILLs and reaps it (D192; `close(0.0)` kills at once). `Process.run` still returns when the child has ended.

## Hash, Encoding, Csv

* `Hash.sha256(text)`, `Hash.sha1(text)`, `Hash.md5(text)` -> lower-case hex; `Hash.sha256_file(path)`, `Hash.md5_file(path)`; `Hash.crc32(text)` -> int; `Hash.fast(text)` -> int (FNV-1a, 63 bits, not cryptographic, stable between runs).
* `Encoding.base64_encode(text, url_safe = false)`, `base64_decode(text)`, `hex_encode`, `hex_decode`, `url_encode`, `url_decode`; a bad input is a `ValueError`.
* `Csv.parse(text, separator = ",")` -> `list[list[str]]` (quotes, doubled quotes, newlines in quotes, CRLF); `Csv.stringify(rows, separator = ",")` -> text with a `\n` after every row.

## Itertools and Collections (functions over lists)

* `Itertools.chain(lists)`, `product(a, b)` -> list of pairs, `zip_longest(a, b, fill)` (a, b and fill of one type in strict files), `combinations(items, k)`, `permutations(items, k = all)`, `windows(items, n)`, `group_runs(items)` (equal neighbours together). Results are lists (not lazy); more than 5 million results is a `RuntimeError`.
* `Collections.counter(items)` -> `dict[T, int]` in first-seen order; `most_common(counts, n = all)` -> list of `(item, count)`; `bisect_left(sorted, x)`, `bisect_right(sorted, x)`.
* Heaps are list methods already (`MinHeapPush`, `MaxHeapPop`, ...); `chunk` is a list method.
* D179 (`docs/collections-2.md`) added `Deque`, `DefaultDict`, `OrderedMap`, `CappedList`, `BitSet`, `FixedArray`, `Date`/`DateTime`/`TimeDelta`, `Random.Generator`, `Process.Child` and `FileStream.Mode.BUFFERED`, written in y-- (embedded modules) so both backends run the same text. Not done: OrderedDict (dicts are ordered), `stack_array[T, N]` / `span[T]` as types.
