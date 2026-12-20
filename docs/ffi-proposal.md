# FFI proposal: calling plain C functions from a shared library

Status: DECIDED and implemented as FFI 1 on 2026-12-20 (task D167; user documentation `docs/ffi.md`, tests `tests/ffi/`). Section 9 records the owner's answers; deviations of the implementation from the text below are listed under "Built differently" at its end. This file was the proposal of task D161.

Owner request: call C ABI functions from any shared library (`.so`, `.dylib`, `.dll`) without writing a C++ wrapper, like Python `ctypes` or Rust `extern "C"`.

## 0. Where we start

Three facilities exist today, and none of them is this one:

| Facility | What it does | Why it is not an FFI |
|---|---|---|
| `cppCompile(code, sample, args)` (book 14.13; checker `src/strict_check.cpp:530`) | compiles a C++ body with `g++` at run time | needs a compiler on the machine, takes seconds, untyped result, refused in strict (`S0013`) |
| native libraries, `liby-<name>.so` (`docs/libraries.md`) | C++ code written against `include/ylang/*.hpp`, loaded by `Interpreter::resolveImport` (`src/interpreter.cpp:2680-2745`: `dlopen` / `LoadLibraryA`, `dlsym("ylang_abi_stamp")`, `dlsym("YlangLoadModule")`) | every library is a C++ wrapper compiled against VM internals (`Value`, `ClassObject`, ...). One layout change breaks all of them, hence the ABI stamp (`docs/library-abi.md`, `include/ylang/abi.hpp`) |
| strict signature files (`ylib.json`, `src/strict_libs.cpp`) | give a native library typed rows such as `@Raylib.get_time() -> float` | they describe a wrapper; they do not make a foreign symbol callable |

The book already promises this feature: 14.13.5 says "once typed foreign functions exist they will replace it".

Pieces we can reuse:

- Fixed-width types `int8 .. uint64`, `byte`, `float32`, `float64` (`docs/fixed-width-proto.md`, `include/ylang/fixed_kinds.hpp`): the exact C scalar types, with `OverflowError` on a value that does not fit.
- `bytes` (`docs/bytes-type.md`, `BytesObject { std::vector<uint8_t> data; }`): a contiguous, mutable byte buffer. `<<engrave>> "file" as "name"` (`docs/macros.md`) already gives a `const bytes` constant, which is the natural way to embed a blob (a font, a shader) and hand it to a C function.
- Reference out-parameters `@x` (`"ref": true` in strict signature rows, `docs/libraries.md`).
- The signature row notation and the checker tables (`src/strict_sigs.cpp`, `src/strict_libs.cpp`): an FFI declaration can register rows in the same tables, so a foreign function types like a built-in.
- The native link line in `src/yrun.cpp:875-900`, which already links `-ldl -lm -pthread` and `libylang_core`.
- Generics (`docs/generics.md`): `Ffi.read[int32](p, 0)` uses the same `name[T](...)` explicit type-argument form that already exists for user functions (`first[int]([9])`).

## 1. Goals and non-goals

Goals

1. Call a function with C linkage from a shared library by declaring its signature in y--. No C++ compiler needed to use it; no VM headers.
2. Typed. The declaration is the only metadata C has, so it is mandatory in both modes (section 2). In strict mode the call is checked at compile time and the native backend emits a direct call.
3. Same behaviour in the VM and the native backend (same errors, same text), as for every other feature.
4. A foreign library survives a ymm upgrade: no ABI stamp, no rebuild.
5. Callbacks (`qsort`, window callbacks) in a safe, bounded form.
6. A library written in y-- (`kind: ymm`) can wrap a C library completely, with classes and `__destruct__`, so a `ylib.json` library can be pure y-- plus a system `.so`.

Non-goals (v1)

- Calling C++ directly (name mangling, templates, exceptions, `std::string`). C++ is reachable only through its `extern "C"` functions. The C++ ABI is compiler-specific; nothing portable can be built on it.
- Parsing C headers inside `ymm`. Proposed as a separate optional tool (2.6).
- Making foreign code safe. The runtime checks what it can (5.3). A wrong signature or a stale pointer crashes the process, as in `ctypes`.
- Loading libraries in WASM (section 7).
- Exporting y-- functions as a C library (the reverse direction).

## 2. Declaring foreign functions

### 2.1 Proposed syntax

A new statement `extern "<library>": { ... }` holding signature-only function declarations. Parameters use y-- type names; there is no body.

```
extern "m": {
   define function cos(x: float64) -> float64
   define function pow(x: float64, y: float64) -> float64
}

extern "c": {
   define function getpid() -> int32
   define function strlen(s: str) -> uint64
   define function c_atoi(s: str) -> int32 as "atoi"       ~ y-- name first, then the C symbol
}

define function main() -> None: {
   println(cos(0.0), getpid() > 0, strlen("héllo"))        ~ 1.0 true 6
   println(pow(2.0, 10.0) === 1024.0)
}
```

Rules:

- The functions are visible in the scope of the `extern` block and are `const` (owner rule for imported functions, imports scoped to their block). They cannot be reassigned or redefined.
- `as "symbol"` renames: the y-- name is free, the C symbol is the string. Without it the C symbol is the y-- name.
- `extern "lib" as L: { ... }` gives a namespace: `L.cos(...)`, like `import Math`. Recommended when two libraries both export `init`. Without `as` the names go straight into scope, like `import X from Y`.
- A symbol missing in the library raises `ImportError` when the block is executed (VM) or at program start (native), naming the library and the symbol, not at the first call. Fail early.
- The block may sit in a `.ymm` library file (`kind: ymm`); `import` of that file exposes the names the file defines, as for any ymm library.

Alternatives considered and rejected: a new `foreign` keyword (same effect, `extern` is the word C, C++ and Rust users know); decorating normal functions (`@extern("m") define function ...`; y-- has no decorators); one `extern` per function (noisy).

### 2.2 Library name resolution

The string is a logical name, resolved at load time in this order (first hit wins):

1. an explicit path (contains `/` or `\`, or ends in `.so`, `.dylib`, `.dll`): used as written (relative to the program's folder, then the current directory);
2. platform expansion of a bare name `m`: Linux `libm.so`, macOS `libm.dylib`, Windows `m.dll`;
3. the system loader search (`dlopen(name)`: `LD_LIBRARY_PATH`, `rpath`, `ld.so.cache`; macOS `DYLD_*` and framework paths; Windows `LoadLibraryA` with the application directory and System32);
4. `./`, `build/` and `~/.yenv/lib/`, the places `resolveImport` searches today (`src/interpreter.cpp:2680`).

Versioned names. On Linux the unversioned `libfoo.so` is a development symlink that often does not exist on user machines (only `libfoo.so.6` does). So a name may list alternatives, tried in order:

```
extern "libm.so.6" | "libm.dylib" | "ucrtbase.dll": { ... }
```

Recommendation: the `|` alternative list is the only versioning mechanism in v1, plus two built-in aliases `c` and `m` for the C runtime and math library on each platform (`libc.so.6`/`libm.so.6`; `libSystem.B.dylib`; `ucrtbase.dll`) so the examples above are portable. Anything else the author spells out. A library handle is opened once per program and never unloaded, which keeps function pointers and callbacks valid.

Per-platform names: `<<ifdef>>` and `-D` (`docs/macros.md`) already choose text per platform before parsing, and `extern` names are needed before the program runs, so v1 adds no new mechanism.

### 2.3 Strict mode

Typed signatures are mandatory in both modes, so strict mode adds checking, not syntax.

- Every parameter and the result must be a type from the FFI table (section 3). `any`, `list` of an unsupported element, `dict`, a user class are compile errors (`ffi-type`) with a help line naming the C types to use.
- Plain `int` and `float` are refused in an `extern` signature, with the help "use int32 or int64 (C `int` is 32 bits, y-- `int` is 64 bits)". This is the main source of `ctypes` bugs and costs nothing to forbid (owner question 7).
- A call is checked like any strict call (`src/strict_calls.cpp`): argument types by the declared types, the result has the declared type, and fixed-width rules apply (an `int32` parameter takes an `int32`; a literal such as `5` converts if it fits).
- The block registers rows in the checker tables in the `ylib.json` notation (`@cos(float64) -> float64`), so the language server, `--dump-types` and the diagnostics work unchanged.
- Native backend: no wrapper, direct call (5.2).

### 2.4 Dynamic mode

The declaration is still typed (C has no other source of truth) but the call site is not checked before the run. At run time the VM converts each argument by the declared type and raises:

- `TypeError` for a value of the wrong kind (`strlen(5)`: `strlen() parameter 's' needs a str, got int`);
- `OverflowError` for a number that does not fit (the fixed-width text, `int32 does not fit ... (-2147483648 to 2147483647)`);
- `MissingArgumentError` / `TooManyArgumentsError` as for any function.

In dynamic mode a plain `int` is accepted for any integer parameter if it fits, and a `float` for a float parameter (convenient for scripts; same range check). The result is returned as the declared fixed-width kind (`typeof` says `int32`), so the type stays visible.

### 2.5 Calling convention

`cdecl` (the platform C convention) on every supported platform. 32-bit Windows `stdcall` is not supported (section 7). On x64 Windows and on Unix the platform has one convention.

### 2.6 Optional: header-to-declaration tool

Not in `ymm`. A separate script `y-ffi-gen` (Python, in the style of `y-lib-raylib/gen/generate.py`, which already turns raylib's API description into `src_gen/`) reads a C header with a real parser (`clang -Xclang -ast-dump=json`, or `pycparser` on preprocessed text) and writes a `.ymm` file with an `extern` block and `extern struct` declarations. It handles functions, scalar typedefs, enums, structs and plain integer macros; it skips what it cannot map and lists it. Reason to keep it out of the compiler: headers need the preprocessor and platform defines, and a y-- program should not depend on `clang` being installed. The generated file is reviewed and committed, as the raylib generation is today.

## 3. Type mapping

### 3.1 Scalars

| y-- type | C type | notes |
|---|---|---|
| `int8 int16 int32 int64` | `int8_t ... int64_t` | exact; C `char`, `short`, `int`, `long long` are these on all supported targets |
| `uint8 uint16 uint32 uint64`, `byte` | `uint8_t ... uint64_t` | `byte` is `uint8` (fixed-width ruling) |
| `float32`, `float64` | `float`, `double` | no promotion except in varargs (3.8) |
| `bool` | `_Bool` (1 byte) | a result byte other than 0 or 1 reads as `true` |
| `c_long`, `c_ulong`, `c_size`, `c_ssize`, `c_wchar` | `long`, `unsigned long`, `size_t`, `ssize_t`, `wchar_t` | aliases with the platform width (`long` is 32 bits on Windows, 64 on LP64), chosen by the compiler per target so one source works everywhere |
| `None` as result | `void` | |

A C `enum` is its underlying integer type, written explicitly (usually `int32` or `uint32`); the header tool also writes a y-- enum. This is the rule library enums already follow in strict code ("a library enum is its `int`", `docs/libraries.md`). `uint64` results keep all 64 bits (the fixed value stores a zero-extended 64-bit integer).

### 3.2 Text: `str`

- In (`const char*` parameter): `str` is passed as a pointer to its NUL-terminated UTF-8 bytes, valid for the call only. Borrowed; nothing to free. A string with an embedded `\0` raises `ValueError` ("a str passed to C may not contain a NUL byte"). A function that writes into the buffer takes `bytes` (3.3), not `str`.
- Out (`const char*` result): `str` copies at once (UTF-8 decode; invalid UTF-8 raises `ValueError` naming the first bad byte index, the text of `bytes.to_str()`). The pointer stays the library's (`getenv`, `strerror`, `SDL_GetError`).
- Out, caller must free (`malloc`ed `char*`): result type `owned_str`, optionally with the free function: `-> owned_str free "free"` (default `free` of the C runtime). The runtime copies, then calls it. (Owner question 5.)
- NULL: `str` result raises `ValueError` on NULL; write `-> str | None` and NULL becomes `None`. A parameter `str | None` passes `None` as NULL.
- Wide strings (`wchar_t*`): not in v1; use `bytes` and encode by hand. Windows `...W` functions are the first need (phase 5).

### 3.3 Byte buffers

Use the existing `bytes` type: its storage is contiguous and mutable.

- Parameter `bytes` (C `void*`, `uint8_t*`, `char*`): the call passes `data()`. Borrowed for the call; the callee may read and write `length(b)` bytes and the change is visible afterwards. C has no length, so the author passes it as a separate `c_size` argument (`read(fd, buf, length(buf))`). A `const` parameter (`const buf: bytes`) documents read-only use and lets a const `bytes` (an `<<engrave>>` constant) be passed; a const `bytes` passed to a non-const parameter is a `ConstError`.
- The object is locked for the duration of the call (the `isLocked` bit of `Value` exists, `docs/fixed-width-proto.md` layout), so a callback that appends to it raises instead of invalidating C's pointer.
- A `bytes` result is refused (the length is unknown). A function returning a buffer returns `ptr`, and the author reads it with `Ffi.read_bytes(p, n)` (3.4).
- Other element types: `list[float32]` and friends cost 32 bytes per element in the VM (every `Value` is 32 bytes, the reason `bytes` exists), so a `list[T]` parameter is converted by copy into a temporary C array (and copied back when the parameter is `@`). Adequate for small arrays (matrices, vertex lists); bulk data goes through `bytes`. No new buffer type in v1 (owner question 6).

### 3.4 Pointers and handles

New primitive type `ptr` (opaque machine address) and `ptr[T]` (typed, checked in strict mode):

- `ptr` holds a `uintptr_t`; `None` converts to NULL, so `ptr | None` is the nullable form. No arithmetic, no `int(p)`, no ordering; `===` / `!==` compare addresses, `p === None` tests NULL. `typeof(p)` is `"ptr"`, printing gives `ptr(0x55d0c0de)`.
- Value layout: a new fixed-width kind (`FW_PTR`) in the `fw` byte, no heap, `Value` stays 32 bytes (the "one tag, a kind byte" reasoning of the fixed-width prototype). Native: `uintptr_t`.
- `ptr[T]` (`ptr[int32]`, `ptr[Vec2]`) lets the checker keep handles apart and lets `Ffi.read` know the element type; at run time it is a `ptr`. In dynamic mode no pointer type is checked.
- Opaque C structs (`sqlite3*`, `SDL_Window*`) are declared as types with no fields:

```
extern struct SDL_Window                       ~ opaque: only pointers to it exist
extern "sdl3": {
   define function SDL_CreateWindow(title: str, w: int32, h: int32, flags: uint64) -> ptr[SDL_Window] | None
   define function SDL_DestroyWindow(w: ptr[SDL_Window]) -> None
}
```

  Passing a `ptr[SDL_Renderer]` where a `ptr[SDL_Window]` is wanted is a strict error.
- Unsafe memory helpers in a small module `Ffi`: `Ffi.alloc(n) -> ptr`, `Ffi.free(p)`, `Ffi.sizeof[T]() -> c_size`, `Ffi.read[T](p, offset) -> T`, `Ffi.write[T](p, offset, v)` (scalar and struct `T`), `Ffi.read_bytes(p, n) -> bytes` (copy), `Ffi.cstr(p) -> str`, `Ffi.null`. Small on purpose: most programs only pass handles around.
- Lifetime: a `ptr` is a number; the VM owns nothing it points to. A y-- class wrapping it frees it in `__destruct__` (destruct at scope exit, ruling 2026-12-14): exactly the RAII pattern the C++ libraries use today (`Texture` unloads itself), and the way to expose a C library safely (section 6).

### 3.5 Structs

Declaration, C layout by default:

```
extern struct Vec2: { x: float32  y: float32 }
extern struct Color: { r: byte  g: byte  b: byte  a: byte }
extern struct Texture2D: { id: uint32  width: int32  height: int32  mipmaps: int32  format: int32 }
extern struct Packed: packed(1): { tag: uint8  value: uint32 }
extern struct Matrix4: { m: float32[16] }
```

- Layout: fields in order with natural alignment; size rounded up to the largest alignment (System V and Win64 agree for these types). `packed(n)` and `align(n)` as shown. A field may be another `extern struct` or a fixed array `T[n]`. Bit-fields, flexible array members and unions are not expressible in v1 (a union is read through `Ffi.read` on a buffer; phase 5).
- Representation: a struct value is a record object over raw C bytes. VM: `StructObject : HeapObject { std::vector<uint8_t> raw; const StructInfo *info; }`; a field read or write goes to the offset with the fixed-width range checks (`v.x = 1.5` stores a float32, `v.r = 300` raises `OverflowError`). Assignment and passing copy it (`__copy__` rule; no shared elements, since fields are scalars or nested structs). Constructor: `Vec2(1.0, 2.0)` or by name `Vec2(x: 1.0, y: 2.0)`. One representation serves by-value and by-pointer use.
- By value (parameter or result `Vec2`): libffi describes it with an `ffi_type` of two floats; the native backend emits the real C struct. This matters: raylib's `DrawCircleV(Vector2, float, Color)` and `LoadTexture(...) -> Texture` are by value, and the ABI differs (SysV classifies small structs into registers; Win64 passes anything over 8 bytes by hidden pointer). libffi implements both; hand-written thunks do not (5.1).
- By pointer: a parameter declared `v: @Vec2` is a reference out-parameter (3.7): the address of the struct's raw bytes is passed (in and out, no copy). A read-only pointer parameter is declared `const v: @Vec2`; the call still passes `@v` and the callee must not write (not checked). A pointer to foreign memory is `ptr[Vec2]`, read out with `Ffi.read[Vec2](p, 0)` (copy).
- The compiler computes `size` and `offset` of each field. There is no header in sight, so a layout declared wrong is the author's bug; the header tool (2.6) takes the numbers from the C compiler (`offsetof`) and writes optional `size(8)` assertions that a generated C test checks. `ymm` itself cannot verify against the real struct (documented limit).

### 3.6 Arrays as parameters

`T*` plus count is the C idiom. The declaration says which form is meant: `bytes` for byte data (3.3); `xs: list[float32]` for a temporary C array copied in (read only; `xs: @list[float32]` copies back after the call); `ptr` plus `Ffi` for anything else. A NULL-terminated string array (`char **argv`) is the parameter type `cstrv` (a `list[str]`, copied in, NULL appended). No other special cases.

### 3.7 Out-parameters

C writes results through `T*` (`int *width, int *height`). Reuse the reference out-parameter rule (`@T`, `"ref": true`): declare `w: @int32`; the call passes `@w`, and the checker already requires a writable variable there (`KitTest.Divmod(17, 5, @rem)`). VM: the current value goes into a temporary, its address is passed, and the result is stored back range-checked into the declared kind. Native: a local and its address, no copy. Supported out types: scalars, `ptr` (`T **out`), structs. `char **out` is not supported (ownership unclear): use `ptr` and `Ffi.cstr`.

```
extern "sdl3": {
   define function SDL_GetWindowSize(w: ptr[SDL_Window], width: @int32, height: @int32) -> bool
}
let w: int32 = 0
let h: int32 = 0
SDL_GetWindowSize(win, @w, @h)
```

### 3.8 Varargs

`printf`-style functions need the argument types at each call, and the ABI differs (SysV sets `al` to the vector register count; Apple arm64 passes variadic arguments on the stack). Declaration: `define function printf(fmt: str, ...) -> int32`. At the call every variadic argument needs an explicit fixed-width type (`printf("%d %s\n", int32(7), "x")`), because C promotes `float32` to `float64` and small ints to `int` and y-- cannot guess. Strict mode refuses plain `int`/`float` there; dynamic mode takes them as `int64`/`float64` (right for `%lld` and `%f`, wrong for `%d`; documented). libffi has `ffi_prep_cif_var` for this. Calls with varargs are flagged by the lint (5.3), since a wrong format string is memory-unsafe.

### 3.9 `errno` and the last OS error

Functions set `errno` (Windows also `GetLastError`). A declaration may add the marker `errno`: `define function open(path: str, flags: int32) -> int32 errno`. After such a call the runtime reads `errno` at once (before the VM runs other code that can change it) and keeps it for `Ffi.errno()` and `Ffi.strerror(n)`; on Windows `Ffi.last_error()`. A marker instead of always capturing: two TLS reads per call are cheap but not free in a hot loop (owner question 8).

### 3.10 Not mapped

`long double`, `_Complex`, SIMD vector types, bit-fields, `va_list` parameters, K&R functions: a compile error "type not supported by the FFI" rather than a guess.

## 4. Callbacks

### 4.1 Syntax

A callback parameter has a function type; a y-- function with exactly that signature passes there:

```
extern "c": {
   define function qsort(base: ptr, n: c_size, size: c_size,
                         cmp: callback(a: ptr, b: ptr) -> int32) -> None
}

define function by_int(a: ptr, b: ptr) -> int32: {
   let x: int32 = Ffi.read[int32](a, 0)
   let y: int32 = Ffi.read[int32](b, 0)
   if x < y: { return int32(-1) }
   if x === y: { return int32(0) }
   return int32(1)
}
qsort(buf, 10, 4, by_int)
```

The argument must be a `define function` or lambda whose parameter and result types equal the callback type (strict: compile error `ffi-callback-type`; dynamic: `TypeError` at the call). Types follow section 3 (no `str` results). Result `None` is `void`.

### 4.2 Capturing functions and `user_data`

C APIs carry a `void *user` for context. A function that captures variables (`docs/closures.md`) is passed through an explicit callback object, because a C function pointer cannot carry state:

```
let cb = Ffi.callback(handler, "(ptr, int32) -> None")     ~ owns the trampoline and keeps the closure alive
SDL_AddEventWatch(cb.pointer, user)
...
cb.release()                                                 ~ also done by __destruct__ at scope exit
```

The parameter form of 4.1 is sugar for "create, pass, release when the call returns": right for synchronous callbacks (`qsort`). A callback the library keeps after the call returns (event watches, audio streams, `atexit`) needs the object form, because otherwise the trampoline is freed under the library. The declaration marks such parameters `retained`: `cb: callback(...) retained`; strict code then refuses a bare function there. (Owner question 9.)

### 4.3 Trampolines

- VM: a libffi closure (`ffi_closure_alloc` / `ffi_prep_closure_loc`) bound to a `FunctionObject`. When C calls it, the handler converts the C arguments to `Value`s by the declared types, calls the VM, and converts the result back. This is the same job the kit's `Caller` already does for `function` parameters (`docs/libraries.md`: a function value passed to a library is a callable the library can call).
- Native strict: a non-capturing function passes its own address through a generated `extern "C"` thunk (one static function per function and signature, zero cost). A capturing closure uses a fixed pool of pre-generated thunks, each bound to one closure slot (64 slots per signature; `callback slots exhausted` after that).
- W^X: libffi closures need memory that is writable then executable; macOS hardened runtime and some SELinux profiles refuse it. libffi handles macOS (`MAP_JIT`) and Linux (double mapping), but it is a known risk. The fixed thunk pool has no such problem, which is why native uses it.

### 4.4 Threads

State is task-local (`docs/concurrency-proposal.md`; one worker in 1.0, and the VM has `thread_local` recursion guards). Rule: a callback runs only on the thread that called the foreign function. Synchronous callbacks (`qsort`, enumerators) are fine. A callback from a library's own thread (audio, network) cannot enter the interpreter. v1: the trampoline compares thread ids; a foreign-thread call prints `FFIError: callback 'handler' was called from a thread that does not own the interpreter` and aborts (there is no y-- frame on that thread to raise into). This matches the owner's answer in the concurrency proposal that thread-affine FFI belongs in `Thread.start` (phase B): later, a callback registered on a `Thread.start` thread runs on that thread's own interpreter state. Until then libraries that need foreign-thread callbacks (SDL audio, miniaudio) keep their C++ wrapper that queues data.

Thread-affine libraries (OpenGL contexts, GUI toolkits that need their creating thread): in 1.0 everything runs on one thread, so this works. With workers, the FFI call is pinned to the thread that opened the library, the same way `FileStream` is task-local (owner answer in the concurrency proposal). A block attribute `main_thread` is reserved for that.

### 4.5 Errors in a callback

A y-- error cannot unwind through C frames (C is not compiled with unwind tables everywhere; Windows SEH differs). The trampoline catches it, stores it as pending, returns zero to C, and when the foreign call returns the runtime raises the stored error in the calling y-- frame with its original trace; a second error in the same call keeps the first. This is the policy the kit bridge uses today ("an error raised in it passes through the library back to the program").

## 5. Implementation

### 5.1 VM

New: `src/ffi.cpp`, an `ExternBlock` statement node (parser, compiler), the `ptr` fixed kind, `StructObject`, a `CALL_FFI` opcode resolved to `ForeignFunction { void *sym; FfiSig sig; ffi_cif cif; }`. The `.ymc` and `.yb` formats get a new constant record for the extern table (no version bump, as for `BYTES`).

Three ways to make the machine-level call:

| Option | What it is | Pros | Cons |
|---|---|---|---|
| A. libffi | generic `ffi_call` from a prepared `ffi_cif`; closures for callbacks | all ABIs: x86-64 SysV and Win64, arm64 (Linux and Apple, variadics), structs by value, varargs, closures. Used by CPython `ctypes` and many others. MIT licence | external dependency; closure memory (W^X); MSVC needs a port or vcpkg |
| B. generated thunks | C++ templates for a fixed set of signatures; the "register trick" of calling through `int64 (*)(int64 x6, double x8)` | no dependency | wrong on Win64 (registers are positional), no structs by value, no varargs, `float32` needs bit casts, Apple arm64 variadics break, no callbacks without assembly |
| C. dyncall | smaller call and callback library, ISC licence | small | less maintained, weaker MSVC support, fewer targets than libffi |

Recommendation: A, as an optional dependency: CMake option `YLANG_FFI`, ON when `libffi` is found (`pkg-config`); Linux packages it, macOS ships it in the SDK, MSVC gets it from `vcpkg`. A vendored copy under `third_party/libffi` (MIT allows it) is the fallback for MSVC and reproducible builds. Without libffi `ymm` builds as today and an `extern` block raises `FFIError: this ymm was built without FFI support`.

Speed: an `ffi_call` with marshalling costs about 50-100 ns (estimate, to be measured in phase 1); a thunk about 5 ns. 10 000 calls per frame is 1 ms: acceptable. If needed, add direct thunks for the ten commonest scalar signatures (`(f64)->f64`, `(i32)->i32`, `(f64,f64)->f64`) behind the same interface: an optimisation after measuring, not part of the design.

### 5.2 Native backend

The strict native backend (`src/transpiler/strict_emit.cpp`, driven by `src/yrun.cpp`) emits C++, so an extern block becomes C declarations in an `extern "C"` block, and a call is a direct call. Two linking models:

- Link time (`-lm`, `-lSDL3`): a direct call or a PLT call; libm intrinsics can inline. The `-l` / `-L` flags are added to the command at `src/yrun.cpp:875-900`. A missing library becomes a link error at compile time instead of a run-time `ImportError`.
- Run time (`dlopen` / `dlsym` at program start, function pointers): the same behaviour as the VM (same name resolution, same alternatives, same early `ImportError`), no link flags, and the binary runs where the library is newer or elsewhere. Cost: one indirect call.

Recommendation: run-time loading is the default in both backends (identical behaviour is a rule in this project); `--ffi=link` selects link time for programs that want inlined libm. `extern "c"` and `extern "m"` may always link directly (always present). The old (non-strict) native backend refuses FFI with a reason, as it does for `bytes`; a dynamic program runs in the VM.

Conversions: scalars as they are, `str` as the strict runtime string's `c_str()`, `bytes` as `data()`, `@int32` as the address of the local, a struct as the generated C struct, `ptr` as `uintptr_t`. No `Value` appears: the call costs what it costs in C.

### 5.3 Memory safety

What the runtime checks:

- every scalar argument against its declared type (`OverflowError`), `str` NUL bytes and UTF-8 results, struct field names and `T[n]` lengths, element types of `list` and `bytes` copies;
- symbol existence and library loading (early `ImportError`);
- `Ffi.read`/`Ffi.write` on memory from `Ffi.alloc` (an allocation table keeps `{base, size}`): bounds checked, `ReferenceError` after `Ffi.free`. Pointers that came from foreign code are not in the table and are not checked;
- a `bytes` argument is locked during the call (3.3).

What it cannot check (documented as unsafe): a wrong signature in the declaration (the commonest bug: stack or register damage, a crash far away), a pointer the library invalidates, a length that does not match its buffer, a format string, a callback stored past its lifetime, races in foreign threads, a library that calls `exit`.

Marking unsafe, in recommended order:

1. Documentation and `ymm --explain ffi` (the `src/explain_text.cpp` pattern used for `cpp-compile`).
2. A lint warning `ffi-raw-pointer` (`src/linter.cpp`) for calls that pass or receive `ptr` or use varargs outside a class method. Plain scalar functions (`cos`) never trigger it.
3. Optional later: a required `unsafe: { ... }` block around such calls in strict files (compile error outside it). It makes the dangerous places greppable but costs a keyword and a node. (Owner question 4.)

Crashes in foreign code. `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGABRT` inside foreign code end the process; recovery is not possible (unknown C state) and must not be faked. The existing crash handler (`src/crash_trace.cpp`) already prints a y-- trace on a fatal signal; extend it with "inside foreign function `SDL_CreateWindow` (library `libSDL3.so.0`)", taken from a thread-local "current foreign call" record (name and library, two stores per call). That turns an anonymous crash into a diagnosable one at almost no cost. Windows: the same through a vectored exception handler. No `sigsetjmp` recovery in v1.

Exceptions crossing the boundary: y-- errors never cross C frames (4.5). A C++ exception or `longjmp` through an `extern "C"` call is undefined behaviour in C++ and not detected; documented. A foreign `exit()` runs `atexit` handlers and our destructors in unspecified order; documented.

## 6. Relation to the native-library system (y-lib-kit, `ylib.json`)

### 6.1 What stays

C++ libraries that expose y-- objects and use VM internals (`ClassObject`, `Caller`, `Value`) keep the kit and the ABI stamp: `y-lib-json`, `y-lib-httplib` (C++ header library), `y-lib-opennn`, `y-lib-qrgen`, `y-lib-tui`, the DSP and mixing code of `y-lib-audio`, and the OpenSSL-independent code of `y-lib-crypto`. Nothing changes for them.

### 6.2 What FFI can replace

A binding needs no C++ wrapper when the foreign API is plain C with a stable ABI and the y-- objects on top can be written in y--. The model is a `kind: ymm` library (supported today: `ylib.json` with `kind: ymm`, installed to `~/.yenv/lib/ymm/<name>/`, typed from its own source) containing an `extern` block and thin `define class` wrappers with `__destruct__`:

```
~ raylib.ymm (generated; sketch)
extern struct Vector2: { x: float32  y: float32 }
extern struct Color: { r: byte  g: byte  b: byte  a: byte }
extern struct Texture2D: { id: uint32  width: int32  height: int32  mipmaps: int32  format: int32 }
extern "libraylib.so.6" | "libraylib.dylib" | "raylib.dll": {
   define function InitWindow(w: int32, h: int32, title: str) -> None
   define function LoadTexture(path: str) -> Texture2D
   define function UnloadTexture(t: Texture2D) -> None
   define function DrawTextureV(t: Texture2D, pos: Vector2, tint: Color) -> None
}
define class Texture: {
   #public:
      define function __construct__(path: str) -> object: { let self.t: Texture2D = LoadTexture(path) }
      define function __destruct__() -> None: { UnloadTexture(self.t) }
   #protected:
   #private:
}
```

Estimate from the repos under `/home/phd/Desktop/CppStuff/Projects/y--lang/`:

| Library | Today | Moves? | Why, what stays |
|---|---|---|---|
| `y-lib-raylib` (150 rows in `ylib.json`; `src/*.cpp` about 2.2 kLOC by hand, `src_gen/*.cpp` about 3.3 kLOC generated by `gen/generate.py`) | C++ wrapper objects over raylib (a C API) | about 85-90% of the call surface: every function with scalar, `str`, small struct and `ptr` arguments. `gen/generate.py` already reads the API description; its backend would emit `.ymm` instead of C++. Stays C++: audio-stream callbacks (foreign thread), `Mesh({...})` uploads from y-- lists (works through `list[float32]` copies, slower), nothing else of note. Raygui's `bool*` and `char*` buffers map to `@bool` and `bytes`. Gain: a raylib upgrade is a regeneration, no ABI stamp, no compile on install. Cost: a by-value struct call through libffi is about 10x slower than the C++ wrapper call (about 0.1 us against 0.01 us, estimate): fine at 60 fps, not for 1M `DrawPixel` calls per frame (use `Image` and `bytes`) |
| `y-lib-sdl3` (274 rows; `src/*.cpp` about 2.3 kLOC) | wrapper over SDL3 (C) | about 80%: windows, renderer, surfaces, most events (`SDL_Event` is a union: `Ffi.read` on a buffer, phase 5). Stays C++: audio callbacks (foreign thread), parts of the GPU API with big structs of pointers |
| `y-lib-audio` (52 rows; 2.4 kLOC) | own DSP and file code over miniaudio | about 15%: the device layer only; the engine and DSP are the library's own C++ code |
| `y-lib-ncurses` (no `ylib.json` yet) | planned ncurses wrapper | about 95%: plain C, `WINDOW*` handles (`ptr`), varargs (`mvprintw`) |
| `y-lib-crypto` (58 rows), `y-lib-httplib`, `y-lib-json`, `y-lib-opennn`, `y-lib-qrgen`, `y-lib-tui` | own C++ code, header libraries, templates | 0%: no C ABI to call, or the C++ is the library |

Summary: of the 9 libraries that have a `ylib.json`, 2 (raylib, sdl3) would move most of their surface, 6 stay C++, and `y-lib-ncurses` would start as FFI. By signature rows about 380-400 of 670 rows (raylib and sdl3 at 80-90%) become pure declarations. The real gain is for new bindings: sqlite3, zlib, libcurl, GLFW, libuv. Binding a C library drops from "write and build a C++ module for three platforms" to "write or generate a text file".

Coupling: an FFI library needs no `abi`, no `cpp` build, no compiler. Its `ylib.json` is `kind: ymm` plus a new key `native` listing the system libraries it needs per platform (`"native": {"linux": ["libraylib.so.6"], "windows": ["raylib.dll"]}`), so `yenv install` can warn about a missing system package. Signatures come free: the checker types a `.ymm` library from its source, which includes its `extern` rows.

Speed note: a strict program using such a library builds natively with direct calls, faster than today's kit bridge, which goes through the VM value bridge (`docs/libraries.md`, "The strict native backend"). Raylib and SDL loops gain from this.

### 6.3 The shared library itself

`yenv install` could also fetch the platform's `.so` (a table in `ylib.json`) but should not in v1: system packages (`apt`, `brew`, `vcpkg`) are the normal source; the `native` key tells the user which to install. Later: `native.fetch` with URL and SHA-256.

## 7. Platforms

| Target | Library name | ABI | Notes |
|---|---|---|---|
| Linux x86-64, arm64 | `libX.so[.N]`, `dlopen` | System V AMD64, AAPCS64 | libffi supports both; an arm64 CI job covers the second |
| macOS x86-64, arm64 | `libX.dylib`, frameworks (`.../X.framework/X`) | SysV, Apple arm64 | Apple arm64 passes variadic arguments on the stack, unlike AAPCS64: libffi's `ffi_prep_cif_var` handles it, hand thunks would not. Hardened runtime blocks unsigned libraries and executable closure memory unless entitled; `ymm` is not hardened, so fine for ymm, a risk for packaged apps |
| Windows x64 (MSVC, MinGW) | `X.dll`, `LoadLibraryA` (already used at `src/interpreter.cpp:2694`) | Win64: four register arguments, positional int/float mix, 32-byte shadow space, structs over 8 bytes by hidden pointer | libffi has a Win64 port and an MSVC build (`vcpkg`). x64 exports are undecorated (the `_f@8` decoration is 32-bit stdcall only). The `.dll` search starts at the application folder; `AddDllDirectory` for `~/.yenv/lib`. `long` is 32 bits (`c_long`), `wchar_t` 16 bits, `char*` APIs use the ANSI code page unless the library takes UTF-8 (`...A` functions mangle non-ASCII text; `...W` need wide strings, phase 5). `errno` is the CRT's, `GetLastError` is separate. Freeing memory across MSVC and MinGW CRTs crashes (documented) |
| Windows x86 | | cdecl, stdcall | not supported |
| FreeBSD, others | `libX.so` | SysV | works if libffi does; untested |

C runtime names: the `c` and `m` aliases (2.2); on Windows `strlen` and `abs` live in `ucrtbase.dll`.

WASM: `dlopen` exists only with `-sMAIN_MODULE` and side modules, and libffi has no Emscripten port in the usual sense. `extern` blocks are a compile error in a WASM build (`ffi-unavailable-platform`); the equivalent there is importing JS or WASI functions, a different design. A library known at link time (`libm`, `zlib` compiled into the module) could use the link-time model of 5.2; out of scope (owner question 11).

## 8. Phased plan, effort, risks

Effort in working days of one developer who knows the code. Risk: L low, M medium, H high.

| Phase | Content | Days | Risk |
|---|---|---|---|
| 0 | Owner answers. Conformance tests as `.ymm` + `.expected` against libc and libm only (no external libraries): `abs`, `labs`, `cos`, `pow`, `strlen`, `getenv`, `qsort`, `snprintf`, `getpid`. | 2 | L |
| 1 | `extern` blocks; scalars, `str`, `bool`, `bytes`, `ptr`, `@` out-params; name resolution and alternatives; early `ImportError`; `FFIError`. VM with libffi; strict rows registered in the checker; CMake option; `.ymc` / `.yb` record. Linux tests. | 8-10 | M: parser and compiler node, serialisation, libffi build |
| 2 | Strict native backend: emit `extern "C"` declarations, run-time `dlsym` loading, `--ffi=link`; same tests, `strict_native_all` comparison. | 4-5 | M |
| 3 | Structs by value and by pointer (`extern struct`, `StructObject`), arrays, `Ffi` memory module, crash-trace context. | 7-9 | H: layout rules, Win64 struct passing, native codegen for struct objects |
| 4 | Callbacks: libffi closures (VM), fixed thunk pool (native), pending-error forwarding, thread check, `Ffi.callback`. | 6-8 | H: lifetimes, W^X on macOS, errors through C frames |
| 5 | Varargs, `errno`, `owned_str`, wide strings, unions, lint `ffi-raw-pointer`, `--explain ffi`, book chapter. | 4-5 | L |
| 6 | macOS and Windows/MSVC CI, vendored libffi for MSVC, `ylib.json` `native` key, `yenv` message. | 5-7 | H: toolchains |
| 7 | `y-ffi-gen`; port raylib's generator to emit `.ymm`; sdl3 after. | 8-12 | M |

Total about 45-60 days. A useful libc/libm/sqlite-class FFI (phases 0-2: scalars, strings, buffers, pointers, VM and native) is 14-17 days. The project's work order puts the stable VM and transpiler first, so this waits for the owner's go, like concurrency.

Risks:

1. A wrong declaration crashes the process with no y-- diagnostic. Mitigation: the crash-trace context (5.3), the generator (declarations from headers, not by hand), the `int` ban.
2. libffi on MSVC, and executable closure memory on hardened macOS. Mitigation: vendored copy; the native backend's thunk pool.
3. VM and native drift (struct copying, `@` out-params, error texts). Mitigation: the differential tools (`strict_native_all.py`, `tests/strict/native/run.sh`) run the FFI conformance tests on both.
4. Lifetimes of borrowed pointers (`SDL_GetError` is valid until the next SDL call). `str` results are copied at once, so no y-- value dangles; `ptr` results can.
5. Struct layout rules drifting from the real ABI (bit-fields, packed plus alignment). Mitigation: support only the safe subset; the generator takes sizes from the compiler.
6. Security: an FFI lets any `.ymm` program call `system()`. `cppCompile` and `Os.Exec` already give that power, so there is no new class of risk, but an installed library can now ship an extern block with no C++ review step. The `native` key makes it visible.
7. Concurrency: foreign-thread callbacks unsupported until `Thread.start`.

## 9. OWNER QUESTIONS

Each question stands alone. The recommendation is mine; the owner decides.

1. **Should y-- get an FFI, and when?** An FFI (call C functions from `.so` / `.dylib` / `.dll` by declaring their signatures in y--) would let C libraries be bound in text files instead of C++ wrapper modules, and let raylib and sdl3 follow upstream without rebuilds. It adds a parser node, a new value kind (`ptr`), struct objects and an optional libffi dependency. The useful core (scalars, strings, buffers, pointers, VM and native) is about 14-17 days. Option A: yes, after the stable VM and transpiler work, before concurrency. Option B: yes, after concurrency 1.0. Option C: not now; keep only the kit. Recommendation: A; it touches the parser and value model lightly and does not overlap the task runtime. B is also fine.

2. **Which syntax declares foreign functions?** Option A: `extern "m" | "libm.so.6": { define function cos(x: float64) -> float64 }` (a block; names in scope, or `extern "m" as M:` for a namespace; `as "symbol"` renames). Option B: per function, `define function cos(x: float64) -> float64: extern "m"` (the library repeated each time). Option C: reuse `import`: `import cos from "m" with {...}` (no new keyword, awkward signatures). Recommendation: A. `extern` is the word C, C++ and Rust users know, a block groups a library and carries the alternatives, and the declarations use y--'s own function syntax.

3. **Which mechanism makes the call in the VM: libffi, dyncall, or hand-written thunks?** libffi (MIT; packaged on Linux, in the macOS SDK, `vcpkg` on MSVC) covers every ABI including structs by value, varargs and closures. Hand-written thunks need no dependency but cannot do structs, varargs or callbacks portably (Win64, Apple arm64). dyncall (ISC) is smaller but weaker on MSVC. Option A: libffi, optional at build time, vendored copy for MSVC. Option B: thunks only, v1 = scalars and `str` (about a week less work, a dead end for raylib and SDL structs). Option C: dyncall. Recommendation: A.

4. **How are FFI calls marked unsafe?** Option A: documentation plus a lint warning (`ffi-raw-pointer`) for `ptr` and varargs outside class methods, nothing else. Option B: a required `unsafe: { ... }` block around any call with a `ptr` argument or result or varargs, in strict files (compile error outside it). Option C: no marking (like `ctypes`). Recommendation: A for v1 and revisit B with real code; B costs a keyword and a block node, and plain scalar functions like `cos` must stay free of it either way.

5. **Who frees a `char*` result?** A C function returning `char*` may return borrowed memory (`getenv`, `SDL_GetError`) or memory the caller must free (`strdup`). Option A: a `str` result is always a copy of borrowed memory, and a separate result type `owned_str` (copy, then call `free` or a named free function) covers the other case; the author chooses in the declaration. Option B: always borrowed; the owner frees by hand with `Ffi.free` (leak-prone). Option C: every `str` result names its free function, no `owned_str`. Recommendation: A.

6. **Do we add a typed-array type now?** `bytes` covers byte data; `list[float32]` works by copy (32 bytes per element in the VM, copied in and out per call). Large numeric arrays (meshes, audio) would want a contiguous typed buffer. Option A: no new type in v1; `list[T]` by copy, `bytes` for bulk, a typed view `Ffi.view[float32](bytes)` later if needed. Option B: add a built-in `buffer[T]` (packed, mutable, fixed-width element) now. Recommendation: A. B is a language feature of its own and should be decided with the `vector` and `bytes` work in hand.

7. **Are plain `int` and `float` allowed in `extern` signatures?** C `int` is 32 bits, y-- `int` is 64 bits and can become a bigint; declaring `int` for a C `int` works by accident for arguments on x86-64 and breaks results and struct fields. Option A: forbid `int` and `float` in `extern` (use `int32`, `int64`, `float64`, `c_long`, `c_size`) in both modes; in dynamic mode a plain `int` value is still accepted for any integer parameter if it fits. Option B: allow them as `int64` / `float64` (convenient, silent traps). Option C: forbid in strict only. Recommendation: A.

8. **How is `errno` read?** It must be read right after the call, before the runtime runs other code. Option A: an opt-in marker on the declaration (`-> int32 errno`) captures `errno` (and `GetLastError` on Windows) after each such call, read with `Ffi.errno()`. Option B: capture after every foreign call (about 2 ns, simpler). Option C: not in v1. Recommendation: A.

9. **Callbacks that the library keeps after the call returns.** A y-- function passed where C expects a function pointer gets a trampoline. For synchronous callbacks (`qsort`) it can be freed when the call returns; for retained ones (event watchers, audio streams) it must live until the program unregisters it. Option A: a `callback` parameter is synchronous and freed on return; retained ones need an explicit `Ffi.callback(fn, signature)` object (released by `release()` or `__destruct__`), and the declaration marks them `retained` so strict code cannot pass a bare function there. Option B: every trampoline lives to the end of the program (no lifetime errors, a bounded leak, 64 thunk slots per signature in native). Option C: no callbacks in v1. Recommendation: A, with B's behaviour as the fallback for retained ones in dynamic mode.

10. **Foreign-thread callbacks and thread-affine libraries.** Libraries such as SDL audio or miniaudio call back from their own thread; OpenGL wants one thread. The runtime keeps task-local state and has one worker in concurrency 1.0. Option A: v1 supports callbacks on the calling thread only; a callback from another thread aborts with a clear message; thread-affine libraries run on the main thread; the foreign-thread case waits for `Thread.start` (the owner's rule for thread-affine FFI). Option B: queue foreign-thread callbacks and run them at the next safe point of the owning thread (a polling `Ffi.pump()`): works for events, not for realtime audio. Option C: nothing beyond documentation. Recommendation: A, then B only if a library needs it.

11. **WASM and other targets without `dlopen`.** Option A: `extern` is a compile error on WASM targets with a clear message; nothing reserved. Option B: reserve the syntax so a future WASM build can link `extern` libraries statically. Recommendation: A; the WASM story (JS imports) is a different design.

12. **How are structs represented?** `extern struct Vec2: { x: float32  y: float32 }` makes a record object over raw C bytes (copied on assignment, typed fields), passed by value, or by address with `@Vec2`. Option A: exactly that: C layout, `packed(n)` and `align(n)`, no unions or bit-fields in v1 (unions through `Ffi.read` on a pointer). Option B: reuse `define class` with a layout annotation: no new object kind, but the classes must forbid inheritance, methods and hidden fields. Option C: no structs in v1 (scalars and pointers only; raylib and sdl3 stay C++ for now). Recommendation: A. B drags class semantics (inheritance, hooks, `__destruct__`) into a layout contract.

13. **Default library name resolution.** Option A: the rules of 2.2: bare names expand per platform, `c` and `m` are portable aliases, `|` lists alternatives, versions are spelled by the author, search order includes `~/.yenv/lib`. Option B: only literal file names and the system loader (the author writes `libm.so.6`; everything else is an error). Option C: A plus a `version N` clause for the Linux soname. Recommendation: A; add C if alternative lists prove clumsy.

14. **Move raylib and sdl3 to FFI?** Once FFI works, both can be regenerated as `.ymm` libraries (extern blocks plus y-- classes with `__destruct__`) covering roughly 85% (raylib) and 80% (sdl3) of their calls. That removes the ABI-stamp coupling and gives faster native calls, but VM calls get about 10x slower per call (estimate) and callback-heavy parts stay C++. Option A: do it library by library, keeping the C++ versions published until the FFI version passes the same test suites. Option B: keep the C++ libraries, use FFI only for new ones. Option C: replace outright. Recommendation: A, raylib first (its generator already exists).

15. **A header-to-declaration tool?** Option A: a separate script `y-ffi-gen` (Python with `libclang` or `pycparser`) outside `ymm`, generating reviewed `.ymm` files, in phase 7. Option B: build header parsing into `ymm` (`extern from "raylib.h":`); needs a C parser and preprocessor in the compiler. Option C: no tool; declarations by hand. Recommendation: A. B pulls a C front end into the compiler and makes builds depend on the headers.

## Decided 2026-12-20

The owner answered section 9 with GO and these rulings (numbers are the questions above):

1. Yes, now (before concurrency).
2. Syntax `extern "m" | "libm.so.6": { define function cos(x: float64) -> float64 }`; `extern "m" as M:` is a namespace; `as "symbol"` renames; declared functions are const like imports.
3. VM calls through libffi, optional at build time (CMake option, found by pkg-config / find_library); without it `extern` raises a clear error at run time and the FFI tests are skipped; vcpkg or a vendored copy for MSVC, and if vendoring is heavy MSVC keeps FFI disabled and documents it; CI stays green on MSVC, macOS, Linux and msys2.
4. Lint `ffi-raw-pointer` for `ptr` and varargs outside class methods; no `unsafe` blocks.
5. `-> str` copies borrowed memory; `-> owned_str` copies, then calls `free` (or a named free function).
6. No `buffer[T]`: `list[T]` by copy, `bytes` / `list[byte]` for bulk data.
7. Plain `int` / `float` are forbidden in extern signatures in both modes (int8..uint64, float32/float64, `c_long`, `c_size`, ...); dynamic mode passes a plain int value when it fits.
8. errno is opt-in: `-> int32 errno`, read with `Ffi.errno()` (`GetLastError` on Windows).
9. A callback parameter is synchronous and freed on return; a retained one needs `Ffi.callback(fn, sig)` (`release()` / `__destruct__`) and the declaration marks it `retained`; in dynamic mode a bare function for a retained parameter lives until the program ends.
10. Callbacks only on the calling thread; a callback from another thread aborts with a clear message.
11. `extern` on a WASM target is a compile error (there is no WASM build yet: guarded and documented).
12. `extern struct Vec2: { x: float32  y: float32 }`: a record over raw C bytes, copied on assignment, typed fields, by value or by address with `@Vec2`, `packed(n)` / `align(n)`; no unions or bit-fields in v1.
13. Library names: bare names expand per platform, `c` / `m` portable aliases, `|` alternatives, the search includes `~/.yenv/lib`.
14. raylib and sdl3 are NOT moved to FFI (the C++ libraries stay); FFI is for hand-written libraries and libraries not worth porting.
15. The header tool `y-ffi-gen` comes later, written by another agent in y-- strict: not part of this work.

### Built differently

* The parser rewrites an `extern` block into ordinary tokens (a `let __ffib_N := __ffi_bind(...)` per function and a function whose body is `__ffi_call(...)`) instead of keeping a new statement node; a struct becomes a class with a `__copy__` (copy on every binding) plus `__ffi_struct(...)`. `FuncStmt::ffiKey` / `ClassStmt::ffiKey` hold the declaration.
* `ptr` is a fixed-width kind (`FW_PTR`) with a checker refusal of arithmetic; `ptr[T]` parses and is stored as `ptr` (the element is not yet checked). `c_*` aliases are usable as types anywhere.
* `Ffi.read[T](p, off)` became `Ffi.read_int32(p, off)` and friends: the VM erases type arguments. `Ffi.read_struct("Vec2", p, off)` / `write_struct` cover structs.
* A `bytes` parameter binds by reference (the callee writes into the caller's buffer); `@Vec2` passes a temporary copy and stores the result back.
* The native backend calls scalars, bool, str, str | None, owned_str, ptr and `@scalar` directly; structs, callbacks, bytes, lists, varargs and `ptr | None` are VM-only for now, and `--ffi=link` is not built.
* Error type `FFIError` (E0072); S-codes S0051-S0056; lint W0047.

