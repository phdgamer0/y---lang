# Fixed-width numbers (prototype)

Branch `proto/fixed-width` (base `b7c75dc`). For owner review: not merged.

Types: `int8 int16 int32 int64 uint8 uint16 uint32 uint64 float32 float64`, and `byte`.

## Design

### Value layout

`Value` stays 32 bytes. The kind goes in a new `uint8_t fw` that sits in the padding byte after `isAddress`
(`type` 4 bytes, `isConst`, `isLocked`, `isAddress`, then 1 spare byte, then the 8-byte union, then `ref`).
Integers live in `iVal` (sign-extended for signed kinds, zero-extended for unsigned kinds), floats in `fVal`
(a float32 holds a double that is exactly a float). No heap allocation. Copy and move assignment copy `fw` too.

`fw` bits: low 4 bits = kind (`FW_I8 .. FW_F64`, `include/ylang/fixed_kinds.hpp`); bit 7 = `FW_PROMOTE`
(the value may widen, see below).

### One tag, a kind byte

One new `ValueType::FIXED`, appended last, plus the kind in `fw`. Reason: the existing hot paths test
`type == INT` / `FLOAT`, so a value of a new type falls to the slow path with no extra instruction in the
int/float fast paths; one tag adds one `case` per switch (typeof, print, hash, equals, serialization)
instead of eleven; the kind is a table lookup (`fwBits`, `fwName`), and the arithmetic is one function
(`fixedBinary`, `src/fixed.cpp`) that computes in `__int128` and range-checks the result. Eleven tags
would only pay off if every fixed op had its own opcode, which it does not.
Nothing orders values by tag (the one `type > BOOL` test in `strictEquals` got `&& type != FIXED`).

`byte` is a pure alias of `uint8` (same kind, `typeof` says `uint8`). A distinct type would only force casts
between two things with the same range and give `bytes` indexing nothing it needs.

### What is not changed

`isNumber()` stays `INT | FLOAT | BIGINT`: a lot of library code assumes that after `isNumber()` the value is
one of those three (a cast of `ref` to `BigIntObject` in the else branch). Library functions get fixed values
through a wrapper instead (next section). `asInt()` / `asFloat()` do read them (uint64 above `LLONG_MAX` saturates in `asInt()`).

### Library functions and methods (owner ruling 2026-12-13)

Every function registered through `guardNative` (all of `Math.*`, `Random.*`, `abs`, `round`, `min`, `max`, `clamp`, ...)
and every number method accepts fixed-width values: the argument goes in as the plain number, and the result is
converted back by `fixedResult`. `abs round floor ceil trunc min max clamp` return the kind of the first fixed argument
(`abs(int8(-5))` is `int8`; `abs(int8(-128))` raises OverflowError; `Math.Floor(float32(2.7))` is `2.0` float32);
every other result becomes `int64` / `float64` (`Math.Sqrt(uint8(16))` is `4.0` float64, `uint8(12).bit_count()` is int64).
Containers keep their elements untouched (`sort`, `reverse`, `shuffle`, `Random.RandChoice`, `Random.Sample`, `sorted`,
`min`/`max` of a list), `sum()` of a list adds in the element kind (overflow raises), `average()` is float64.
Indexing (`xs[uint8(2)]`, also stores) accepts a fixed-width int. `range(a, b[, step])` and `a..b` need one fixed kind for
all fixed bounds (TypeError otherwise), a plain bound must fit that kind (OverflowError), float kinds are a TypeError; the
range counts in plain ints.

## Rules chosen

### Literals

- Suffix: `255u8 -3i16 1.5f32 7u64 0xFFu8 0b101u8 1e3f32 5f32` (`i8 i16 i32 i64 u8 u16 u32 u64 f32 f64`).
  A suffix literal out of range is a compile-time `SyntaxError`: `integer literal '300u8' does not fit uint8 (0 to 255)`.
  The sign belongs to the literal (`-128i8` is legal), except before `**` (`-2u8 ** 2` is `-(2u8 ** 2)`, so an error).
  An integer suffix on a float literal is a compile error.
- Constructor: `uint8(x)`, `float32(x)`. Accepts fixed, int, bigint, bool, float (truncates toward zero, like `int()`)
  and str (parsed like `int("12")`, `float("1.5")`). Out of range raises `OverflowError`:
  `uint8(300) does not fit uint8 (0 to 255)`; `float32(1e39)` also raises (arithmetic that reaches inf does not).
  `int8(nan)` is a `ValueError`. `uint8()` is 0.
- The compiler never folds an expression that contains a fixed value, so OverflowError and the mixed-kind warning
  belong to run time.

### Arithmetic

- Same kind op same kind gives that kind. Every int result is range-checked (`+ - * ** << //` of min by -1, `-x`).
  Overflow raises `OverflowError`, text `uint8 overflow: 200 (8 bits) + 56 (6 bits) needs 9 bits, uint8 holds 8 (unsigned)`
  (unary minus: `int8 overflow: -(-128) (8 bits) needs 9 bits, int8 holds 8 (signed: 7+sign)`; unsigned minus: `cannot negate uint8: an unsigned value has no negative`, always, also for 0).
- `/` always gives `float64` (owner ruling), `//` always gives `int64` (a quotient that does not fit int64, only for uint64, raises),
  unless the operands are cast first. `**` with a negative exponent gives float64.
- `//` floors (`int8(-7) // int8(2)` is `-4`), `%` takes the sign of the divisor and keeps the kind, as for plain ints.
- Zero divisors keep the existing `DivisionByZeroError` texts. Float arithmetic follows IEEE: no overflow error, `inf` appears.
  float32 computes in double and rounds, which is exact for `+ - * /`.
- Bit operators `&& || ^^ !!` and shifts: integer kinds only. Shifts keep the left operand's kind; a shifted-out bit is
  an overflow (`uint8(1) << 8` raises), a negative count is the existing `ValueError`; `>>` is arithmetic for signed
  and logical for unsigned kinds. `!!x` is the bitwise not inside the width.
- Comparison `< <= > >=` is exact across all kinds and against plain int, bigint, float and bool
  (`uint64(18446744073709551615) > int64(9223372036854775807)`, `int8(-1) < uint8(0)`), no warning.
- `===` needs equal kinds and values (`uint8(5) === int8(5)` is false, as `1 === 1.0` is). `==` is truthiness, unchanged. This includes a plain int literal: with `k: int64`, `k % 5 === 0` is always false on the VM and natively; write `k % 5 === int64(0)` or `int(k % 5) === 0` (Fixes 15 checked that both backends agree).
- Dict and set keys: kind is part of the key (`{uint8(1): "a", int8(1): "b", 1: "c"}` has three keys); hash = value + kind.

### Mixing kinds, plain numbers

1. **A plain number *literal* that fits adopts the fixed type, in both modes, with no cast and no warning.** `x + 1` with
   `x: uint8` is a uint8 add; a plain int *variable* (`x + n`) gets the RuntimeWarning even when its value fits (the VM tells
   them apart by a mark, `FW_LITERAL`, on a constant that is written as an operand: stored in `.ymc`/`.yb` as the high bit of the
   type byte / the tags `LINT`, `LFLOAT`; `x++`, `x += 1` and the `sum()` seed count as literals). The result kind is the same either way; `float32 * 2.5` is float32. "Fits": an int by range; an int against a float kind when it
   is exactly representable (2^24 for float32, 2^53 for float64); a plain float against float32 when its magnitude is
   within float32's range (it is rounded), against float64 always. A plain float never adopts an int kind.
   This is the same rule that makes `let x: uint8 = 5`, `x += 250`, `list[uint8]` elements and typed parameters work.
   Typed stores (`let x: uint8 = n`, parameters, list elements) convert by value in the VM and are not warned about; strict refuses a plain variable there.
2. **Anything else mixed** (two fixed kinds, or a fixed value with a plain int/float that does not fit):
   - strict: compile error `operator-type`, "needs an explicit cast", and a plain `int`/`float` variable never mixes.
   - VM: a `RuntimeWarning` on stderr, once per distinct mix per run, computed in the *common kind*:
     both float: float64; float with int: float32 only for float32 with an int of at most 16 bits, else float64;
     both int of one signedness: the wider; mixed signedness: the signed kind of `max(signed width, 2 * unsigned width)`
     capped at 64 (uint8 + int8 gives int16; uint32 + int32 gives int64; uint64 + int64 gives int64 and may overflow).
     A plain int that did not fit counts as int64, a plain float as float64.
     A fixed value with a bigint: both leave the fixed world and compute as plain numbers.
   - Unsigned meets signed (`uint8 + int8`): the same warning in a plain run; `ymm -c` (and so any build) refuses the file with a
     TypeError when both kinds are evident from the source (a suffix literal, a constructor call, or a variable declared with the
     kind); strict mode refuses it as `operator-type`.
   The warning is a `RuntimeWarning`, so `catch Warning` turns it into an exception like other warnings.

### Widening under `T | bigint` (rewritten 2026-12-13)

`let x: uint8 | bigint = 250`: when a value is stored under a union that contains `bigint`, its `FW_PROMOTE` bit is set
(`enforceType`). Arithmetic whose operand has the bit and whose result does not fit widens instead of raising:
8 -> 16 -> 32 -> 64 bits, same signedness, then a BigInt. The result keeps the bit. A plain int that does not fit
the promoting operand takes the smallest same-signedness kind that holds it (no warning). A widened value
(uint16, ...) still fits the declared union (`fitWidened`: needs a `bigint` alternative and a fixed alternative of the
same signedness that is not wider). Without `bigint` in the type, overflow raises. The rule follows unions elsewhere in the language: an untyped `let b = x` takes x's declared type, so `b` keeps widening;
a destination with its own declared type decides for itself and clears the mark unless its type also has `bigint`
(`let z: uint8 = x`, a parameter typed `uint8`, a `list[uint8]` element); narrowing (`x is uint8 as n`) gives a plain
uint8 that raises. A `list[uint8 | bigint]` element widens. The strict checker types `x + 1` on `uint8 | bigint` as the same union
(untyped `let b = x` is refused in strict as for every union: write `let b: uint8 | bigint = x`) and refuses `let z: uint8 = x` without
narrowing, where the VM converts by value at run time.

### Printing and conversion

- `println(uint8(5))` prints `5`; a float32 prints the shortest text that reads back as that float
  (`float32(0.1)` is `0.1`, `float32(1.1) * float32(3.0)` is `3.3000002`, `float32(1) / float32(3)` is `0.33333334`);
  `formatNumber(v, true)` is `formatNumber` with `to_chars(float)`.
- `typeof` returns the kind name: `uint8`, `float32`. `x is uint8` tests the kind; `x is int` is false for a fixed value.
- `int(x)` gives a plain int (a BigInt for a uint64 above int64 max), `float(x)` a plain float, `string(x)` the text,
  `bool(x)` truthiness. Containers print their elements as above.
- `.ymc` / `.yb`: a constant is the type byte, the kind byte and 8 union bytes (`.ymc`), or `FIXED uint8 255` /
  `FIXED float32 1.5` (`.yb`); out-of-range or unknown kind is a damaged-file error. The format version is not bumped
  (old files are unchanged; an old VM refuses a file with a fixed constant, as it refuses any unknown tag).
- `ymm explain OverflowError`, `RuntimeWarning` and `operator-type` describe the new cases.

### Strict mode

A new type kind `TK::Fixed` (name = kind). Annotations, literals with suffix, constructors (signature rows
`.uint8(any) -> uint8` ...), same-kind operators, ordering across kinds, narrowing by `is`, and the rules above
(plain literal takes the expected type; `x += 1`; unary minus on a signed literal; unsigned minus refused) are checked.
Not typed in strict: library signatures other than `int/float/string/typeof/println`-style `any` parameters.

The static type `uint8 | bigint` is the *widening family*: the checker and `scripts/strict_soundness.py` read it as covering
`uint8`, `uint16`, `uint32`, `uint64` and `bigint` (same signedness, not narrower), since a value stored under it widens at run time and
`typeof` then says `uint16`. A union without `bigint` covers only its own kinds. Test: `tests/strict/ok_fixed_width_widen.ymm`, the line
`let b: uint8 | bigint = x` after `b += 70000` (checked by the soundness spot-check in `tests/strict/run.sh`).

### Overflow style, `--release`, and the Rust-style methods (owner ruling 2026-12-13)

Default everywhere: overflow raises OverflowError, like a Rust debug build. `ymm -c --release f.ymm` (also `-c -h`) writes a
build without overflow checks: fixed-width `+ - * <<`, unary minus and `**` wrap in two's complement. The flag is bit 1 of the
`.ymc` flags byte (format version 2, as for strict) and a `.release` line in `.yb`; the VM reads it when it loads the file
(`g_fixedRelease`). A program that overflows therefore prints different numbers in a release build. Division by zero, `uint8(300)`
constructors and conversions still raise in both builds (a checked conversion, like Rust's `try_from`, not an `as` cast).
`--release` with `-t` builds strict native programs without overflow checks (the C++ builtins wrap; never signed-overflow UB).
Every fixed-width int has, with the same result in every build: `wrapping_`, `checked_` (None on overflow), `saturating_`,
`overflowing_` (a `(result, bool)` tuple) for `add sub mul neg`, and `wrapping_shl`, `checked_shl`, `overflowing_shl`
(the count is reduced modulo the width; checked / overflowing flag a count of at least the width). The argument is the same
kind or a plain int that fits. Strict has signatures for all of them (`fixed.*` rows); tests use `===`.

### NaN

`<= >= < >` with a float32 or float64 NaN are false, like a plain float (`OP_LTE` / `OP_GTE` use `isNanValue`). Test: `tests/fixed_width_lib.ymm`.

### Native backends

Strict native (`#mode=strict`, `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`) compiles fixed-width numbers to real C++ types
(`int8_t .. int32_t`, `long long`, `uint8_t .. uint32_t`, `unsigned long long`, `float`, `double`) with the VM's results, texts and positions;
see `docs/strict-mode-log-fixed.md` for what is native and what is refused. `ymm -t --release` builds a program whose `+ - * ** <<` and unary minus wrap
(`#define YS_FX_RELEASE`). The old dynamic backend (`ymm -t` of a file without `#mode=strict`) still refuses these types:
"cannot transpile fixed-width numbers (`uint8`: the old native backend has no int8 .. float64; a `#mode=strict` file can use them natively)".

## Measurements

Machine: the dev box, release `-O3 -flto`, one run each (instruction counts repeat to 0.001%).

**Memory and time, list of 10M values, sum loop** (`scratchpad` programs; `xs.append(...)` then `for v in xs: s += v`):

| program | peak RSS | time |
|---|---|---|
| 10M plain ints | 324,004 KB | 0.70 s |
| 10M `uint64` (same kind accumulator) | 323,884 KB | 1.31 s |
| 10M `uint8`, `uint64` accumulator (mixed kinds, warning once) | 323,924 KB | 3.22 s |

Memory is identical: a `Value` is 32 bytes whatever the number, so a `list[uint8]` costs 32 bytes per element, as a
`list[int]` does. Only a packed container helps (below): 10M bytes would be 10 MB, 32x less.
Time: the fixed loop is 1.9x the plain loop (one extra range check through `__int128`, one `fw` compare, and the
`uint64(...)` call per element which is a native call, not an opcode); a mixed-kind loop is 4.6x (full `fixedBinary`).
`OP_ADD`, `OP_SUB` and `x += e` have a same-kind fast path (`fixedFast`) after the int/float ones.

**Effect on existing code** (`perf stat -e instructions:u`, bench controls, base `b7c75dc` build vs this branch):

| bench | base | new | change |
|---|---|---|---|
| fib_untyped | 4,088,408,884 | 4,049,646,634 | -0.9% |
| method_calls | 2,671,067,729 | 2,631,094,908 | -1.5% |
| loop_sum_untyped | 3,606,550,305 | 3,526,571,344 | -2.2% |
| n_queens | 3,583,921,173 | 3,524,261,120 | -1.7% |
| b_listops | 2,122,217,596 | 2,123,182,654 | +0.05% |

No slowdown: the fixed paths all sit behind the existing int/float tests; the small drop is code layout, not a gain.
`Value` copy assignment stores one more byte (`fw`), which the compiler merges with the neighbouring flags.

## Checks

See the hand-back report (numbers are recorded there, run at the final commit).

## Tests

`tests/fixed_width_basic.ymm`, `tests/fixed_width_mixed.ymm` (also run as `.ymc` and `.yb` by `tests/run.sh`),
`tests/fixed_width_lib.ymm`, `tests/fixed_width_lib2.ymm`, `tests/fixed_width_widen.ymm`, `tests/fixed_width_signmix.ymm` (rejected by `-c`),
`tests/strict/ok_fixed_width.ymm`, `ok_fixed_width_widen`, `ok_fixed_width_methods`, `bad_fixed_width`, `bad_fixed_width_widen` (all in `tests/strict/`).
A release build is checked by hand (`ymm -c --release f.ymm`, run the `.ymc` and the `.yb`): `uint8(250) + uint8(10)` prints 4 there and raises in a default build.
The deliberate `==` uses in `fixed_width_basic.ymm` (truthiness) are marked with a comment.

## Not done

- **Strict native backend**: done (2026-12-14, `docs/strict-mode-log-fixed.md`); refused shapes are listed there. The old dynamic backend has no fixed-width types.
- **Packed `bytes` value**: not added. It needs a new `ValueType`, an object, and changes in indexing, slicing, `length`, iteration,
  `==`/`===`, `list`/`str` conversions, printing, copy, hashing, GC marking and methods: about 15 places and about a day; the 32x memory
  win above is the reason to do it before the native types.
- Strict signatures for library *functions* with fixed arguments (`abs(x)`, `sum(list[uint8])`, `Math.*`): only the methods have rows.
- Typed stores (`let x: uint8 = n`) of a plain int *variable* do not warn in the VM (they convert by value); strict refuses them.
- `catch Warning` around a mixed-kind operation was not tested. The sign-mix compile error only sees kinds evident in the source
  (literal, constructor call, declared variable), not kinds that arrive through calls.

## Open questions (remaining)

1. `uint64 + int64` computes as int64 in a plain run (may raise OverflowError above 2^63); builds refuse the mix when it is evident.
2. The mark `FW_LITERAL` leaks in one way: a literal that is the left operand of an in-place int op is cleared, but a marked constant
   stored by a native that copies its argument keeps the mark; none is known today.
