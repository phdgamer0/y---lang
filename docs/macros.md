# Lexer macros and native closures (branch `vm/macros`, from `cd3adaf`, 2026-12-14)

Four new macros beside `<<replace>>`, all handled in `src/lexer.cpp` (so every backend gets them: the VM, `.ymc`, `.yb`, the strict checker, both native
backends, `ymm -t`, `ymm fix`), a `-D` flag, and closures (capture lists) in both native backends.

## Macros

State kept by the lexer: `macros` (the `<<replace>>` table, shared with every nested `tokenize` call), `importedFiles` (files pasted so far, reset by the
one-argument `tokenize`, which the driver calls once per program), `lexSourcePath` (the file being lexed, set by the driver and by `<<import>>`), `lexDefines`
(`-D` flags). All three globals are in `include/ylang/lexer.hpp`.

### `<<import>> "file"`

The file is read, its `#mode` line is blanked (`scanPragma`), it is tokenised with the same macro table, and its tokens (without `END`) are appended.
Path: relative to the importing file (`lexSourcePath`; the REPL has none, so the current directory). A file is pasted once per program, keyed by its canonical
path; the main file is in the set from the start, so a cycle back to it is harmless. Missing or unreadable (or a directory): lexer error `E0008`, positioned on the
directive, so compilation stops with "could not compile". Because the macro table is shared, a `<<replace>>` in the pasted file is visible after it.
Inside a module loaded by the `import "x.ymm"` statement, `<<import>>` is relative to the module (`vm.cpp` sets `lexSourcePath` around its `tokenize`).

Limit: tokens of the pasted file keep the line and column they have inside that file, so a parser error or a lint about pasted code quotes the wrong line of the
importing file (a lexer error in the pasted file gets a note "this is line N of the imported file"). Fixing it means a (file, line) pair in every token; not done.

### `<<if>> / <<elif>> / <<else>> / <<endif>>`

Token level, as C `#if`. The lexer evaluates the condition (the rest of the directive's line), and drops the text of every branch not taken **before it is lexed**, so
dropped text may be anything (unterminated strings, unbalanced braces). Finding the end of a dropped branch is a plain text scan for `<<if>>`, `<<ifdef>>`,
`<<ifndef>>` (depth + 1), `<<endif>>`, `<<endifdef>>` (depth - 1) and, at depth 0, `<<elif>>` / `<<else>>`; it does not know strings or comments (limit: a directive
spelled inside a string of a dropped branch is counted). After a taken branch the lexer keeps lexing; at its `<<elif>>` / `<<else>>` it drops up to the matching end.

The condition is tokenised with the current macro table (so macro names and `-D` names expand to their literal text) and evaluated by a small recursive-descent
evaluator (`CondEval`): literals int / float / bool / str, `===  !==  <  <=  >  >=`, `and or not`, `+ - * / // %`, unary `+ -`, parentheses; `+` joins two strings.
Ints are 64-bit (wrapping, no BigInt), `===` between different types is false, ordering different types is an error, division by zero is an error. Anything else
(a name that is not a macro, a call, `==`, `!=`, a string with an escape the lexer rejects) is a `SyntaxError` positioned at the offending token. A missing `<<endif>>`
(also at end of file), a stray `<<elif>> / <<else>> / <<endif>>`, and `<<endif>>` closing an `<<ifdef>>` (or the reverse) are errors.
`<<elif>>` after `<<ifdef>>` is an error (use `<<else>>`).

### `<<ifdef>> NAME ... <<endifdef>>`, `<<ifndef>>`

True when `NAME` is a key of the macro table at that point: a `<<replace>>` name of this file or of a pasted one defined before it, or a `-D` name.
`<<else>>` is allowed. `<<ifndef>>` was trivial and is in. Both close with `<<endifdef>>`.

### `-D`

`ymm -D NAME`, `-D NAME=value`, `-DNAME=value` (before the file name); `ymm.json` next to the program: `"defines": {"NAME": value, ...}` (scanned like
`max_call_depth`, not a JSON parser: values are strings, numbers, `true`, `false`; `-D` wins). A define becomes a macro `NAME` -> value text (no value: `1`; a value that
is not a number, `true` or `false` is wrapped in quotes as a string). So `NAME` in code also expands, as with C `-D`. It does not expand inside f-string
expressions or type text (the parser's sub-lexers get an empty table).

### `b"..."` bytes literal (owner ruling, added last)

Lexer: `b` directly followed by `"` or `'` starts a literal (a new `BYTES` token holding the raw bytes); `b` anywhere else is an ordinary identifier. Escapes: `\xNN`
(any byte), `\n \t \r \a \b \f \v \0 \\ \" \'`. Errors (with position): unknown escape, `\x` without two hex digits, a raw byte above 127 (write `\xNN`), a literal not
closed on its line. `b""` is empty. Parser: `BytesExpr` (`ExprType::BYTES_LIT`, a node of its own, not a flagged `StringExpr`, so no pass can mistake it for a `str`).
Compiler: one `Value::Bytes` constant (the VM already copies a container constant on every load, `freshConstant`, so mutating the result never changes the literal).
`.ymc`: the constant type tag `BYTES` (the `ValueType` byte), then a `uint32` length and the bytes. `.yb`: `BYTES x<hex>` (`BYTES x` is empty). **No version bump**: the
format version numbers (1 and 2) describe the header and flags; an old file has no `BYTES` record so it loads exactly as before, and an old `ymm` that meets a new file
stops with its existing unknown-constant error instead of misreading it. Strict checker: type `bytes`. Strict native: the VM's `bytes(str)` evaluated on the string
literal, held boxed (`K::RG`, reads only, as every bytes there). Old native: refused with the existing `bytes` reason. Tests: `tests/bytes_literal` (escapes, empty, `b` as a
name, a fresh object per evaluation; run as source, `.ymc`, `.yb`), `tests/bytes_literal_bad` (compile errors), `tests/strict/native/bytes_literal`.

### `<<engrave>> "file" as "name"`

Lexed to the tokens of `let const name: bytes = b"<file bytes>"`: a real `BYTES` constant (an earlier version of this branch built it at run time with `bytes("...")`;
the literal ruling replaced that). A missing file, a name that is not an identifier or is a keyword, and a missing `as "name"` are errors. An empty file gives
`bytes([])`. 1 MB of random data: compile and run 8 ms (measured with the first lowering; the constant path copies the same bytes once), `.ymc` 1,049,282 bytes.
The old native backend refuses `bytes` by design, so `<<engrave>>` is refused there with that reason.

## Closures in the native backends

Owner ruling 6 of 2026-12-03 (capture lists) already worked in the VM, `.ymc`, `.yb`, the checker and the book. Both native backends used to refuse a capture
list. Now:

### Strict native (`src/transpiler/strict_emit.cpp`, `lambdaExpr`)

A `define lambda function<<...>>(...)` becomes a C++ lambda with init-captures held in the `ys::Fn` (a `std::function`):

| form | C++ |
|---|---|
| `x`, `$x` (int, float, bool, str) | captured by value when the closure is made; each call starts with a local copy (the VM resets a number at every call) |
| `x`, `$x` (list of int / float / bool) | the list is copied once into a `std::shared_ptr`; every call, and every copy of the closure value, works on that one list (the VM shares it too) |
| `@x` | a C++ reference to the variable; allowed only when the lambda is the value of a `let f = ...` of the enclosing function and `f` is only ever called (no other mention of the name), because a closure that outlives the variable would dangle where the VM raises `ReferenceError` |
| `*`, `@*`, `$*` | the names the body uses that are variables here and that the body does not declare itself, then as above |
| `<<>>` | nothing captured |

Refused with a reason (`strict-native: no: ...`): a captured variable of another type (a `list[str]`, a nested list, a dict, an object, a function, a big int, a boxed or
aliased variable); a captured list that the closure assigns as a whole (`c = ...`: the VM resets it per call, the shared list would not be); an `@` capture in a closure
that may outlive the variable; a capture list on a `define function` (nested or top-level). Tests: `tests/strict/native/closure_capture.ymm`, `closure_escape.ymm`,
`tests/strict/refused/closure_capture.ymm`, `closure_ref_escape.ymm`.

Known soft spot: the emitter's whole-function analyses (`mutatedNames`, never-assigned, bounds) do not look into lambda bodies (`kids()` stops at `LAMBDA`). An `@`
capture that the closure writes is a write the enclosing function's analysis does not see. The tests print the variable after the writes and agree with the VM; a stronger
guarantee would need the analyses to count `@` captured names as written.

### Old native (`src/transpiler/expressions.cpp`, `statements.cpp`, `analysis.cpp`)

The old backend is Env based, so this is direct: at creation each captured value is evaluated (`@x`: `__y_make_ref`, `$x`: `__y_deep`, `x`: `__y_shallow`) into a
`std::vector<Value> __cap` held by the C++ lambda; each call binds them as locals of the call's Env (`__y_bind_refparam` for `@`, plain `set` otherwise, so a captured
list is shared between calls and a number starts again). The analysis marks every `@x` capture as an escaping name (so `x` lives in the Env and can be referenced) and
counts the others as reads. A nested `define function inner<<w>>` takes the same path as a lambda. Dead references give the VM's `ReferenceError` text (tested).
Refused: `<<*>>`, `<<@*>>`, `<<$*>>` (the backend has no free-name analysis of a body; list the names, or use strict mode), a capture list on a top-level function.
Test: `tests/transpile/closure_capture.ymm`.

## Tests added

VM (`tests/`, also run as `.ymc` and `.yb` by `tests/run.sh`): `macro_import`, `macro_import_missing`, `macro_if`, `macro_if_bad_cond`, `macro_if_unclosed`,
`macro_ifdef`, `macro_engrave`, `macro_engrave_missing` (data and helper files in `tests/macros_data/`, which `run.sh` copies next to each test), plus a driver block in
`tests/run.sh` for `-D` and `ymm.json`. Strict native: `macro_import`, `macro_if`, `macro_engrave`, `closure_capture`, `closure_escape`. Old native: `macro_import`,
`macro_if`, `macro_ifdef`, `closure_capture`. `scripts/transpile_check.py` now also treats a file pasted by `<<import>>` as a module (not a program).

## Numbers

Checks (`scripts/checks_for_change.sh cd3adaf`, final binary): `tests/run.sh` 299 passed, 0 failed (source, `.ymc`, `.yb`); `tests/transpile/run.sh` 194 + 11 programs pass; `tests/strict/run.sh` 200 passed; `tests/strict/native/run.sh` all pass; `strict_examples_check.py --all` 3870 rows, 0 failures; `strict_native_all.py` 0 differences (listed skips only: stdin, nondeterministic, timeout); fuzz 5 x 60 programs, 0 differences; corpus 3739 pass, 0 differences, 89 vm_skip, 31 module, 22 by_nature, 3 unsupported (the old backend refuses `bytes` by design: `bytes_file`, and the new book examples `macro_engrave`, `bytes_literal`). Two runs had passing-time artefacts, both explained: an edit of `include/` during a run changes what `ymm -t` compiles against, and a first run showed 4 `fuzzu_11_*` link errors (`deepCopy` undefined) that the unmodified `cd3adaf` build showed too and that were gone after the next rebuild.

Perf (`perf stat -e instructions:u`, base = `cd3adaf` build, before the bytes literal; the lexer change adds one `<<` test per token start): fib_untyped 3,991,889,807 / 3,991,922,591 (+0.001%), loop_sum_untyped 3,525,717,272 / 3,525,748,841 (+0.001%), n_queens 3,681,819,587 / 3,680,057,173 (-0.05%), a 6.7 MB source of 60,000 functions (lexer, parser, compiler) 308,879,024,238 / 308,993,962,916 (+0.04%).

Engrave, 1 MB: 8 ms to compile and run (first lowering).

## Not done / owner questions

- Nested `define function name<<...>>` in strict native (a hoisted plain function has no place for the captured values; it would need the call sites rewritten to a closure value).
- Wildcard captures in the old native backend.
- Line numbers of pasted code (see `<<import>>`).
- `<<if>>` conditions cannot test `-D` names that are strings with an escape, only plain text; `-D` values are not typed beyond number / bool / string.
- Question: should a `-D NAME` define also be visible as a macro in code (it is, as in C)? Kept because the condition evaluator needs the value.
