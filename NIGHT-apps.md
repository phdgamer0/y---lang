# Night of 2026-12-26: applications in y--

Programs in `apps/<name>/` (yenv projects: `ymm.json`, `src/main.ymm`, modules beside it, `cases` = the scripted runs). `apps/run.sh [app...]` builds each
natively, runs every case on the VM and natively and compares stdout, stderr and exit status. Smallest programs: `apps/findings/NN-*.ymm`.

## Applications

| program | what | lines, files | libraries | cases | native build | slowest case: VM | native, 1 worker | native, 4 workers |
|---|---|---|---|---|---|---|---|---|
| arena | game server and bots over WebSocket | 413, 6 | Crypto, Http, Json | 8 | refused | 0.70 s, 50 MB |  |  |
| belt | space shooter that writes its frames and sound | 500, 6 | Audio, Json, Raylib | 10 | old backend, 13.9 s | 7.16 s, 618 MB | 5.13 s, 1043 MB | 4.03 s, 1043 MB |
| bourse | exchange: order book, accounts, candles | 367, 3 |  | 7 | old backend, 18.6 s | 3.80 s, 65 MB | 4.83 s, 63 MB | 4.77 s, 63 MB |
| calc | calculator with units and variables | 223, 1 |  | 7 | old backend, 20.9 s | 0.01 s, 17 MB | 0.01 s, 13 MB | 0.01 s, 13 MB |
| cavern | text adventure | 333, 1 |  | 8 | strict, 7.7 s | 0.01 s, 19 MB | < 0.01 s, 10 MB | < 0.01 s, 10 MB |
| chess | chess engine with perft | 650, 3 |  | 4 | strict, 10.1 s | 5.74 s, 28 MB | 0.05 s, 15 MB | 0.05 s, 13 MB |
| glimmer | ray tracer, a task per row | 449, 4 | Raylib | 13 | strict, 14.4 s | 21.91 s, 51 MB | 0.25 s, 36 MB | 0.18 s, 37 MB |
| kvd | key-value server and client | 651, 5 | Crypto, Socket | 7 | refused | 1.06 s, 31 MB |  |  |
| ledger | double-entry accounting | 1243, 11 | Json | 42 | old backend, 12.4 s | 0.25 s, 44 MB | 0.21 s, 36 MB | 0.21 s, 36 MB |
| logmill | log analysis with tasks | 266, 5 | Json | 12 | old backend, 11.7 s | 0.42 s, 34 MB | 0.47 s, 26 MB | 0.47 s, 26 MB |
| mdsite | Markdown site generator | 618, 3 | Crypto, Json, QRgen | 10 | old backend, 7.4 s | 0.05 s, 35 MB | 0.03 s, 27 MB | 0.03 s, 27 MB |
| octo | 8 bit console (CHIP-8) and its assembler | 428, 3 | Crypto, Raylib | 25 | refused | 2.51 s, 50 MB |  |  |
| paddle | paddle game | 271, 3 | SDL | 7 | old backend, 9.2 s | 0.05 s, 56 MB | 0.06 s, 37 MB | 0.06 s, 37 MB |
| plotd | chart service | 466, 6 | Crypto, Http, Json, Raylib | 16 | refused | 1.01 s, 190 MB |  |  |
| qrtext | QR codes as text | 14, 2 | QRgen | 3 | strict, 2.1 s | < 0.01 s, 22 MB | < 0.01 s, 13 MB | < 0.01 s, 16 MB |
| reader | neural network that reads drawn digits | 147, 3 | OpenNN, Raylib, Tui | 9 | old backend, 10.5 s | 0.96 s, 67 MB | 0.92 s, 59 MB | 0.88 s, 59 MB |
| sheet | spreadsheet | 1102, 6 | Crypto, Json, Raylib, Tui | 9 | old backend, 19.2 s | 3.77 s, 141 MB | 3.74 s, 135 MB | 3.91 s, 135 MB |
| snake | snake | 179, 1 |  | 11 | refused | 0.09 s, 26 MB |  |  |
| studio | tunes to sound, spectrum | 347, 4 | Audio, Crypto, Raylib, Tui | 17 | old backend, 17.9 s | 3.68 s, 100 MB | 4.14 s, 80 MB | 3.99 s, 81 MB |
| sudoku | sudoku solver | 150, 1 |  | 9 | strict, 6.4 s | 2.30 s, 20 MB | 0.03 s, 15 MB | 0.04 s, 13 MB |
| sweeper | minesweeper | 175, 1 |  | 7 | strict, 5.5 s | 0.02 s, 22 MB | < 0.01 s, 15 MB | < 0.01 s, 15 MB |
| tarn | interpreter of a small language | 1381, 7 |  | 19 | old backend, 11.0 s | 9.03 s, 30 MB | 10.49 s, 25 MB | 10.64 s, 25 MB |
| tickets | ticket tracker with a web API | 499, 6 | Crypto, Http, Json, QRgen, Tui | 8 | refused | 0.13 s, 49 MB |  |  |
| topview | process monitor | 226, 5 | Ncurses | 10 | old backend, 8.4 s | 0.03 s, 23 MB | 0.01 s, 17 MB | 0.01 s, 17 MB |
| trainer | network training | 175, 3 | Json, OpenNN, Tui | 11 | old backend, 12.5 s | 0.79 s, 62 MB | 0.54 s, 50 MB | 0.52 s, 50 MB |
| twenty48 | 2048 | 172, 1 |  | 7 | refused | 1.06 s, 23 MB |  |  |
| vault | password store | 453, 6 | Crypto, Json, QRgen, Tui | 4 | old backend, 17.6 s | 0.24 s, 43 MB | 0.23 s, 35 MB | 0.22 s, 35 MB |
| wordle | word game and solver | 156, 1 |  | 9 | strict, 7.6 s | 7.74 s, 21 MB | 0.24 s, 13 MB | 0.23 s, 13 MB |
| ydb | SQL database | 1754, 7 | Json | 5 | old backend, 23.8 s | 0.25 s, 34 MB | 0.24 s, 26 MB | 0.24 s, 26 MB |

Every case gives the same stdout, stderr and exit status on the VM and natively, with 1 and with 4 workers (464 comparisons, no difference). "old backend": the strict native backend refuses the program (reasons in finding 47) and `ymm -t` falls back. "refused": neither backend builds it, the cases ran on the VM only. Build times are for one program with the runtime already compiled; the machine was shared, so times under a second are rough.

## Findings

Severity: A wrong result or silent VM/native difference, B refusal / crash / wrong message that stops an ordinary program, C hurts, D cosmetic.

### 01 A: a const object changed through a reference parameter (open)
`01-const-through-ref-param.ymm`. `let b := a` with `a` a `let const` object, then `change(@b)`: the checker says nothing; the VM raises `ConstError` E0027 (rc 1), the native program changes the object and prints `6` (rc 0).

### 02 C: a class test narrows only with `as` (open, message)
`02-comprehension-narrowing.ymm`. `if s is Circle: { s.r }`, `s is Circle and s.r > 1`, a comprehension filter and `if not (s is Circle): { return }` do not narrow; the S0020 text does not mention `as`. Also: `if f() is T as n` and `x is T as n and cond` are not allowed, so an extra variable with a written-out type is needed each time.

### 03 B: a function that returns a tuple holding a list or an object is refused natively (open)
`03-tuple-with-list-result.ymm` (`-> tuple[list[int], int]`, `-> tuple[Block, int]`): "vector or list-tuple result" / "function result type" (strict_emit_program.cpp:289, 297, 320). Met in twenty48 and mdsite: "the value and where I stopped" is the usual result of a parser step. Workaround: a small result class.

### 04 B: a field as a `@` argument (fixed, fa0c8836)
`step(@self.player)`, `fill(@g.items)`: refused natively for objects, lists, dicts and sets.

### 05 B: `Collections.Deque[UserClass]` (open)
`05-deque-of-objects.ymm`: "built-in function repr of this type at 117:59": the position is inside the library's own source, which the message does not say (strict_emit_calls.cpp, `repr`).

### 06 B: `enumerate` / `zip` over a const list of strings (fixed, a0ea9bc2)

### 07 C: `groups.get(k, [])` cannot infer `[]` (open)
`07-dict-get-empty-default.ymm`: S0023, although the value type of the dict is known. The same for `return xs if c else []` in some places.

### 08 C: a loop unpacks pairs but not triples (open, missing feature)
`08-loop-over-triples.ymm`: `for const a, b, c in list_of_triples` is "Mismatch between loop variables and collections", an E0023 ValueError at compile time.

### 09 C: a dict literal as a `json` argument (open)
`09-dict-literal-as-json-argument.ymm`: `Json.stringify({"table": "t", "rows": rows})` with `rows: json` is S0023 "different types (str and json)"; `let doc: json = {...}` of the same literal is accepted.

### 10 B: methods of a class that is only reached through an imported class (fixed)
`10-class-of-a-field-not-imported.ymm`: `box.token.show()` was S0020 "class 'Token' has no method 'show'" unless the file also imported `Token` by name. Every program with more than two modules meets this.

### 11 B: built-in Json and the json library raise different errors (open, needs a ruling)
`11-json-errors-differ-by-library.ymm`: `ValueError` from the built-in module, `ParseError` (not a `ValueError`) from the installed library. "Installed library wins" then changes which `catch` works. Recommendation: `ParseError` should inherit `ValueError`, or the library should raise `ValueError`.

### 12 A: a const object whose subclass method writes (fixed as a refusal, dbfddc2e)
`12-const-object-overriding-method-writes.ymm`: the VM raises `ConstError`, the native program changed the object. The strict backend now leaves such programs to the old one. Remaining hole: the override is defined in the importing file and the call is in a module. Recommendation: make it S0026.

### 13 C: a lambda inside a method cannot use private members of its own object (open, design)
`13-lambda-in-a-method-private.ymm`: `AccessError` on the VM, S0021 in strict files. `xs.filter(... self.limit ...)` is ordinary code; the workaround is a public member or a local copy.

### 14 A: `let const x := ...; return x` (open, needs a ruling)
`14-const-local-returned.ymm`: the VM drops the const when the call is an argument, keeps it through a variable; native raises `ConstError` in both. The checker is silent. W0044 recommends `let const` for exactly such locals, and the error then appears far away: about eight times in ydb and kvd. Recommendation: returning a const local does not make the object const, or the checker reports it.

### 15 A: an error leaves a scope with a failed task (fixed, tests/concurrency/scope_error_uncaught.ymm)
`15-error-leaves-scope-with-failed-task.ymm`: the VM prints only the scope's error and loses the task's; native raises `AggregateError` of both, as docs/concurrency.md says. Cause: `handleLangError` in src/vm.cpp, the branch without a handler, throws without merging the scope's failures. The `line` of such an error is 0.

### 16 A: a const string stored in a list changes (fixed as a refusal)
`16-const-string-in-a-list.ymm`: `let const s := "abc"; xs.append(s); xs[0].upper()`: the VM raises `ConstError`, the native program changed the const variable itself. The strict backend now refuses a program that both stores a const string in a collection and changes strings through an index.

### 17 B: an error no `catch` took was reported at the `try`, in the wrong file (VM, fixed)
An error of an imported function that passes a `try` with other catches was shown as `main.ymm:33:1 in main()`: the line of the module, the file and frame of the `try`, and no calls. The VM now keeps the trace taken when the handler was entered. Test `tests/error_passes_catch.ymm`; `custom_errors.expected` changes (`in fetch()` instead of `in main()`).

### 18 C: a program the strict backend refuses is built by the old one without a word (open)
`ymm -t` falls back silently; chess then ran as slowly as the VM (perft: VM 13.0 s, native 14.8 s). When both refuse, the message gives the old backend's position and two reasons; the strict backend's own position is only in `--emit-cpp --strict-report`. Recommendation: a one-line note with that reason and position.

### 19 B: refusals removed so that ordinary programs build natively
* a global initialised by a function call, when any class of the program reads a later global; `__helper` methods taken for hooks (d098ef8c)
* a method parameter default that reads a global constant (d098ef8c)
* `(x + 1, y)` appended, added or passed as an argument (55934205); a printed set of tuples did not compile (same commit)
* `cells[y][x].n++`, `a[i * w + j]++`, `f(i).x = v` (9f5c3620). With it an A: in `h.cs[7].v = f()` the native program ran `f()` before the index error, the VM does not
* on `list[Class]`: `filter select reject any all none find find_index first last contains remove extend sorted sorted_by sort_by each is_empty`, `map` to strings; `filter` on lists of numbers and strings; `for i, x in enumerate(objects_or_rows)` (c8db203e)
* a closure that captures by value a string which is also stored in a list (`tests/strict/native/capture_shared_string.ymm`)
* a union argument for a library parameter when each member fits, `Tui.VBox([Tui.Text(a), Tui.Text(b)])` (acac8ed5)

### 20 B: a socket closed under the task that serves it (VM, fixed, 005ed732)
The natural accept loop, `let const conn := listener.accept(); handlers.append(spawn serve(conn, store))`, closed the connection at the end of the iteration. Test `tests/strict/libs/ok_task_resource.ymm`.

### 21 B: checking time grew exponentially with recursive descent parsers (fixed, fa8af824)
A 500 line parser took 1.1 s to check, now 0.04 s. Test `tests/strict/ok_method_paths.ymm`.

### 22 C: `json` cannot be indexed in strict files (open, missing feature)
S0032. Every program that reads Json needs its own accessor module (`apps/tickets/src/fields.ymm`). Recommendation: `value["key"]` and `value[i]` give `json`, with a run-time error when the shape differs.

### 23 C: an `int` that overflows raises `TypeError` "Cannot change type of locked variable" (open)
Same on the VM and natively. A developer looks for `OverflowError`.

### 24 B: native refusals that are still open
`Atomic`, `Mutex`, `Channel` and library objects as class fields, library properties (`addr.port`): kvd and tickets run on the VM only. A loop over a const container of lists (ydb). A static field without a type (calc). `const`, which W0044 recommends, causes most refusals.

### 25 C: small things that hurt
* `switch`: no case with several values; a case without `break` repeats for ever
* no type alias: `int | float | str | bool | None | Obj` is written 60 times in tarn
* `if xs[i + j] is T as n` is a syntax error: `as` wants a plain name, field or element
* `skip` and `from` are keywords, so they are not usable as names; the message says only "Expected variable name"
* S0027 "no strict signatures yet" is also shown when the library is not installed or `YENV_HOME` is not set
* `let const x := f()` with a union result is S0023 although a const never takes another value: the type could stay the union. In `sheet`, `ydb` and `tarn` every call of an evaluator needs `let const v: float | str | bool | Fault | None = ...`
* `let const a, b = f()` and `let a, b := f()` are syntax errors ("Typed, const or locked names cannot be unpacked from one value"), so an unpacked pair is never const and the lint cannot ask for it. `if f() is not None as r` is refused
* a refusal of the native backend gives line and column, not the file: "at 62:42" in a program of seven modules
* a misspelt member of a library or module has no suggestion (`Random.Float`, `Tui.bold`); operator methods that do not exist (`__add__`, `__getitem__`, `__length__`) are accepted without a word
* a callback of a library is not checked: a WebSocket handler with `data: str` compiles and fails at the closing event with "expected string(), got None()"; the library's documentation has to say `str | bytes | None`
* `Http`'s `any` cannot be written in a strict file ("Unknown type 'any'") although signatures and error texts use the word
* a statement followed by `if` on the same line is read as a conditional expression: `xs.sort() if xs[0] < 0: { ... }` is E0008 "needs 'else'". One-line bodies are the style of the cheat sheet, so this is met often; the message could say "start `if` on a new line"
* fixed-width numbers (`apps/octo`): `uint8(128) >> bit` wants the shift count as `uint8` too, `value // uint8(100)` is an `int64`, so the usual byte arithmetic goes through `int(...)` and back
* `int("ff", 16)` does not exist: no way to read hexadecimal or binary text; `1..=n` is "Expected expression" without a word about `1...n`; `" or ".join(xs)` is "a str has no method 'join'" without the y-- form `xs.join(" or ")`
* `spawn obj.method(x)` is refused: a function that calls the method is needed each time
* a range has no `to_list()`; no `sort` with a comparison function; no unwrap for `T | None`; no abstract methods (`throw NotImplementedError` by hand)
* `Json.stringify` of a nested literal with mixed kinds needs a variable declared `json` first
* W0003 "hides the built-in" for a method or parameter named like a global function (`swap`, `input`, `all`): a method cannot hide it
* the VM names the wrong file for an error in a module's constructor (`c1.ymm:7:77` was in `mod_c1.ymm`)
* `FileStream.Direction` is an "unknown type" as a parameter type
* a native program keeps library temporaries alive until the end of the statement, the VM drops them at once: visible only through a destructor
* `SDL.Hint.set` fails when the environment variable is set; `SDL.Event()` is S0027 in strict files; the ncurses library has no signature file, so a strict program cannot use it
* `yenv init` writes a program without `#mode=strict`, and a `ymm.json` without a newline at the end

### 26 C: a dict literal with values of different kinds for a library's `dict` parameter (open)
`Audio.WavWriter(path, {"channels": 2, "metadata": [...]})` is S0023; `Http.Response.json({...})` accepts the same shape because its parameter is `json`. Same cause as 09: the expected type is not passed down to the literal. Workaround: a variable with a written-out type (`apps/belt/src/sound.ymm`).

### 27 B: a lint suggested a change that stops the program (fixed)
`27-lint-suggests-const-that-crashes.ymm`. The list of built-in methods that only read (`keys`, `count`, `find`, ...) was also used for objects of imported classes, whose `keys` may write: W0044 said `const pilot`, and with that the program stopped with `ConstError`. Second lint: W0025 "imported but never used" for a class that only a parameter, field or result type names; without the import the program does not compile. Test `tests/strict/ok_lint_imported_class.ymm`.

### 28 B: a syntax error in an imported strict module was not reported (fixed)
`28-syntax-error-in-a-module.ymm`. The importer only said "unknown type 'Report' ... not a class". It now also says `the strict module "x.ymm" has a syntax error (line 7: ...)`. Test `tests/strict/bad_module_syntax.ymm`.

### 29 B: `x is Module.Class as n` was a syntax error (fixed)
OpenNN returns the base class `Optimizer`, whose signature has none of the setters, so the narrowing is needed for every training program. Test `tests/strict/libs/vm_as_class.ymm`.

### 30 A: tasks, channels and locks inside a list given to a task arrived empty (VM, fixed)
`30-handles-in-a-list-argument.ymm`. `spawn wait_all(crew)` with `crew: list[Task[None]]`: `TypeError: join() needs the object it belongs to`, or a `DeadlockError` when a channel is in the list. The native build is right. The arguments of a task were loaded as constants, and loading a constant list copies what it holds. Test `tests/concurrency/handles_in_containers.ymm`.

### 31 A: the VM's garbage collector emptied a module that a library holds (fixed)
`apps/tickets load 4 50`: after some hundred requests every JSON answer failed with `ImportError: Http: the Json module has no function stringify`. The Http library looks the Json module up once and keeps it in a C++ variable; the collector sees no reference from the program and clears it. Any server on the VM that runs long enough meets this. Test `tests/strict/libs/ok_module_held.ymm`.

### 32 A: a list given to a constructor became const in the native program (fixed)
`32-constructor-const-param.ymm`, met in cavern: `define function __construct__(const rooms: dict[str, Room])` with `let self.rooms: dict[str, Room] = rooms`. A later `self.rooms[k].things.pop(0)` works on the VM and raised `ConstError` natively. The VM marks the elements where a const value is passed, not in the constructor. Test `tests/strict/native/ctor_const_param.ymm`.

### 33 B: `yenv run dev` and `yenv run release` fail for a project with modules (fixed in yenv: the build copies the modules)
In `apps/paddle`: `ModuleNotFoundError: Module file not found: court.ymm`. The build writes `build/main.yb`, and the program looks for its modules next to that file, not in `src/`. `yenv run`, `run native` and `build native` work. Fix: `yenv build dev|release` copies the modules, or `ymm -c` records the source folder. (Yenv/src/cli.cpp:1454, 1497.)

### 34 C: `for const k, v in d` makes only `k` const
Each name needs its own word: `for const k, const v in d`. The cheat sheet's example (line 115) reads as if one `const` covered both. The effect is seen late: `v` is refused by the native backend as a copy that can be changed. In a comprehension `for const k in xs` is a syntax error, although the loop statement takes it.

### 35 C: C-style out-parameters do not narrow
`while SDL.poll_event(@e) do: { if e !== None: { e.type } }` is S0035 in strict files; `if e !== None as const ev` works. `ylib.json` types the out-parameters `any`, so nothing is checked. `SDL.Event()` has no constructor in the signature file; `apps/paddle/src/stage.ymm` is therefore a dynamic module.

### 36 A: an exact power becomes a float (open, needs a ruling)
`36-bigint-power-becomes-float.ymm`. The checker types `bigint ** int` as `float | bigint`; a variable written with that type holds `4.052555153018976e+18` instead of `4052555153018976267` for `3 ** 39`, because a result below 2^63 is an `int` at run time, no member of the union, and is widened to float. Nothing is reported. Also `x is bigint` is false for a declared `bigint` with a small value. Recommendation: an `int` that meets a union with `bigint` stays exact; `bigint ** <non-negative literal>` is `bigint`.

### 37 A: `x !== None` crashes for a class that defines `__identical__` (open, needs a ruling)
`37-none-test-calls-the-hook.ymm`. The hook is called with `None`: `TypeError: Type mismatch for 'o': expected Date, got None()`. The checker accepts the test, and the cheat sheet recommends it (S0024). `Time.Date`, `DateTime` and `TimeDelta` are affected. Recommendation: a comparison with `None` never calls a hook whose parameter cannot hold `None`. Workaround: `is not None`.

### 38 B: arguments after a `*spread` were refused (fixed, 77a90812)
`38-arguments-after-a-spread.ymm`: `Table(first, *middle, last)` for a variadic parameter was S0019 "takes 0 arguments, got more"; the VM ran it. Cause: src/strict_calls.cpp, `bindArgs`, skipped all parameters after a spread. What follows a spread must now fit every parameter it can land in; a second spread is checked too (it was not checked at all before). Test: tests/strict/{ok,bad}_spread_then_args. A spread into a variadic function is still refused natively, with a reason.

### 39 B: `yenv export` says "Self-contained: runs on any Linux x86_64 machine" when it is not (fixed: `ymm -t --static` refuses a program that loads modules from their source files)
`apps/paddle`: `SDL` is imported in a dynamic module (`stage.ymm`). The exported file stops with `Unknown module 'SDL'`, also on the machine that built it, and it looks for `court.ymm` at the path it was built from. `apps/qrtext` (strict, QRgen imported in a module) exports correctly.

### 40 B: `bigint` in a method signature is refused natively (open)
`src/transpiler/strict_emit_analysis.cpp:1387`. An exact `Decimal` class (`apps/ledger`) cannot be built on the strict backend.

### 41 A: a library's objects were refused when two modules import the library (VM, fixed, 924b7962)
`41-library-classes-per-import.ymm` + `lib41.ymm`. Each `import Raylib` ran the library's entry point again: new classes, and the C++ side knows only the newest ones. A `Raylib.Color` made in one module stopped with `TypeError: color: expected a Color`, a sentence that cannot be understood from the program; the native build bound the library once and was right. Every application of more than one module that shares library objects meets this (found with `apps/plotd`). Now src/interpreter.cpp sets a library up once in the process and binds the same namespace everywhere. Test: tests/strict/libs/ok_shared_classes.

### 42 B: an optional argument of a library method cannot be skipped (half fixed, 676f95dd)
`42-skipping-an-optional-argument.ymm`: `client.get(path, {}, headers)` was S0023 "the key and value types of `{}` cannot be inferred"; the parameter is a bare `dict`, so `{}` is now accepted (and `[]` for a bare `list`). Still open: `%headers = {...}` is S0019 "has no parameter names", and on the VM it is an extra positional argument ("takes 1 to 3 argument(s), got 4"). The library kit knows the parameter names. Recommendation: put them in the signatures and bind them in the kit's `Args`.

### 43 A: an object taken out of a `const` container stays const wherever it is stored (open, needs a ruling)
`43-const-container-freezes-objects.ymm`, met in `apps/sheet`: `define function put(const cells: dict[int, Cell])` with `self.cells[k] = cells[k]`. A write to `self.cells[k].value` much later is `ConstError`, at a line that has nothing to do with the parameter, and the checker says nothing. The same for a `const` object parameter that is stored (`define function add(const o: Order): { self.orders.push_back(o) }`) and for `let const x := queue.pop_front(); other.push_back(x)`: four times in the 400 lines of `apps/bourse`. Same family as 01, 27 and 32: `const` marks the objects, not the view. Recommendation: the checker refuses to store an element of a const container in a place that is not const (S0026, "copy it with `$`"), or a const parameter is a read-only view that does not mark its objects.

### 44 C: `===` between a float and an int is always false, silently
`44-float-never-identical-to-int.ymm`. `n === Math.Floor(n)` is the usual test for a whole number; `Floor` returns an `int`, so it is never true. The cheat sheet says so, the checker knows both types and says nothing. The first version of `apps/sheet` had the bug in three places. Recommendation: a warning "always false: float and int" with the conversion as the suggestion.

### 45 C: a function that changes only its copy of a list was not warned about (W0048) (fixed, 8be31634)
`45-dropped-list-change.ymm`. The lint judged only parameters that are never read, and `xs[i] = xs[i] * 2` reads. An in-place `fft(re, im)`, `sort_rows(xs)` or `scale(xs)` ported from any other language does nothing. Met in `apps/studio`. The lint now also judges functions that read a list of numbers only to change it again and have no other effect. Test `tests/lint_dropped_reads.ymm`.

### 46 B: `if x is None: { skip }` did not narrow (fixed, 167c96a7)
`46-skip-does-not-narrow.ymm`. `return`, `break`, `continue` and `throw` in the block narrow `x` behind it, `skip` did not, although it ends the round. The usual guard at the head of a loop was S0024 "may be None".

### 47 B: what keeps programs with libraries off the native backend
Most of the programs that combine libraries do not build on the strict backend (table above). Each has one or two constructs that are refused, and the rest of the program is lost with it: `ymm -t` then uses the old backend, which is no faster than the VM, or refuses. Removed this night: a const container given to a library, Json or Csv; a top-level variable initialised by a module function; `pop`, `has_key` and `is_empty` of a dict that holds objects; a library object in a field; an int constant of the file in an index or size; comprehensions of json values and library objects; append to a local list of library objects.
Still refused, with the program that needs it:

| construct | program |
|---|---|
| `Mutex[UserClass]`, `Channel[tuple[...]]` as a field | arena, plotd, logmill |
| `x is Library.Class`, `===` between library objects | reader |
| `for i, c in enumerate(<list of library objects or json>)` | belt, kvd |
| `list[LibraryClass \| OtherClass \| str]` | trainer |
| a const list of flat strings, or a slice of one, for a parameter that may change it | vault, sheet |
| `sorted_by` on a list of objects | topview |
| `list[tuple[Object, Object]]` | ydb |
| `is` against a class related to a union member | tarn |
| a lambda that captures `self` and outlives the method | tickets |
| a field `list[uint8]` or `stack_array[uint8, N]` | octo |
| `list[tuple[int, UserClass]]` as a method result (`items` of an `OrderedMap`) | bourse |
| `bigint` in a method signature | ledger |
| a spread into a variadic function | finding 38 |

Recommendation: in this order, `Mutex`/`Channel` of user objects, `enumerate` over VM-held lists, `is` for library classes.

### 48 A: the VM's garbage collector emptied what a closure had captured (fixed, 5cb0de9c)
`48-gc-empties-captures.ymm`, met in `apps/bourse`: after some 3000 orders a listener stopped with `ReferenceError: the reference is dead`. The collector never looked at the captured values of a closure (`FunctionObject::captured`, src/vm_ops.cpp `markObject`). A closure that outlives its scope is the only holder of what it captured, by value or by reference, so the first collection emptied lists and dicts, removed the fields of objects and killed references: wrong results without an error when the captured value is a list. Every program with callbacks, undo closures or handlers that runs long enough (50,000 allocations) meets it. Native code was right. Test `tests/gc_closure_captures.ymm`.

### 49 A: writes to const objects that the native program let through (fixed, 45043c17)
`49-const-compound-store.ymm`. `o.v -= 1`, `o.v++`, `o.s += "x"` on a const object raise `ConstError` on the VM; the native program checked only `=`. The const mark was also lost natively when an element of a const container was stored in a dict, written in a dict literal, or chosen by `a if c else b` and `a or b`. Test `tests/strict/native/const_mark_stores.ymm`; 37 ways to store an object were compared.

### 50 A: "util.ymm" of two folders (fixed as a refusal, 6e400c37)
`50-same-file-name-in-two-folders/`: `main.ymm` and `sub/x.ymm` both import "util.ymm" and mean the file next to them. The VM does that; the checker gave the second one the first file's names, and the native program called the wrong function without a word. The checker is right now, the strict backend leaves such programs to the old one, which handles them. Test `tests/transpile/same_named_modules.ymm`.

### 51 B: a module that uses an imported generic could not be imported (fixed, 6e400c37)
A module without generics of its own, with a field `orders: Deque[Order]` (Collections) or `Stack[int]` (another module), compiled alone and failed when imported: "class 'Deque[Order]' has no method 'push_back'", or "'Box' takes 1 type argument(s): write Box[T]" when the module is in another folder. Two modules that both use `Stack[int]` were refused natively. Both work now, and the importer can use `holder.stack.count()`. Test `tests/strict/native/module_generic_instances.ymm`.

### 52 B: `Math.Abs` was a call of the VM's library (fixed, 334c2553)
Each call looked the function up by name under a lock. `apps/glimmer`, 320 x 192 with 2 samples: 5.0 s with 1 worker, 7.4 s with 2, 10.8 s with 4. After the fix, with twice the samples: 2.0 s, 1.2 s and 0.7 s.

### 53 A: the garbage collector emptied functions that only a library holds (fixed, 11309d6d)
`apps/plotd load 4 600`: "[Http] the handler of POST /charts failed" for every request after the first collection. A route handler is a closure that only the C++ code of the Http library holds; no root of the VM shows it, so the collector took it for garbage and emptied it. The same for WebSocket handlers (`arena`), and it is the general form of 31. The collector now compares the number of references an unmarked object has with the number it finds in other unmarked objects: more than that means somebody outside holds it, and it stays with everything it reaches (`VM::gcMarkHeld`, src/vm_ops.cpp). This replaces the special case of 31, needs no change in the libraries, and costs time only in proportion to the garbage (5.1 s instead of 4.7 s for a program that makes 3 million objects in circles). Test `tests/strict/libs/ok_listener_held.ymm`.

## Assessment

29 programs, 13,900 lines, all in strict mode; the largest has 1750 lines (`ydb`), so nothing here says how a program of 10,000 lines feels. Every library was used at least once.

### What the language carried well

* Ordinary application code. Classes, closures, generics, f-strings, comprehensions, `switch`, `try` and modules were enough for a SQL database, an interpreter, a spreadsheet with undo, a chess engine and a ledger; the design never had to be bent for lack of a feature.
* The checker. Most mistakes were found before the first run, with a message that names the fix. `vault` and `reader` ran correctly almost at once.
* Tasks and channels. Servers, a crew of workers, a task per row of a picture: short code, no data race, equal output with 1 and 4 workers. `glimmer` gives bit-identical floats on the VM and natively.
* The libraries together. `tickets` (Http, Json, QRgen, Crypto, Tui), `studio` (Audio, Raylib, Regex, Tui) and `arena` (WebSocket, Json) needed no glue. `yenv init`, `install`, `run`, `build native` worked for all projects.
* The strict native backend, when it accepts the program: 30 to 115 times faster than the VM on the programs that compute (chess, glimmer, sudoku, wordle), two thirds of the memory, and no difference in output left in these programs. The known open ones are findings 01, 14 and 15.

### What hurt, in this order

1. **Native speed is all or nothing.** One refused construct in one function sends the whole program to the old backend, which was as slow as the VM or slower (`tarn` 9.0 s on the VM, 10.5 s native; `bourse` 3.8 and 4.8 s), and nothing says so unless `--strict-report` is given. A developer sees "native" and measures no gain. The most useful change would be to refuse per function and keep the rest on the strict backend; the cheapest is a note with the reason and the file.
2. **`const` is a property of the object, not of the name.** The lint recommends `let const`, the program then stores or returns the object, and a write far away stops at run time (01, 14, 27, 32, 43). I met it in most programs over 300 lines, and it is the only part of the language I never learned to predict. The checker knows enough to report it.
3. **The VM's garbage collector had three holes** (31, 48, 53) that only show in programs that run long: a server lost a module, a closure lost its captures, a library lost its handlers. All three programs with a web server stopped answering after a few hundred requests. They are fixed. No test ran the collector often; with a build that collects every 200 allocations the VM tests and the applications found the third one in minutes. Recommendation: an environment variable for it (`YMM_GC_EVERY=n`) and one nightly run of `tests/run.sh` with it.
4. **Unions have to be written out.** No type alias, no inference of a union result, `as` needed at each narrowing, no triples in loops. `tarn` repeats one union 60 times.
5. **Small syntax traps**: a `switch` case without `break` repeats, `if` after a statement on one line is a conditional expression, list parameters are copies, `===` between a float and an int is false.

### What a developer would miss most

A type alias; `json` that can be indexed; interfaces or abstract methods; a profiler; the backend's name in the normal output of `ymm -t`; a formatter; error messages of native refusals with a file name; a debugger was not needed, the traces are good.

## Checks

On the last source state (11309d6d): `tests/run.sh` 403 passed, `tests/concurrency` 60 passed, `tests/strict/libs` 21 programs (checker, VM, native). The same VM tests and the concurrency tests with a collection every 200 allocations (a private build): 403 and 60 passed. `apps/run.sh`: no difference; seven programs are refused natively and were only run on the VM.
Before the last three source commits (5cb0de9c or older): `tests/strict/native` all programs, `tests/transpile` 222 pass and 3 skipped by nature, `clang++ -fsyntax-only` on the changed files. After them only the native programs that use dicts of lists, `has_key` or `is_empty` were built again.
Not checked: MSVC and macOS builds, ThreadSanitizer, the old book examples, sound on a real device, a real terminal or window.
