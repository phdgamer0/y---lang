# Build flags: leaving features out, and the runtime header

Groundwork for a small-target build (the `ymini` branch). Nothing here changes the default build.

## Features that can be left out

One option each, default `ON`. `-DYLANG_PRESET=mini` changes the defaults of the ones a micro-controller cannot have (the preset only sets defaults, so use a fresh build folder when you switch it, or name the options).

| CMake option | What it leaves out | In `mini` |
|---|---|---|
| `YLANG_WITH_EVENTS` | `Events` (keyboard and mouse, X11) and the X11 link | off |
| `YLANG_WITH_SERIAL` | `Serial` | off |
| `YLANG_WITH_REGEX` | `Regex` (PCRE2 is neither found nor fetched); `Os.Glob` raises an error that names the flag | off |
| `YLANG_WITH_JSON` | `Json` (and yyjson) | on |
| `YLANG_WITH_FILESTREAM` | `FileStream`, `Path`, `Permission` | off |
| `YLANG_WITH_PROCESS` | `Process` | off |
| `YLANG_WITH_HASH` | `Hash` and `Encoding` | on |
| `YLANG_WITH_FFI` | `extern` blocks and `Ffi` (libffi is not looked for) | off |
| `YLANG_WITH_OLD_BACKEND` | `ymm -t` of a file that is not `#mode=strict` (the C++ emitter in `src/transpiler/{helpers,analysis,prepass,expressions,statements,imports,classes,finalize}.cpp`) | off |
| `YLANG_WITH_NATIVE_TASKS` | the native task scheduler (`task_rt.cpp`, the context switch, `strict_task_rt.cpp`); concurrency runs on the VM, as on platforms without native tasks | off |

The defaults and the one list of modules per flag are in `include/ylang/features.hpp` and `src/features.cpp`; the options are in the `features` block of `CMakeLists.txt` (flag, source files it adds). The flags reach every target as compile definitions `YLANG_WITH_<X>=0|1`, so `ymm` and the programs it builds agree.

Importing a module that was left out, or writing an `extern` block, is a compile-time error in the VM, in the strict checker and in both native backends:

    error: the module 'Regex' is not part of this build of ymm: regular expressions was left out (cmake -DYLANG_WITH_REGEX=ON puts it back; see docs/build-flags.md)

`scripts/mini_check.sh` builds the mini preset, checks that error for every left-out feature in the three modes, and runs the programs of `tests/strict/native` that import none of them.

Not a flag, with the reason: there is no socket or time-zone code in the core (sockets are the separate `Http` library; the only time-zone code is `localtime_r` / `tzset` in `lib_typed.cpp`; only the task scheduler waits on descriptors, and it goes with `YLANG_WITH_NATIVE_TASKS`). The VM side of concurrency (`conc.cpp`, 2.7k lines) is called from `vm.cpp`, `methods.cpp`, `yrun.cpp` and `strict_rt.cpp`; leaving it out needs the checker to refuse `spawn`, `Task`, `Channel` first, so it is on the blocker list below.

## Sizes (Release, no LTO, x86-64, GCC 16)

| | full | mini |
|---|---|---|
| `libylang_core.so` | 15.47 MB | 13.72 MB (-11 %) |
| `ymm` | 0.747 MB | 0.708 MB |
| clean build, CPU time (6 jobs, no LTO) | 1141 s | 999 s (-12 %) |

The core is the VM, the strict checker and both emitters; the left-out modules are about a tenth of it. Most of what is left is the interpreter, the checker and the emitter, which a target without a C++ compiler does not need either: that is the next flag (see below).

## The runtime header of native programs

`include/ylang/strict_rt.hpp` is an umbrella. The parts (moved verbatim from the old file; line numbers are those of the old file):

| old lines | new file | holds |
|---|---|---|
| 1-1092, 1093-1291 | `strict_rt_core.hpp` | handles (`op`), errors, frames, ints with growth, output, strings, lists, shared cells (`Cp`, `Lst`, `OT`), range intervals, deep copy |
| 1292-1412 | `strict_rt_bridge.hpp` | the bridge lock, boxed VM values (`V`) |
| 1413-1633 | `strict_rt_fixed.hpp` | fixed-width numbers (`fx`) |
| 1634-1707 | `strict_rt_vmvals.hpp` | `bytes`, vectors, tuples of lists, `read_back` |
| 1708-1861 | `strict_rt_numunion.hpp` | `int | float` (`Num`), unions (`std::variant`), `vof` |
| 1862-2011 | `strict_rt_func.hpp` | cached functions, function values (`Fn`) |
| 2012-2045 | `strict_rt_opt.hpp` | enum helpers, `T | None` |
| 2046-2413 | `strict_rt_obj.hpp` | objects (`Obj`, `fmt_o`, `oeq`, `feq`, `dp`, ...) |
| 2414-2701 | `strict_rt_dict.hpp` | dicts, sets, tuple formatting (`dfmt`, `tget`, `CellFmt`) |
| 2702-2708 | `strict_rt_lstov.hpp` | the `Lst` overloads of `feq`, `deq`, `deep`, `vof` |
| 2710 | (include of `strict_native_rt.hpp`, now after `func`) | |
| 2712-2736 | `strict_rt_ffi.hpp` | `ffi_rt` |

Each part includes the parts and the standard headers it needs. The emitter (`src/transpiler/strict_emit_headers.cpp`) writes `strict_rt_core.hpp`, then every part that has a name in the program text (`src/transpiler/strict_emit_layers.inc`, written by `scripts/gen_emit_layers.py`: run it after changing a header), then the standard headers the program's own `std::` names need. A `std::` name the table does not know makes the program include the whole umbrella. `YMM_FULL_RUNTIME=1` forces the umbrella.

`scripts/strict_headers_check.py` is the test of that choice: it builds each program with its parts and with the whole header and compares the assembly of every function (`--quick`: only that it compiles, fast enough for all of `tests/strict/native`).

A small program can miss a part that a bigger one brings by accident. `scripts/strict_alone_check.py` looks for these: it writes about 6,000 programs that each use one type in one place, and compiles every different C++ text (three minutes with three jobs). Give it file names to check those programs instead.

When the C++ of the strict backend does not compile, `ymm -t` says so and builds the program with the older backend. The test suites set `YMM_NO_FALLBACK=1`, which turns that off, so that such a program still counts as a failure.

### Cost of the include lines (instructions in the compiler, `ymm -t` flags without a precompiled header)

| program | before | after |
|---|---|---|
| hello world | 3.80 G | 2.06 G |
| mid-size (`tests/strict/native/fuzzn_2_7.ymm`) | 3.91 G | 3.22 G |
| large (`apps/chess`) | 3.91 G | 3.59 G |
| `apps/bourse` | 3.91 G | 3.65 G |

The standard headers are most of it: `<string> <vector> <memory>` alone are 1.14 G, `<cmath>` 0.47 G more, `<functional>`, `<map>`, `<set>`, `<random>` 0.2-0.3 G each. The core no longer includes `<cmath>`, `<functional>`, `<map>`, `<set>`, `<unordered_set>` and `<random>` (the builtins `__builtin_fmod` and friends stand in; `msvc_compat.hpp` maps them for MSVC). A program that uses classes, dicts, unions and lists needs the rest, so the saving is large only for small programs.

## What a native program needs from `libylang_core`, and why there is no VM-free runtime yet

A hello world needs five symbols: `ys::out`, `ys::run_main`, `ys::raise_recursion`, `ys::max_depth`, and the marker `ys_rc_ERROR_...`. A program with lists, dicts, objects and strings adds the error raisers (`raise_key`, `raise_index`, ...), the slow path of integer arithmetic (`slow_bin`, `slow_cmp`, `ovf_bin`, `big_free`), `fmt_i`, `slab::refill`, the string and list methods (`sm::s_*`, in `strict_rt_methods.cpp`) and `throw_obj`. Library calls (`Os`, `Time`, a C++ library) add the boxed values: `ys::V::*`, `call_func`, `call_method`, `call_mod`, `get_mod`, `bytes_dup`, `vm_index`, `tl_*`, and the `ylt::` entry points of `lib_typed.cpp`.

The blockers, in the order they would be tackled:

1. **Errors.** `ys::raise` builds the VM's `LangError` (`errors.hpp`: the class hierarchy, codes, message tables) and `ys::Error` wraps it; printing an uncaught error goes through `diagnostics.cpp`. A native-only error type with the same hierarchy and texts is the first step.
2. **Big integers.** `slow_bin`, `slow_cmp`, `slow_clone`, `big_free` evaluate on the VM's `Value` / `BigInt` (`EvaluateConstBinary`). The arithmetic is separate from the interpreter (`fixed.hpp`, the bigint code) but sits in objects with `Value`.
3. **Boxed values (`V`).** A wrapper of the VM's `Value`: library calls, `bytes`, vectors, tuples of lists, fixed-width numbers across the bridge. A program with no VM library call never builds one, but the header names the type.
4. **Number and text formatting** (`fmt_f`, `fmt_i`, `str(float)`) shares code with the VM so that both print the same; it lives in `pystring`, `conv_parse` and `Value::toString`.
5. **`run_main`** starts the VM state the runtime still reads (`g_vmGcOff`, the module sources for error excerpts, the interpreter for library modules).
6. **Tasks** (`strict_task_rt.cpp`) use `conc_hook.hpp` and the VM's concurrency; the scheduler itself (`task_rt.cpp`) is independent but needs `ucontext`/assembly, `epoll` or `poll`, `mmap`, threads.
7. **Platform:** `dlopen` (FFI), `mmap` for stacks, `std::iostream`, `std::filesystem` in `Os`.

`strict_rt_methods.cpp` and `task_rt.cpp` include no VM header (the first calls `ys::raise`); the rest of `strict_rt.cpp` (1.7k lines) is the section list above (errors 42-243, VM arithmetic 243-436, boxed values 640-1123, bytes and vectors 1124-1292, program 1388+). The clean small step is to cut `strict_rt.cpp` along those lines into `strict_rt_base.cpp` (errors, output, strings, lists, slab, run_main without VM state) and `strict_rt_vm.cpp` (the rest), and build the first as a static library; it was not started here because (1) and (2) have to change first.

Leaving out the checker, the emitters and the VM themselves (what a target without a C++ compiler does not need) needs the same cut and is not started.
