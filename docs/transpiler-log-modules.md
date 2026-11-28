# Transpiler log: modules, imports and names (branch tp2/modules)

## Decision: imports are loaded through the VM at run time

An `import "f.ymm"` / `import a, b from "f.ymm"` / import of an installed library is not translated to C++. The
transpiler compiles the import statement with the VM's own `ByteCodeCompiler` (the same OP_IMPORT plus binding
instructions the VM would run) and embeds that chunk in the generated file (`CppTranspiler::emitVMImport`); the
program runs it on `transpiled_vm` with `__y_run_import` when the statement is reached. This is the sketch of commit
`0abce6e`, cherry-picked and finished.

Why not transpile the module into the same C++ file: the module loader, "run once", idempotent imports, the
const module name and const dict, snapshot semantics of named imports, `InvalidImportError` text with the
"did you mean" help, `CircularImportError`, the syntax-error-names-the-module-file rule, `moduleDir` lookup and
the installed-library path are all in `src/vm.cpp` (`OP_IMPORT`) and `ModuleInfo`. Transpiling would copy them and
diverge; loading through the VM matches the VM in every program by construction, and a module is data that may
not exist when the program is transpiled (it is looked up relative to the run directory). The cost: module code
runs on the VM (bytecode), not as native C++. Programs that import modules are mostly small drivers around them.

Pieces needed on top of the sketch (all in `transpiler_runtime.hpp` unless noted):

- A module member is a VM `FunctionObject`/class. `__y_call` already sent those to `__y_call_vm` (classes work).
  `module.f(args)` (`__y_invoke`) went to the interpreter's method resolver, which ran the function without its
  module scope (NameError for the module's own globals); now a member of a module dict is called with `__y_call`.
- `module.name` (`__y_get_prop`) / `module.name = v` (`__y_set_prop`): the op functions copy their parameters, which
  dropped the module link (stale values: `module.counter` stayed at the import-time value) and the const flag
  (no ConstError). A module dict is now read directly (`refreshModule`, a property of a const dict is const) and
  assignment to a const dict raises `Cannot change property 'x' of a const object`.
- `__y_assign` on a global const names the variable (`Cannot assign to const variable 'UNIT'`), as the VM does for
  globals (locals keep the unnamed text).
- Calls on an expression (`fs[1]("z")`, `d["k"]()`, `table["a"](41)`) were refused (`call on an expression`); now
  `__y_call(<expr>, args)`.
- An import inside a function or block binds its names as locals of that scope, as in the VM (branch lang/imports).
  The same chunk runs on `transpiled_vm` with a scratch `Env` as its globals (`__y_run_import_scoped`), so the module
  loads once per program and the const rules are the VM's; `__y_bind_import` then copies the requested names into
  `current_env` (erasing a previous binding first, a loop body binds again each iteration) and `shadowWithEnv` marks
  them as Env names. `import * from` inside a function still fills the globals, as in the VM. A named import of a
  function or class is const: the VM chunk does it through `OP_DEFINE_VAR` flag 0x20, the direct built-in path calls
  `__y_const_imports`. A module-level `import` of a built-in module stays on the direct `resolveImport` path.
- Known difference outside imports: a lambda or nested function in the native program still reads the locals around
  it (its `current_env` is captured); the VM gives a `NameError`. `tests/transpile/mod_scoped.ymm` leaves that case out.

## Functions as values

User functions were registered in the globals as anonymous natives (`<native function>`) and `main` was not
registered at all (NameError). They are now `__y_named_native(name, ...)`: a `NativeFunctionObject` with a new
`name` field (`objects.hpp`), printed as `<function name>` by the two print sites in `objects.cpp` and reported as
`function` by `typeof` (`stdlib/builtins.cpp`). The field is empty for every VM-made native, so the VM is unchanged.
`main` is registered too.

Late binding: `greet = shout` then `greet()` called the old function because a call of a user function is a direct C++
call. `prePass` now collects every name the program assigns, `let`s or binds as a parameter / loop variable
(`collectBoundNames`); a user function with such a name is called through the name (`__y_call(__y_get(...))`) instead
(`lateBound`). Other functions keep the direct call (speed).

## Driver

`ymm --emit-cpp` / `-t` no longer compile with `isCompileOnly` (only `-c` does). The static check reported an
undefined name before the program ran; the generated code looks every unbound name up when its line runs, so the
program prints up to that line and raises the VM's NameError (test `mod_names`).

## `example programs/dictionaries.ymm`

Not a name problem: `[f"{k}={v}" for k, v in prices]`, a comprehension with two variables. The parser stores the
variables as the string `"k,v"`; the transpiler bound one variable named `k,v`, so `k` was undefined. Fixed in the
comprehension code (`__y_iter_pairs`, `__y_tuple_at`): same entries as `for k, v in d`.

## Numbers

Import-related subset of the corpus (113 files with an `import "..."` or a non-built-in library, plus
`example programs/`): see the end of this file for before / after.

## Not done / notes

- A `cached` lambda (`ch08/cachedlambda.ymm`) memoizes natively: a static table in the generated lambda body (the VM keeps
  the table on the lambda expression, so every value made by it shares one), key = the bound argument list after defaults
  (`VectorHash`/`VectorEqual`, so `1`, `1.0`, `true`, `"1"` are different keys and lists, dicts, sets, tuples compare by
  content), errors are not cached, a `None` result is. Keyword arguments to a lambda are not bound by transpiled lambdas
  at all (separate gap).
- The example programs that still fail (`this expression` x3, multi-clause comprehension, an overload cpp error) are
  other packages.
- VM rules now followed here: a named import of a function or class is const, a module variable is a snapshot the
  importer may assign, imports inside a scope are local. `Cannot assign to const variable` has a name for globals
  and none for locals in the VM (two different throw sites).
