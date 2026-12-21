# Strict native types: design of a low-level types library for `#mode=strict`

**Implementation status (D187, 2026-12-21; the user doc is `docs/native-types.md`):**

| item | state |
|---|---|
| sized integers, float32 / float64 (sections 3, 4) | built earlier (`docs/fixed-width-proto.md`), without `import ... from Native` |
| `stack_array[T, N]` (section 5) | **built**: parser (`TypeSpec::nativeKind` / `sizeExpr`), checker, VM (a list), native (`ys::SA<T, N>`, a `std::array`). Differences from the text below: no `Native` import (the name is a type name in strict files, like `int8`); elements are numbers, bool, or stack_arrays (a matrix, D191: inline `SA<SA<..>>`, rows copied with it); `stack_array[T, N](xs)` converts a list with a run-time length check (ValueError, D191); `T.MAX` / `T.BITS` in a size are not built; `typeof` says `"stack_array"` (D191); the methods are `fill reverse sort swap to_list copy`; codes below |
| `span[T]` (section 6) | **built** for a list or a stack_array passed whole: `@xs: span[T]` / `@const xs: span[T]`, the resize-free rule (6.4) as a call-graph pass, VM = a reference to the list, native = `ys::Span<T>`. `for @x in s` is built (D187). **Not built**: the slice argument `@xs[a:b]` (the VM copies a slice, so it cannot alias storage; refused until the VM has views) and `s.sub(a, b)`; D191 prototyped a view class and lists what blocks it in `docs/native-types.md` ("Span slices") |
| `bitset[N]` (7.2) | **built**: VM = `Collections.NativeBitSet` (a `BitSet` whose `__copy__` gives the value semantics; `bitset[N]()` and `bitset[N].from_uint64(x)` are constructors the parser turns into calls), native = `ys::BS<N>` over `std::bitset<N>`. Operators `&& || ^^ !! << >> === !==` (and the compound forms), `b[i]`, `b[i] = v`, `for bit in b`, `length(b)`, printing `0b...`; methods `set reset flip flip_all count any all none copy to_uint64 from_uint64`. Differences from 7.2: negative indexes count from the end (as the library class does); `typeof` is `"bitset"` (D191); `OverflowError` for a `from_uint64` value with a bit at or above N |
| `ordered_map[K, V]` (7.1) | **built**: VM = `Collections.NativeOrderedMap` (an `OrderedMap` with `__copy__`, and `lower_or_none` / `upper_or_none`: the checker renames `lower_bound` / `upper_bound` to them), native = `ys::OM<K, V>` over `std::map`. Keys int, float (a nan is ValueError), str; values int, float, bool, str; `m[k]`, `m[k] = v`, `k is in m`, `length(m)`, `for k in m` (keys in order, over a snapshot), `get keys values items first_key last_key lower_bound upper_bound range pop_first pop_last remove clear copy`; `m === n`, `delete m[k]` and `for k, v in m` (rewritten to `m.items()`) are built (D191); `typeof` is `"ordered_map"`; printing is the library class's `OrderedMap({k: v})` |
| byte helpers (7.4), `define cpp function` with span (9.5) | not built |

Codes: the design's S0100 .. S0113 collide with the positional table of `src/strict_check.cpp` (last was S0062), so the checker kinds were appended: S0063 `native-size` (design S0105), S0064 `native-element` (5.6), S0065 `native-index` (S0109), S0066 `native-operation` (S0111 and the slice / concatenation rules), S0067 `native-too-big` (S0112), S0068 `native-key` (S0113), S0069 `native-collection` (D3 option c), S0070 `native-size-mismatch` (literal length), S0071 `span-position` (6.3 rules 1 and 2), S0072 `span-resize` (S0107, and the reassignment of a span). S0100 / S0101 / S0102 (the `Native` import) are not used.

Status of the rest of this text: design only. Syntax marked **(proposed)** that is not in the table above does not exist yet.
Transcripts marked "runs today" were produced with the prebuilt `ymm` of the main checkout (`build/release/ymm`), warnings cut.
Base: branch `feature-transpiler` at `4588517` (it contains `docs/strict-mode-design.md`, called "the main design" below; its rules are cited as R1..R32, its stages as S1..S9, its decisions as D1..D11). Branch: `strict/native-types`.

Contents: 1 Purpose | 2 Name and import | 3 Sized integers | 4 float32 and float64 | 5 `stack_array` | 6 Views | 7 Other containers | 8 The VM | 9 Rest of strict mode | 10 What not to include | 11 Staged plan | 12 Open decisions | 13 Risks | Appendix A prior art | Appendix B measurements | Appendix C facts about y-- found while researching

---

## 0. Summary in twelve lines

1. The library is a built-in module, working name `Native`, importable only in a `#mode=strict` file.
2. Version 1 gives: `int8 int16 int32 int64 uint8 uint16 uint32 uint64 float32 float64`, `list[T]` of them, `stack_array[T, N]`, `span[T]` (a view, parameters only), bit and byte helpers, and explicit wrapping/saturating/checked arithmetic.
3. `int64` is the same type as `int`, and `float64` is the same type as `float`. They are aliases, not new types.
4. Overflow stays an error (`OverflowError`) for every sized integer, signed or unsigned. Wrapping is asked for by name.
5. No implicit conversion between two different numeric types, except: an integer literal that fits, and a sized value into a `float64` when the conversion is exact. Relaxing later does not break programs. Tightening later would.
6. `stack_array` copies on assignment, exactly like `list` already does at the container level. It may not be an element of a collection in v1 (the sharing rule would force a heap cell and lose the point of the type).
7. `@` keeps its meaning: a reference to a variable (`T&` in C++). A view is a new parameter-only type `span[T]`, written `@xs: span[T]` or `@const xs: span[T]`. C++17 has no `std::span`, so the emitter writes its own small checked `y::Span<T>`.
8. A function that takes a `span` must be "resize-free" (it cannot shrink or grow any list it did not create). This is checked statically. It makes a dangling view impossible without a borrow checker.
9. `ordered_map` means **sorted by key** (C++ `std::map`). Insertion-ordered is a different thing; it is not in v1.
10. `bitset[N]` in v1 or v2 (cheap). A dynamic bit list, a fixed-capacity list and a ring buffer are later.
11. Sized types need no new run-time tag in the VM for ints: the checker knows every static type, so the compiler emits width-specific opcodes. `float32` needs one shared formatter. VM and native share **one** header with every arithmetic and printing helper, so they cannot drift.
12. Measured gain (section 1.3): 1 byte instead of 8 per `uint8` element (32 bytes in today's VM); `float32` loops 2.0 to 2.4 times faster than `float64` on vectorisable code; checked arithmetic costs 1.1 to 1.7 times on vectorisable loops and 3.5 times on a long dependent chain.

---

## 1. Purpose and scope

### 1.1 What plain strict mode already gives

From the main design (1.3): `int` is `int64_t`, `float` is `double`, `bool`, `str` is `std::string`, `list[T]` is `std::vector<T>`, `dict[K, V]` a hash table, classes are structs, `bigint` is a class. Checked `int` arithmetic (R11). Nothing in plain strict mode lets the programmer pick a width, a layout, or a fixed size.

### 1.2 What the library adds

| plain strict type | library type | when to use which |
|---|---|---|
| `int` (64 bit, signed) | `int8 int16 int32` | many small numbers (memory, cache), or a value that must match a 32-bit file field or C API |
| `int` | `uint8` | bytes: buffers, pixels, binary files, network data |
| `int` | `uint16 uint32 uint64` | the full unsigned range: ports, hashes, checksums, bit masks |
| `int` | `int64` | the same type as `int`; writing it documents "this must be 64 bits because of a format" |
| `float` (double) | `float32` | big arrays of reals where 7 digits are enough (graphics, audio, machine learning); half the memory, 2 times the speed in vector loops |
| `float` | `float64` | the same type as `float` (alias) |
| `list[T]` (heap, resizable) | `stack_array[T, N]` | a size known when the program is written: a 3-vector, a 4x4 matrix, a lookup table, a block of 64 bytes. No heap, no resize, copied on assignment |
| `list[T]` parameter | `span[T]` parameter | one function that works on a `list[T]` or on any `stack_array[T, N]`, or on a slice of either, without a copy |
| `dict[K, V]` (hash) | `ordered_map[K, V]` | iteration in key order, first/last key, range queries |
| `list[bool]` | `bitset[N]` | many flags; 1 bit each instead of 1 byte |

### 1.3 Is the gain speed, memory, layout, or all three?

All three, but not equally. I measured with small C++ programs (`docs/native-types-bench/bench.cpp`; GCC 16.2, `-O2`, best of 5, x86-64, the machine was shared with other jobs, so treat the numbers as +-20%; Appendix B has the code and the raw output).

**Memory (certain, it is arithmetic).** One million elements:

| representation | bytes per element | 1,000,000 elements |
|---|---:|---:|
| `list[int]` in today's VM (`std::vector<Value>`, `sizeof(Value)` = 32) | 32 | 32 MB |
| `list[int]` in strict native (`std::vector<int64_t>`) | 8 | 8 MB |
| `list[int32]`, `list[float32]` native | 4 | 4 MB |
| `list[uint8]` native | 1 | 1 MB |
| `list[bool]` native (`std::vector<bool>` is bad: see 10) | 1 | 1 MB |
| `bitset[N]` | 1/8 | 125 KB |

`sizeof(Value)` = 32 comes from a mirror struct with the same members as `struct Value` in `include/ylang/objects.hpp` (`size.cpp`); I did not link the real header. The VM keeps 32 bytes per element in v1 even for `list[uint8]` (section 8). The saving is native-only until the VM gets packed storage (8.6).

**Speed.**

| measurement | result |
|---|---|
| sum of 64M elements, DRAM-bound | `uint8` 0.014 s, `int32` 0.016 s, `int64` 0.025 s: narrow wins 1.7 times (less data to read) |
| same sum, 16K elements, fits cache, 20,000 passes | `uint8` 0.063 s, `int32` 0.046 s, `int64` 0.055 s: **no gain** (at `-O2` the widening add of `uint8` vectorises worse than `int32`) |
| `y = a*x + y`, 4M elements, 50 passes | `float32` 0.084 s, `float64` 0.198 s: **2.4 times** (DRAM) |
| same, 8K elements in cache, 20,000 passes | `float32` 0.025 s, `float64` 0.050 s: **2.0 times** (twice the lanes per vector op) |
| `-O3` instead of `-O2` | same ratios (0.095 / 0.217 and 0.025 / 0.052) |

Reading: the win is **capacity and bandwidth**, and SIMD width for `float32`. A narrow integer does not make scalar arithmetic faster. Do not promise "faster" for `int8` loops; promise "smaller".

**Layout.** A struct with `uint8, int64, uint8` fields is 24 bytes; the same fields reordered are 16 bytes. Sized fields make a struct match a file or C record. This is the real reason for binary formats and FFI (section 9).

**Cost of checked arithmetic** (D1 of the main design says checked). Measured at `-O2` with `__builtin_*_overflow`:

| loop | unchecked | checked | ratio |
|---|---:|---:|---:|
| `int32` sum, 16M elements | 0.0035 s | 0.0059 s | 1.7 (the checked loop is not vectorised) |
| `int64` sum, 16M elements | 0.0075 s | 0.0082 s | 1.1 |
| `uint8` pairwise add, portable range test | 0.0022 s | 0.0037 s | 1.7 |
| dependent chain, 200M x (multiply, add) | 0.089 s | 0.309 s | **3.5** |

The main design (7.2) quotes +18% for a checked `int64` sum. That number is right for `int64` only. A narrow type loses vectorisation, and a latency-bound chain pays for the branch after every step. Both are still 10 to 100 times faster than the VM. Section 3.2 gives the escape hatch (explicit wrapping functions in a hot loop).

### 1.4 Scope

In: the types, their operations, how each maps to C++, how the VM gives the same results. Out: raw pointers, manual memory, unsafe casts (section 10), SIMD intrinsics, GPU types, user generics (owner decision), multiple inheritance (owner decision).

---

## 2. Name and import form

### 2.1 The name

Imports in y-- are capitalised module names (`Math`, `Random`, `Vector`, `FileStream`).

| candidate | for | against |
|---|---|---|
| **`Native`** (recommended) | says what it is: "native types". Short. Matches the word the project already uses for unboxed C++ values | the transpiler and `Value::Native` already use "native" for other things (a native function, the `NATIVE` local kind in the analysis). The VM also runs these types, so the name is slightly off |
| `Sized` | exact for the integers and arrays | does not fit `ordered_map`, `bitset`, `float32` |
| `Lowlevel` | honest warning | long; invites unsafe features nobody wants (section 10) |
| `Variables` (the owner's working name) | | it does not say what is inside; every module defines variables |

Recommendation: **`Native`**. It is the least bad. The module is a *built-in* (registered in `src/stdlib`, like `Vector`), not a `liby-native.so` (8.7 says why).

### 2.2 Import form

The existing grammar (`src/parser.cpp` around line 1280; BOOK 13.2) is `import Name1, Name2 from Module`. Type names in an annotation must be parsed as plain identifiers by `Parser::parseTypeSpec` (it takes one `IDENTIFIER` and looks it up in a fixed table, `typeNameToValueType`; an unknown lower-case name is a syntax error today: `Unknown type 'int8'`). So the form that fits the grammar with the least change is the named import:

```ymm
~ proposed
#mode=strict
import int32, uint8, float32, stack_array from Native

define function checksum(@const data: list[uint8]) -> uint32: {
   let sum: uint32 = 0
   for b in data do: {
      sum = uint32.wrapping_add(sum, uint32(b))
   }
   return sum
}
```

Rules:

1. A type name from `Native` is usable only if it was imported **at the top level** of the file. A block-scoped import (owner's rule: imports are scoped to their block) would make a type name appear and disappear inside a signature, so the checker rejects an import from `Native` that is not at the top level: `error[S0102 StrictError]: 'Native' must be imported at the top of the file`.
2. `import Native` (the whole module) and `import * from Native` are allowed. They bind the same names. The static functions (`uint8.wrapping_add`) belong to the types, so they need no extra import.
3. Parser support: in a strict file the parser accepts the fixed set of names (`int8`..`float64`, `stack_array`, `span`, `bitset`, `ordered_map`) in type position, as it already accepts a class name that starts with a capital or is in `classNames`. The checker then verifies that each used name was imported. Error: `error[S0101 StrictError]: type 'uint8' needs: import uint8 from Native`. This keeps the parser independent of import order.
4. `int64` and `float64` need no import? They are aliases of `int` and `float`, which are always available. I recommend that they are importable (so a format-driven file reads uniformly) but also accepted without import, because `let x: int64` cannot be an error when `int` is fine. Keep it simple: **no import needed for `int64` and `float64`**; importing them is allowed and does nothing.

### 2.3 Why strict-only, and the exact error

Reasons:

1. A sized type is only meaningful where the compiler knows every static type. In a dynamic file `let x: uint8 = 255` is a run-time lock on a boxed value; `x + 1` would have to check the width of a `Value` at run time and carry a width inside it. That is exactly the cost strict mode removes (main design 1.2).
2. The VM must match native results. In a non-strict file nothing proves which operation is meant (the mypyc trap, Appendix A: interpreted `u8(255) + 1` is 256 and compiled it is 0).
3. Typed collections in non-strict files forget their type on copy (BOOK 4.5.5, main design R8). A `list[uint8]` that silently becomes an untyped list loses the range rule.

Error when imported from a non-strict file (proposed). It is raised by the parser, because the parser knows the mode and sees the import before anything runs. The VM also checks when it loads a `.ymc` whose chunk is not strict (a hand-made file):

```text
error[S0100 StrictError]: module 'Native' can only be imported in a '#mode=strict' file
 --> app.ymm:1:8
  |
1 | import uint8 from Native
  |                   ^^^^^^
  = help: add `#mode=strict` as the first line of the file, or use `int` and `list[int]` here
```

### 2.4 Could part of it be allowed in non-strict files later?

Possibly the *helpers* that need no new type: `popcount`, `rotl`, byte reading from `list[int]`. They would work on plain `int` values (the byte is `0..255` as an `int`) and could be offered as an ordinary module (`Bits`) without the gate. The types themselves: no. I recommend not doing this until the strict VM flag is stable (S2); it can be a separate, tiny module later.

---

## 3. Sized integers

### 3.1 The types

| type | range | C++ | note |
|---|---|---|---|
| `int8` | -128..127 | `int8_t` | |
| `int16` | -32768..32767 | `int16_t` | |
| `int32` | -2^31..2^31-1 | `int32_t` | |
| `int64` | -2^63..2^63-1 | `int64_t` | **alias of `int`** |
| `uint8` | 0..255 | `uint8_t` | |
| `uint16` | 0..65535 | `uint16_t` | |
| `uint32` | 0..2^32-1 | `uint32_t` | |
| `uint64` | 0..2^64-1 | `uint64_t` | the one with VM representation trouble (8.2) |

Constants on every type (proposed): `T.MIN`, `T.MAX`, `T.BITS`. They are compile-time constants (`uint8.MAX` is the literal 255 of type `uint8`).

Why `int64` is an alias of `int` and not a new type: if they were different types, `int` (what `length(xs)` and `range` produce) and `int64` would need explicit conversion both ways for no gain, and every library function taking `int` would reject `int64`. They have the same range and the same overflow rule, so they are the same type. Same for `float64`. `typeof(x)` of both is `integer` / `float`, as today.

### 3.2 Overflow

**What each language does** (Appendix A has sources):

| language | signed overflow | unsigned overflow | explicit other forms |
|---|---|---|---|
| Rust | panic in debug, wrap in release | same | `wrapping_*`, `checked_*`, `overflowing_*`, `saturating_*` |
| Zig | illegal behaviour: safety-checked in Debug and ReleaseSafe, undefined in ReleaseFast | same | `+%` wrap, `+|` saturate, `@addWithOverflow` |
| Swift | trap | trap (also `0 - 1`) | `&+ &- &*`, `addingReportingOverflow` |
| Go | wraps silently | wraps silently | none; constants that do not fit are a compile error |
| C / C++ | **undefined behaviour** | wraps | `-fwrapv`, `__builtin_add_overflow` |
| C# | wraps unless `checked` | same | `checked { }`, `unchecked { }` |
| Java | wraps | (no unsigned) | `Math.addExact` throws |
| Mojo, mypyc compiled | wraps | wraps | none |
| NumPy scalars | wraps with a `RuntimeWarning` | same | |
| Nim | checked (signed overflow raises) **(memory)** | wraps | `+%` family |

The pattern of the safe languages (Rust, Swift, Zig safe modes): arithmetic is checked by default and the unchecked forms have a visible name. The pattern that hurts: Rust's release builds differ from debug builds (a test passes in debug, a program wraps in release), Zig's ReleaseFast makes overflow undefined, C++ makes signed overflow undefined, and mypyc has an interpreted/compiled split: `u8(255) + 1` gives 256 when interpreted and 0 when compiled. y-- has an interpreted/compiled split by design (VM and native). The only safe choice is **one rule that both implement identically and that does not depend on optimisation level**.

**Proposed rule.**

1. `+ - * ` and unary `-` on any sized integer: if the exact result does not fit the type, raise `OverflowError` (the main design's D1 option (a), same as `int`). Unsigned types too: `uint8(0) - 1` raises.
2. `//` and `%`: floor semantics as in y-- (`-7 // 2` is `-4`; runs today). `MIN // -1` raises `OverflowError`. Division by zero: `DivisionByZeroError`.
3. `<<` that loses bits (the shifted value does not fit) raises `OverflowError` (main design R11 for `int`). `>>` is arithmetic for signed and logical for unsigned, never overflows.
4. Explicit alternatives, as **static functions on the type** (proposed). They exist for `add sub mul neg shl`:

| form | meaning | example |
|---|---|---|
| `T.wrapping_add(a, b)` | modular result | `uint8.wrapping_add(250, 10)` is `4` |
| `T.saturating_add(a, b)` | clamp to `T.MIN`/`T.MAX` | `uint8.saturating_add(250, 10)` is `255` |
| `T.checked_add(a, b)` | `T | None`: `None` on overflow | `uint8.checked_add(250, 10)` is `None` |
| `T.overflowing_add(a, b)` | tuple `(result, did_overflow)` | `(4, true)` |

Why static functions and not operators like Zig's `+%`: a new operator needs lexer, parser and precedence work (`a +% b` also reads like `a + %b`), and `%` is already modulo. Functions need only a signature table row (R26). If hot code needs them often, the owner can add operators later; the semantics are fixed by the functions.

A hot loop that wants no check writes the wrapping function and pays the call syntax only. Example, a 32-bit FNV-1a hash (the usual place where wrap is wanted):

```ymm
~ proposed
#mode=strict
import uint8, uint32 from Native

define function fnv1a(@const data: span[uint8]) -> uint32: {
   let h: uint32 = 2166136261
   for b in data do: {
      h = h ^^ uint32(b)
      h = uint32.wrapping_mul(h, 16777619)
   }
   return h
}
```

(`^^` is the existing bitwise xor; `^` is logical `xor` in y--, a trap: see 3.9.)

**Rejected alternatives and why.**

| option | consequence | verdict |
|---|---|---|
| wrap for all (Go, mypyc, Mojo) | simplest and fastest; silent wrong answers; differs from `int`, which raises (a program that moves a value from `int` to `int32` changes behaviour without a warning) | no |
| signed errors, unsigned wraps (Nim) | two rules to remember; `uint8(0) - 1` silently becomes 255, the classic underflow bug | no |
| debug check, release wrap (Rust) | VM/native and `-O0`/`-O3` could differ; the project compares VM output with native output | no |
| undefined (Zig ReleaseFast, C++) | the project runs `-O0` vs `-O3` checks to find UB | never |
| saturate all (DSP style) | rarely what a program wants as the *default* | no, but offered by name |

**Cost.** Section 1.3. The C++ emitted (section 3.13) is branch-free on the happy path except one predicted branch.

### 3.3 Arithmetic between different sizes and signedness

Rule: **both operands must have the same type.** No promotion table. `int8 + int16` is a compile error. `int32 + int` is a compile error. `uint8 + int8` is a compile error.

```ymm
~ proposed, rejected
let a: int8 = 100
let b: int16 = 200
let c = a + b
   ~ error[S0103 StrictError]: cannot add int8 and int16
   ~  = help: convert one side: int16(a) + b
```

Exceptions (the only implicit conversions):

1. **An integer literal** (or a constant expression of literals and `let const` names) takes the type of the other operand if it fits: `a + 1`, `x === 255` for `uint8`. If it does not fit: `error[S0102 StrictError]: 300 does not fit uint8 (0..255)`. This is NEP 50's "weak scalar" rule (NumPy) and mypyc's "sticky" rule, and Nim's literal rule. It is a compile-time check, so it has no run-time cost.
2. **A sized integer into `float64`/`float` when exact** (every value of the source type is representable): `int8 int16 int32 uint8 uint16 uint32` yes. `int64`/`int` into `float` is already allowed by main design R12 (it is lossy above 2^53; that is existing behaviour and is kept for `int` only). `uint64` into `float` no (needs `float(x)`). Into `float32`: no, except a literal that is exactly representable.
3. `float32` into `float64`: yes (exact).

Everything else is explicit. Why no promotion (as in C):

- C promotes `uint8 + uint8` to `int` (the cppreference page says the operands go through integral promotion to `int` first), so `a + b` is 300 for 200 + 100 and a store back into a `uint8` truncates to 44. A promotion rule would give a result type different from the operand type; then `let c: uint8 = a + b` needs a cast and the overflow rule of 3.2 would have to be defined on the *wider* result. That is a second rule set. Rust, Swift, Go, Zig, Mojo, Kotlin, mypyc (between native types) all require same types. NumPy had value-based promotion and replaced it (NEP 50) because the result type depended on the value.
- A promotion table (e.g. `int8 + int16 -> int16`) is the Nim "widening is implicit" rule. It is lossless but makes `a + b` hide which overflow check runs, and `int32 + uint32` has no lossless common type below `int64`.

Open decision D2 (section 12) offers the lossless-widening alternative. The recommendation is the strict form because loosening later breaks no program and tightening later breaks all of them.

### 3.4 Mixing with `int` and `float`

- `int` is `int64`. `int32 + int` is rejected (3.3). Convert: `int(x) + n` or `int32(n)` (checked).
- Sized integer with a `float`: **`int32 * float` is accepted** (exact widening to `float64`, rule 2 of 3.3); the result is `float64`. `uint64 * float` is rejected (write `float(x)`, which rounds). With `float32` no integer type mixes implicitly: `int32 * float32` is rejected (not exact in general).
- `bool` is not a number in strict (main design R12, proposed). Unchanged.

### 3.5 Literals

```ymm
~ proposed
let b: uint8 = 255          ~ ok
let c: uint8 = 256          ~ error[S0102 StrictError]: 256 does not fit uint8 (0..255)
let d: uint8 = -1           ~ error[S0102 StrictError]: -1 does not fit uint8 (0..255)
let e: int8 = 0xFF          ~ error[S0102]: 255 does not fit int8 (-128..127); write -1, or int8.from_bits(0xFF)
let f := uint8(7)           ~ type uint8, from the conversion call (R1: inferred from the initialiser)
let g = 7                   ~ type int. A bare literal is always int (or float)
```

There is no literal suffix (`7u8`) in v1. A suffix needs a lexer change; `uint8(7)` is a constant expression and costs nothing. A suffix is a cheap later convenience.

Hex and binary literals: Nim reads `0b10000000'i8` as -128 by bit width. Go and Rust reject `0xFF` for `i8`. Proposed: **reject**, because "the literal looks like 255 and means -1" is a bug generator. The explicit way to say "these bits" is `int8.from_bits(0xFF)` where the argument is a `uint8` (or a literal that fits `uint8`); and `x.to_bits()` is `T.to_bits(x)` returning the unsigned type of the same width. Both are 1-instruction casts in C++.

### 3.6 Conversions

Syntax (proposed): the type name called like a function, as `int(x)` and `float(x)` already work (R27).

| form | meaning | errors |
|---|---|---|
| `T(x)` | **checked**: the value must be representable | `OverflowError` if an integer is out of range; `ValueError` if a string is not a number; for a float source: truncate toward zero first (as `int(f)` does today: R27), then range check; NaN: `ValueError`; infinity: `OverflowError` |
| `T.wrap(x)` | keep the low bits (two's complement truncation) | none; source must be an integer type |
| `T.saturate(x)` | clamp | none; NaN gives 0 (as JavaScript clamped arrays and Rust `as` do) |
| `T.checked(x)` | `T | None` | `None` instead of `OverflowError` |
| `T.from_bits(u)` / `T.to_bits(x)` | reinterpret same-width bits (`int8` <-> `uint8`) | none |

Swift offers the same three in the same spirit: `Int8(x)` traps, `Int8(exactly:)`, `Int8(truncatingIfNeeded:)`, `Int8(clamping:)`. Rust's `as` truncates silently and `try_from` is checked: the verdict of the Rust community is to prefer `try_from`; y-- makes the checked one the short one.

Examples:

```ymm
~ proposed
let n: int = 300
let a = uint8(n)              ~ OverflowError: 300 does not fit uint8
let b = uint8.wrap(n)         ~ 44
let c = uint8.saturate(n)     ~ 255
let d = uint8.checked(n)      ~ None   (type uint8 | None)
let s = uint8("17")           ~ 17
let t = uint8("abc")          ~ ValueError
let u = uint8("999")          ~ OverflowError
let k = int32(2.9)            ~ 2
let w = float32(n)            ~ 300.0 (exact; for a large int it rounds to nearest)
```

`int(x)` where `x` is a sized integer is the widening/narrowing to `int`: it never fails except for `uint64` above 2^63-1 (`OverflowError`). `bigint(x)` of any sized integer is exact. `T(b)` where `b` is a `bigint` is checked. `uint64(x)` of a negative value raises.

### 3.7 Division and modulo of negatives

Floor, as `int` (BOOK; runs today: `-7 // 2` is `-4`, `7 % -2` is `-1`). This is different from C++, Rust, Java, Go and every C API (they truncate toward zero), so the emitter writes a helper and a program that ports C code or reads a binary format must know. Truncating forms are offered as `T.quot(a, b)` and `T.rem(a, b)` (proposed) for exactly that reason. For unsigned types floor and truncation are the same.

`/` between two sized integers gives `float64` (as `int / int` gives `float`; runs today: `7 / 2` is `3.5`). `float32 / float32` gives `float32`.

### 3.8 Shifts

- The shift amount may be any integer type or literal. It is not mixed with the left operand's type.
- Negative amount: `ValueError` ("Negative shift count"; runs today for `int`).
- `x >> n`, `n >= BITS`: result is `0` (unsigned and non-negative signed) or `-1` (negative signed). This matches today's `int` (`-8 >> 70` is `-1`, `8 >> 70` is `0`; BOOK 3.9.1). In C++ a shift by `>= width` is **undefined**, so the emitter must clamp, not write `x >> n`. This is the pitfall.
- `x << n`: `n >= BITS` with `x != 0` raises `OverflowError`. A shift that drops set bits raises `OverflowError`. `T.wrapping_shl(x, n)` drops bits silently; `n >= BITS` gives 0 (not `n` modulo `BITS`: Rust masks the amount, which surprises people; giving 0 agrees with the reading "multiply by 2^n, keep the low bits").
- Rotation: `T.rotl(x, n)`, `T.rotr(x, n)` for unsigned types; `n` is taken modulo `BITS` (rotation is periodic, so modulo is the only sensible reading).

### 3.9 Bitwise operators

y-- spells them with doubled symbols: `&& || ^^ !!` (BOOK 3.9). The single symbols `& | ^ !` are the logical `and or xor not`. **Trap found while researching:** `300 & 255` is a logical and and gives `255` (runs today), not 44. A programmer coming from C will write `x & 0xFF` and get silent nonsense, and strict mode does not change the meaning of operators (owner decision). Because logical `and` on two integers is rarely meant, I recommend a **checker error** in strict mode when `&`, `|`, `^` have two operands of a sized integer type: `error[S0108]: '&' is logical and on integers; use '&&' for bits`. Plain `and` stays legal for `bool`. This is a rejection, not a change of meaning, so it fits "strict only forces types".

Rules:

- `a && b`, `a || b`, `a ^^ b`: same type on both sides (a fitting literal adapts); result has that type. No promotion, so `uint8 && uint8` is `uint8` (in C++ it is `int`; the emitter casts back).
- `!!x`: complement within the width. `!!uint8(5)` is `250`. For signed types `!!x` is `-x - 1`, as for `int` today (`!!12` is `-13`). There is no promotion trap: C++ `~uint8_t(5)` is `int` `-6`, a classic bug.
- A literal operand must fit the type: `x && 0xF0` is fine for `uint8` and an error for `int8` (use `int8.from_bits(0xF0)`).

### 3.10 Comparison

`<  <=  >  >=  ===  !==` need the same type on both sides (a fitting literal adapts). Comparing `int32` with `uint32` is a compile error, so the C trap `-1 < 1u` (false in C, because `-1` becomes `4294967295`) cannot be written. If the programmer wants it, the conversion is visible: `int64(a) < int64(b)`.

`==` keeps its truthiness meaning (owner decision). The main design (R13) already makes `==` legal only on `bool`; sized integers follow that: `a == b` is a compile error pointing to `===`. `===` on two values of the same sized type compares the values (and different types are rejected at compile time, because the answer would always be false: R13).

A literal out of range in a comparison is an error, not "always false": `x < 300` with `x: uint8` is rejected (`300 does not fit uint8`). Rust has the lint `overflowing_literals` for this; y-- makes it an error.

### 3.11 Unary minus and `abs`

`-x` on an unsigned type is a **compile error** (Rust rejects it too; C++ wraps silently). Write `0 - x` (runs, and raises if `x != 0`) or `T.wrapping_neg(x)`. On a signed type `-MIN` raises `OverflowError`. `abs(x)` on a signed type raises for `MIN`; on unsigned it is the identity (and `abs` of an unsigned is a lint-level silly call: allowed).

### 3.12 `**`, indexes, ranges, dict keys, printing, `typeof`, parsing, hashing, `bigint`

| topic | rule |
|---|---|
| `x ** n` | result type is the type of `x`; `n` is any integer type, must be `>= 0` (`ValueError`); overflow raises. A literal exponent works the same. For `float32`: result `float32`, `n` int or float32 |
| list index `xs[i]` | `i` may be any sized integer except `uint64` (convert with `int(i)`); the value is used as an `int` (negative values index from the end, as for lists today; `uint` types can never be negative). The error is `IndexError` as today |
| `range(a, b)` | stays `range` over `int`. Bounds may be any sized integer except `uint64`; they widen to `int` (an exact conversion). The loop variable is `int`, not the bound's type. Reason: `range(0, 256)` over `uint8` bounds cannot even write the end value |
| `for x in xs` | element type of `xs` (`uint8` for a `list[uint8]`) |
| dict and set keys | allowed (they are hashable value types, R8). `dict[uint8, str]` accepts only `uint8` keys. `d[1]` with a literal adapts. Native `std::unordered_map<uint8_t, V>`. The VM stores the key as an `INT` `Value` (8.2); the hash is the hash of the integer, which is identical for equal values. Order of iteration is unspecified (D8 of the main design) |
| `println`, `string(x)`, f-strings | decimal text like `int`; `uint64` prints unsigned. `f"{x:x}"`, `:b`, `:o`, `:08b` apply to the value; for a negative signed value they print a sign and the magnitude (as `int` today). Use `T.to_bits(x)` first to see two's complement bits. The spec is checked at compile time (R27) |
| `typeof(x)` | folded at compile time to `"int8"`, `"uint8"`, ... `"float32"`; `int64` gives `"integer"` and `float64` gives `"float"` (aliases). A sized value that crosses into non-strict code becomes a plain int and has `typeof` `"integer"` there (8.5) |
| parsing | `T("17")` as in 3.6; whitespace and base prefixes as `int(str)` does (`int("12")` is `12` today; `int("999999999999999999999")` returns a bigint today, so for `int` strict-mode `int(str)` should raise `OverflowError`; this is a main-design item) |
| hashing | the hash of an integer value; `hash(uint8(5)) == hash(5)` is not a promise; do not compare hashes across types |
| `bigint` | `bigint(x)` exact for every sized integer; `T(b)` checked (`OverflowError`). `bigint + int8` is rejected: convert one side. (The main design says `int` widens implicitly to `bigint`; sized types do not, to keep one rule: convert first) |

### 3.13 C++ emitted for checked operations

Shared header `native_ops.hpp` (no VM include; the VM includes the same file, 8.3). All operations are templates on the C++ type. The shape:

```cpp
// proposed. T is int8_t..int64_t, uint8_t..uint64_t
template <class T> [[noreturn, gnu::cold, gnu::noinline]] void throw_overflow(const char* op);

template <class T> inline T add(T a, T b) {
#if defined(__GNUC__) || defined(__clang__)
    T r;
    if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0)) throw_overflow<T>("+");
    return r;
#else   // MSVC and others: portable, still defined behaviour
    if constexpr (sizeof(T) < sizeof(int)) {            // widen: cannot overflow int
        int r = int(a) + int(b);
        if (r < std::numeric_limits<T>::min() || r > std::numeric_limits<T>::max()) throw_overflow<T>("+");
        return (T)r;
    } else if constexpr (std::is_unsigned_v<T>) {
        T r = T(a + b);                                 // unsigned wrap is defined
        if (r < a) throw_overflow<T>("+");
        return r;
    } else {                                            // signed 32/64
        if ((b > 0 && a > std::numeric_limits<T>::max() - b) ||
            (b < 0 && a < std::numeric_limits<T>::min() - b)) throw_overflow<T>("+");
        return T(a + b);
    }
#endif
}
```

`__builtin_add_overflow(a, b, &r)` with all three of type `T` stores the wrapped result and returns true on overflow (GCC and Clang; the Clang page I fetched did not reach this section, so this is from memory: **not re-verified in this session**). For `int8`/`int16` GCC computes in `int` and tests the range: no special cost. The `wrapping_*` functions are `T(U(a) + U(b))` with `U` the unsigned type (no UB). `saturating_*` is `__builtin_*_overflow` then pick `MIN`/`MAX` from the operands' signs.

Cost: section 1.3 (1.1 to 1.7 on vectorisable loops, 3.5 on a dependent chain). Division: `if (b == 0) throw; if (is_signed && a == MIN && b == -1) throw; floor adjust` (about 5 instructions more than C). Shifts: `n >= BITS ? clamp : a >> n`.

Compile flags for generated code: **never** `-ffast-math`, and add `-fwrapv` as defence against any accidental signed overflow in emitted helper code. Also `-ffp-contract=off` (4.5).

---

## 4. float32 and float64

### 4.1 Relation to `float`

`float64` is a pure alias of `float` (a C++ `double`). The names exist so that a format-driven file can say both `float32` and `float64` side by side. `typeof` gives `float`. They are interchangeable everywhere. This is Rust's `f64` vs y--'s `float`, not a new type.

### 4.2 Promotion and mixing

Rules (proposed):

| expression | result |
|---|---|
| `float32 op float32` (`+ - * /`) | `float32` |
| `float32 op float64` | **`float64`**: the `float32` operand widens exactly. (Rust rejects this mix; Zig and Swift require a cast; NumPy promotes to `float64`; Mojo requires explicit.) |
| `float32 op literal` | the literal adapts to `float32` (rounded to nearest). A float literal that is out of range for `float32` (`1e50`) is a compile error, not `inf` |
| `float32 op int` | rejected; write `float32(n)` |
| `float32 op int32` | rejected too, for the same reason (not an exact conversion in general; `int16` and `uint8` would be exact, but one rule is easier) |
| `float32 < float32` | numeric compare; with `float64`: widen the `float32` first |

Decision on `float32 op float64`: the two safe options are "reject" (Rust, Swift, Zig, Mojo) and "widen" (NumPy). Widening is lossless and cannot hide a bug that matters, and y-- already widens `int` to `float`. I recommend widening for this single pair. If the owner wants the strictest language, rejecting is a one-line checker change (D2).

NumPy's lesson (NEP 50, fetched): `np.float32(3) + 3.0` was `float64` and `float32_array + 3.0` stayed `float32` under the old value-based rules; the replacement rule is "Python floats are weak and adopt the array's dtype". y-- gets the same effect without a "weak" concept only because there are no run-time-typed scalars: a **literal** adapts, a **variable** of type `float` does not.

### 4.3 Literals and printing

A literal `0.1` with context `float32` is rounded to the nearest `float32` (0.100000001490116...). `let x: float32 = 16777217` (an integer literal) is an error because it is not exact (`16777216` is the next float32).

**Printing is the hard part.** The VM prints a `float` with the shortest decimal that round-trips a double (`0.1 + 0.2` prints `0.30000000000000004`; `1/3` prints `0.3333333333333333`; `1.0` prints `1.0`; runs today). If a `float32` value were stored as a double and printed with that routine, `float32(0.1)` would print `0.10000000149011612`. Printing a `float32` must use the shortest decimal that round-trips **as a float32** (`0.1`). One shared formatter implements that: C++17 `std::to_chars(char*, char*, float)` gives the shortest round-trip digits (GCC 11 or newer; for an older compiler a loop trying 1 to 9 significant digits with `%.*g` and `strtof` until it round-trips gives the same digits). The layout around the digits (the `.0` suffix for whole numbers, the exponent rule, `inf`, `nan`) must reuse the code the VM already has for doubles, so that `float32(3)` prints `3.0` and a very large value switches to exponent form at the same threshold as `float`. That layout code is shared, in `native_ops.hpp`, called by both.

NaN and infinity print as `nan`, `inf`, `-inf` (runs today for doubles: `1e300 * 1e10` prints `inf`; `nan` prints `nan`).

### 4.4 NaN, infinity, division by zero

- IEEE behaviour: overflow of `+ - *` gives `inf`; `inf - inf` is `nan`; comparisons with `nan` are false; `nan !== nan` (runs today for doubles: `nan === nan` is false).
- **Division by zero is an error in y--** (runs today: `5 / 0.0` raises `DivisionByZeroError`), not `inf`. `float32` follows: `x / 0.0` raises. So `inf` appears only from overflow. The emitted code needs the `if (b == 0)` test, as it does for `float`.
- `//` and `%` on floats: whatever the main design settles for `float` (today `7.5 // 2` prints `3` and `typeof` is `integer`: a type-instability the main design should remove; I did not analyse it further). `float32` has no rule of its own: it uses the `float` rule applied in `float64` and converted back (open item, not decided here).
- `float32(x)` of a finite `float64` outside the `float32` range gives `inf` (IEEE conversion; the same thing that arithmetic overflow does). The literal case is a compile error (4.2).
- `int` conversion: `int32(f)` as 3.6.

### 4.5 Identical results in VM and native: how

1. **Basic operations.** For `+ - * /` and `sqrt`, computing in `double` and rounding once to `float` gives the same result as computing in `float`. This is a known theorem (Figueroa, "When is double rounding innocuous?": a double has more than `2p + 2` bits for a float's `p = 24`, since 53 >= 50). It lets the VM use its existing double code and round with `(float)`. **I did not re-derive this here; it is a literature fact I rely on.**
2. **Math functions** (`sin`, `pow`, `exp`, ...): C++ `std::sin(float)` calls `sinf`, which is not guaranteed to equal `(float)sin((double)x)`. Rule: **a `float32` math function is defined as `(float)f((double)x)`**. The emitter writes exactly that, and the VM does exactly that. They agree because both call the same double function. (This costs a little speed against `sinf`; the correctness comes first.)
3. **Fused multiply-add.** GCC's default `-ffp-contract=fast` (outside strict ISO mode) may fuse `a * b + c` into one FMA on a machine with FMA (`-march=native`), which changes the last bit against the VM's separate multiply and add. The generated program is compiled with `-ffp-contract=off`. (This is also a risk for plain `float` today; the main design should adopt it too.)
4. **x87.** On 32-bit x86 without SSE, `float` arithmetic uses extended precision. Not a supported target; the generated code uses `-msse2 -mfpmath=sse` when the target is x86-32. (From memory: not tested.)
5. **No fast-math, ever**: `-ffast-math` allows reassociation and `inf`/`nan` assumptions. It is forbidden for generated code.

---

## 5. `stack_array`

### 5.1 Declaration (proposed)

```ymm
~ proposed
#mode=strict
import int16, uint8, float32, stack_array from Native

let const SIZE = 4                                   ~ a compile-time constant (5.2)

define function main(): {
   let a: stack_array[int16, 4] = [1, 2, 3, 4]        ~ exactly 4 elements, checked at compile time
   let b: stack_array[uint8, SIZE] = [0] * SIZE       ~ [v] * N repeats
   let m: stack_array[stack_array[float32, 3], 3] = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]
   a[0] = 9
   m[1][2] += 0.5
   println(a, length(a), m[1])
}
```

Parser change (minimal): in `Parser::parseTypeSpec`, the loop that reads element types after `[` calls `parseTypeSpec(false)`, which expects an identifier. For `stack_array` and `bitset` the second argument is a constant integer expression. The change: `TypeSpec` gets one new field `long long size = -1` (and `base` stays `LIST` for `stack_array`, with a marker), and the arg loop accepts an integer literal or a `let const` name when the type name is one of the sized-container names. `list[int8, 4]` stays a syntax error ("takes one element type"). Nothing else in the grammar changes. I considered `stack_array(4)[int8]` using the `()` default slot: rejected, because that slot means "default value" (`list(1, 2)[int]`), so it would give two meanings to one syntax.

`.ymc` and `.yb` files store types as text (`TypeSpec::str()`), so the text form needs the size: `stack_array()[int16(), 4]`.

### 5.2 What counts as a compile-time constant

An integer **literal**; a top-level `let const` (or `let const` in the same function) whose initialiser is a constant expression; `+ - * // %` and parentheses over constants; `T.MAX`, `T.BITS`; `length` of a `stack_array` **type** is not a thing. Not a constant: a function call, a parameter, `length(xs)`, a non-const `let`. Error: `error[S0105 StrictError]: array size must be a constant integer >= 1`. Reason: C++ needs `N` in the type (`std::array<T, N>`). An N that is a const global works because the checker folds it before emitting. `N == 0` is rejected (zero-size arrays are a source of special cases in every language: Zig, Rust and C++ all allow them and then need care).

### 5.3 Semantics: value, shared, or reference?

Facts about y-- today (runs today, section C): `let b = a` for a list makes a **new container** with the same elements (shallow copy); `[t]` puts `t` itself into a list and a later in-place change through `l[0]` changes `t`. For a `stack_array` of scalars (the only element types allowed, 5.6) "shallow copy" and "deep copy" are the same, because scalars cannot be mutated in place.

So, for a plain assignment, passing, and returning, **the list rule already is value semantics**, and `std::array` has value semantics. They match; no conflict:

| situation | y-- today for `list` | `stack_array[T, N]` | C++ |
|---|---|---|---|
| `let b = a` | new container, shared elements | copy of N elements | `std::array<T, N> b = a;` |
| pass `f(a)` plain parameter | shallow copy semantics | copy (or `const&` if the callee never writes) | by value / `const std::array<T,N>&` |
| pass `f(@a)` | reference to the variable | reference | `std::array<T,N>&` |
| return `return a` | copy | copy (NRVO) | by value |
| field `self.pts` | held in the object | **inline in the struct** | `std::array<T,N>` member |
| `let l = [a]` (put in a list) | **shares `a`** (owner's rule) | **not allowed in v1** | see below |

**Collections.** The owner's rule says that putting a variable in a collection shares it. For a handle type the strict design stores a `y::Cell<T>` (a pointer to heap) per element (main design 1.4, R9). For an array that means `std::vector<y::Cell<std::array<T,N>>>`: one heap allocation per array and an indirection, which loses the layout benefit (`std::vector<std::array<float,3>>` is contiguous). Options:

- (a) Treat `stack_array` as a handle type: allowed in collections, stored in cells, sharing rule honoured exactly. Slow, layout lost, but correct.
- (b) Treat it as a value type in collections: `[a]` **copies**. Contiguous, fast. It breaks the owner's rule for this one type (observable: `let l = [a]; l[0][0] = 5` leaves `a` unchanged).
- (c) **Forbid** it as an element of `list`, `dict`, `set`, `tuple`, `ordered_map` in v1 (compile error that explains why). No rule is broken and nothing slow is generated. Later it can become (a) or (b) without breaking any v1 program.

Recommendation: **(c) now.** Use cases that need many small arrays (a list of 3-vectors) use a class with three `float32` fields, or one flat `list[float32]` indexed `3*i + k`, or a `stack_array[stack_array[float32, 3], N]` with a constant N. Decision D3.

The same applies to `bitset[N]` (7.2).

VM: a `stack_array` is a `ListObject` flagged fixed-size. `let b = a` already copies a list container. The only added behaviour is "no resizing", which the checker already forbids; the VM raises `RuntimeError` if a resizing method is reached through a path the checker could not see (it cannot happen for a checked program; kept as a guard).

### 5.4 Bounds checks

- A **constant** index outside `0..N-1` (or `-N..-1`) is a compile error (`error[S0109 StrictError]: index 7 is outside stack_array[int16, 4]`). It would always raise `IndexError`; the main design (D7) turns provable run-time errors into compile errors.
- Other indexes: checked, always, with the same `IndexError` as a list (text: `List index out of range` today; `stack_array` shares the VM and native message, so a program printing `e.message` agrees). Negative indexes count from the end, as for lists (runs today: `l[-1]` is the last element). In C++ `y::at(arr, i)` tests `i >= N` for the common non-negative case and handles `i < 0` on the cold path.
- Removal: in a `for i in range(0, length(a))` loop, or `for x in a`, the index is proven in range and the check is dropped (main design S8, bounds-check elision). Appendix B section 4 shows a predicted bounds test costs about 10% in a tight sum loop (0.171 s against 0.191 s, within noise) and 0% for random access (0.219 s both ways); so "always checked" is affordable, and elision is an optimisation, not a requirement.
- **No unchecked access** (section 10).

### 5.5 Iteration, methods, construction

- `for x in a do:` iterates over a copy of each element (`const T&`/value in C++). `for @x in a do:` gives a reference (writes go into the array).
- `length(a)` is the constant `N` (folded).
- Methods (proposed, signatures for the table): `a.fill(v) -> stack_array[T, N]` (in place; with the owner's optional bool `a.fill(v, false)` returning a changed copy), `a.reverse()`, `a.sort()` (same optional bool; sorting rules as lists), `a.to_list() -> list[T]` (a copy), `a.copy() -> stack_array[T, N]` (explicit), `a.contains(x)` is `x is in a`. No `append`, `pop`, `insert`, `extend`, `clear`, `remove`, `resize`: `error[S0111]: stack_array has a fixed size; use list[T]`.
- From a list: `stack_array[T, N].from_list(xs)` is awkward; prefer a conversion call `stack_array[T, N](xs)` raising `ValueError` if `length(xs) != N`. Both are optional; v1 can ship with literals, `[v] * N`, and `to_list`.
- Printing: `[1, 2, 3, 4]`, like a list. One print path, so VM and native agree. `typeof(a)` folds to `"stack_array"`.
- Equality: `a === b` compares element by element; the two types must be identical (`N` too).
- Ordering `<`: lexicographic, as lists.

### 5.6 Element types

Allowed: any of the numeric types (`int`, sized ints, `float`, `float32`, `bool`) and `stack_array` of those (a matrix). Not allowed in v1: `str`, `list`, `dict`, `set`, classes, `bigint`, `tuple`, `T | None`. Reason: these are handle types or non-trivial. The allowed set is "plain data": the C++ type is trivially copyable, `memcpy`-able, hashable as bytes, and safe to give to a C function. It also removes every sharing question inside the array. If handle elements are wanted later, they follow the cell rule (R9) and `std::array<y::Cell<T>, N>`.

### 5.7 Size limits and the stack

The generated program runs on a thread with a **1 GB** stack when it can be created (`include/ylang/transpiler_runtime.hpp`: `__y_run_big_stack`, `__y_thread_stack = 1L << 30`, with `pthread_attr_setstacksize`); if thread creation fails it falls back to the main thread (typically 8 MB: **not verified here**). The main design's recursion limit is 20,000 frames. So the budget per frame is 1 GB / 20,000 = about 52 KB, minus what the other locals need. Rules (proposed):

| where | limit |
|---|---|
| a `stack_array` of at most 4 KiB anywhere | always fine |
| local variable or by-value parameter | at most 64 KiB per array, and at most 16 KiB of array locals summed over one function **if that function is on a call cycle** (the checker knows this for R23). 20,000 x 16 KiB = 320 MB < 1 GB |
| a global (`let` at top level) or a class field | up to 16 MiB (static storage or inside a heap object, not in a frame) |
| anything bigger | `error[S0112 StrictError]: stack_array[T, N] is 2097152 bytes; limit 65536 for a local. Use list[T]` |

`bitset[N]` follows the same limits (`N / 8` bytes). A by-value array parameter is a copy in the callee frame; the emitter passes `const&` when the callee does not write, so the common case does not pay. The main design's risk 10 ("strict has no fixed arrays, so low risk") no longer holds with this library; this section is the update.

### 5.8 Class fields, returns, nesting

```ymm
~ proposed
#mode=strict
import float32, stack_array from Native

define class Particle: {
   #public:
      let self.pos: stack_array[float32, 3] = [0.0, 0.0, 0.0]    ~ inline in the struct
      let self.vel: stack_array[float32, 3] = [0.0, 0.0, 0.0]
      define function step(dt: float32): {
         for let i = 0 if i < 3 then i++ do: {
            self.pos[i] += self.vel[i] * dt
         }
      }
   #private:
   #protected:
}

define function origin() -> stack_array[float32, 3]: { return [0.0, 0.0, 0.0] }   ~ returned by value
```

```cpp
// emitted (cut)
struct Particle : y::Object {
    std::array<float, 3> pos = {0.0f, 0.0f, 0.0f};
    std::array<float, 3> vel = {0.0f, 0.0f, 0.0f};
    void step(float dt) { for (int64_t i = 0; i < 3; ++i) pos[i] = y::add(pos[i], y::mul(vel[i], dt)); }
};
static std::array<float, 3> yf_origin() { return {0.0f, 0.0f, 0.0f}; }
```

The class instance itself is on the heap (`y::Ref<Particle>`); only the array's storage is inline in it.

### 5.9 C++ mapping

`stack_array[T, N]` is `std::array<T_cpp, N>` (C++11, no standard bump). Element access goes through `y::at` for the checked path. Nested arrays are `std::array<std::array<float, 3>, 3>`, which is contiguous (row-major). `std::array` is an aggregate and trivially copyable when `T` is.

---

## 6. Views: `@` as span and string_view

### 6.1 What `@` means today

`@` marks a reference. At a definition, `@x` binds the parameter to the caller's *variable* (writes go back); at the call site the argument also carries `@`. `@const` makes it read-only. A reference variable `let r = @x` aliases `x`. (BOOK chapter 5; main design R5.) Runs today:

```ymm
define function bump(@n: int): { n += 1 }
define function main(): {
   let x = 1
   bump(@x)
   let r = @x
   r += 10
   println(x, r)        ~ 12 12
}
```

A reference to an *element* names an index, not an address: after `l.pop()` twice the reference `@l[1]` reads `NoType` forever (BOOK 5.7.3, runs today). So the VM's references are safe and dynamic; a native pointer or span would be undefined behaviour in the same situation. This is why a reference cannot simply be emitted as `std::span`.

Slices today (runs today): `l[1:3]` **copies** (`sl[0] = 99` does not change `l`), and clamps like Python (`[1, 2, 3][1:10]` is `[2, 3]`, `[5:7]` is `[]`). `@l[1:3]` is a run-time `TypeError` ("List index must be an integer"), so that spelling is free.

### 6.2 What each `@` parameter becomes in C++ today (main design R5), and what could change

| y-- parameter | C++ | could it be a view? |
|---|---|---|
| `@n: int` | `int64_t&` | no. A view of one scalar is a reference |
| `@xs: list[T]` | `std::vector<T>&` | **no**: the callee may `append`, `pop`, `clear` through `@` (that is what a reference to a list means). A span cannot resize. Emitting a span would change which programs are legal |
| `@const xs: list[T]` | `const std::vector<T>&` | a `Span<const T>` would be no faster (a `const&` to a vector is a pointer; a span is pointer + length). It would let `stack_array` arguments in too, but that is a different type issue (6.3) |
| `@s: str` | `std::string&` | no: in-place methods (`upper`, `append`) resize |
| `@const s: str` | `const std::string&` | **yes, as a pure emitter optimisation**: `std::string_view` avoids a temporary `std::string` when the argument is a string literal or substring. The program text does not change. Allowed only when the callee passes it to nothing that needs a NUL-terminated string. Belongs to S8 (performance passes), not to this library |
| `@x: stack_array[T, N]` | `std::array<T,N>&` | a view would allow other sizes: that is `span[T]` (6.3) |

Answer to the owner's idea ("`@` possibly emitted as `std::span` for sequences and `std::string_view` for strings"): **not for `@` as it is.** `@` means "the callee may change my variable", and a view cannot change what it points to the length of. A view is a different promise, so it gets a different type (6.3). `string_view` for read-only strings is an invisible optimisation.

### 6.3 `span[T]`: the new parameter-only type (proposed)

```ymm
~ proposed
#mode=strict
import uint8, stack_array, span from Native

define function sum(@const xs: span[uint8]) -> int: {       ~ read-only view
   let total = 0
   for b in xs do: { total += int(b) }
   return total
}
define function zero(@xs: span[uint8]): {                    ~ writable view: elements, not the length
   for @b in xs do: { b = 0 }
}
define function main(): {
   let a: stack_array[uint8, 4] = [1, 2, 3, 4]
   let l: list[uint8] = [10, 20, 30, 40, 50]
   println(sum(@const a), sum(@const l), sum(@const l[1:3]))      ~ 10 150 50
   zero(@l[0:2])                                                  ~ the first two elements of l become 0
}
```

Rules:

1. `span[T]` is **only legal as a parameter type**. Not as a local, field, element type, or return type (v1). This is Nim's `openArray` (the Nim manual says `openArray` "can only be used for parameters"), and for the same reason: a view that cannot be stored cannot outlive what it views.
2. It must be written with `@`: `@xs: span[T]` (elements writable, length fixed) or `@const xs: span[T]` (read only). A view is a reference, so it uses the reference mark; no new sigil.
3. A call passes a `list[T]`, any `stack_array[T, N]`, or a slice of either, with `@` or `@const` at the call site (mismatch is a compile error, R5). The slice form `@xs[a:b]` is accepted **only as an argument to a span parameter**. The bounds are clamped like the copying slice (6.1) and the view has the clamped length.
4. In the callee the span supports: `length(s)`, `s[i]` (checked, `IndexError`), `s[i] = v` (only for a writable span), `for x in s`, `for @x in s` (writable span only), `s.to_list()`, `s.sub(a, b)` (a narrower span, same lifetime). Nothing that changes the length: no `append`, no `pop`.
5. The callee cannot store the span, return it, capture it, or pass it on to a function that stores it (rule 1 makes the last impossible). It can pass it on to another `span` parameter (`@const s` forwarding).
6. `span` of `str`: none in v1 (6.6).

C++: C++17 has no `std::span` (C++20, cppreference). Choices:

| choice | for | against |
|---|---|---|
| `std::span` with `-std=c++20` for generated code | standard | forces C++20 compile for generated code (slower compile on old GCC, not all CI compilers); `operator[]` is **unchecked** (undefined on bad index): y-- needs `IndexError` with the VM's message |
| `gsl::span` / `tcb::span` | C++14 ports | a dependency; still unchecked (gsl may terminate) |
| **own `y::Span<T>` struct** (recommended) | 25 lines, header-only, checks like `y::at`, same code for `const`, no dependency, C++17 | must be written and tested |

```cpp
// proposed, in native_ops.hpp
template <class T> struct Span {                  // T may be const-qualified
    T* p; int64_t n;
    Span(T* p_, int64_t n_) : p(p_), n(n_) {}
    template <size_t N> Span(std::array<std::remove_const_t<T>, N>& a) : p(a.data()), n((int64_t)N) {}
    Span(std::vector<std::remove_const_t<T>>& v) : p(v.data()), n((int64_t)v.size()) {}
    T& operator[](int64_t i) const { if (i < 0) i += n; if ((uint64_t)i >= (uint64_t)n) throw_index(); return p[i]; }
    int64_t size() const { return n; }
    Span sub(int64_t a, int64_t b) const { /* clamp like list slices */ return {p + a, b - a}; }
};
```

A `Span<const T>` accepts a `std::array<T,N>` too (const conversion). The emitter passes `Span<T>` by value (16 bytes, trivially copyable, passed in registers).

### 6.4 Why this is safe without a borrow checker

The danger of a view is that the viewed storage goes away or moves. Where it goes wrong in other languages:

- C++ `std::span` and `std::string_view`: dangling after the owner is destroyed or reallocated (cppreference: invalidated "when an operation invalidates a pointer in the range"; `std::string_view{"x"s}` of a temporary dangles).
- Go: slices alias an array; `append` may or may not reallocate, so two slices sometimes share and sometimes not (a well-known trap; **memory**, not fetched).
- Rust: slices are safe because the borrow checker forbids mutating the owner while a slice lives.
- C# `Span<T>` is a `ref struct`: it cannot be a field of a class, cannot be boxed, cannot be captured by a lambda, cannot be an array element (Microsoft docs, fetched). The compiler enforces "stack only".
- Swift `Span` is `~Escapable`: its lifetime is tied to the thing it came from; cannot escape the scope (SE-0447, fetched).
- Nim `openArray`: parameter only.
- Zig slices: bounds checked; lifetime is the programmer's problem (illegal behaviour if stale).

Common design: **a view cannot be stored.** y-- adopts it (6.3 rule 1 to 5). That removes "owner destroyed" (a callee's frame is nested inside the caller's, and no `delete` of a variable is allowed in strict mode: R20).

What remains is "owner **resized** while the view is alive". It can only happen during the call, because the view cannot outlive the call. Three routes could resize the viewed list during the call: (1) the callee resizes the same list through another reference; (2) the callee calls something that resizes it through a global or a field; (3) a call that receives the list both as a span and as an `@list` parameter. One static rule closes all three:

> **Resize-free functions.** A function with a `span` parameter must not (transitively) call a resizing operation (`append`, `pop`, `insert`, `extend`, `clear`, `remove`, `delete xs[i]`, `sort`, `reverse`, reassigning a list variable, and so on) on any `list` that it did not create itself as a local.

The checker computes one bit per function, `resizesForeign`, on the whole-program call graph (strict programs are closed: R25). A function pointer or a virtual call counts as calling every function with a compatible signature. A function with a `span` parameter and `resizesForeign` set is rejected at its definition: `error[S0107 StrictError]: 'f' has a span parameter, so it must not resize lists it does not own (it calls xs.append at line 12)`.

Why this is enough: the only way to reach the viewed list is through a path the callee did not create. If the callee never resizes a list it did not create, the viewed list cannot be resized for the length of the call. A list the callee creates is a different list. Aliasing (`f(@const l, @l)` with the same `l` in both) is harmless for the span because the other parameter cannot resize either (rule applies to all lists of the function). This costs nothing at run time. It is a conservative check; some correct programs are rejected (a function that both takes a span and appends to its own `@out` parameter must be split in two). The check is implementable as one extra attribute pass in S5 (it needs the same call graph as R23 and the const analysis of R21).

The same rule makes `stack_array` spans always safe (arrays cannot resize at all) and a `stack_array` local cannot die while its span is used (the callee is nested).

VM behaviour is identical because no case differs: the VM span is a `ViewObject` (list, offset, length) with checked access. Bad programs do not pass the checker, so there is no "VM gives NoType, native crashes" gap like the element-reference case (6.1). That gap exists today for `@l[i]` element references in strict native code; the main design R5 forbids returned references and restricts others, and I recommend (not decided here) that strict v1 reject `let q = @l[i]` for a resizable list, for the same reason.

### 6.5 Views beyond parameters

| option | what it allows | cost |
|---|---|---|
| (a) parameters only (recommended) | everything in 6.3 | none |
| (b) also local views, `let v = @l[2:5]`, that never escape | cleaner code for "work on a window" | needs liveness: between creation and last use, the owner must not be resized or reassigned in the same function and must not be passed as `@`/`@const` to any function that has `resizesForeign` set. Doable (a local, intraprocedural, conservative pass), but it is the first thing that makes the checker flow-sensitive |
| (c) views in fields and lists, returns | what Rust and Swift (future) do | requires lifetimes: a borrow checker. **No.** |

Recommendation: (a) for v1; (b) later if programs need it. A local view can always be rewritten as a function taking a `span` parameter.

### 6.6 Strings

- `std::string_view` is read-only, non-owning, **not NUL-terminated** (cppreference). A mutable `@s: str` must stay `std::string&` (in-place methods resize). So there is no "mutable string view". A mutable sequence of bytes is `span[uint8]` over `list[uint8]` or `stack_array[uint8, N]`.
- Slices of a string as a view: `s[2:5]` copies today and `@const s[2:5]` is not defined. The only gain is avoiding an allocation. Not in v1. If added: `@const s[a:b]` as an argument to an `@const t: str` parameter, emitted as `std::string_view(s).substr(a, b - a)`, safe by the same resize-free rule applied to strings (in-place string methods count as resizing). I did not test the VM semantics of out-of-range string slices.
- `s.bytes()` returns a `list[uint8]` copy (UTF-8 bytes; `length("héllo")` is 6 in y--, so the byte view and `length` agree). A zero-copy byte span of a string would break the sharing rule in 5.3 style (the string can change in place), so not in v1.

### 6.7 Worth it?

Slices as views: yes as call-site sugar for a `span` parameter (it is where the copy hurts: `sum(xs[1000:2000])` copies 1000 elements). Views everywhere: no. The value of `span[T]` is mostly "one function for `list` and `stack_array`", and the byte-buffer helpers of 7.4 are written against it.

---

## 7. Other containers

Verdicts for version 1:

| candidate | v1? | reason |
|---|---|---|
| `ordered_map[K, V]` (sorted) | later (v2), design here | needs the dict machinery of S5 first; useful but not "native types" |
| `bitset[N]` | yes (v1, last item) | small, fits the `stack_array` machinery, 1/8 the memory of `list[bool]` |
| dynamic bit list | later | needs growth; `std::vector<bool>` is a trap, write own words |
| fixed-capacity list (`static_vector`, `ArrayVec`) | later | no heap and bounded; overflow rule to decide; after `stack_array` proves out |
| deque / ring buffer | later, **not in this library** | a general container (y-- list `pop(0)` is O(n)); belongs to the strict stdlib |
| flat hash map | no | an implementation choice for `dict`, invisible: S8 of the main design |
| struct-of-arrays | no | a layout transformation; objects are shared references, and the transformation would need an escape analysis |
| packed bool list | = dynamic bit list | |
| small string | no | `std::string` already has SSO; implementation detail |
| fixed-point / decimal | no (separate library) | a numeric domain library, not a layout type |
| SIMD vectors (`simd[float32, 4]`) | later (v3) | needs ISA choice; `float32` loops over `stack_array` auto-vectorise (1.3: 2.0 times) without it. Mojo makes SIMD primary; y-- has a `Vector` module (math vectors `<1, 2>`: boxed `Value`s of any numbers, dynamic dimension) which must not be confused |
| byte buffers and endianness helpers | **yes (v1)** | the main reason for `uint8` and `span` |
| saturating / wrapping helpers | **yes (v1)** | section 3.2 |
| bit operations | **yes (v1)** | section 7.4 |
| unchecked indexing | **no** | section 10 |

### 7.1 `ordered_map[K, V]`

**Which "ordered"?** Two meanings exist:

| meaning | example | C++ | iteration |
|---|---|---|---|
| **sorted by key** | `std::map`, Rust `BTreeMap`, Java `TreeMap` | red-black tree (`std::map`) or B-tree (Rust `BTreeMap`: B-1 to 2B-1 elements per node, fewer allocations, better cache behaviour; abseil `btree_map`) | ascending key order; also `first`, `last`, `lower_bound`, range queries |
| **insertion-ordered** | Python `dict` (3.7+), JavaScript `Map` | vector of entries plus a hash index (not in the standard library) | order of first insertion |

The owner thinks in C++ terms (`std::array`, `bitset`, `span`, `string_view`), and in C++ "ordered map" is `std::map`, "unordered" is `unordered_map`. Recommendation: **sorted by key**, named `ordered_map`. Insertion order is a different feature and would be named `insertion_dict` or be a dict mode (D8 of the main design, option (b)); it is **not** in this library. State the meaning in the name if the owner prefers: `sorted_map`. (Open decision D5.)

```ymm
~ proposed
#mode=strict
import ordered_map from Native

define function main(): {
   let m: ordered_map[str, int] = {}
   m["pear"] = 3
   m["apple"] = 5
   m["fig"] = 1
   for k, v in m do: { println(k, v) }          ~ apple 5, fig 1, pear 3  (key order)
   println(m.first_key(), m.last_key())          ~ apple pear
   println(m.keys_from("b"))                     ~ ["fig", "pear"]: keys >= "b"
}
```

Operations: `m[k]` (`KeyError` if missing), `m[k] = v`, `m.get(k, default)`, `k is in m`, `delete m[k]`, `length(m)`, iteration in key order, `m.keys()`, `m.values()`, `m.first_key()`, `m.last_key()` (`KeyError` on empty), `m.lower_bound(k) -> K | None` (first key >= k), `m.range(lo, hi) -> list[tuple[K, V]]` (a copy; keys `lo <= k < hi`), `m.pop_first()`, `m.pop_last()`. Complexity: O(log n) for lookup, insert, delete; O(n) iteration.

Pitfalls to design around:

- **Tuple keys.** y-- orders tuples by the **first element only** (owner's rule). So `(1, 2)` and `(1, 3)` are *equivalent* under `<`, and `std::map` would treat them as the same key. Rule: tuple keys are rejected in `ordered_map` (`error[S0113]: ordered_map keys need a total order; tuples compare by first element only`). `dict[tuple[...], V]` is not affected: it hashes.
- **Float keys.** `nan` breaks the strict weak order. Rule: inserting or looking up a `nan` raises `ValueError`.
- **Allowed keys:** `int`, sized ints, `float` (not nan), `float32`, `str`, `bool`, enums.
- Mutating the map while iterating it: same rule as `dict` today (not examined here; to be copied from the VM's dict iteration behaviour).
- Values that are handle types use cells (R9), as `dict` does.

C++ and measurements (1M random `int64` keys, Appendix B): `std::map` insert 0.64 s, find (1M) 0.53 s, iterate 0.077 s; `std::unordered_map` insert 0.33 s, find 0.052 s (10 times faster), iterate 0.041 s; a sorted vector with binary search, find 0.27 s (2 times faster than the tree, but O(n) insert). A B-tree would sit near the sorted-vector figure for find and keep O(log n) insert. So: `ordered_map` is **10 times slower on lookups than `dict`**. Say so in the docs: use `dict` unless order matters. Implementation: `std::map<K, V, y::Less<K>>` in v2 (no dependency); a vendored B-tree only if it is measured to matter.

VM: a `MapObject` holding `std::map<Value, Value, ValueLess>` using the VM's existing ordering (the one `sort` uses). Size M.

### 7.2 `bitset[N]`

```ymm
~ proposed
#mode=strict
import bitset from Native

define function main(): {
   let flags: bitset[64] = bitset[64]()            ~ all zero
   flags[3] = true
   flags.set(5)
   flags.flip(5)
   println(flags[3], flags.count(), flags.any())       ~ true 1 true
   let mask: bitset[64] = flags && flags              ~ bitwise ops between equal N
   println(flags)                                     ~ 0b000...01000 (64 digits, bit 0 is the rightmost: like std::bitset::to_string)
}
```

`N` is a compile-time constant as in 5.2 (`std::bitset<N>`; limit 16 MiB / 8). The VM cannot use `std::bitset<N>` with a run-time N, so it stores `vector<uint64_t>` words; both implement the same operations on the same bit numbering, so results agree. Operations: `b[i]`, `b[i] = bool`, `set(i)`, `reset(i)`, `flip(i)`, `flip_all()`, `count()`, `any()`, `all()`, `none()`, `&& || ^^ !!` between two `bitset[N]` of the same N, `<<` and `>>` (logical; **bits shifted out are dropped**: a bitset is a bit vector, not a number, so this is not an overflow; documented difference from integer `<<`), `to_uint64()` for `N <= 64` (`OverflowError` otherwise), `bitset[N].from_uint64(x)`. Index out of range: `IndexError`. Value semantics, like `stack_array` (same collection restriction, D3).

A bitset that must grow (a sieve of size `n` read at run time) needs the dynamic bit list (later). Until then `list[bool]` (1 byte per element) works.

### 7.3 Candidates judged "later"

- **Fixed-capacity list** `capped_list[T, N]` (Rust `ArrayVec`, C++ `static_vector`): `append` past `N` raises `OverflowError`; storage inline; same restrictions as `stack_array`. After v1.
- **Dynamic bit list** `bit_list`: `append(bool)`, `[i]`, `count()`; 64-bit words. The C++ `std::vector<bool>` is a trap (it is not a container of `bool`: `auto x = v[0]` is a proxy; `&v[0]` does not compile; not thread-safe per element), so the emitter must not use it for `list[bool]` either (10).
- **Ring buffer / deque:** strict stdlib, not here.

### 7.4 Bit operations and byte helpers (v1)

All are static functions on the unsigned types (so no method table on scalars is needed). Proposed signatures:

```text
uint32.popcount(x: uint32) -> int          ~ number of set bits
uint32.clz(x: uint32) -> int               ~ leading zeros (BITS for 0)
uint32.ctz(x: uint32) -> int               ~ trailing zeros (BITS for 0)
uint32.rotl(x: uint32, n: int) -> uint32   ~ n modulo BITS
uint32.rotr(x: uint32, n: int) -> uint32
uint32.byteswap(x: uint32) -> uint32
uint32.read_le(@const buf: span[uint8], offset: int) -> uint32    ~ IndexError if offset + 4 > length(buf)
uint32.read_be(@const buf: span[uint8], offset: int) -> uint32
uint32.write_le(@buf: span[uint8], offset: int, v: uint32)
uint32.write_be(@buf: span[uint8], offset: int, v: uint32)
float32.read_le(@const buf: span[uint8], offset: int) -> float32   ~ bit pattern; nan payloads preserved
```

Defined for `int16 uint16 int32 uint32 int64 uint64 float32 float64` (and `read`/`write` of one byte is just indexing). C++: `popcount` is `__builtin_popcount[ll]` (portable fallback loop; C++20 `std::popcount` not available); `clz`/`ctz` use `__builtin_clz` with a zero guard (those builtins are undefined for 0); `rotl` is `(x << n) | (x >> (BITS - n))` with `n %= BITS` and `n == 0` handled (the naive form shifts by BITS, which is undefined); `read_le` is `memcpy` into the integer (then `byteswap` on a big-endian host) so there are no unaligned-access or aliasing violations. The `memcpy` compiles to one load. Endianness of the host is a compile-time constant of the emitter and the VM uses explicit shifts, so the result is host independent.

Example (parse a 12-byte header: magic, version, length):

```ymm
~ proposed
#mode=strict
import uint8, uint16, uint32, span from Native

define function parse(@const buf: span[uint8]) -> uint32: {
   if uint32.read_be(@const buf, 0) !== 0x89504E47: { throw ValueError, "bad magic" }
   let version = uint16.read_le(@const buf, 4)
   return uint32.read_le(@const buf, 8)
}
```

(`0x89504E47` fits `uint32`, so the literal adapts.)

---

## 8. The VM side

The VM is the reference. Strict programs must give identical output on the VM and native. This section says how.

### 8.1 One shared implementation

Both the VM and `strict_rt.hpp` include one header, `include/ylang/native_ops.hpp` (proposed): checked add/sub/mul/neg/shift/div/mod for every width, the wrapping/saturating/checked forms, conversion rules, `float32` rounding and formatting, bit helpers, endian helpers, `Span`. It depends only on `<cstdint>`, `<limits>`, `<charconv>`. Same code on both sides means the same results by construction, including the error text. The cost is that the header must not include VM headers (the main design already requires a VM-independent strict runtime, 6.4).

### 8.2 Representation in `Value`

`struct Value` is 32 bytes: `type` (a 4-byte enum), three `bool`s plus `isAddress`, an 8-byte union of `iVal`/`fVal`/`bVal`/pointers, and a `shared_ptr<HeapObject>`. There is no spare field for "which width". Adding one grows `Value` or forces a change of `ValueType` to one byte. Two ways:

| | A: **static lowering** (recommended) | B: runtime tag in `Value` |
|---|---|---|
| ints | `Value` is a plain `INT`; `iVal` holds the value sign- or zero-extended. The strict compiler knows the static type of every expression (S2 annotates `Expr::sty`), so it emits **width-specific opcodes**: `ADD_CK kind`, `SUB_CK`, `MUL_CK`, `NEG_CK`, `SHL_CK`, `CMP_U64`, ... where `kind` is an operand (0..11) | a `numKind` byte in `Value`, set when a value is created; operations read it |
| float32 | `Value` is a `FLOAT` whose `fVal` is exactly a float32 value; `ADD_F32` etc. round after the operation | needs the tag to print |
| `uint64` above 2^63 | stored as the bit pattern in `iVal` (as `unsigned long long`); `CMP_U64`, `DIV_U64`, `STR_U64` read it as unsigned | the tag tells |
| printing, `string(x)`, f-strings | `println(x)` with a static type lowers to `FMT kind`; printing a container uses the container's `elemSpec` (a `TypeSpec` the VM already keeps on typed lists) | automatic |
| `typeof` | folded at compile time (R19) | read from the tag |
| `===` | same-kind compare: ordinary `INT`/`FLOAT` compare; the checker guarantees equal kinds | compare the tag too |
| cost | no change to `Value`; zero cost for non-strict programs; strict chunks use new opcodes; `Value` stays 32 bytes | `Value` grows to 40 bytes (a 25% memory hit for **every** program), or `ValueType` is shrunk to `uint8_t` (a change across the whole VM) |
| risk | a sized value that escapes without its static type (a boxed `any`, S7; the non-strict boundary, R25) loses the kind | none for that |

Recommendation: **A**. It is the same mechanism the main design already needs for checked `int` (5.4: "emits the checked integer opcodes... per-chunk strict flag"). Add a `numKind` operand to those opcodes rather than a second opcode family.

The escape rule for A: at the `any` or non-strict boundary, a sized integer becomes a plain `int` (value preserved; a `uint64` above `INT64_MAX` becomes a `bigint`), a `float32` becomes a `float` (exact). Coming back needs the checked conversion `as T`/`T(x)` (R25, 3.6). The native side does the same conversion, so both agree. `typeof` at the boundary says `integer` / `float`.

Typed list elements (`list[uint8]`): the VM keeps `ListObject.elements` as `Value`s (32 bytes per element) plus `elemSpec`. The existing write check (`enforceType`, "on every later write") gets a range test from the `TypeSpec`'s kind, so `xs.append(300)` on a `list[uint8]` raises `OverflowError` through every route (method call, index write, `extend`, a call through `any`), not only where the compiler sees a literal. `TypeSpec` gets a `numKind` field next to the new `size` field (5.1); its text form (`uint8()`) round-trips through `parseTypeSpecText` for `.ymc`/`.yb`.

### 8.3 Where range and overflow checks happen

In the opcode handlers `ADD_CK` etc., calling the functions of `native_ops.hpp` on `iVal`. Inline in the interpreter loop for `int64` (the main design's checked-`int`), through a small switch on `kind` for the rest. One more cold branch per arithmetic op. Cost in the VM: 1 to 3% on strict arithmetic, none elsewhere (guess, not measured: the VM already dispatches on type per op).

### 8.4 Per type: size of the VM work

| item | VM work | size |
|---|---|---|
| `int8..int32`, `uint8..uint32` (scalar ops, conversions, literals) | `numKind` operand on checked opcodes, conversion opcode, compile-time literal check, `TypeSpec` names | M |
| `int64`, `float64` aliases | parser/checker only | S |
| `uint64` | unsigned compare/divide/print opcodes, bigint boundary | M |
| `float32` | rounding after each op, shared formatter, math functions via double | M |
| `list[T]` of sized types | `elemSpec` range check | S (rides on the above) |
| `stack_array` | `TypeSpec.size`, fixed-length flag, constant-index compile check, matrix indexing | M |
| `span[T]` | `ViewObject` (list pointer, offset, length, writable flag), slice-view expression, call-site check | M |
| bit and byte helpers | native functions in the module | S |
| `bitset[N]` | `BitsetObject` (words), operators, print | M |
| `ordered_map` | `MapObject` | M |
| packed storage for `list[uint8]` etc. (8.6) | `TypedArrayObject`, every list method for it | L |

### 8.5 `.ymc` and `.yb`, `typeof`, printing, equality, ordering

- `.ymc`: new opcodes and `TypeSpec` fields change the format; bump `YMC_FORMAT_VERSION` (already planned for the strict flag in the main design 5.6; do both in one bump). The export table (signatures) contains the new type names.
- `.yb`: `.mode strict` directive plus the new opcode mnemonics; the assembler needs them (`src/assembler.cpp`).
- `typeof`: compile-time constant in strict code (3.12). Never visible to non-strict code, which only sees `int`/`float`.
- Printing: 3.12, 4.3. A `list[float32]` prints each element with the float32 formatter, because the list's `elemSpec` says `float32`.
- Equality and ordering: same-type only (the checker), `INT`/`FLOAT` compares; `uint64` through unsigned compare opcodes. Tuples order by the first element only (owner's rule) for tuples containing sized types too: the runtime comparator is the shared one, not `std::tuple`'s.

### 8.6 What can be a library (`liby-native.so`) and what cannot

How an external module works today (read from `src/interpreter.cpp` `resolveImport` and `/home/.../y-lib-qrgen`): `resolveImport` first looks in the built-in `modules` map (like `Vector`); if the name is missing it `dlopen`s `liby-<lowercase name>.so` from `./`, `build/`, or `~/.yenv/lib/`, then calls `extern "C" void YlangLoadModule(std::shared_ptr<Env>, const std::vector<std::string>&)`, which fills the environment with `Value::Native` functions and class objects. The library is compiled against the ymm headers (`include/ylang`, `src`) and takes its symbols from the running ymm.

| piece | as an external `.so` | must be in the core |
|---|---|---|
| new type names in annotations (`int8`, `stack_array[T, N]`) | **no**: the parser must know them before any module loads | parser, `TypeSpec`, checker |
| static types of expressions and the width-specific opcodes | **no** | checker, compiler, VM |
| overflow, literal fit, mixing rules | **no** | checker |
| functions: bit helpers, byte read/write, wrapping functions | yes, as `Value::Native` functions | but the **strict checker needs signatures at compile time** and a C++ twin in `strict_rt` |
| containers `ordered_map`, `bitset` as opaque objects with methods | possible (an `INSTANCE` with native methods) | the strict checker needs their method signatures and the strict runtime needs a C++ twin |
| `.ymmi` signature declarations | files shipped with the library | the checker must load them |

Conclusion: **built-in module in `src/stdlib/native.cpp`** for v1. A `.so` makes sense only for the later containers and only after the signature-file mechanism (`stdlib/strict/*.ymmi`, main design R26) exists, because without it a strict file importing the library could not be type-checked. The main design says dynamically loaded modules (`Events`, `Serial`, `Raylib`) are not strict-importable in v1; the same applies.

### 8.7 Packed storage (the "later" VM work)

For memory and zero-copy FFI in the **VM path** (not only native) a `TypedArrayObject : HeapObject` holding raw bytes and an element kind is needed; `list[uint8]`, `stack_array` and `span` over it read and write through typed accessors. Every list method and the `ValueHash`/printing/iteration code must learn it. Size L. Not required for correctness. Defer until a real program is memory-bound in the VM.

---

## 9. Interaction with the rest of strict mode

### 9.1 Class fields and layout

A class with sized fields becomes a struct whose fields are in declaration order (C++ does not reorder; padding is added for alignment). A struct `{uint8, int64, uint8}` is 24 bytes, `{int64, uint8, uint8}` is 16 (Appendix B). The emitter does **not reorder** (field order is observable through `__variable_names__`, R19). Advice in the docs: put wide fields first. A class derives from `y::Object`, so there is a header (reference count and a vtable pointer when virtual) before the first field: **a y-- class is not a C struct** and cannot be passed to C by pointer. Layout control (`packed`, explicit offsets, C compatibility) is **not** in v1: `__attribute__((packed))` makes misaligned loads and takes the address of a misaligned field; use `read_le` helpers (7.4) on a byte array for exact formats. A later `define record` (plain data, no header, trivially copyable, C layout) would be the honest tool for FFI structs. Not designed here.

### 9.2 Overloads on sized types

Allowed and resolved statically (R7). `describe(x: int8)` and `describe(x: int16)` are different overloads; a call `describe(5)` with a literal is **ambiguous** (a literal fits both) and is a compile error; write `describe(int8(5))`. A literal and `int` overload: `describe(x: int)` and `describe(x: uint8)`: `describe(5)` picks `int` (a bare literal is `int`), which is the least surprising rule. State it in the checker.

### 9.3 Boundary to non-strict code

Covered in 8.2: sized values are erased to `int`/`float` (or `bigint` for large `uint64`), and returning needs `T(x)`/`as T`. A `list[uint8]` passed to a non-strict function becomes a plain list of ints (copy, as the main design R25's boxed path does).

### 9.4 Standard library functions that take `int` or `float`

Rule: **no implicit widening** into library calls except where 3.3 allows it. `Math.Sqrt(x)` takes `float`; passing a `float32` widens (exact), passing an `int32` widens (exact). `Math.Pow(int8, int8)`: not exact (`int` to `float` of `int8` is exact, so allowed). `uint64` into a `float` parameter: rejected (convert). The library functions that return `int` give `int`; to store in a `uint8`: `uint8(f())` (checked). `length(x)` returns `int`. `Random.Int(0, 255)` returns `int`; `uint8(Random.Int(0, 255))`.

### 9.5 FFI and zero-copy

Today `cppCompile(code, sample, args)` passes values by **copying**: a list becomes `std::vector<elementType of its first element>` where the types it knows are `long long`, `double`, `bool`, `std::string` (`src/stdlib/ffi.cpp`: `getDeepCppType`). A list of `uint8` would arrive as `std::vector<long long>`. The main design (R29, S9) proposes a typed inline C++ function. With this library the parameters can be views, so the generated C++ is a direct call with no copy:

```ymm
~ proposed (combines S9 of the main design with span)
#mode=strict
import float32, span from Native

define cpp function dot(@const a: span[float32], @const b: span[float32]) -> float32: """
   float s = 0.0f;
   for (int64_t i = 0; i < a.size(); i++) s += a[i] * b[i];
   return s;
"""

define function main(): {
   let xs: list[float32] = [1.0, 2.0, 3.0]
   let ys: list[float32] = [4.0, 5.0, 6.0]
   println(dot(@const xs, @const ys))       ~ 32.0
}
```

Native: the body is pasted into `static float yf_dot(y::Span<const float> a, y::Span<const float> b)`: no copy, the `Span` points into the vector. VM: falls back to `cppCompile` with the arguments copied into `std::vector<float>` (needs `getDeepCppType` taught `float`; today it would use `double`), so the result equals the native one; it is slower on the VM, but the project only needs identical results. The span guarantees (6.4) hold for the pasted C++ **only if the C++ author respects them**: the body must not store `a`. That is a documented rule of `define cpp function`, not something the compiler can enforce.

For an external C library, a `span[T]` argument becomes `(p, n)`; a `stack_array[T, N]` argument becomes `T*`. Only those two forms cross: no raw pointer type exists in y-- (section 10).

### 9.6 Binary file I/O

`FileStream` opens files for text (`Open`, `SafeOpen` in `src/stdlib/io.cpp`; I found no byte-level read or write there; **not fully verified**: the file object's methods live elsewhere and I did not read all of them). Proposed additions, needed for the byte helpers to be useful: `f.read_bytes(n) -> list[uint8]`, `f.write_bytes(@const buf: span[uint8])`, `FileStream.read_all_bytes(path) -> list[uint8]`. These need a stdlib signature each (R26) and work with every VM/native path since both use `std::vector<uint8_t>`.

---

## 10. What NOT to include

| tempting | why not |
|---|---|
| raw pointers, `address_of`, pointer arithmetic | breaks every guarantee of strict mode (R5 forbids dangling references; the VM has no addresses) and the VM could not mirror it |
| manual memory (`alloc`/`free`) | leaks, double free; the language has reference counting |
| unchecked casts between types (`reinterpret_cast`) | the VM cannot reproduce it. `from_bits`/`to_bits` on same-width integers, and `float32.from_bits`/`to_bits`, are the only reinterpretations and are fully defined |
| implicit narrowing | the cause of most C bugs; rejected by Rust, Swift, Go, Zig, Mojo |
| **unsigned as the default index or size type** | C++ `size_t`: `i < v.size()` with `int i = -1` is false (cppreference; the classic bug). Kotlin's own docs list collection sizes and indices as a *non-goal* for unsigned types ("signed integers help catch accidental overflows"). `length` returns `int`, indexes are `int` |
| UB-based optimisation (signed overflow assumed away, `__builtin_unreachable`, `-ffast-math`, strict aliasing tricks) | the project compares `-O0` with `-O3` output to find UB; one UB would make VM and native differ by optimisation level |
| `std::vector<bool>` for `list[bool]` | proxy reference, not a real container; use `std::vector<uint8_t>` or `unsigned char` |
| unchecked indexing (`get_unchecked`) | cheap checks (1.3: 0 to 15%); a way around them makes bugs invisible |
| wrapping as the default | 3.2 |
| a promotion table | 3.3 |
| `byte` as a second name for `uint8` | two names for one type; use `uint8` |
| arbitrary-width ints (`int7`, Zig `u7`) | no C++ type, no need |
| `float16`, `bfloat16` | no portable C++17 type and no way to make the VM equal; later if a platform needs it |
| a `char` type | strings are UTF-8 bytes; a byte is `uint8` |
| user-defined generics to write `stack_array` helpers for any T/N | owner decision: none in v1. Built-ins are generic inside the compiler |
| alias declarations (`type Mat = ...`) | not asked for; a `let const N` and a class are enough in v1 |

---

## 11. Staged plan

Sizes: S = a day or two, M = about a week, L = several weeks. Stage names `N1..N6` are this library's; the dependency on the main design's S1 to S9 is stated for each. Nothing here can start before the main design's S1 (the pragma): the library is gated by it.

| stage | content | needs | size | files |
|---|---|---|---|---|
| **N0** | pragma gate for the import: `import ... from Native` is accepted only in strict files; the module is an empty built-in; errors S0100 and S0102 | S1 | S | `src/parser.cpp` (reject), `src/stdlib/native.cpp` (new, registers `modules["Native"]`), `src/diagnostics.cpp`, `src/explain_text.cpp`, `tests/strict/bad_native_import.ymm` |
| **N1 (first deliverable)** | **sized integers + `list` of them + conversions + overflow + wrapping/saturating/checked + bit helpers**: `int8 int16 int32 uint8 uint16 uint32` (+ `int64` alias); literal fit; same-type rule; conversions `T(x)`, `.wrap`, `.saturate`, `.checked`; `&`-on-integers lint; `MIN/MAX`; `popcount clz ctz rotl rotr byteswap`. `uint64` follows in N1b. Useful alone: byte buffers (`list[uint8]`), hashes, checksums, 32-bit arithmetic | S2 (static types, the per-chunk flag, checked opcodes) and, for native, S3 | L (the VM and checker half is M, the shared header is S) | `include/ylang/native_ops.hpp` (new, shared), `include/ylang/types.hpp` (`TypeSpec.numKind`), `src/parser.cpp` (type names), `src/strict_check.cpp`, `src/compiler.cpp` + `src/vm.cpp` (`numKind` operand), `src/serialization.cpp` + `src/assembler.cpp`, `src/stdlib/native.cpp`, `strict_rt` header, emitter |
| N1b | `uint64` (unsigned compare/div/print, `bigint` boundary) | N1 | M | same files |
| N2 | `float32` and `float64` alias, shared formatter, `-ffp-contract=off` | N1, S3 | M | `native_ops.hpp`, `strict_rt`, emitter flags |
| N3 | `stack_array[T, N]` including the parser size argument, fixed-size lists in the VM, nested, as fields, limits | N1, S3, S4 (classes for fields) | M | `src/parser.cpp`, `types.hpp` (`TypeSpec.size`), checker, VM `fixedLen`, `strict_rt` |
| N4 | `span[T]` parameters, `@xs[a:b]` call-site views, `resizesForeign` pass, `y::Span<T>`, byte read/write helpers over spans | N3, S5 (signature table, const analysis) | M to L | checker call-graph pass, `ViewObject`, `strict_rt` |
| N5 | `bitset[N]` | N3 | M | `BitsetObject`, `strict_rt` |
| N6 | `ordered_map` (sorted) | S5 (dict machinery) | M | `MapObject`, `strict_rt` |
| N7 | `define cpp function` with spans (zero-copy FFI); binary `FileStream` methods | N4, S9 | M | ffi, io |
| later | packed VM storage (8.7), local views, `capped_list`, `bit_list`, SIMD, `define record` | | L each | |

**Tests.** Every item gets: `tests/strict/native/*.ymm` with `.expected`; a table-driven boundary generator (a script that, for each type, op and boundary operand pair from `{MIN, MIN+1, -1, 0, 1, MAX-1, MAX}`, writes a y-- test and computes the expected answer or error with Python big integers, then runs VM and native and compares: this is the only practical way to cover 8 types x 12 operations); `transpile_check.py` for VM-vs-native; `transpile_opt_check.sh` (`-O0` vs `-O3`: finds UB in the emitted helpers); a float32 printing test with 1000 random float32 bit patterns (print on VM and native; compare text; round-trip with `strtof`); the rejection tests, one per error code S0100 to S0113, each run through `ymm file`, `-c` and `--emit-cpp` with equal diagnostics (as the main design S1 requires).

---

## 12. Open decisions for the owner

### D1. Overflow rule for sized integers

- (a) **`OverflowError` for all, wrapping/saturating/checked by name** (3.2). Consistent with `int` (main D1). Costs 1.1 to 1.7 on vectorisable loops, 3.5 on dependent chains.
- (b) Wrap for unsigned, error for signed (Nim). Two rules; `uint8(0) - 1` is 255 silently.
- (c) Wrap for all. Fastest. A value moved from `int` to `int32` changes behaviour silently; hashes are easy to write.
**Recommendation: (a).** Add Zig-style wrapping operators later if programs need them.

### D2. Implicit conversions

- (a) **None except fitting literals and exact widening into `float64`** (3.3, 3.4, 4.2).
- (b) Lossless widening between integer types is implicit (`int8 -> int16 -> int32 -> int64`, `uint8 -> int16`, ...), as Nim does. `int32 + int` then works.
- (c) Promote like C. Rejected everywhere (3.3).
Also inside D2: `float32 op float64` widens (recommended) or is rejected.
**Recommendation: (a)**, because (b) can be added later without breaking anything and (a) cannot be re-tightened. Expect complaints about `int32 + int`; the message shows the one-word fix.

### D3. `stack_array` (and `bitset`) semantics

- (a) Handle type: collections hold cells; the owner's sharing rule applies exactly. Correct, slow, not contiguous.
- (b) Value type: `[a]` copies. Fast, contiguous. Breaks the rule for this type.
- (c) **Forbidden as a collection element in v1; value semantics on assignment, passing and return** (5.3).
**Recommendation: (c)**; revisit (a) or (b) when a real program needs a list of arrays.

### D4. Do views exist beyond parameters?

- (a) **No: `span[T]` as a parameter type and `@xs[a:b]` at call sites only** (6.3, 6.5).
- (b) Also non-escaping local views (flow-sensitive checker).
- (c) Views in fields, lists and returns (a borrow checker).
**Recommendation: (a)**. And whether `span` accepts a `list[T]` at all, or only `stack_array`: accept both under the resize-free rule (6.4). If the check proves too hard to get right, ship (a) with `stack_array` only and add `list` after.

### D5. The meaning of `ordered_map`

- (a) **Sorted by key** (`std::map`; B-tree later). Name `ordered_map` or `sorted_map`.
- (b) Insertion-ordered (Python `dict`). Would be a dict mode (main D8).
- (c) Both, under two names.
**Recommendation: (a), and name it `ordered_map`** if the owner means C++'s map; `sorted_map` if the owner wants no ambiguity.

### D6. The library name

- (a) **`Native`**; (b) `Sized`; (c) `Lowlevel`.
**Recommendation: (a).**

### D7. `int64` and `float64`: aliases or distinct types

- (a) **Aliases of `int` and `float`.**
- (b) Distinct types requiring conversion from `int`/`float`.
**Recommendation: (a).** (b) buys nothing and breaks every library signature.

### D8. `uint64` in version 1

- (a) **Yes, from N1b**, with the bit-pattern representation and `bigint` at the boundary (8.2).
- (b) Not until a program needs it. It is the type with the most special cases (printing, comparison, conversion to `int`, `float`).
**Recommendation: (a) after the other widths work**, because 64-bit hashes (FNV-64, xxHash) and file sizes need it.

### D9. Syntax for the array size

- (a) **`stack_array[T, N]`** with a small parser extension (5.1).
- (b) `stack_array(N)[T]` (reuses the `()` slot; clashes with "default value").
- (c) `stack_array[T][N]` (looks like nested indexing).
**Recommendation: (a).**

### D10. `&` on integers in strict mode

- (a) **Checker error pointing to `&&`** (3.9). No meaning change, just a rejection.
- (b) Leave it (a silent trap).
**Recommendation: (a).**

---

## 13. Risks

1. **VM and native drift.** The biggest risk. Mitigation: one shared header (8.1), the boundary-table generator (11), `-O0`/`-O3` comparison. mypyc's split (interpreted 256, compiled 0) is the warning.
2. **float32 printing and math.** Silent differences in the last digit. Mitigation: shortest-float32 formatter shared, math via double, `-ffp-contract=off`, the 1000-pattern test. Unverified: the double-rounding theorem for the VM path is a literature fact I did not re-check.
3. **`Value` has no room for a tag.** Option A avoids it (8.2) but depends on S2 annotating every expression. Values that lose the static type (`any`, the non-strict boundary) lose the kind; the erasure rule is documented.
4. **Stack use.** Arrays in frames against 20,000 frames and a 1 GB stack (5.7). The limits are computed from the figures, not tested. The fallback thread-less path (8 MB) was not checked.
5. **Parser changes** (`TypeSpec.size`, new names, `@xs[a:b]`) touch code that `.ymc` serialisation parses back. Every change needs a round-trip test.
6. **The resize-free check is conservative.** Some correct programs are rejected; function pointers and virtual calls widen the call graph. If real programs hit it often, drop to `stack_array`-only spans (D4).
7. **Operator surprises that exist already:** `&` is logical, `^` is `xor`, `==` is truthiness, `//` of a float returns an int. The library cannot fix them. The `&` lint (D10) helps.
8. **Scope creep.** The list of "later" items is attractive. The first deliverable is N1 alone.
9. **Checked-arithmetic speed.** 3.5 times on a dependent chain is a real cost for hash-style code. The wrapping functions are the answer, but a program written naturally with `+` will be slower than the C it is compared to. Say so in the book chapter.
10. **Dict and map order.** `ordered_map` iterates in key order; `dict` does not promise an order; a program mixing the two must not confuse them.
11. **Owner rules that interact:** tuple ordering by first element only (breaks `ordered_map` tuple keys: rejected, 7.1); `[t]` shares (drives D3); imports block-scoped (type names need a top-level import, 2.2); imported functions are const (the `T.wrapping_add` forms are always const).

---

## Appendix A. Prior art

Pages fetched in this session are marked (F). Marked (M) are from my own knowledge and were **not** re-checked now. Fetched text that was clearly the fetch tool's own recollection rather than the page (the Swift `InlineArray` page returned only a title) is marked (M*).

| System | Sized ints, overflow, conversions | float32 | Fixed arrays | Views | What went wrong or is regretted |
|---|---|---|---|---|---|
| **Rust** (F) | no implicit conversions; `as` truncates; `try_from` checked; overflow panics in debug, wraps in release; `wrapping_`, `checked_`, `overflowing_`, `saturating_` | `f32`, no implicit mix with `f64` | `[T; N]`, stack, `N` constant; bounds panic | slices, safe by the borrow checker | release builds differ from debug; the book says relying on wrap is an error |
| **Zig** (F) | `+ -` overflow is illegal behaviour (checked in safe modes, undefined in ReleaseFast); `+%` wrap; `+|` saturate; arbitrary width `u7` up to 65535 bits; `@intCast`, `@truncate` (M) | `f32` | `[N]T` | slices are fat pointers, bounds checked | ReleaseFast: overflow becomes undefined |
| **Swift** (F) | `+ - *` trap; `&+ &- &*` wrap; `addingReportingOverflow`; no implicit conversion; `Int8(exactly:)`, `truncatingIfNeeded`, `clamping` | `Float`/`Double`, explicit | `InlineArray<N, T>` / `[N of T]`, value semantics, Swift 6.2 (M*) | `Span` (SE-0447, F): non-escapable, lifetime tied to its source, bounds checked | `UnsafeBufferPointer` escaped closures; `Span` is the fix |
| **Go** (F) | wraps silently, signed and unsigned; explicit conversions; a constant that does not fit is a compile error | `float32` | arrays are values (copy on assignment) | slices share the array (F); `append` pitfall (M) | silent wrap |
| **C / C++** (F cppreference) | usual arithmetic conversions; `unsigned char + unsigned char` is `int`; signed vs unsigned comparison converts the signed side (`-1 < 1u` false); signed overflow UB; unsigned wraps; `-fwrapv`; `__builtin_add_overflow` (M) | `float`; promotion rules differ with `FLT_EVAL_METHOD` (M) | `std::array<T, N>` | `std::span` C++20 (F), `std::string_view` C++17 (F): dangling, not NUL-terminated | `size_t` indexes make `i < v.size()` with `-1` false |
| **C#** (F for ref struct) | `checked`/`unchecked` (M); no implicit narrowing | `float` | arrays are heap (M); `stackalloc` (M) | `Span<T>`: `ref struct`, stack only, no class field, no boxing, no lambda capture (F) | the restrictions are the design |
| **Java** (M) | no unsigned types (`byte` is signed; `& 0xFF` idiom); wraps; `Math.addExact` throws | `float` | arrays are heap objects | none | no unsigned |
| **Kotlin** (F) | `UByte`..`ULong` inline classes; literals `1u`; explicit conversions; unsigned arrays (`UByteArray`) are Beta | | | | docs state unsigned types are a **non-goal for sizes and indices** |
| **Nim** (F) | unsigned ops wrap; `+% -%` for unsigned reading of signed; only widening conversions are implicit; a literal that fits adapts; `0b10000000'i8` is -1 by bit width; signed overflow raises (M) | `float32` | `array[N, T]` (M) | `openArray`: **parameters only** (F) | |
| **Crystal** (M) | `Int8`..`UInt64`; `+` raises `OverflowError`; `&+` wraps | `Float32` | `StaticArray(T, N)` | `Slice(T)` | |
| **Julia** (M) | `Int8`..`UInt128`; wraps silently; `Base.checked_add`; mixed arithmetic promotes | `Float32` | `NTuple`, `SVector` (StaticArrays) | `view`, `SubArray` | |
| **D** (M) | `byte ubyte short ... ulong`; wraps; integer promotion like C; `std.experimental.checkedint` | `float` | static arrays `T[N]` are values | slices `T[]` (pointer + length) | slices alias; `a.length` can dangle |
| **Odin** (M) | `i8`..`u64`, `f32`; wraps; explicit conversions | | `[N]T` | slices `[]T` | |
| **Mojo** (F) | `Int8`..`UInt256`, `Float32/64`, `SIMD`; both signed and unsigned **wrap**; no automatic widening or narrowing; `cast()` | IEEE | page does not mention `InlineArray`/`Span` | | |
| **mypyc** (F) | `i64 i32 i16 u8`: **compiled arithmetic wraps; interpreted native ints behave like `int` (`u8(255)+1` is 256)**; implicit int<->native; native types do not mix with each other; `int` operand coerces ("sticky"); narrowing truncates; from `int` raises `ValueError` if out of range | `float` only | | | "Lists always contain boxed integers": no memory gain for lists |
| **Cython** (M) | `cdef int` etc.: C semantics (wrap), `cython.overflowcheck` directive | `cdef float` | C arrays, typed memoryviews | memoryviews | C overflow rules leak in |
| **NumPy** (F) | NEP 50: Python scalars are "weak", adopt the array's dtype; `uint8(100) + 200` is `uint8(44)` with a warning; `uint8(1) + 300` is an exception; old value-based promotion removed | `float32 + python float` stays `float32`; `float32 array * float64` is `float64` | | | silent overflow after indexing a `uint8` array; `np.float32(1/3) == 1/3` changed |
| **LuaJIT FFI** (M) | cdata ints with C semantics | `float` | `ffi.new("int[16]")` | pointers | |
| **AssemblyScript** (M) | `i8..i64`, `u8..u64`, `f32`; wrap | | `StaticArray<T>` | | |
| **Dart** (M) | `int` is 64-bit; `Uint8List`, `Int32List`, `Float32List` typed data (fixed length) | | typed lists | `Uint8List.view`, `sublistView` | |
| **JavaScript** (F) | typed arrays: `Uint8Array` wraps modulo 2^8 and truncates fractions; `Uint8ClampedArray` clamps and rounds half to even; NaN becomes 0; out-of-range index writes are **silently ignored**; fixed length | `Float32Array` | fixed length | views over one `ArrayBuffer` share memory | silent ignore of bad writes |
| **Python** (M) | `dict` keeps insertion order (3.7+) | | | | |
| **Rust `BTreeMap`** (F) | | | | | B-tree: B-1 to 2B-1 elements per node, fewer allocations, better cache use, more comparisons; iteration in key order |

### Sources

- Rust data types, overflow, arrays: https://doc.rust-lang.org/book/ch03-02-data-types.html
- Rust `BTreeMap`: https://doc.rust-lang.org/std/collections/struct.BTreeMap.html
- Zig integer overflow, wrapping and saturating operators, slices: https://ziglang.org/documentation/master/#Integer-Overflow
- Swift overflow operators and conversions: https://docs.swift.org/swift-book/documentation/the-swift-programming-language/advancedoperators/
- Swift `Span` (SE-0447): https://github.com/swiftlang/swift-evolution/blob/main/proposals/0447-span-access-shared-contiguous-storage.md
- Swift `InlineArray`: https://developer.apple.com/documentation/swift/inlinearray (the fetch returned only a title; details above from memory)
- Go specification (integer overflow, constants, arrays and slices): https://go.dev/ref/spec#Integer_overflow
- C++ usual arithmetic conversions: https://en.cppreference.com/w/cpp/language/usual_arithmetic_conversions
- C++ `std::span`: https://en.cppreference.com/w/cpp/container/span
- C++ `std::string_view`: https://en.cppreference.com/w/cpp/string/basic_string_view
- C# `ref struct`: https://learn.microsoft.com/en-us/dotnet/csharp/language-reference/builtin-types/ref-struct
- Kotlin unsigned types: https://kotlinlang.org/docs/unsigned-integer-types.html
- Nim manual (`openArray`, integers): https://nim-lang.org/docs/manual.html
- Mojo types: https://mojolang.org/docs/manual/types
- mypyc native integers: https://mypyc.readthedocs.io/en/latest/using_type_annotations.html
- NumPy NEP 50: https://numpy.org/neps/nep-0050-scalar-promotion.html
- MDN `Uint8ClampedArray`: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Uint8ClampedArray
- Clang checked-arithmetic builtins: https://clang.llvm.org/docs/LanguageExtensions.html#checked-arithmetic-builtins (the fetch did not reach that section; signatures from memory)
- Double rounding is innocuous for `+ - * / sqrt` when the wide format has at least `2p + 2` bits: S. Figueroa, "When is double rounding innocuous?", ACM SIGNUM Newsletter 30(3), 1995 (M, not fetched)

---

## Appendix B. Micro-measurements

Machine: x86-64, 12 hardware threads, shared with other jobs (load average 2 to 6 during the runs). GCC 16.2.1, `-O2 -std=c++17` (and `-O3` where stated). Best of 5 (3 for the maps). Single thread. Treat as +-20%. Code: `docs/native-types-bench/bench.cpp` and `docs/native-types-bench/size.cpp` (committed with this document). Build: `c++ -O2 -std=c++17 bench.cpp -o bench`.

Raw output of `bench` at `-O2`:

```text
== 1. sum of 64M elements (s, best of 5)
uint8 0.0142  int32 0.0160  int64 0.0248
== 1b. cache resident (16K elements x 20000 reps, s)
uint8 0.0632  int32 0.0460  int64 0.0550
== 2. y = a*x + y, 4M elements x 50 reps (s)
float32 0.0836  float64 0.1978
   in cache (8K elements x 20000 reps): float32 0.0245  float64 0.0501
== 3. checked arithmetic, 16M-element sum (s)
int32 wrap 0.0035  int32 checked 0.0059 | int64 wrap 0.0075  int64 checked 0.0082
uint8 pair-add: wrap 0.0022  checked-portable 0.0037
dependent chain 200M mul+add: unchecked 0.0888  checked 0.3089
== 4. array vs vector, 256 x 4M reps (s)
std::array<int64,256> 0.1712   vector with manual bounds test 0.1908
random index 32M reads of a 8M-element vector: unchecked 0.2198  checked 0.2191
== 5.
maps n=1048576 (s)         insert   find   iterate
  std::map             0.637  0.525  0.077   (red-black tree, sorted)
  std::unordered_map   0.326  0.052  0.041   (hash, unordered)
  sorted vector       build-by-sort only  0.265 find (binary search)
  insertion-ordered    0.215 insert (vector + hash index)
```

(The label "sorted vector ... find" prints the find time, 0.265 s; the build-by-sort time is not shown.) At `-O3`: sums `uint8 0.0149 int32 0.0203 int64 0.0307`; cache-resident `0.0665 / 0.0476 / 0.0607`; axpy `float32 0.0952 float64 0.2170`, in cache `0.0249 / 0.0520`; int32 checked `0.0084` against wrap `0.0034`; int64 `0.0098` against `0.0064`; chain `0.4868` against `0.1325` (the `-O3` run was only recorded up to section 3).

Notes: the "array vs vector" figures differ by 11% in this run; the bounds test is a predicted branch and I read it as noise. The chain benchmark mixes a multiply and an add with recovery code `t = 1` on overflow; its checked/unchecked ratio (3.5 at `-O2`, 3.7 at `-O3`) is a worst case for a latency-bound loop. `size.cpp` output: `Value(mirror)=32 int64=8 int8=1 float32=4`, `struct{u8,i64,u8}=24 reordered=16 std::array<u8,16>=16`.

What I did **not** measure: any y-- program on the VM with sized types (they do not exist yet); compile time of generated code with `std::array`/`Span`; stack behaviour of large frames; MSVC; a B-tree map; `std::to_chars(float)` against a `%.9g` loop.

---

## Appendix C. Facts about y-- found while researching (all run on the prebuilt `ymm`)

- Type annotations parse as `name [ '(' defaults ')' ] [ '[' types ']' ] ( '|' ... )*` (`Parser::parseTypeSpec`); `list[int]`, `dict[str, int]` work today (runs today: `let a: list[int] = [1, 2]`); an unknown lower-case type name is a syntax error; element arguments must themselves be types (an integer is not accepted).
- `import Name, Name from Module` (members first); modules are built in (`modules[...]`, like `Vector` in `src/stdlib/math.cpp`) or `liby-<name>.so` with `YlangLoadModule`.
- The existing `Vector` module is a dynamic math vector (`std::vector<Value>`, any numbers, `vector(1.5, 2)`), not typed numeric storage.
- `Value` is 32 bytes in a mirror (type 4, flags 4, union 8, `shared_ptr` 16).
- `&` `|` `^` `!` are logical; `&& || ^^ !!` are bitwise; `~` starts a comment (so `~5` is not complement). `300 & 255` prints `255`. Runs today.
- `x >> n` for `n` larger than the width: `-8 >> 70` is `-1`, `8 >> 70` is `0`; `1 << 64` is a bigint (BOOK 3.9.1).
- Hex and binary literals exist (`0xFF`, `0b101`); digit separators (`1_000`) are a syntax error.
- `f"{255:x}"` prints `ff`; `{7:>4}` pads. Runs today.
- `5 / 0.0` raises `DivisionByZeroError`; `1e300 * 1e10` is `inf`; `nan === nan` is false.
- `7.5 // 2` prints `3` and `typeof` is `integer`; `-7.5 // 2` is `-4`; `int(3.9)` is `3`, `int(-3.9)` is `-3`.
- `int("999999999999999999999")` returns a bigint today.
- `l[1:10]` clamps to `[2, 3]`; `l[5:7]` is `[]`; `l[2:1]` is `[]`; slices copy; `@l[1:3]` raises `TypeError: List index must be an integer`.
- `let n: int = 9223372036854775807` then `n += 1` raises `TypeError: Type mismatch for 'n': expected int(), got bigint()`.
- `typeof(1 << 70)` is `integer`.
- References to elements are index-based; after the list shrinks they read `NoType` (BOOK 5.7.3).
- A generated native program runs on a 1 GB stack thread (`__y_run_big_stack`); the VM stops at 20,000 frames (`src/vm.cpp`, `frames.size() >= 20000`).
- `cppCompile` copies its arguments and knows only `long long`, `double`, `bool`, `std::string`, and `std::vector`/map/set of them.
