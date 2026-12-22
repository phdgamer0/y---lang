# Calling C libraries: `extern` (FFI 1)

`extern` declares functions of a shared library (`.so`, `.dylib`, `.dll`) and calls them. No C++ wrapper, no compiler: the declaration is the only description C has, so
it is written in y-- types and checked. Design and reasoning: `docs/ffi-proposal.md` (the owner's decisions are recorded in its section 9). Tests: `tests/ffi/`.

```
import Ffi

extern "m" | "libm.so.6": {
   define function cos(x: float64) -> float64
   define function pow(x: float64, y: float64) -> float64
}
extern "c": {
   define function strlen(s: str) -> c_size
   define function getenv(name: str) -> str | None
   define function c_atoi(s: str) -> int32 as "atoi"      ~ the y-- name first, then the C symbol
}

define function main() -> None: {
   println(cos(0.0), strlen("héllo"), getenv("HOME") !== None)
}
```

## Syntax

* `extern "lib" [| "alt" ...] [as Name]: { define function f(params) -> T [errno] [as "symbol"] ... }`. The functions are `const` and sit in the scope of the block
  (like `import X from Y`). With `as Name` they are reached as `Name.f(...)`; use it when two libraries export the same name.
* `extern struct Vec2: { x: float32  y: float32 }`, with `packed(n):` or `align(n):` before the `{`; `extern struct Handle` (no body) is opaque: only pointers to it exist.
* A symbol or library that cannot be found raises `ImportError` when the block runs (program start for a top-level block), naming the library and the symbol.
* `extern` in a program built for a WASM target is a compile error (`S0055 ffi-unavailable-platform`, a SyntaxError in a dynamic file).
* The block is rewritten by the parser into ordinary tokens (a `let` that loads the symbol and a function whose body is the call), so checker, VM and native backend see
  normal functions; `FuncStmt::ffiKey` marks them.

## Types

Plain `int` and `float` are refused in an extern signature, in both modes (C `int` is 32 bits, y-- `int` is 64). In dynamic mode a plain int *value* is still accepted for an
`int32` parameter when it fits.

| y-- type | C type |
|---|---|
| `int8 int16 int32 int64`, `uint8 .. uint64`, `byte`, `float32`, `float64` | the exact C type |
| `c_char c_uchar c_short c_ushort c_int c_uint c_long c_ulong c_longlong c_ulonglong c_size c_ssize c_wchar c_float c_double` | the type of this platform (`c_long` is 32 bits on Windows); usable anywhere a type is |
| `bool` | `_Bool` |
| `str` | `const char *`: a borrowed UTF-8 copy for the call (a NUL byte raises `ValueError`); as a result it is copied at once (bad UTF-8 or NULL raises `ValueError`) |
| `str \| None` | NULL is `None` |
| `owned_str` (result) | `char *` the caller frees: copied, then freed with `free` or `-> owned_str free "name"` |
| `bytes` | `void *`: the buffer itself (the parameter binds by reference, so the callee's writes are visible; `const buf: bytes` is read only) |
| `ptr`, `ptr[T]`, `ptr \| None` | an address. `===` / `!==` and printing only (no arithmetic, ordering or `int(p)`); the checker refuses them. `Ffi.null` is NULL |
| `list[scalar]` | a temporary C array copied in; `@list[int32]` copies it back |
| `@T` (T scalar, bool, ptr, struct) | an out-parameter: pass `@name`; the callee's write is stored back |
| `extern struct` | by value, or by address with `@Vec2`; see below |
| `callback(a: ptr, b: ptr) -> int32 [retained]` | a function pointer; see below |
| `...` | C varargs; every variadic argument needs a fixed-width type (`int32(7)`) |
| `None` (result) | `void` |

`dict`, `set`, classes, unions other than `T | None` and `any` are refused (`S0051 ffi-type`).

### Structs

`extern struct Name: { ... }` makes a class with typed fields and a `__copy__`, so a struct value is copied on every binding like a C struct, and the C layout (natural
alignment, `packed(n)`, `align(n)`, nested structs, fixed arrays `m: float32[16]`) is computed from the declaration. By value it goes through libffi as the real C struct;
`@Vec2` passes the address of a temporary copy and stores the result back into the object. Not supported in version 1: unions, bit-fields, a packed or aligned struct *by value*.
Constructors take every field: `Vec2(1.0, 2.0)`. `Ffi.sizeof("Vec2")`, `Ffi.read_struct("Vec2", p, off)`, `Ffi.write_struct(p, off, v)` work on raw memory.
A struct must be declared before the block that uses it.

### Callbacks

A `callback(...)` parameter takes a `define function` or lambda with matching types; it is synchronous: the trampoline is freed when the call returns (`qsort`).
A library that keeps the pointer (event handlers) needs `retained`: make the callback object and pass its pointer.

```
let cb = Ffi.callback(handler, "(int32) -> None")
set_handler(cb.pointer)
...
cb.release()            ~ or let the object die: __destruct__ releases it
```

In dynamic mode a bare function for a retained parameter works and lives until the program ends; a strict program may not do that (`S0053`). Callback parameters and results are scalars,
bool, ptr and str (str only as a parameter). An error raised in a callback cannot unwind through C: it is stored, C gets a zero, and the foreign call re-raises it when it
returns. A callback called from a thread other than the one that made the foreign call prints `FFIError: the callback ... was called from a thread that does not own the
interpreter` and aborts the process.

### Threads and pinned handles

`Thread.start` threads and FFI (docs/concurrency.md). Native programs: the tasks of a program that calls C run on one worker (a library is not known to be thread safe), a `Thread.start` thread is an OS thread of its own, so a blocking C call in it does not stop the rest.
In the VM, an `extern` block that runs inside a `Thread.start` thread (or inside a task that thread spawned) *opens its library there*: the functions it declares are pinned to that thread, and a call from any other thread raises `ThreadAffinityError` (a child of `FFIError`: `catch FFIError` sees it, `ymm explain ThreadAffinityError`).
A declaration that was also bound outside a thread (a top-level block, the main program) is not pinned. Two threads that run the same function each open their own copy. Natively the same rule holds (since 1.5): a block inside a function binds when it runs, in the thread that runs it, and a call from another thread raises the same `ThreadAffinityError` with the same text (the thread names are `thread N` / `task N` in start order, as in the VM). A top-level block binds at program start on the main thread and is free everywhere. A function an `extern` block declares may be passed as a value natively (a nested function normally may not).
`tests/ffi/dyn_thread_affinity`.

### errno

`-> int32 errno` captures `errno` (Windows: `GetLastError()`) right after the call; read it with `Ffi.errno()` and `Ffi.strerror(n)`.

## The `Ffi` module

`import Ffi`: `alloc(n)`, `free(p)`, `offset(p, bytes)`, `sizeof("int32")`, `read_int8 .. read_float64`, `read_ptr` and `write_...(p, offset, value)` (one pair per scalar kind),
`read_bytes(p, n)`, `write_bytes(p, off, b)`, `cstr(p)`, `errno()`, `strerror(n)`, `callback(fn, sig)`, `read_struct`, `write_struct`, `null`. Memory from `Ffi.alloc` is
bounds checked and `ReferenceError` after `Ffi.free`; pointers from foreign code are used as given. (The proposal wrote `Ffi.read[int32](p, 0)`; the VM erases type arguments, so the
type is in the name.)

## Library names

`c` and `m` are portable aliases (`libc.so.6`/`libm.so.6`, `libSystem.B.dylib`, `ucrtbase.dll`; without a file of its own the process is searched). A bare name expands per platform
(`foo` -> `libfoo.so` / `libfoo.dylib` / `foo.dll`); a name with a path or a suffix is used as written. Alternatives with `|` are tried in order. Searched: the system loader
(`LD_LIBRARY_PATH`, `DYLD_LIBRARY_PATH`, `PATH`), `~/.yenv/lib`, and on Linux the highest `libfoo.so.N` in the usual library folders. Libraries stay open until exit.

## Safety

A wrong declaration crashes the process (as in `ctypes`); nothing can check it. The runtime checks argument types and ranges (`OverflowError`), NUL bytes, UTF-8 and NULL
results, and `Ffi.alloc` memory. The lint `ffi-raw-pointer` (`W0047`) warns about a call of an extern function that takes or returns a raw `ptr`, or is variadic, outside a class
method: keep such calls in a class that frees the resource in `__destruct__`. There are no `unsafe` blocks.

## Codes

`S0051 ffi-type`, `S0052 ffi-plain-number`, `S0053 ffi-callback`, `S0054 ffi-struct`, `S0055 ffi-unavailable-platform`, `S0056 ffi-call`, `W0047 ffi-raw-pointer`, error type
`FFIError` (E0072). `ymm explain <name>` has the texts.

## Build and platforms

libffi is optional at build time: `cmake -DYLANG_FFI=AUTO` (default: used when found by `pkg-config` or `find_library`), `ON` (a missing libffi is an error), `OFF`.
Without it `ymm` builds as before, the declarations still parse and check, and running an `extern` block raises `FFIError: this ymm was built without FFI support`; `tests/ffi/run.sh` then
skips. Linux: `libffi-dev`; macOS: the SDK or `brew install libffi`; msys2: `pacman -S mingw-w64-x86_64-libffi`. **MSVC: FFI is disabled** unless vcpkg's `libffi` is
found by `find_library` (`vcpkg install libffi:x64-windows` with the toolchain file); a vendored copy was not added (the build stays green without it). 32-bit Windows `stdcall` is not supported.

## Native backend (`ymm -t`)

A strict program that uses scalars, `bool`, `str`, `str | None`, `owned_str`, `ptr` and `@scalar` out-parameters is built natively: each function is a direct call through a
function pointer that `dlsym` finds when the program starts (the same `ImportError`, at the same point; a block inside a function resolves when it runs), and the `Ffi` module is the VM's own code. Not yet native (the
transpiler refuses with the reason; `ymm file.ymm` runs it in the VM): structs, callbacks, `bytes`, lists, varargs, `ptr | None`. `--ffi=link` (link-time binding) is not built.

## Generating declarations: y-ffi-gen

Writing `extern` blocks by hand is slow and a wrong signature crashes the process, so `tools/y-ffi-gen/y-ffi-gen.ymm` reads a C header and prints the declarations. It is a y-- program (strict mode, about 1600 lines: a tokenizer, a recursive descent parser for the declaration subset of C, a mapper to y-- types), not part of `ymm`, and it runs on the VM or built natively (`ymm -t tools/y-ffi-gen/y-ffi-gen.ymm -o y-ffi-gen`).

```
ymm tools/y-ffi-gen/y-ffi-gen.ymm -- <header.h | '<system.h>'> --lib <name> [--prefix X] [--only REGEX]
                                     [-I dir]... [-D NAME[=value]]... [-o out.ymm] [--cc compiler] [--dynamic]
```

* It runs the system C preprocessor (`$CC`, else `cc`, `gcc`, `clang`) with `-E -dD` and your `-I` / `-D`; so it needs a POSIX shell and a C compiler, and the macros are read from the same run.
* `--lib` is the name written in `extern "name":`. `--only REGEX` keeps the functions, constants and structs whose name matches (a system header needs it: `'<math.h>' --lib m --only '^(cos|sin|pow)$'`). `--prefix gl_` strips the prefix from function and constant names and keeps the C name in `as "gl_add"`. Without `--only` only the declarations of the header itself and of the headers in its folder are kept (not `<stdint.h>`).
* The output goes to stdout or to `-o`: the generated-file comment, `extern struct` declarations, one `extern "lib": { ... }` block, then the constants. It starts with `#mode=strict`, `#module` and `#public:` (a binding file is a module: it is imported, never run; docs/modules.md) and passes the strict checker. Use the names in a program with `import f, g, CONST from "bindings.ymm"`.
* `--dynamic`: no `#mode` line. C varargs functions are declared in both modes (`...`); in a strict file the checker types the variadic arguments, so each one needs a fixed-width number, `bool`, `str` or `ptr` at the call (`int32(7)`), and a plain `int` is refused.

What it maps (C to y--):

| C | y-- |
|---|---|
| `int`, `unsigned`, `short`, `long long`, `signed char`, `unsigned char`, `intN_t`, `uintN_t` | `int32`, `uint32`, `int16`, `int64`, `int8`, `uint8`, `intN`, `uintN` |
| `long`, `unsigned long`, `size_t`, `ssize_t`, `wchar_t`, `intptr_t`, plain `char` | `c_long`, `c_ulong`, `c_size`, `c_ssize`, `c_wchar`, `c_ssize`, `c_char` |
| `float`, `double`, `_Bool` / `bool`, `void` result | `float32`, `float64`, `bool`, `None` |
| `const char *`; `char *` parameter / result | `str`; `str` (comment: a buffer the callee writes is not `str`) / `str \| None` (comment: ownership) |
| `void *`, `T **`, pointer fields and results | `ptr`; a pointer result or parameter of a struct is `ptr[Name]` |
| `const T *` parameter / `T *` parameter (scalar) | `list[T]` / `@T` (both with a review comment) |
| `struct S *` parameter | `@S`, but `ptr[S]` when some function of the header returns an `S *` (a handle) |
| function pointer (also through a typedef) parameter | `callback(a0: T, ...) -> R` (comment about `retained`); as a field or result: `ptr` |
| `struct` (typedef'd or tagged, nested, `T x[N]`, `packed`, `aligned(N)`) | `extern struct` with the same fields; the `packed(1)` / `align(N)` attributes become `packed(1):` / `align(N):` |
| a struct that is only declared, or whose layout cannot be written | `extern struct Name` (opaque), with a comment when fields were skipped |
| `enum` | typed constants (`let const RED : int32 = 0`), not a y-- `Enum`: C enumerators are integers that cross the ABI, and `int32` passes to an `int32` parameter as it is |
| `#define N <integer expression / float / string literal>` | `let const N : int32 \| int64 \| float64 \| str`; the integer evaluator knows `+ - * / % << >> & \| ^ ~ ! && \|\|`, comparisons, casts, other macros and enumerators |

Skipped with a `~ y-ffi-gen: skipped ...` line (inside the extern block for functions, after it for macros): bit-fields and unions (the struct becomes opaque), flexible array members, `long double`, `_Complex`, `__int128`, `_Float128`, macros with parameters, expression macros that are not constants, integers beyond 63 bits, strings with `\x` escapes, inline or static functions with a body, variables (`extern int x;`: `extern` declares functions only), unknown type names (the rest of the header is still read), `sizeof` in a constant. `__attribute__((...))`, `__asm__`, `__extension__`, `restrict`, `volatile` are ignored; an `__asm__("name")` label becomes `as "name"`. `#pragma pack` is not followed (the output says so). Names that are y-- keywords get a trailing underscore (`in` becomes `in_ ... as "in"`); a leading `__` is stripped from parameter names.

The result is meant to be read: every guess (an array, an out-parameter, who frees a `char *`) is marked with `~ review:`. Tests: `tests/ffi_gen/run.sh` (header cases with expected files, `<math.h>` / `<string.h>` / `<stdlib.h>` checks, an end-to-end run of generated bindings against a built C library on the VM and native, and the tool built with `ymm -t`).
