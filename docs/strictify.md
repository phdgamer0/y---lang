# strictify: from a dynamic program to `#mode=strict`

`ymm strictify file.ymm` reads a dynamic y-- program and writes the same program as a `#mode=strict` file: the pragma, `-> T` on every function, `name: T` on every parameter, and a type on every `let`. It keeps your comments, layout and names. It is itself a strict y-- program (`tools/strictify/strictify.ymm`, about 1700 lines), written the way the library tool `y-ffi-gen` is.

## Usage

```
ymm strictify prog.ymm                 print the strict program on standard output
ymm strictify prog.ymm -o strict.ymm   write it to a file
ymm strictify --in-place a.ymm b.ymm   replace the files (the old text stays as a.ymm.bak)
ymm strictify --check prog.ymm         convert in memory, write nothing, report only
```

Options:

| option | meaning |
|---|---|
| `-o OUT` | write to `OUT` (one input file) |
| `--in-place` | overwrite each input; the old text is kept as `FILE.bak` |
| `--check` | write nothing; the exit status says whether every file converts |
| `--no-run` | do not run the program; use the text and the checker only (no input of the program is needed, but fewer types are found) |
| `--no-verify` | skip the behaviour check. By default the original and the result both run with empty standard input and their output is compared; a difference is marked in the result and makes the exit status 1. A variable that got a float or a bigint at run time (`k **= -1`, `big *= 4`) is widened by this check |
| `--keep-lines` | pragma on line 1 (in place of a blank or comment line, else in front of the code) so no line number moves; the default puts the pragma on a line of its own |
| `--timeout N` | seconds the program may run while it is probed (default 30) |
| `--ymm PATH` | the `ymm` to run (default: the one that started `ymm strictify`) |
| `--quiet` | no summary on standard error (also accepted before the subcommand: `ymm --quiet strictify f.ymm`) |

Exit status: 0 when every file converted and passes `ymm -c`, 1 when a file still fails the checker (or the behaviour check found a difference), 2 for a usage error.

## How it learns the types

A function's types are not in the text of a dynamic program, so strictify asks the program. It writes a copy in which every parameter, every `return`, every `let`, every `.append(x)` / `.add(x)` and every `name = value` reports the type of the value it saw, and runs that copy on the VM from the program's own folder with empty standard input. The types it saw go into the source. The values seen are merged: `int` and `None` become `int | None`; `int` and `float` become `int | float`; two classes become their nearest common base class.

Then it runs the strict checker (`ymm -c`) on the result and repairs what is left: a parameter or return the run did not reach gets the candidate type (taken from the text, from the return expressions, then a short list of common types) that removes the error without adding one; a variable that holds `None` first gets `T | None`; a variable assigned a wider type than it was declared with is widened. What no candidate fixes stays red and is marked with a comment above the line:

```
~ strictify: review: S0033 not-callable: 'f' is a int, not a function
```

A type that is a guess (a function that never ran) is marked `~ strictify: review: guessed ...`.

### Rules for `let`

- `let x = 5` becomes `let x := 5` where the checker can read the type from the value, `let x: T = value` where it cannot (an empty `[]` or `{}`, `None`, a value that is a union) or where the value is another variable (so `let b = a` keeps its meaning: an explicit type copies exactly as the dynamic `=` did).
- `let a, b = f()` becomes `let a, b := f()`.
- A variable that is declared with one type and assigned another gets the union (`int | float`).
- An empty list or set gets its element type from the `.append` / `.add` calls the run saw.

## What it cannot do

- It only knows what the run showed. Run the program with the inputs that reach every function (a program that reads standard input sees an empty one), or accept the review marks.
- A library module (no `main`, only functions) is not run on its own, so its functions are typed from the text and the checker alone. Convert the program that imports it first and the module afterwards by hand, or give the module a small `main` that calls each function.
- Function-typed parameters and returns (`function[(int) -> int]`), `*args` / `**kwargs`, dictionaries that start empty and are filled by `d[k] = v`, and programs that need a class from a dynamic module the converted file cannot import are left to review marks.
- A parameter or a `let` local the checker proves is never changed (W0044) gets `const` (`let const x = ...`), so the result has no such warnings and builds under `--release` (kept only if the result still passes the checker, has no W0044 left and prints the same).
- It does not change what a program does: the strict checker may refuse a program that is dynamic on purpose (a deliberate `TypeError`, a name that changes type). Those stay dynamic.

## Where the tool is found

`ymm strictify` looks, in order, for `$YMM_STRICTIFY` (a `.ymm` script or a native build of it), a native `ymm-strictify` next to `ymm`, `<ymm dir>/../share/ymm/tools/strictify/strictify.ymm` (installed by `cmake --install`), `strictify.ymm` next to `ymm`, and the `tools/strictify/strictify.ymm` of the source tree the ymm was built from. It runs the script on the same `ymm`; nothing else has to be installed. You can also run it directly: `ymm tools/strictify/strictify.ymm -- prog.ymm`.

## Tests

`tests/strictify/run.sh <ymm>` converts the programs in `tests/strictify/cases/` and compares with `*.expected`; each result must also pass `ymm -c` and print what the original printed. `tests/strictify/corpus.py` runs the tool over the strict examples of the book (see `docs/longtail.md`, "strictify", for the numbers).

## Native build

`ymm -t tools/strictify/strictify.ymm -o ymm-strictify` builds it natively (about 70 s). Put the binary next to `ymm` (or set `YMM_STRICTIFY`) and `ymm strictify` uses it: 0.04 s instead of about a second per small file.
