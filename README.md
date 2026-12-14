# y--

![y--](https://github.com/user-attachments/assets/71d3098c-122f-46dc-8e58-dd65d92b0c03)

y-- is a scripting language with a bytecode VM written in C++. It reads like a high-level language. When you need more control, copies, references and constness are written out in the code (`$x`, `@x`, `const`) rather than guessed. I use it for games (it ships Raylib bindings), small simulations and terminal tools.

```
define function fib(n): {
   if n < 2: return n
   return fib(n - 1) + fib(n - 2)
}

define function main(): {
   let squares = [i * i for i in range(10)]
   println(squares)
   try: { println(squares[20]) } catch IndexError as e do: { println("caught:", e.message) }
   println(fib(20))
}
```

```
$ ymm fib.ymm
[0, 1, 4, 9, 16, 25, 36, 49, 64, 81]
caught: List index out of range
6765
```

The language itself is described in [BOOK.md](BOOK.md). The standard library has man pages under [Documentations/](Documentations), and [example programs/](example%20programs) has complete programs, from a Huffman tree to Raylib games.

## Install

### Prebuilt binaries

Every push to `main` publishes a [release](../../releases/latest) with:

| file | contents |
|---|---|
| `y_lang_linux.tar.gz` | `ymm` and `libylang_core.so` (x86-64) |
| `y_lang_arm.tar.gz` | the same for ARM64 |
| `y_lang_windows.exe` | a single executable |

On Linux, keep `ymm` and `libylang_core.so` in the same folder. `ymm` finds the library next to itself. For example:

```bash
mkdir -p ~/.local/lib/ymm && tar -xzf y_lang_linux.tar.gz -C ~/.local/lib/ymm
ln -s ~/.local/lib/ymm/ymm ~/.local/bin/ymm
```

On Windows, put the `.exe` in a folder on your `PATH`.

### With yenv

[yenv](https://github.com/phdgamer0/yenv) installs and updates y--, and sets up projects (`yenv init`, `yenv build`, `yenv run`). See its README.

### From source

You need CMake 3.16+ and a C++17 compiler (GCC, Clang or MSVC). On Linux, `libx11-dev` and `libxtst-dev` enable the `Events` module. Without them it builds as a no-op. The line editor used by the REPL (replxx) is downloaded during configuration.

```bash
git clone https://github.com/phdgamer0/y---lang.git
cd y---lang
cmake -B build_cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build_cmake --parallel
./build/release/ymm   # starts the REPL; type exit to leave
```

The binary and library end up in `build/release/`. Two CMake options:

- `-DYLANG_NATIVE=ON`: optimizes for your CPU (`-march=native`). The binary may not run on other machines.
- `-DYLANG_LTO=OFF`: turns off link-time optimization, so development builds link faster.

With Visual Studio's `cl` (a "Developer Command Prompt", `cmake -B b -G Ninja -DCMAKE_BUILD_TYPE=Release -DYLANG_LTO=OFF`) the VM, the compiler and the checker build and run the same programs as with GCC. `ymm -t` and the strict native backend do not: the C++ they generate uses GCC extensions, so with an MSVC build `ymm -t` stops with a message; use `ymm --emit-cpp` and build the file with GCC or Clang, or use a MinGW build of ymm.

## Usage

```bash
ymm program.ymm [args...]   # run a program; args go to main(args)
ymm                         # interactive REPL
ymm -c program.ymm          # compile to bytecode: program.ymc
ymm -c -h program.ymm       # compile to readable bytecode: program.yb
ymm program.ymc             # run compiled bytecode (.ymc or .yb)
ymm -t program.ymm          # transpile to C++ and build a native binary
ymm fix program.ymm         # apply the suggestions of the diagnostics (--dry-run to preview)
ymm explain E0012           # explain an error code, error type or lint; no argument lists them all
```

A program needs a `main()` function. Only declarations (functions, classes, variables, imports) may sit outside it.

`ymm` reports every syntax error in a file in one run, along with lint warnings (unused variables, unreachable code, misspelled names, and so on). Runtime errors show where they happened and the calls that led there. Every error type and lint has a code (`E0012`, `W0018`); `ymm explain <code>` describes it with an example and a fix. Diagnostics that know the correction show it as a `suggestion`, and `ymm fix` applies those to the file.

`print(...)` writes its arguments and stays on the line; `println(...)` ends the line.

`-t` writes `program.cpp` next to the source and builds it with the CMake tree that `ymm` was built from. It needs that source tree, so it does not work with the prebuilt binaries. It does not cover the whole language yet.

## Development

```bash
tests/run.sh              # run every tests/*.ymm, also as .ymc and .yb, and diff against .expected
tests/run.sh "" --update  # rewrite the .expected files after an intended change
```

| path | what |
|---|---|
| `src/lexer.cpp`, `src/parser.cpp` | source to AST, with error recovery |
| `src/linter.cpp`, `src/diagnostics.cpp` | lint warnings and error output |
| `src/compiler.cpp` | AST to bytecode |
| `src/vm.cpp`, `src/vm_ops.cpp` | the bytecode VM |
| `src/error_runtime.cpp`, `src/reflection.cpp` | built-in `Error` and `Enum` classes, class reflection |
| `src/transpiler/*.cpp` | AST to C++ (`-t`) |
| `src/stdlib/` | Math, IO, Time, Regex, FFI, Events and the other modules |
| `src/serialization.cpp`, `src/assembler.cpp` | `.ymc` and `.yb` formats |

## License

Copyright (c) 2026 Yazdan Samari. All rights reserved. See [LICENSE](LICENSE).
