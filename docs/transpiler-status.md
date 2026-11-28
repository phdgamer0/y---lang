# C++ transpiler: status

`ymm -t file.ymm` turns a program into C++ that runs on the same value model as the VM and links
against `libylang_core.so`. The VM is the reference. Line numbers below are for the tree this
document was written against (`src/transpiler.cpp` = T, `include/ylang/transpiler.hpp` = H,
`include/ylang/transpiler_runtime.hpp` = R, `src/yrun.cpp` = Y).

## Architecture

The transpiler is not a separate compiler: it runs after the normal front end.

1. Driver (Y:411-510). The file is lexed and parsed to an AST, then compiled to bytecode with
   `isCompileOnly = true` (same static checks as `ymm -c`; a compile error stops here, so a
   `SyntaxError`/`NameError` from the compiler is reported exactly as the VM reports it).
   `transpiler.generateConstants()`, `prePass(program)`, then `transpileStmt` for every top-level
   statement, then `finalize(stem)`. If `unsupported` is non-empty every entry is rendered as
   `error[unsupported]: ymm -t cannot transpile <what>` (Y:464-476), the exit status is 1 and nothing is
   written.
2. `ymm --emit-cpp file.ymm [-o out.cpp]` stops after `finalize` and writes the C++ (Y:478-488). `-t`
   additionally writes `<file>.cpp` next to the source, copies it to `build/release/transpiled.cpp`
   (one shared file) and builds the CMake target `transpiled_bin` (CMakeLists.txt:176-194), then
   copies the binary next to the source.
3. `prePass` (T:887): registers every top-level `define function` as a `UserFunctionInfo` (H:21),
   chooses its C++ signature (`getCppType`, T:779: typed parameters become `long long`, `double`,
   `bool`, `std::string`, otherwise `Value`), emits the forward declaration. `main` becomes `y_user_main`.
4. `analyzeFunction` (T:374): per function, one `LocalDecl` (H:40) per parameter and `let`. A
   declaration nothing reaches by name (`@x`, lambda capture, `eval`-like use) is a C++ local:
   `NATIVE` when every stored value has one static type (`long long`/`double`/`bool`; untyped ints
   only if no store can overflow, because the VM would switch to BigInt), `VALUE` (boxed `Value`, no
   hash lookup) otherwise. Anything else is `ENV`: stored in the runtime `Env` (a
   `shared_ptr<Env>` chain, `current_env`) and read with `__y_get(current_env, "x")`. Type
   inference is `exprType` (T:173) and `emitNative` (T:287): a bottom-up walk of literals,
   arithmetic, comparisons, calls of typed functions; `joinType` (T:130) widens to `Value`.
5. Expressions (`transpileExpr`, T:946-1538): everything non-native is built from `Value` and the
   runtime helpers: literals, variables, calls to user functions (direct C++ call with named
   arguments, defaults, varargs/kwargs packing, `ref`/deep/shallow copy modes, T:993-1205), calls
   to anything else (`__y_call(__y_get(current_env, name), {args})`), lambdas (C++ lambda capturing
   `current_env`, T:1209), method calls (`__y_method_call`, T:1307: sends a fake `MethodCallExpr` to
   the VM's own method resolver, so all built-in methods behave as in the VM), index, list / dict /
   tuple / vector / set literals, `++/--`, ownership (`@x`), binary ops (T:1384, with constant
   folding through `EvaluateConstBinary`), ternary, ranges, slices, single-clause comprehensions
   (T:1494), f-strings, `e.message`-style field reads (T:1528).
6. Statements (`transpileStmt`, T:1640-2545): let/multi-let, assign/multi-assign, if, while,
   do-while, for, for-each, skip/break/continue, return, switch, assert, throw,
   try/catch/finally (finally also runs for return/break/continue, T:1590-1640 and 2248), function
   definitions (T:2316; nested ones become lambdas stored in `current_env`), import of built-in
   modules (T:2525: `y_transpile_interp->resolveImport`).
7. `finalize` (T:2547): emits the header include, global declarations, function declarations and
   definitions, constant pool, then `int main` which creates an `Interpreter`, wires
   `transpiled_vm`, registers user functions in the global `Env`, runs the top-level statements,
   calls `y_user_main` (with the same `args` convention as the VM) and wraps everything in
   `try { } catch (...) { return __y_report_uncaught(); }`.

## Runtime header (R, 739 lines)

Header-only helpers on top of the real VM types (`Value`, `Env`, `VM`, `Interpreter`; so the
semantics of strings, lists, dicts, BigInt, errors, modules are the VM's own): `__y_val` /
`__y_to_*` conversions (R:21-156); checked integer arithmetic that throws the VM's overflow
behaviour (R:59-67); env access (`__y_get`, `__y_assign`, `__y_make_ref`, typed env refs,
R:160-215); comparisons and arithmetic with `long long`/`double`/`Value` overloads (R:225-530);
index/slice/range/set-index (R:532-670); `__y_call` (R:676: native functions, class constructors
for the built-in error classes only, function objects); `EnvRestorer` for block scopes (R:707);
`__y_method_call` (R:722); `__y_get_field` (R:87); uncaught error rendering (R:97: same layout as
the VM, no source excerpt, `Program crashed: error code N, process exit status 1` on stderr);
`__y_stack_check` which throws `RecursionError` before the native stack ends (R:106-121).

Linking: the generated file includes `ylang/transpiler_runtime.hpp` (which pulls `objects.hpp`,
`vm.hpp`, `diagnostics.hpp`, `ast.hpp`), is compiled with `-DYLANG_NO_HEAVY_INCLUDES`
(CMakeLists.txt:191) and linked against `libylang_core.so` with an rpath to its directory. The
native program therefore contains no interpreter loop for user code but does carry the whole
core library (built-in methods, modules, error types).

## Compiling an emitted file by hand

From the repository root, with `R=$PWD`, `S=<scratch dir>`:

    F="-w -O0 -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$R/include/ylang -I$R/include -I$R/src"
    # once: precompiled header (3 s)
    mkdir -p $S/pch && echo '#include "ylang/transpiler_runtime.hpp"' > $S/pch/pch.hpp
    c++ $F -x c++-header $S/pch/pch.hpp -o $S/pch/pch.hpp.gch
    # per program (about 1.6 s at -O0 with the PCH, about 2.5 s without it)
    build/release/ymm --emit-cpp prog.ymm -o $S/prog.cpp
    c++ $F -I$S/pch -include pch.hpp $S/prog.cpp -o $S/prog -no-pie -rdynamic \
        -Wl,-rpath,$R/build/release $R/build/release/libylang_core.so -lm -ldl -lrt

The X11 libraries on the CMake link line are not needed. Use `-O3` (as the CMake target does) for
speed measurements; the PCH must be rebuilt when any header in `include/ylang` or the flags change
(`scripts/transpile_check.py` keys it on a hash of both). `-fno-lto` is only needed if the global
flags enable LTO.

## Supported

Functions (typed/untyped params, defaults, named args, varargs/kwargs, ref params, return types,
`-> int(5)` defaults, `cached`), recursion, lambdas and nested functions, all loops, switch, try/catch/finally,
throw/assert, ints (with BigInt promotion), floats, bools, strings, lists, dicts, tuples, sets,
vectors, ranges, slices, f-strings, single-clause comprehensions, ownership moves, built-in
modules (`import Math`, `Os`, ...) and every built-in method (they run through the VM's resolver),
built-in error classes, `main(args)`.

## Refused: `error[unsupported]`

| construct | where | message |
|---|---|---|
| `define class` (any class) | T:2522 | `class definition` |
| import of a non-built-in library or a `.ymm` file | T:2525-2530 | `import of 'X' (only built-in modules)` |
| `delete` | T:2537 | `delete` |
| comprehension with more than one `for`/`if` clause | T:1498 | `a comprehension with more than one \`for\` / \`if\`` |
| any expression kind without a case (`default:` of `transpileExpr`) | T:1534 | `this expression` |
| any statement kind without a case | T:2541 | `this statement` |

Not through that channel: a call whose callee is an expression (`f(x)(y)`, `obj.fn(x)` stored in a
field, etc.) throws `SyntaxError: -t cannot transpile a call on an expression` from inside
`transpileExpr` (T:996). The user sees a `SyntaxError` header instead of `error[unsupported]`.
`scripts/transpile_check.py` counts it as `unsupported`.

## Silently wrong or missing (found by reading and by the baseline run)

See `docs/transpiler-baseline.md` for the measured list. From reading the code:

- A user function called with too few arguments and no default gets `0`, `0.0`, `false`, `""` or
  `NoType` instead of the VM's error (T:1167-1178).
- Uncaught errors thrown by runtime helpers carry line/col 0:0 (for example the constant
  reassignment errors at T:1813-1818, `__y_report_uncaught` renders no source excerpt), so the
  `-->` line differs from the VM. The error type and message are what the check compares.
- `Value::Float(std::to_string(...))` fallbacks at T:35 and T:956 keep only 6 decimals. No program
  of the corpus reaches them (literals keep their raw text), but a folded constant could.
- `serializeValue` (T:30-100) writes functions as `Value::NoType()` (T:93).
- `__y_method_call` allocates fake AST nodes with `new` and leaks them if the method throws (R:731).
- Dict/set literals use `unordered_map`/`unordered_set` in C++ literal order; the iteration order is
  whatever the container gives, which can differ from the VM's order.
- `-t` is not re-entrant: it always overwrites `build/release/transpiled.cpp` and the single
  `transpiled_bin` target; baked in source/build paths mean it needs the ymm build tree (Y:489).
- Block-scoped `current_env` handling relies on `//@envr` marker lines removed in `finalize`
  (T:2596-2608): a text post-pass.
