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
one of those three (a cast of `ref` to `BigIntObject` in the else branch). So library functions (`abs`, `round`,
`Math.*`, indexing with a fixed value, `range(uint8(5))`, `.sum()` on a list method) do not accept fixed values
and say so; convert with `int(x)` / `float(x)`. `sum()`, `min`, `max`, `sorted`, `==`, `===`, `<`, hashing,
`string()`, `bool()`, `int()`, `float()`, `typeof`, `is`, f-strings and printing do accept them.
`asInt()` / `asFloat()` do read them (uint64 above `LLONG_MAX` saturates in `asInt()`).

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
  Overflow raises `OverflowError`, text `uint8 overflow: 200 + 56 does not fit uint8 (0 to 255)`
  (unary minus: `int8 overflow: -(-128) does not fit int8 (-128 to 127)`; unsigned minus: `cannot negate uint8: an unsigned value has no negative`, always, also for 0).
- `/` on ints gives a float, as plain ints do: `uint8(7) / uint8(2)` is `3.5` of kind `float64`
  (float32 / float32 stays float32). `**` with a negative exponent gives float64.
- `//` floors (`int8(-7) // int8(2)` is `-4`), `%` takes the sign of the divisor, as for plain ints.
  `//` on float kinds gives a plain int (the language's rule for float `//`).
- Zero divisors keep the existing `DivisionByZeroError` texts. Float arithmetic follows IEEE: no overflow error, `inf` appears.
  float32 computes in double and rounds, which is exact for `+ - * /`.
- Bit operators `&& || ^^ !!` and shifts: integer kinds only. Shifts keep the left operand's kind; a shifted-out bit is
  an overflow (`uint8(1) << 8` raises), a negative count is the existing `ValueError`; `>>` is arithmetic for signed
  and logical for unsigned kinds. `!!x` is the bitwise not inside the width.
- Comparison `< <= > >=` is exact across all kinds and against plain int, bigint, float and bool
  (`uint64(18446744073709551615) > int64(9223372036854775807)`, `int8(-1) < uint8(0)`), no warning.
- `===` needs equal kinds and values (`uint8(5) === int8(5)` is false, as `1 === 1.0` is). `==` is truthiness, unchanged.
- Dict and set keys: kind is part of the key (`{uint8(1): "a", int8(1): "b", 1: "c"}` has three keys); hash = value + kind.

### Mixing kinds, plain numbers

1. **Plain number that fits adopts the fixed type, in both modes, with no cast and no warning.** `x + 1` with
   `x: uint8` is a uint8 add; `float32 * 2.5` is float32. "Fits": an int by range; an int against a float kind when it
   is exactly representable (2^24 for float32, 2^53 for float64); a plain float against float32 when its magnitude is
   within float32's range (it is rounded), against float64 always. A plain float never adopts an int kind.
   This is the same rule that makes `let x: uint8 = 5`, `x += 250`, `list[uint8]` elements and typed parameters work.
   In the VM the test is on the value (a variable holding 5 adopts too); strict tests the literal.
2. **Anything else mixed** (two fixed kinds, or a fixed value with a plain int/float that does not fit):
   - strict: compile error `operator-type`, "needs an explicit cast", and a plain `int`/`float` variable never mixes.
   - VM: a `RuntimeWarning` on stderr, once per distinct mix per run, computed in the *common kind*:
     both float: float64; float with int: float32 only for float32 with an int of at most 16 bits, else float64;
     both int of one signedness: the wider; mixed signedness: the signed kind of `max(signed width, 2 * unsigned width)`
     capped at 64 (uint8 + int8 gives int16; uint32 + int32 gives int64; uint64 + int64 gives int64 and may overflow).
     A plain int that did not fit counts as int64, a plain float as float64.
     A fixed value with a bigint: both leave the fixed world and compute as plain numbers.
   The warning is a `RuntimeWarning`, so `catch Warning` turns it into an exception like other warnings.

### Widening under `T | bigint`

`let x: uint8 | bigint = 250`: when a value is stored under a union that contains `bigint`, its `FW_PROMOTE` bit is set
(`enforceType`). Arithmetic whose operand has the bit and whose result does not fit widens instead of raising:
8 -> 16 -> 32 -> 64 bits, same signedness, then a BigInt. The result keeps the bit. A plain int that does not fit
the promoting operand takes the smallest same-signedness kind that holds it (no warning). A widened value
(uint16, ...) still fits the declared union (`fitWidened`: needs a `bigint` alternative and a fixed alternative of the
same signedness that is not wider). Without `bigint` in the type, overflow raises. The bit travels with the value
(it also reaches untyped variables that receive the result; it is ignored by `===`, hashing and printing).
Open question 3 below.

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

### Native backends

Not implemented. Both refuse a program that uses a fixed-width name or a suffix literal at `ymm -t` / `--emit-cpp`:
"cannot transpile fixed-width numbers (`uint8`: the native backends do not have int8 .. float64 yet)".
See "Not done".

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
`tests/strict/ok_fixed_width.ymm`, `tests/strict/bad_fixed_width.ymm`.
The deliberate `==` uses in `fixed_width_basic.ymm` (truthiness) are marked with a comment.

## Open questions for the owner

1. Should a plain int *variable* that fits adopt silently in the VM (value-based, as now), or should the VM warn
   unless the operand is a literal, matching strict exactly? The VM cannot see "literal" at run time without a
   compiler flag on the constant operand; the value-based rule is simpler and never wrong, but it is laxer than strict.
2. Unary minus on any unsigned (also `-uint8(0)`) raises. Wanted, or only for non-zero?
3. The widening flag travels with the value. The alternative is a per-variable rule (the store re-checks), which
   would raise on `let y = x + 10` for an untyped `y` that gets the widened value. Which do you prefer?
4. `isNumber()` excludes fixed values, so library functions refuse them (use `int(x)`). Letting `Math.*`, `abs`, `round`,
   indexing and `range` accept them needs an audit of 67 `isNumber()` call sites. Do it now, or per library as they are written?
5. `//` on float kinds returns a plain int, `/` on int kinds returns float64. Should a fixed operand keep a fixed result
   (`//` -> same float kind truncated; needs an overflow rule)?
6. `uint64 + int64` computes as int64 (may raise OverflowError for values above 2^63): wanted, or refuse always?
7. NaN with `<=` / `>=` on float32: `OP_LTE` only checks plain floats for NaN, so `float32(nan) <= 1` is true. Fix before merge.
8. Bytes in the native backends and in `FileStream.read_bytes`: below.

## Not done

- **Strict native backend** (`strict_emit.cpp`, `strict_rt.hpp`: `int8_t .. double`, `__builtin_add_overflow`) is not
  written. The emitter is 6,400 lines keyed on a closed set of kinds (`K::I`, `K::F`, ...); a fixed kind needs a new
  `K` family, a C++ type map, checked operators printing the same text (`fwArithOverflowMsg` etc. in
  `fixed_kinds`/`fixed.cpp` are written to be shared), constructors, printing (float32 shortest text), and typed
  parameters and containers. Estimated two to three days. Today both native backends refuse with a reason.
- **Packed `bytes` value** (one `std::vector<uint8_t>` in one heap object): not added. It needs a new `ValueType`,
  an object, and changes in indexing (read/write), slicing, `length`, iteration, `==`/`===`, `list`/`str`
  conversions, printing, copy, hashing, GC marking, `.ymc` (none, no constants), plus methods: roughly 15 places
  in `vm.cpp`, `vm_ops.cpp`, `objects.cpp`, `methods*.cpp`, `builtins.cpp` and the strict signatures. Doable, about a
  day, and the memory win above (32x) is the reason to do it before the native types. Indexing a `bytes` returns `uint8`.
- Library functions accepting fixed values (open question 4); indexing with a fixed index (`xs[uint8(1)]` is a
  TypeError: use `int(i)`); `.sum()`/`.min()` list methods; `Math.*`.
- Strict library signatures for fixed values (`sum(list[uint8])` ...).
- No lint for "could use a smaller type"; no `ymm explain` code for the literal range error (it is a SyntaxError).
- `catch Warning` around a mixed-kind operation was not tested.
