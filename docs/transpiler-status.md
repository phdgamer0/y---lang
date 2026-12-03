# C++ transpiler: status

`ymm -t file.ymm` turns a program into C++ that runs on the same value model as the VM and links against
`libylang_core.so`. THE VM IS THE REFERENCE: a transpiled program must print what the VM prints. Names, not line
numbers, are used below so the text does not go stale. Files: `src/transpiler/*.cpp` (T, see below),
`include/ylang/transpiler.hpp` (H), `include/ylang/transpiler_runtime.hpp` (R), the driver in `src/yrun.cpp` (Y).

## Source files of the transpiler (`src/transpiler/`)

One class (`CppTranspiler`, `include/ylang/transpiler.hpp`), its members spread over files by responsibility; what the files
share (helper prototypes, the `g_*` per-program state) is in `internal.hpp`. Round 7 moved the code without changing it:
`ymm --emit-cpp` output of 4,198 programs is byte-identical before and after.

| file | lines | holds |
|---|---:|---|
| `helpers.cpp` | 287 | C++ literal escaping, constant serialisation, small AST predicates, compound-operator tables |
| `analysis.cpp` | 766 | type inference: `exprType`, `emitNativeRaw`, `analyzeFunction`, scopes |
| `prepass.cpp` | 568 | `getCppType`, `prePass` (function registration, signatures), AST scans |
| `expressions.cpp` | 983 | `transpileExprRaw`, `transpileCond`, `emitNative`, `transpileExpr`, position wrappers |
| `statements.cpp` | 1,414 | `transpileStmtRaw` (every statement), try / finally unwinding, `wrapReturn` |
| `imports.cpp` | 39 | `emitVMImport` |
| `classes.cpp` | 327 | `transpileClass`, `transpileMethod`, `newOp` |
| `finalize.cpp` | 76 | `finalize`: the generated file's text |

## Architecture

The transpiler is not a separate compiler: it runs after the normal front end.

1. Driver (Y, the `transpileToCpp` branch). The file is lexed and parsed, then compiled to bytecode with
   `isCompileOnly = true` (the static checks of `ymm -c`; a compile error stops here and is reported as the VM reports
   it). Then `CppTranspiler::prePass(program)`, `transpileStmt` for every top-level statement and `finalize(stem)`. If
   `unsupported` is not empty every entry is rendered as `error[unsupported]: ymm -t cannot transpile <what>`, the
   exit status is 1 and nothing is written.
2. `ymm --emit-cpp file.ymm [-o out.cpp]` stops after `finalize` and writes the C++. `-t` also writes `<file>.cpp` next
   to the source, copies it to `transpiled.cpp` in the CMake runtime output directory (`YLANG_RUNTIME_DIR`, the
   directory that holds `ymm`), builds the CMake target `transpiled_bin` in the build tree the driver was built in
   (`YLANG_BUILD_DIR`) and copies the binary next to the source. It is not re-entrant (one shared `transpiled.cpp`) and
   needs the ymm source and build tree to exist (paths are baked in at build time).
3. `prePass`: resets every per-program static, registers every top-level `define function` as a `UserFunctionInfo`,
   chooses its C++ signature (`getCppType`: typed parameters become `long long`, `double`, `bool`, `std::string`,
   otherwise `Value`) and writes the forward declaration. `main` becomes `y_user_main`; a function is `yf_<name>`, a
   later overload `yfo<n>_<name>`, a parameter `a_<name>` (`cppParam`), a local `y_<name>_<n>`, so a y-- name can never
   be a C++ keyword or a runtime name.
4. `analyzeFunction`: one `LocalDecl` per parameter and `let`. A declaration nothing reaches by name (`@x`, lambda,
   ...) is a C++ local: `NATIVE` when every stored value has one static type (`long long`, `double`, `bool`; untyped
   ints only when no store can overflow, because the VM would switch to BigInt), `VALUE` (a boxed `Value`, no hash
   lookup) otherwise. Anything else is `ENV`: stored in the runtime `Env` chain (`current_env`) and read with
   `__y_get(current_env, "x")`. Types come from `exprType` / `emitNative` (a bottom-up walk of literals, arithmetic,
   comparisons, calls of typed functions); `joinType` widens to `Value`.
5. Declared types (`let x: int`) are kept per binding: `NativeVar::si` (a `SpecInfo`) lives in the same scope stack
   (`nativeScopes`) as the binding, `topSpecs` holds bindings made outside every block. `findSpec` answers with the
   innermost binding, so a type never leaks to another function, block or loop variable of the same name.
6. Expressions (`transpileExpr`): calls to user functions are direct C++ calls (named arguments, defaults, `*args`,
   `**kwargs`, copy modes; when two arguments have effects they are evaluated into temporaries in source order and passed
   in parameter order); calls of anything else are `__y_call(__y_get(current_env, name), {args})` (a braced list, so
   left to right); lambdas become `FunctionObject`s (`__y_func`) whose body is a C++ lambda; method calls go through
   `__y_method_call`, which hands the VM's own method resolver a `MethodCallExpr` of stack nodes, so every built-in
   method behaves as in the VM; indexing, literals (`__y_dict_lit` / set literals build in the VM's order), `++/--`,
   ownership (`@x`, `$x`), binary operators, ternary, ranges, slices, comprehensions, f-strings.
   Speed paths, all with the general path as fallback: a read of an Env variable or the callee of a built-in call
   (`println`, `abs`, ...) goes through `__y_get_site`, a per-site cache of the `Var*` guarded by `g_envShape` (the
   VM's own guard for its global slots; the value is read from the `Var` every time, so rebinding, shadowing and
   `delete` are seen); `for i in range(a, b, c)` with bounds of unknown type evaluates them once into `Value`s and
   runs on `long long` when all are ints and `range` still is the built-in (`__YRangeLoop`, the variable is a boxed
   local); `l[i]` / `d[k]` reads and writes of a plain list or dict skip the copies and the general path when the
   index is an int (or a string key) that is present / in range (`__y_get_index`, `__y_set_index`; typed
   collections, constants, references, modules, missing keys and every error take the general path).
7. Statements (`transpileStmt`): let / multi-let, assignment, if, while, do-while, for, for-each, skip / break /
   continue, return, switch, assert, throw, try / catch / finally (finally also runs for return / break / continue:
   `wrapReturn` uses the shape the return emitter recorded in `lastRetKind`), function definitions (nested ones become
   lambdas), imports.
8. `finalize`: the include, global declarations, function declarations and definitions, then `int main` which creates an
   `Interpreter`, wires `transpiled_vm`, registers user functions in the global `Env`, runs the top-level statements,
   calls `y_user_main` (same `args` convention as the VM) and wraps everything in
   `try { } catch (...) { return __y_report_uncaught(); }`.

Text post-processing: `finalize` removes the block `EnvRestorer` lines of blocks that declared nothing in
`current_env`; a function whose body never touches `current_env` loses its Env. A restorer line is marked by a
leading `\x01<id>\x01`, a byte `cppStr` always escapes inside a literal, so user text can never look like it. No
other pass searches generated text for markers.

## Runtime header

`transpiler_runtime.hpp` (about 3,100 lines) is header-only, on top of the real VM types (`Value`, `Env`, `VM`,
`Interpreter`), so strings, lists, dicts, BigInt, errors and modules are the VM's own. Sections: value conversions
(`__y_val`, `__y_to_*`), checked native arithmetic, errors and the uncaught-error report, boxed locals, Env access,
truthiness, comparisons and arithmetic with `long long` / `double` / `Value` overloads, indexing and slices,
`__y_call`, scope restoration (`EnvRestorer`, `__y_release_env`), `__y_method_call`, and the class machinery (below).
`__y_stack_check` and `__YFrame` count calls and raise the VM's `RecursionError`; the program runs on a thread with a
1 GB stack (`__y_run_big_stack`).

## Calls through function values, constructors and operators (rounds 7 and 9)

`__y_call` / `__y_call_in` of a `FUNCTION` or `OVERLOAD` value call `__y_call_direct`. The VM still binds the arguments (defaults,
keywords, `omit`, typed and `$` parameters, overload choice, every error), but in a run that ends at the body's first
instruction: the stub chunk of a transpiled function calls a trampoline (`__y_trampoline`, `__YCell`), which while a capture is
armed (`__y_capture`) records the bound arguments and returns. The body then runs in C++ (`__y_enter_direct`), so the 500-run limit of `VM::run` does
not apply. The result goes through `__y_finish_return` (the VM's OP_RETURN work for return types, const, `None`) only when it needs it. The same entry is used by
`__y_invoke` (a method call the exact-fit fast path does not take), `__y_call_vm` (a class: the constructor; an object: `__call__`) and `__y_via_dunder` (an operator on an object:
`+`, `<`, `==`, `[]`, unary `-`, ... call the dunder the VM instruction would call). Cached functions (the entry erases the `None` the VM stored under the key and stores the real
result) and functions with an `@` parameter (a plain value is passed as the value) are entered too. `Class(args)` with arguments that fit the constructor makes the object in C++ without any VM run.
In-place dunders, `__has__`, `__put__`, bound methods and `__to_bool__` run in one nested run, as in the VM (`__y_call_nested`).

Depth rule (round 9, `transpiler-log-round9.md`): one `__YFrame` per call, whatever the way of calling, 20,000, plus one for the outermost call through a value (what `ch08/limit` counts); the whole program runs
inside one `VM::run` so the VM's 500-nested-run count starts at 1 too. `scripts/depth_probe.py` prints VM and native depth for 47 calling shapes; all match except `x++` with `__increment__`
(248 / 498), a destructor chain started by `delete` (497 / 498) and a plain call by name from a loop in `main` (one level too deep; the VM's own count varies by one with the shape of the searching code). Still a VM run (limit 500, as in the VM): a target that is not a transpiled function, callbacks of built-ins.

## Classes and objects

The program uses the VM's own object model: a class is a `ClassObject` built at run time by the VM's instructions,
instances are `InstanceObject`, so MRO, access rules, static fields, enums, error classes, reflection and destructor
tracking work unchanged. A method body is a C++ function `m_<Class>_<name>_<n>(Value self, Value obj, params...)`
wrapped in a `FunctionObject`, so the VM's binder does defaults, keywords, type checks and copy modes. Every other
operation on an object is one VM instruction run by a `__YOp` (a static object per source site, bound to the class that
contains it) on a pooled VM (`__YLease`); `__y_get_prop`, `__y_set_prop` and `__y_invoke` answer the common case in C++
with the same checks. When a program has a `__destruct__` or a `delete`, every local lives in an `Env`
(`programHasDelete`); a call or block ends by releasing its locals oldest first, or newest first while an error unwinds towards an open try block
(`__y_release_env`, `__y_try_depth`), as the VM pops its slots; an error no try block can take is not unwound by the
VM, and the survivors die at the end oldest first. A try that has a typed catch is approximated: any open try counts. Details: `docs/transpiler-log-classes.md`.

## Object speed (round 8)

`__YOp` keeps a per-site cache (class, calling class, `g_classEpoch`) used by `__y_get_prop`, `__y_set_prop` and `__y_invoke_fast`: the
access, const / type-flag and method lookups happen once per class, the instance's own field is still looked up per call. Method bodies
take `self` / `obj` as `const Value &`. A function whose only Env use is name lookup gets no Env and looks names up from the globals. A lambda
call opens its Env on the lambda's base Env (linear recursion through a variable). Numbers and what was not done: `transpiler-log-round8.md`.
A by-value list or dict argument of a function that only reads the parameter (`p[i]`, calls of `abs` / `length`) is passed without the copy (round 9: `RoWalk` in `prepass.cpp`, `__y_shallow_ro`; proof and tests in `transpiler-log-round9.md`).

## Rounds 10 and 11

Round 10 was the second independent review (`transpiler-review-2.md`: 8 reproduced bugs, B1 to B8, and the speed table). Round 11 (`transpiler-log-round11.md`)
fixed B1 to B7 (B8 stays in `tests/transpile_todo/`), made the driver run the compiler without a shell, and (Part B) made native code at least as fast as the VM on the four
programs the review found slower:

- A y-- `throw Type, msg` costs one C++ throw (no local throw and catch, no rethrow to find the type: `__y_current_error` reads the exception object directly on libstdc++ and libc++).
- A function with a `throw Type, msg` outside any try (`ntThrow` in `UserFunctionInfo`) is a template on `NT`. A call that is a whole statement inside a try body (`f(x);`, `let v = f(x)`,
  `v = f(x)`, `v += f(x)`, `return f(x)`) runs `f<true>`, which puts the error in `__y_nt_slot` and returns; the caller jumps to the handler of the try (it sits after the C++ try, outside the
  catch clause, and rethrows with `__y_rethrow`). No unwinding at all. Not used when the program reads error positions (`g_usesPos`) or has destructors (`programHasDelete`), and only in `-t` output of functions; methods are not templated.
- `let self.f = v` (a field declaration) is stored without a VM run after the first one per class and caller; `obj !== None` / `===` without `__identical__` / `__distinct__` and `let a = obj` without `__copy__` do not run the VM.
  `let self.f = v` no longer copies `v` (it did: a shared list stayed shared in the VM, copied natively; `__copy__` ran natively only).
- `Class(args)` finds its constructor once per class and class epoch.
- `list.map / select / reject / find / Any_Of / All_Of / None_Of(function)` loops natively (one VM run per element, as the resolver does, so the 500-run limit is unchanged); a transpiled function with one plain parameter is bound directly.

## What is supported

Functions (typed and untyped parameters, defaults, named arguments, `*args` / `**kwargs`, `@` parameters, return types,
`-> int(5)` defaults, `cached`), recursion, lambdas and nested functions, all loops, switch, try / catch / finally,
throw / assert, ints with BigInt promotion, floats, bools, strings, lists, dicts, tuples, sets, vectors, ranges, slices,
f-strings, comprehensions, ownership moves, classes (inheritance, access levels, static fields, enums, error classes,
dunders, destructors), imports of built-in modules, `.ymm` files and installed libraries (also inside scopes), every
built-in method, `main(args)`. Refused with `error[unsupported]`: an expression or statement kind without a case in
`transpileExpr` / `transpileStmt` (`this expression`, `this statement`); none occurs in the corpus.

## Known differences from the VM

- Native programs print no compile-time warnings (lints). A warning raised at run time (a failing `__destruct__`) is
  printed with `<input>` as file name and without a source excerpt.
- An uncaught error has no source excerpt, and errors raised by runtime helpers can carry position 0:0, so the `-->`
  line differs; the error kind and message are the same. The checker compares stdout, exit status and the error header.
- Recursion limit: `ch14/depth4` probes the VM's value stack (by nature). The depth of every calling shape equals the VM's (round 9), with the two exceptions in "Calls through function values, constructors and operators".
- Error `line` / `col` are exact only in programs that read them (`__Y_AT` wrappers, round 6 log); elsewhere they are 0.
- Cycles of objects are not collected during the run (the VM's collector would free live C++ locals); a destructor of an
  unreachable cycle runs at the end.
- Other references to a deleted object are scrubbed only in globals, Envs and VM stacks.
- A class defined inside a function sees only globals from its methods.
- Programs that print their script path or `Os.args`, or random numbers, cannot match (`BY_NATURE` in the checker).
- In a source tree `-t` always overwrites one shared `transpiled.cpp` and needs the ymm build tree. With the headers and `libylang_core.so` next to the executable (`cmake --install`: `<prefix>/bin`, `lib`, `include/ylang`) it compiles the file next to the source with `$CXX` / `c++` and needs no source tree (round 7 log).

## Compiling an emitted file by hand

From the repository root, with `R=$PWD` and `S=<scratch dir>`:

    F="-w -O0 -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$R/include/ylang -I$R/include -I$R/src"
    # once: a precompiled header (3 s)
    mkdir -p $S/pch && echo '#include "ylang/transpiler_runtime.hpp"' > $S/pch/pch.hpp
    c++ $F -x c++-header $S/pch/pch.hpp -o $S/pch/pch.hpp.gch
    # per program
    build/release/ymm --emit-cpp prog.ymm -o $S/prog.cpp
    c++ $F -I$S/pch -include pch.hpp $S/prog.cpp -o $S/prog -no-pie -rdynamic \
        -Wl,-rpath,$R/build/release $R/build/release/libylang_core.so -lm -ldl -lrt

The X11 libraries on the CMake link line are not needed. Use `-O3` for speed. Rebuild the precompiled header when any
header in `include/ylang` or the flags change.

## Running the checker, the -O3 check and the benchmarks

    TMPDIR=$PWD/build/tmp python3 scripts/transpile_check.py --ymm build/release/ymm -j 8 --json out.json <files or dirs>
    scripts/transpile_opt_check.sh [ymm] [prog.ymm ...]    # -O0 against -O3: any difference is undefined behaviour
    scripts/transpile_bench.sh [ymm] [prog.ymm ...]        # VM time, native -O3 time, ratio; programs in tests/transpile/bench

`transpile_check.py` runs the VM and the native build (-O0) of every program and sorts it into `pass`, `unsupported`,
`cpp_error`, `runtime_diff`, `native_crash`, `timeout`, `vm_skip` or `by_nature`. `tests/transpile/*.ymm` has no
expected files: it compares with the live VM. `tests/transpile/rev_*.ymm` are the regression programs of the review
round (declared types per scope, named-argument order, hostile names and text, exceptions through native frames).

Round 12 (`transpiler-log-round12.md`): a typed `str` variable or parameter as an index (`d[k]`, `d[k] += 1`, `d[k1][k2]`) compiles; lambdas and nested functions (also inside methods) see
sibling nested functions by name; class and collection return types (`-> L`, `-> list[int]`) work on methods and function values; 11 typed programs in `tests/transpile/typed/`.

Round 13 (`transpiler-log-round13.md`): the 17 native-vs-VM differences of `docs/hunt-transpiler.md` are fixed except a few generator programs: one operand-order rule for every construct (`CppTranspiler::seqNeeded` / `hoistValues`), by-value arguments bound as the VM binds them (`__y_bind_copy`), typed int parameters checked like typed locals, const and lock flags of arguments kept, `finally` after no-unwind jumps, `-1` defaults, per-iteration scope for locked / const `let`, destructor order, distinct text markers; the VM parser no longer reads an `else` beyond a comprehension filter's bracket. Tests: `tests/transpile/r13_*.ymm`.

Round 14 (`transpiler-log-round14.md`): the generated code of the dynamic backend is faster, behaviour unchanged: native int expressions with an overflow fallback to the boxed code (`optLambda`), typed scalars stay native when a store is untyped (`__y_st_int...`), in-place `x++` / `+=` / element truthiness / element store / `append` on boxed locals, comprehensions over `range` without the range list, per-site direct method calls (`__y_invoke_d`, `__y_field_iadd`), native `switch` compare for compile-time int cases (enum members folded), int literals as `long long` operands. Tests: `tests/transpile/r14_*.ymm`.
