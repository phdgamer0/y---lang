# Strict native: fixed-width numbers (owner go-ahead 2026-12-14)

Branch `strict/fixed` (from `07d1d78`). Before: strict native 2,075 of 2,306 programs; no program that uses a fixed-width type was native
(`kindOf` gave `K::X`, the old backend refused with "the native backends do not have int8 .. float64 yet").

## What is native now

New emitter kinds: `K::FX` (a scalar) and `K::LX` (a list of them).

- Scalars `int8 int16 int32 int64 uint8 uint16 uint32 uint64 float32 float64` (and `byte`) as `int8_t .. int32_t`, `long long`, `uint8_t .. uint32_t`,
  `unsigned long long`, `float`, `double`: locals, globals, parameters (also with defaults), results, class fields, lambdas, `T | None`, tuples,
  ternary, `x += e` and the other compound operators.
- Literals: suffix literals (`255u8`, `-128i8`, `1.5f32`, `-0.0f32` keeps its sign), plain literals that took the kind, negative plain literals.
- Operators with the VM's texts and positions: `+ - * / // % ** << >> && || ^^ !!`, unary minus, `< <= > >=` (exact across kinds), `===` / `!==`
  (different kinds are never identical), truthiness, `str + fixed`.
  Overflow uses `__builtin_*_overflow` (never signed wrap); `/` gives float64, `//` int64 (a uint64 quotient past int64 raises), division by zero and
  `0 ** negative` raise the VM's errors.
- Conversions `uint8(x)` ... from fixed, int, bool, float, str and bigint (str and bigint through the VM's own constructor), `int(x)`, `float(x)`,
  `string(x)`, `bool(x)`, `typeof`, `x is int8`, f-strings and `println`; float32 prints the shortest text that reads back as that float.
- `wrapping_ / checked_ / saturating_ / overflowing_` `add sub mul neg shl`.
- `list[int8 | int16 | int32 | uint8 | uint16 | uint32 | uint64 | float32]` (`std::vector`; uint8 lists hold `ys::fx::U8` because `vector<unsigned char>` is the
  `list[bool]` type): literal, index read/store/compound store, `append`, `length`, `for`, copy, `$`, `+`, slices, `===` (not float lists), passing and returning.
  Every other list method and `sorted` / `reversed` run through the VM on a converted copy (`ys::mcall`, `vof`, `read_back`).
- `ymm -t --release` / `--emit-cpp --release` define `YS_FX_RELEASE`: `+ - * ** <<` and negation wrap (the C++ builtins; the low bits of a 64 x 64 bit product
  are kept, as Rust does).

## Still refused (the file stays on the old backend, which refuses fixed types with the strict reason)

- `T | bigint` widening unions: native since longtail batch 3 as a boxed VM value (`ys::V`) - stores go through `ys::wide_store` (the VM's `enforceType`: first member the value fits, `FW_PROMOTE` set), operators through `ys::binop`, `===` through `vm_streq`, plain literals stay plain ints. Not yet: fields, containers, `is` narrowing, ordering (the checker refuses it on the family).
- `list[int64]`, `list[float64]` (the C++ types are the plain int / float list types), dict / set keys or values of fixed kinds, tuples inside lists,
  list fields of fixed numbers, list comprehensions of them, `x is in list`, `sum / min / max` of them (the checker has no signature).
- `==` / `!=` on fixed numbers (truthiness, the VM's rule), `and` / `or` yielding a fixed operand, `switch` on one, `//` on float kinds,
  `**` of a signed kind with an exponent that is not a plain non-negative literal (the VM gives a float64 for a negative one), ordering int kind against
  float kind or against a plain int variable that may be a BigInt, `int()` of a float kind (goes through `d2i`, fine) is native.
- Ranges and library functions with fixed arguments (`abs`, `Math.*`): the checker types none of them in strict mode.
- The old dynamic backend (`ymm -t` without `#mode=strict`) still refuses these types.

## VM changes (bugs found while comparing)

1. A plain literal or int passed to a fixed-width parameter (`f(7)` with `x: uint8`) raised TypeError (`coerceToType` ran before the type spec); now it converts, as the docs say.
2. `let const m: int8 = 100` was inlined as the plain constant 100, so `m * m` gave 10000 instead of OverflowError; fixed-width consts are no longer inlined.
3. A literal past int64 into a `uint64` place (`let b: uint64 = 18446744073709551615`) raised a TypeError; `fixedAccepts` / `toFixedKind` take a BigInt that fits.
4. `-0.0f32` / `-0.0f64` shared a constant-pool slot with `0.0f32` and printed `0.0`; the pool now keeps the sign.
5. `wrapping_mul` and release-build `*` / `**` of two 64-bit values past 127 bits gave 0 (an overflow marker was wrapped); they keep the true low bits now.
Found, not fixed: a `uint8 | bigint` product past 127 bits builds a wrong BigInt (marker value); list element-store errors of the native backend report the
column of the index instead of the assignment operator for plain `list[int]` (my `list[fixed]` code uses the operator column as the VM does).

## Tests and checks

`tests/strict/native/fixed_{arith,shapes,lists,methods,errors}`; fuzz mode `scripts/strict_fuzz.py --fixed` (random kinds, edges, nested expressions,
conversions, methods, lists, caught-error texts with line and column). `YS_RELEASE=1 scripts/strict_sanitize.py` builds with `--release`.

## Check numbers (final tree)

`scripts/checks_for_change.sh 07d1d78`: tests/run.sh 285 passed, 0 failed; transpile 190 + 11; strict 199 passed; strict native suite all pass (5 new `fixed_*`);
strict examples `ALL 3870 2306 2075`, 0 verification failures (native count 2,075 of 2,306 before and after: no example program uses a fixed-width type);
strict_native_all no failures; strict fuzz 5 modes x 60, 0 differences; corpus 3,734 pass, 0 differences.
`--fixed` fuzz (VM against native, checked mode): seeds 3-9, about 1,150 programs, 0 differences after the fixes above; release mode (`-c --release` run against `-t --release`): 190 programs, 0 differences.
ASan/UBSan (`strict_sanitize.py`): 337 fixed-width programs, checked and `--release`, clean.

## Owner questions

1. `list[int64]` / `list[float64]` need a different C++ element type (a wrapper) to stay apart from the plain lists: wanted?
2. The checker rejects `x++`, `range(uint8 ...)`, `abs(int8)`, `sum(list[uint8])`, `min/max` of fixed lists although the VM runs them: add checker signatures?
3. `uint8 | bigint` widening natively would need a variant type per union (`std::variant<uint8_t, uint16_t, uint32_t, uint64_t, BigInt>`): wanted?
