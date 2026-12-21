# Modules

A module is a file that other files import. Any `.ymm` file can be imported (that has always been so and has not changed). Version 4.1 adds three things for files that are *meant* to be modules: the `#module` line, access sections (`#public:` / `#private:`) and generic classes through the namespace form of `import`.

## `#module`

```
#module                 ~ a module
#module geometry        ~ the same, with its name (geometry.ymm)
#mode=strict            ~ the pragma lines combine, in any order
#module geometry
```

* The line goes in the pragma area of the file: only a shebang line, blank lines, comments and the other pragma (`#mode=...`) may come before it. After code it is the lexer error `misplaced-mode-pragma` ("'#module' must come before any code"). Nothing may follow the name on the line except a `~` comment. Written twice, or malformed, it is S0059 `module-pragma`.
* The optional name must be the file name without `.ymm`: importers use the file name (`import "geometry.ymm"` gives the namespace `geometry`), so a name that says something else is S0061 `module-name`. Decision: the name is a check, not a rename.
* **A module is imported, never run.** `ymm geometry.ymm` and `ymm geometry.ymc` stop with `E0074 ModuleError` ("this file is a module ('#module'): it cannot be run as a program", exit status 1), `ymm -t` and `--emit-cpp` with "cannot be built as a program". A module has no `main()`: a `define function main` in it is S0060 `module-main`. `ymm -c`, `ymm -c -h`, `ymm --dump-types` and `ymm fix` work on a module on its own (that is how it is checked and compiled); the `.ymc` / `.yb` carries a "module" flag (bit 4 of the flags byte, `.module` line in a `.yb`; the format version is the same, an older ymm ignores the flag) so that the compiled file is refused too. The linter does not warn "missing-main" for a module.
* A file without `#module` is unchanged in every way: it imports as before, has no sections, everything in it is public.

## Access sections

The same spelling classes use, at the top level of a `#module` file:

```
#module geometry
#public:
define function area(r: float) -> float: { return square(r) * 3.14159 }
let PI: float = 3.14159
#private:
define function square(x: float) -> float: { return x * x }
let calls: int = 0
```

* No section: everything is public (an old file is a module-shaped file already). The first `#public:` or `#private:` starts a section that lasts to the next one; `#protected:` has no meaning at the top level (syntax error with a hint).
* The sections are allowed only in a `#module` file. In a plain file `#public:` / `#private:` is a syntax error that says to add `#module` (decision: one mode is clearer than sections that mean something in some files only).
* What a section holds: top-level `define function`, `define class` (generic ones too), `let`.
* **A private name is not visible to importers.** All four ways to reach it refuse, with a clear error naming the module and the name:

| use | VM | strict checker |
|---|---|---|
| `import square from "m.ymm"` | `ModuleError` (E0074) at the import | S0062 `private-name` at the import |
| `m.square(...)`, `m.secret`, `m["x"]` | `ModuleError` at the access (catchable) | S0062 at the access |
| `import * from "m.ymm"` | skips it (a later use is the NameError of any undefined name) | skips it (S0018 unknown-name at the use) |
| `m.keys()` | lists public names only | same, native too |

  Decision for `import *`: it never errors for what it leaves out, since it never named anything; the use of the name is the error.
* **The module's own code still uses its private names.** A function the importer calls runs in the module's scope, so `area` calls `square`. A generic function or class of the module is instantiated in the importing file, and its instance may call the module's private helper functions and generics (the "module helper functions" of generics 4); the importer's own code may not (S0062). A private helper *class* works the same way since generics version 5 (the instance uses the module's class, the importer cannot name it: S0062).
* Reflection on a module: the module value is a dictionary of its public names, so `m.keys()` and iteration show public names only. Decision: the private names are not reflected on the importer's side; inside the module `__function_names__` and friends are the module's own, so they list everything (the module sees itself).
* `.ymc` / `.yb`: the compiled file of a module keeps the sections only as source (the importer always loads the `.ymm` text); nothing changes in the bytecode.

## Generic classes through the namespace form

```
import "gstack.ymm"                              ~ gstack.ymm: define class Stack[T]: { ... }
define function fill(s: gstack.Stack[int]) -> None: { s.push(1) }
let s: gstack.Stack[int] = gstack.Stack()        ~ T from the declared type
let t := gstack.Stack[str]()                     ~ or written
```

* `m.Stack[int]` is a type everywhere a type is written, and `m.Stack[int](args)` / `m.Stack(args)` a constructor, in the checker, the VM (type arguments are erased; the call is the module call `m.Stack(args)`) and both native backends (the instance `Stack_int` is a class of the importing file, built from the module's code).
* **After `import "m.ymm"` only `m.Stack` names the class** (generics version 5.1). The bare `Stack` was accepted by the checker in version 4.1 for compatibility and is now an error: `'Stack' is in the namespace 'm': write m.Stack` (S0018 unknown-name; the VM says the same as a NameError help, it never defined the bare name). `import Stack from "m.ymm"` and `import * from "m.ymm"` bring the bare name, as before. Inside the module (and in the instances made from its code) the bare name is still the way to write it.
* Generic functions through the namespace form (`m.first(xs)`, `m.first[float](xs)`) are unchanged. Their helper functions now resolve in the module for the instance in the namespace form too (it only worked for the named import before).

## Tools

* **Checker**: `#module` (and the sections) are read by the one checker every path uses (ymm, `-c`, `--emit-cpp`, `-t`, an `import` of a strict module). The checks of a module file are those of any file, plus S0059-S0062.
* **`ymm fix`** parses a module like any file (sections included) and applies the same suggestions.
* **`ymm strictify`** keeps a `#module` first line first and puts `#mode=strict` on a line of its own after it; a module is converted without the probing run (a module cannot run), so its types come from the code and the annotations only.
* **`y-ffi-gen`** writes `#mode=strict`, `#module` and `#public:` at the head of a generated binding file (a binding file is imported, never run); `--dynamic` writes `#module` and `#public:` too.

## Errors and codes

| code | name | meaning |
|---|---|---|
| E0074 | ModuleError (child of ImportError) | a `#module` file run, built, or its `.ymc` run; a private name used (VM) |
| S0059 | module-pragma | `#module` malformed or written twice |
| S0060 | module-main | `main()` in a module |
| S0061 | module-name | `#module name` is not the file name |
| S0062 | private-name | a private name used (checker) |

(A top-level `#public:` / `#private:` in a plain file, and `#protected:` at the top level, are ordinary syntax errors, E0008.)

## Editor support

The LSP and editor repositories are separate; this is what they need.

* **New pragma line**: `#module` optionally followed by an identifier, only in the head of the file (before the first token other than comments, blank lines, a shebang and `#mode=...`). Highlight it like `#mode`: the keyword `#module` as a preprocessor / pragma keyword, the name as a namespace / module name. A TextMate rule: `^\s*(#module)(?:\s+([A-Za-z_][A-Za-z0-9_]*))?\s*(~.*)?$`.
* **Access sections at the top level**: `#public:` and `#private:` are already class tokens (`#public:`, `#private:`, `#protected:`); the same rule must apply at the top level of a file. In a semantic-token provider, a top-level `#public:` / `#private:` line is the same token type as in a class. Folding: a section runs to the next section tag or the end of the file.
* **Completion** after `#` at the start of a line in the head: `#mode=strict`, `#mode=dynamic`, `#module`; at the top level of a `#module` file: `#public:`, `#private:`.
* **Diagnostics**: the codes above arrive as ordinary `ymm` diagnostics (`ymm -c file`), no new protocol. The new run-time error class is `ModuleError`, a child of `ImportError` (add it to the error-class list used for `catch` completion).
* **Hover / go to definition** across files: `import x from "m.ymm"` of a private name is an error, so completion for `import {` and for `m.` should list public names only (the module's `#private:` names are everything after a `#private:` line up to the next section tag).
* **Grammar word list** added since version 4: pragma words `module`; no new keyword (`public`, `private` already exist).
