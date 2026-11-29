# Strict mode, stage S1: log

Branch `strict/s1`, base `b94721d`. Design: `docs/strict-mode-design.md`. This stage adds the `#mode=strict` pragma and
the syntactic checks. It changes no run-time behaviour and no generated C++.

## Owner decisions that override the design document

1. Strict mode only forces types. An accepted strict file runs exactly as it does without the pragma (tests/strict/run.sh runs every `ok_` program again with the pragma line blanked and compares).
2. A declaration is `let x := value` or has a written type (`let a: int = 3`). `let x = value` is refused. `let const` follows the same rule.
3. `==` is not restricted (R13 dropped), `&`/`|` untouched, no `any`, no generics.
4. Every function, method and lambda needs a type on each parameter and a written return type.

## What is implemented

| piece | where |
|---|---|
| pragma scan, `PragmaInfo scanPragma(code)` (finds `#mode=...` in the head, returns the text with that line blanked, so line and column numbers stay) | `src/lexer.cpp`, `include/ylang/lexer.hpp` |
| `#mode` seen by the lexer anywhere else: error `misplaced-mode-pragma` (so also in the REPL, inside a class, after code) | `src/lexer.cpp` |
| `StrictChecker`: `strictCheck(program)` returns all errors of the file, sorted | `src/strict_check.cpp`, `include/ylang/strict_check.hpp` |
| positions the checker needs (parameter name, `-> T` written, function name, the `=` of a `let`) | `include/ylang/ast.hpp`, `src/parser.cpp` |
| one call site for `ymm file`, `-c`, `-c -h`, `--emit-cpp`, `-t` (they share the front half of `main`), also `ymm fix` | `src/yrun.cpp` |
| strict module imported: same checker, first error thrown, others counted in a note | `src/vm.cpp` (OP_IMPORT) |
| `ymm explain S0001`...; `ymm explain` lists them | `src/explain.cpp`, `src/explain_text.cpp` |
| compiled files | `src/serialization.cpp`, `src/assembler.cpp` |
| tests | `tests/strict/` (47 checks), wired into `tests/run.sh` as one counted item (217 -> 218) |
| corpus report | `scripts/to_strict.py` (about 60 lines) |

### Pragma rules (design 5.5)

`#mode=strict` / `#mode=dynamic` (spaces around `=` allowed, a `~` comment may follow on the line). Before it only: a shebang
line, blank lines, `~` comments, backtick comments. Errors:

| code | kind | message |
|---|---|---|
| S0014 | unknown-mode | `unknown mode 'fast'` (also `malformed '#mode' line` when there is no `=`) |
| S0015 | duplicate-mode-pragma | `the mode is already set by the '#mode' on line N` |
| S0016 | misplaced-mode-pragma | `'#mode' must come before any code` |

`~#mode=strict` is a comment. `#public:` `#private:` `#protected:` are untouched (test `bad_pragma_in_class` shows they still parse).
Each file has its own mode: a module is scanned when it is imported.

### The checks

All are syntactic. A diagnostic is `error[S00nn kind]` with source excerpt, `= help:` and, for declarations, a `= suggestion:` that `ymm fix` applies.

| code | kind | fires on | message (short) |
|---|---|---|---|
| S0001 | untyped-declaration | a local `let x = v`, `let const x = v`, `let x` with no type and no value, `let a, b = 1, 2` (each name) | `variable 'x' has no type`; fix: `=` to `:=` |
| S0002 | untyped-field | `let self.x = v` in a class body or method; class-level `let x = v` | `field 'self.x' has no type`; fix as above |
| S0003 | untyped-global | top-level `let x = v` | `global 'x' has no type`; fix as above |
| S0004 | untyped-parameter | a parameter (also `*rest`, `**opts`, lambda parameters) with no `: T` | `parameter 'a' of 'f' has no type` |
| S0005 | missing-return-type | function, method, lambda with no `-> T` | `'f' has no return type` |
| S0006 | notype-written | `NoType` written as a type anywhere (parameter, result, `let`, element type) | `... is written as NoType, which means any value` |
| S0007 | bare-collection-type | `list`, `set`, `dict`, `tuple`, `vector` with no `[...]`, nested ones too (`list[list]`) | `... is a bare 'list'` |
| S0008 | field-outside-constructor | `let self.x` inside a method other than `__construct__` (or in a lambda) | `'let self.x' adds a field outside the class body and the constructor` |
| S0009 | undeclared-field-assignment | `self.f = v` in class C, or `p.f = v` where `p` was declared in the same function as `let p := C(...)` / `let p: C`, when C, its parents (all in this file) and its subclasses declare no `f` | `class 'C' does not declare a field 'f'` |
| S0010 | method-assignment | the same receivers, when `f` is a method of C or an ancestor | `'f' is a method of 'C'` |
| S0011 | delete-variable | `delete x`, unless `x` was declared in the function with a union containing `None` | `'delete x' leaves the name with no value` |
| S0012 | delete-field | `delete obj.f` | `'delete .f' removes a field` |
| S0013 | cpp-compile | the name `cppCompile` used as a call or a value | `'cppCompile' is not available in strict files` |

Not checked on purpose (no place to write a type today): the variable of a `for` (also `for let i = 0 if ...`), comprehension variables, `catch ... as e`, and the unpacking form `let a, b = pair`.
The unpacking form is accepted in S1 although the owner's rule says every declaration is typed: the parser refuses `let a, b := pair` and
refuses a type on an unpacked name ("Typed, const or locked names cannot be unpacked from one value"), so no refused-form can be rewritten into a legal one. Needed in S2: a way to type it (`let a: int, b: str = pair` allowed) or reject it.

### Compiled files

`ymm -c` of a strict file writes `.ymc` version 2: the version-1 layout plus one flags byte after the source hash (bit 0 = strict). `.yb` gets `.version 2` and a `.mode strict` line.
A non-strict file still writes version 1, byte-identical to before. The loaders read both. Running a compiled file does not check again (nothing to apply yet in S1).

### `ymm fix`

Cheap: it already applies every `Fix` of a diagnostic. The strict checker adds the `=` to `:=` fix, so `ymm fix file.ymm` rewrites `let x = 5`, `let const x = 5`, `let self.x = 0`, global lets and `let a, b = 1, 2` (the fix sits on the first name's diagnostic and rewrites the single `=`). Tested.

## Syntax facts learned (what can be written today)

- Parameter: `a: int`, `*rest: T`, `**opts: T`, default `a: int = 1` or `a: int(1)`. `@a` / `$a` / `const a` marks go before the name.
- Return type: `-> T`. Nothing returns is written `-> None`; it works for functions, methods, lambdas and `__destruct__`, and returning a value from it is a run-time `TypeError`. A function with no `->` returns anything (`NoType`).
- **A constructor cannot be `-> None`**: the VM raises `Return type mismatch in '__construct__': expected None, got object()`. `-> object` and `-> ClassName` both run. The checker requires a written type and the help text says `-> object`. S2 should decide the official form.
- Variable: `let x := v` (type of v), `let x: T = v`, `let x: T` (no value), bare `x := v` and `x: T = v` inside blocks (the parser inserts `let`, so they are the same node). `let a, b := 1, 2` and `let a: int, b: int = 1, 2` exist. `let u, v: int` covers both names.
- Collection types: `list[int]`, `dict[str, int]`, `set[int]`, `tuple[int, str]`, `vector[float]`; the long form `list()[int()]` is the same. Unions `int | None`, `list[int, str]` (union of element types). So S0007 asks for something that can be written today.
- Function types: only `function` / `lambda`, no signature. **Needed for S2**: `function[(int) -> int]`. The checker accepts `f: function`.
- `any` does not exist; `NoType` is its spelling and is refused (S0006). `object` means any instance and is accepted.
- No typed loop variable: `for let i: int = 0 ...` is a syntax error. `catch E as e` and comprehension variables have no type slot either.
- Top level accepts only `let`, `define`, `import`.
- `#` produced a HASHTAG token before; only classes used it. `#mode=` at line 1 was a syntax error in old builds, so an old ymm refuses a strict file loudly.
- `d[key]` on a `dict` with a typed `str` key makes today's transpiler emit C++ that does not compile (`no matching function for call to __y_get_index`): independent of strict mode, found while writing `ok_basic`; the test uses `d.get(key, 0)`.

## Left for S2 (and why)

- `==` and `===` rules, operator typing, overload checks, `None` narrowing, assignment of the wrong type, undeclared names, call arity: all need expression types.
- `let x = []` etc. need no extra rule now: `let x = []` is refused by S0001 and `let x: list[int] = []` is allowed.
- R15 reads and writes of undeclared fields (`p.nope` as a read), `delete` of a `T | None` variable proved by type (S1 uses the declaration spelling), access sections, multiple inheritance, const tracking.
- S0009/S0010 on receivers other than `self` and simple same-function variables of known class (parameters typed with a class name are covered, fields and returns are not). Silent when the class has a parent defined elsewhere.
- R6 function types, R25 interop (a strict file may import a non-strict one and the reverse; no check), the `.ymc` export table.
- The AST interpreter path (`interpreter.cpp`, reachable only in VM_DEBUG_MODE) was not touched: it has its own import code and does not look at the pragma.
- Strict flag of a `.ymc` is stored and read back but nothing uses it yet.

## Places where the design document is wrong or unclear

1. The document proposes `error[S0001 StrictError]` with one kind. The diagnostic code of this code base is a function of the kind name (`diagnosticCode(kind)`), so each check has its own kind (`untyped-declaration`...) and S0001... are numbered in table order. Codes differ from the document's examples (S0030 for an unknown mode is S0014 here).
2. R3 says "a function with no `->` returns nothing". Today a missing `->` means "no constraint"; `-> None` is the real form, and a constructor cannot use it (see above).
3. R1/R2 call destructuring "inferred". It can neither be typed nor written with `:=` (see above).
4. Section 5.6: `YMC_FORMAT_VERSION` bump. Not done for non-strict files, on purpose: they stay byte-identical; only strict files get version 2.
5. Section 5.5 says the pragma "replaces the line by an empty line". Implemented as a blanked line of spaces, line and column numbers unchanged. The mode is returned by `scanPragma`, not carried by the parser (`ProgramInfo` not needed).
6. Appendix B "for let i: int is a syntax error" confirmed. Section 8's `R13` and `NoType` items were dropped or turned into S0006 by the owner decisions.
7. The design's "function that returns a value must say `-> T`" cannot be checked syntactically without the return statements, and the owner chose to require the written type on all functions, which makes it moot.

## Corpus (scripts/to_strict.py --check)

The converter adds the pragma and rewrites `let x = v` (also `let self.x = v`) to `:=`. Counts are errors over all files, after the rewrite.

example programs (67 files): 0 pass.

| errors | kind |
|---:|---|
| 358 | S0005 missing-return-type |
| 287 | S0004 untyped-parameter |
| 65 | S0001 untyped-declaration (forms the converter does not rewrite, e.g. `let a, b = 1, 2`; not analysed further) |
| 39 | S0007 bare-collection-type |
| 38 | S0002 untyped-field (not analysed further) |
| 2 | S0009 undeclared-field-assignment |
| 1 | S0011 delete-variable |
| 1 | S0013 cpp-compile |

tests/transpile (134 files): 0 pass; S0005 745, S0004 562, S0001 90, S0002 61, S0011 11, S0007 9, S0009/S0010/S0012 1 each.
The first error of nearly every file is S0005. The book chapters were not scanned (`book/src` is not in this worktree). The commonest remaining work is writing `-> T` and parameter types by hand; nothing else comes close.

## Test counts

- `bash tests/run.sh build/release/ymm`: 218 passed, 0 failed (217 before, plus the strict item).
- `tests/strict/run.sh`: 47 passed (8 ok programs, 19 bad programs, 16 explain pages, explain by name, fix, REPL, two header-version checks). Each ok program is also run without the pragma and as .ymc/.yb; each bad one through `ymm`, `-c`, `-c -h`, `--emit-cpp`, `-t` (the import case is VM-only).
- Native check (`scripts/transpile_check.py`) of the seven `ok_` programs: all `pass`. Folder runs: `tests` 331 programs, 329 pass, 1 runtime_diff and 1 vm_skip as at the baseline; no program changed class against the baseline (the 26 new ones are the strict tests; refused files count as `pass` because VM and native print the same error). `example programs`: 31 programs that were `native_crash` in the baseline (old checker, scratch folder on /run/media) are `pass` with the new checker; none got worse.

## Not verified

- `-t` was run only for refused files (it stops before building); an accepted strict file was built natively through the checker (which uses `--emit-cpp`), not through `ymm -t`.
- The baseline native run was made with the checker as of `b94721d` before the batch-compile update of `7a9c93a` was taken; the later runs use the new checker.
- Windows paths and CRLF pragma lines were handled in the code (`\r` skipped) but not run.
