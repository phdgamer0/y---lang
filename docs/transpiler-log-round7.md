# Transpiler round 7 (`tp7/depth-split`)

Start: commit 2eae09a. The VM was not changed.

## Part 1: recursion through function values

Cause: every call of a function value ran the stub chunk of the target in a new `VM::run`, which refuses at 500 nested runs.

Fix (all in `transpiler_runtime.hpp`): a call through a function value still goes to the VM for argument binding, so every
binding rule and error is the VM's own, but the run is cut short. The stub chunk of a transpiled function calls a trampoline
instead of the body; while a capture is armed (`__y_capture`, set by `__y_enter_direct`) the trampoline records the bound
arguments and returns. The VM run ends, then the body runs in C++ with those arguments. No second binder was written.
`__y_finish_return` repeats what OP_RETURN does to the result (return type conversion and errors, `-> T` checks, const, `None`)
by running a one-instruction function through the VM, and only when the result is not already of the declared type.
Frame rule unchanged (one `__YFrame` per call through a value; `ch08/limit` 19,996 / 19,996 and `r6_depth_via_value` pass).

Entry points that use it: `__y_call` (FUNCTION, OVERLOAD), `__y_call_in` (calls inside methods), `__y_invoke` (a method call
that the exact-fit fast path does not take: defaults, keywords, typed parameters).

Tests (`tests/transpile/`, each failed before the change except `r7_depth_builtin`, which is a parity test):

| test | shape | before | after |
|---|---|---|---|
| r7_depth_funcvalue | function passed as argument and called (plain, typed with `-> int`, defaults, keywords, overload value, through a variable), 5,000 to 7,000 deep, then 30,000 deep to the VM's error | RecursionError at 500 | same as VM |
| r7_depth_lambda | lambda calling itself through a global variable, with a typed parameter and a default | fail | same as VM |
| r7_depth_method | method stored in a variable (`let m = w.walk`), method with a default parameter called from a method, 30,000 deep | fail | same as VM |
| r7_depth_builtin | recursion through a callback of `map` | same limit as VM (500, the VM itself) | same |
| r7_value_binding | not deep: defaults, `omit`, keywords, every binder error, typed parameters and returns, `$` and `@` parameters, `*args` / `**kwargs`, overload choice, cached function, no-result function, through a variable | (new) | same as VM |

Left (still one nested VM run, limit 500): functions with an `@` parameter (a reference to the VM's stack slot would dangle after
the run; `ch08/refvalue` found this), cached functions, `__construct__`, a target that is not a transpiled function (a library
function written in y-- and loaded by the VM), and every call the VM makes itself.

Finding (not a VM bug, a native cost): a lambda that recurses through a variable runs on one shared Env, and each call pushes a new
Env on top of the previous one, so a global lookup (`fact`) walks the whole chain: 2,500 deep takes 0.4 s at -O0, 5,000 deep 1.4 s,
20,000 deep about 19 s (quadratic). Function definitions do not do this. Not changed (needs a different Env design for lambdas);
the lambda test is kept at 2,500 / 3,000 levels because of it.

VM findings (not changed):
- A method stored in a field and called as `self.cb(n)` re-enters `VM::run` in the VM itself and stops at 500 (the VM's own
  limit); native now matches it, since that call is made by the VM.
- A callback given to a built-in (`[x].map(f)`) re-enters the VM and has the same 500 limit in the VM.
- A lambda cannot see a local of the function that defines it (dynamic scope), so a self-recursive lambda must live in a global.

## Part 2: `tests/transpile/run.sh` in `tests/run.sh`

Measured: 93 programs, cold cache (`build/transpile_check` deleted), 12 cores: 42 s wall, 388 s CPU. On the 4 cores of a CI
runner that is about 1.5 to 2 minutes, under the limit. The block of `tests/run.sh` that ran the VM-comparing check of
`tests/transpile` now calls `tests/transpile/run.sh` instead (same programs, compared with the `.expected` files; one test in the
count, so the total stays 217). `YMM_NO_TRANSPILE=1` skips it.

## Part 3: split of `src/transpiler.cpp`

Done by a script (kept out of the repo): the code was cut at member-function boundaries and moved. The only edits: `static` removed
from the 25 file-level helper functions and 9 variables, with a prototype / `extern` in `src/transpiler/internal.hpp`; `dfltEnv` (a template) lives
in that header. `CMakeLists.txt` and the README table list the new files. Files and sizes are in `docs/transpiler-status.md`.

Proof: `ymm --emit-cpp` on every `.ymm` of `example programs`, the book `ch*` examples, `tests/` and `tests/transpile/`
(4,198 programs; plus a second run with `YMM_TP_POS=1` for every program under `tests/`), output and exit status kept: 8,608 files before the split,
8,608 after, 0 differences (`diff -rq`).

## Part 4: `ymm -t` without the source tree

What `-t` used from the source tree: `YLANG_SOURCE_DIR` / `YLANG_BUILD_DIR` / `YLANG_RUNTIME_DIR` (compiled in), `cmake --build ...
--target transpiled_bin` in the build tree (headers from `include/ylang`, the precompiled header, `libylang_core.so`), and the
shared `transpiled.cpp` there. The generated code includes only the 11 headers of `include/ylang` and needs `libylang_core.so`.

Now: `ymm` looks for `<exe dir>/../include/ylang/transpiler_runtime.hpp` (or `<exe dir>/include`) and `libylang_core.so` in `<exe dir>`
or `<exe dir>/../lib`. When both are there it compiles `<source>.cpp` itself with `$CXX` or `c++` (`-O3 -DYLANG_NO_HEAVY_INCLUDES`),
links the library with an rpath to its directory and writes the executable next to the source. Otherwise it uses the compiled-in
source and build tree as before, and when that is missing too it says what is needed. CMake got install rules (`ymm` to `bin`,
`libylang_core.so` to `lib`, `include/ylang` to `include`); the rpath of `ymm` is now `$ORIGIN:$ORIGIN/../lib`.
`YMM_TEST_NO_SOURCE_TREE=1` makes the compiled-in paths unusable (test hook).

Test: `cmake --install build_cmake --prefix <dir outside the repo>`, copy two programs there, run
`YMM_TEST_NO_SOURCE_TREE=1 <dir>/bin/ymm -t prog.ymm` in that directory: both built and printed what the VM prints
(`binary_search`, `r7_depth_funcvalue`). With the same variable, the build-tree `ymm` (headers and library not next to it) refuses
with the message above. Not automated; not covered: Windows and macOS (the installed lookup reads `/proc/self/exe`, falls back to
`argv[0]`), a program that imports a `.ymm` library (the import is resolved at run time as for any native program), compile time
without the precompiled header (the source-tree path keeps CMake's precompiled header; the installed path compiles the full runtime header every time, not measured).

## Not verified

- The installed mode was run on Linux only, with GCC.
- Frame accounting for an overload value called through a variable was not compared with the VM's frame count at the limit (no test
  probes it); `ch08/limit` and `r6_depth_via_value` cover plain function values and lambdas.
