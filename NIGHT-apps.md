# Night of 2026-12-26: applications in y--

Programs in `apps/<name>/` (yenv projects: `ymm.json`, `src/main.ymm`, modules beside it, `cases` = the scripted runs). `apps/run.sh [app...]` builds each
natively, runs every case on the VM and natively and compares stdout, stderr and exit status. Smallest programs: `apps/findings/NN-*.ymm`.

## Applications

(table at the end of the night)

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

### 15 A: an error leaves a scope with a failed task (open)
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
* S0027 "no strict signatures yet" is also shown when the library is not installed
