# Standard streams, `Os.Run` and the non-mutating string twins (D172)

## `System.stdin`, `System.stdout`, `System.stderr`

`import System` gives three objects, built like a FileStream handle (methods on an object):

| object | type (strict) | methods |
|---|---|---|
| `System.stdout`, `System.stderr` | `OutStream` | `write(text)`, `write_line(text)` (the text is optional: `write_line()` ends a line), `flush()` |
| `System.stdin` | `InStream` | `read_line() -> str`, `read() -> str`, `lines() -> list[str]` |

* `write` takes any value in a dynamic file (it is shown like `print` shows it); strict signature: `write(str)`.
* `print`, `println` and `System.stdout.write` use the same C++ stream, so the order of the output is the order of the calls. A `stderr` write
  flushes what stdout holds first (the streams are tied), so a terminal or `2>&1` shows program order.
* Each call is one write: `write_line("a")` is one write of `a\n`, never two (the owner rule for `println`, kept for the streams).
* `stdin` shares the buffer of `input()`: `input()` and `System.stdin.read_line()` take lines in turn. `read_line()` raises `EOFError` at the end
  of the input exactly like `input()`; `lines()` returns what is left (an empty list at the end); `read()` returns the rest as one string (`""` at the end).
  In a program with tasks the reads wait without blocking the other tasks (as `input()` does).
* FileStream has no `sync`, so the streams have none either (`flush()` only).
* Strict: `let out: OutStream = System.stdout`, `InStream`. The checker knows the methods; the strict native backend holds the stream as the
  VM's own value (like `Serial` and file handles) and prints what the VM prints (`tests/strict/native/std_streams.ymm`); the old native backend runs it through the VM runtime.
* Not done: `System.stdout` as a writable FileStream with `seek`/`tell` (a stream has no position), `close()`, a redirect of `print` to another stream.

## `Os.Run(command) -> (out, err, code)`

`Os.Exec(command)` is unchanged (stdout as a string; stderr stays on the terminal). `Os.Run` runs the command through the shell and returns a tuple
`(out, err, code)`: what it wrote on stdout, what it wrote on stderr (captured through a temporary file, removed afterwards), and the exit status (128+N
when a signal ended it). Unpack it: `let out, err, code = Os.Run("make 2>&1 ...")`. Strict: `tuple[str, str, int]`.

## Non-mutating twins of the str methods

The str methods that change their receiver (`upper`, `trim`, `replace` ...) are kept as they are (they change the string and return it). Each has a twin
that works on a copy and returns a new string; the receiver stays as it is, also when it is `const`. The twin is named with the past participle.

| mutating | twin | | mutating | twin |
|---|---|---|---|---|
| `upper` | `uppered` | | `trim` | `trimmed` |
| `lower` | `lowered` | | `trim_left` | `trimmed_left` |
| `capitalize` | `capitalized` | | `trim_right` | `trimmed_right` |
| `casefold` | `casefolded` | | `strip`, `lstrip`, `rstrip` | `stripped`, `lstripped`, `rstripped` |
| `swapcase` | `swapcased` | | `center`, `ljust`, `rjust` | `centered`, `ljusted`, `rjusted` |
| `title` | `titled` | | `pad_left`, `pad_right` | `padded_left`, `padded_right` |
| `reverse` | `reversed` | | `zfill` | `zfilled` |
| `sort` | `sorted` (`sorted(true)` for descending) | | `replace`, `replace_first`, `replace_last` | `replaced`, `replaced_first`, `replaced_last` |
| `remove` | `removed` | | `remove_prefix`, `remove_suffix` | `removed_prefix`, `removed_suffix` |
| `insert` | `inserted` | | `append` | `appended` |
| `indent`, `dedent` | `indented`, `dedented` | | `wrap`, `truncate` | `wrapped`, `truncated` |
| `repeat` | `repeated` | | `squeeze` | `squeezed` |
| `snake_case`, `kebab_case`, `camel_case` | `snake_cased`, `kebab_cased`, `camel_cased` | | `slug` | `slugged` |
| `escape`, `unescape` | `escaped`, `unescaped` | | `resize` | `resized` |

The twin takes the arguments of the original without the "modify the original" flag. `reserve` has no twin (it only asks for capacity).

* Runtime (`src/methods.cpp`): `Resolve_methods` runs the original on a copy of the receiver. The table is `include/ylang/str_twins.hpp`.
* Strict: the checker rewrites `s.uppered()` to `($s).upper()` (a copy), so the VM and both native backends need nothing more. A user class may still have its own
  `sorted()` or `reversed()`: the rewrite is by the static type (`str`), not by the name.
* Strict: a mutating str method on a `const` string (`let const name = ".."; name.trim()`) is refused at compile time (`S0026 const-write`) with the hint to use the twin;
  `s.upper(false)` (the copy flag) is allowed. In a dynamic file it is a `ConstError` at run time as before.
* Lint `inplace-result` (W0022) now names the twin in its help text.

## Other things changed in D172

See `docs/longtail.md` "Fixes 14" and `report.md` "Fixes 14 (D172)".
