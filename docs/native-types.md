# Native container types (strict mode)

Status (D187): **all four types are built** (parser, checker, VM, native): `stack_array[T, N]`, `span[T]`, `bitset[N]`, `ordered_map[K, V]`; see "What is left" at the end. The design is `docs/strict-native-types-design.md` (sections 5 to 7); this page says what exists and how it behaves.

These types exist **only in `#mode=strict` files**. In a dynamic file the parser says `'stack_array' is a native container type: it needs a '#mode=strict' file`. Dynamic code has the library classes of `docs/collections-2.md` (`Collections.FixedArray`, `BitSet`, `OrderedMap`), which stay as they are.

There is **no import**. The design wrote `import stack_array from Native`; the fixed-width types (`int8` .. `float64`) were built without one, and the container names follow them: they are type names that the parser knows in strict files (a class of the same name hides them).

## stack_array[T, N]

A fixed array: exactly `N` elements, stored inline (a `std::array`, no heap), copied when it is assigned, passed by value or returned.

```ymm
#mode=strict
let const N: int = 4

define function total(const a: stack_array[int, 4]) -> int: {
   let s: int = 0
   for const x in a do: { s += x }
   return s
}

define function main() -> None: {
   let a: stack_array[int, 4] = [1, 2, 3, 4]
   let b: stack_array[float, N] = [0.5] * N       ~ `[v] * N`: N equal elements
   a[0] = 9
   a[-1] *= 2
   let c: stack_array[int, 4] = a                  ~ a copy: c[1] = 100 leaves a alone
   println(a, b, length(a), total(a), a === c)
}
```

* **Size**: an integer literal, or a `let const` name (top level or in the function), combined with `+ - * // %` and parentheses; at least 1. Otherwise S0063 `native-size`. It is part of the type: `stack_array[int, 3]` and `stack_array[int, 4]` are different types.
* **Element type**: `int`, `float`, `bool`, `int8 .. uint64`, `float32`, `float64`. Anything else is S0064 `native-element` (strings, objects and collections are handle types). A stack_array of stack_arrays (a matrix) is **not** in this version.
* **Literals**: `[a, b, c]` with exactly N elements (S0070 `native-size-mismatch`), and `[v] * N` (the count must be the constant N). A comprehension, `list(...)` or a slice does not make one.
* **Indexing**: `a[i]`, `a[i] = v`, `a[i] += v`, `a[i]++`; a negative index counts from the end. A constant index outside the array is S0065 `native-index`. Any other index is checked at run time: `IndexError` with the same text as a list (`List index out of range`, `List assignment index out of range`).
* **Operations**: `length(a)` (the constant N), `for x in a`, `for @x in a`, `x is in a`, `a === b` (element by element; both the same type), `<` `>` (as lists), printing (`[1, 2, 3, 4]`), `string(a)`, `typeof(a)` (`"list"`: the VM value is a list).
* **Methods**: `fill(v)`, `reverse()`, `sort()`, `swap(i, j)`, `to_list()` (a copy as a `list[T]`), `copy()`. The resizing methods and everything else are S0066 `native-operation` (`a.append(5)` says "a stack_array has a fixed size"). `a + b`, `a * 3` and slices `a[1:3]` are S0066 too: they would make a different length.
* **Not interchangeable with list**: a `list[T]` does not go where a `stack_array[T, N]` is wanted, and the other way round (S0017 type-mismatch). The library functions that take a list (`sum`, `sorted`, `map`, ...) refuse a stack_array: write `sum(a.to_list())`.
* **Not in collections**: `list[stack_array[int, 3]]`, a set, dict or tuple of them is S0069 `native-collection`. The owner's rule says putting a variable in a collection shares it; sharing an inline array would need a heap cell per element, which loses the point. Use a class with the fields, or one flat `list[T]` indexed `3 * i + k`.
* **Size limits**: a local variable or parameter at most 65 536 bytes (S0067 `native-too-big`), a global or a class field at most 16 MiB (the program runs on a large stack, but a call chain multiplies the frame).
* **Where it can live**: local variable, parameter (`a: stack_array[int, 4]` is a copy; `@a:` is a reference; `@const a:` a read-only reference), result type, class field (inline in the object), global.

### How the VM and the native program agree

The VM holds a stack_array as an ordinary list: the checker has already proved the length and refuses every operation that changes it, so the list never changes size. Everything the program can observe (values, copies on assignment and call, error messages, printing) is the list's. The native backend emits `ys::SA<T, N>` (`include/ylang/strict_native_rt.hpp`), a `std::array` that converts to and from `std::vector<T>`, so any library helper written for a list still takes one (as a copy) and the hot operations (index, store, `for`, length, `fill`, `sort`, `reverse`, `swap`, `===`, copy) work on the array in place.

`int` elements keep the language's overflow rule: an `int` expression that grows past 64 bits is a BigInt, which a typed `stack_array[int, N]` refuses with the VM's TypeError message. The same check is made natively (`[k, k + 1]` in a `let` or `return`); in other places (an argument, an operand) a literal whose elements can overflow stays on the VM, and `ymm -t` says why.

### Speed

`tests/bench_native/stack_array.ymm` (3 million 3-vector cross products built and returned, then 30 million lookups in a 256-entry table), native, `-O2`: see `report.md` ("Native container types (D187)") for the numbers. The gain is where a value is built and dropped in a loop (no heap block per array); an index into a long-lived array costs the same as for a list.

## span[T]

A view of a `list[T]` or a `stack_array[T, N]`: one function for both, no copy. It is **only a parameter type**, written with the reference mark.

```ymm
#mode=strict
define function total(@const xs: span[int]) -> int: {      ~ read only
   let s: int = 0
   for const x in xs do: { s += x }
   return s
}
define function scale(@xs: span[float], const k: float) -> None: {   ~ elements writable, the length is fixed
   for let i = 0 if i < length(xs) then i++ do: { xs[i] *= k }
}
define function main() -> None: {
   let items: list[int] = [4, 9, 2, 7]
   let fixed: stack_array[int, 3] = [1, 2, 3]
   println(total(@items), total(@fixed))
}
```

* The call writes `@x` with the name of the list or array variable (also for an `@const` parameter). A `list[float]` does not go to a `span[int]` (S0017).
* In the callee: `length(s)`, `s[i]` (`IndexError` like a list), `s[i] = v` (only a writable span; a `@const` one is a ConstError at check time), `for x in s`, `s.to_list()`, passing it on to another span parameter. No `append`, `pop`, ...; no assignment of the span variable; no slice.
* Anywhere else (a variable, a field, a result, an element type) a span is S0071 `span-position`; a span parameter written without `@` is S0071 too.
* **The resize-free rule (S0072 `span-resize`)**: a function with a span parameter must not, directly or through the functions it calls, resize a list it did not create (`append`, `pop`, `insert`, `extend`, `clear`, `remove`, `resize`, `delete xs[i]`, assigning a whole list to a name it does not own, a slice assignment). A list the function makes itself (a local `let`) is its own. A call through a function value counts as resizing. The rule is checked for the whole program (the call graph), costs nothing at run time and is conservative: split a function that both takes a span and appends to another list.
* **VM and native**: the VM passes the list itself (a span parameter is a reference parameter of a list), so a write through the span changes the caller's list; natively `ys::Span<T>` is a pointer and a length into the list's (or the array's) storage. The rule above is what makes the two the same: the viewed list cannot change length while the call runs.
* **Not built**: the slice argument `@xs[a:b]` (the VM copies a slice, so a view of one would not alias; S0071 `span-position` "a slice cannot be passed as a span" at the call, pass the whole list and the bounds), `s.sub(a, b)`, `for @x in s`.

## bitset[N]

A fixed set of N bits, `1/8` byte per bit, copied when it is assigned, passed by value or returned. Natively a `std::bitset<N>`; on the VM the library class `Collections.NativeBitSet` (a `BitSet` that copies on every binding).

```ymm
#mode=strict
let const N: int = 16
define function main() -> None: {
   let a: bitset[N] = bitset[N]()                 ~ all zero
   a[3] = true
   a.set(5)
   a.flip(5)
   let b: bitset[N] = a                            ~ a copy
   b.flip_all()
   println(a, b, a && b, a || b, a ^^ b, !!a, a << 2, a >> 1)   ~ printed as 0b0000000000001000 (bit 0 is the rightmost digit)
   println(a.count(), a.any(), a.none(), a.all(), a === b, bitset[8].from_uint64(170).to_uint64())
}
```

* **Size**: as for `stack_array` (S0063 / S0067): an integer literal or a `let const` name, at least 1, at most 16 MiB (a local variable at most 64 KiB, `bitset[524288]`).
* **Construction**: `bitset[N]()` (all zero) and `bitset[N].from_uint64(x)` (the bits of the `uint64` x; a bit at or above N is `OverflowError`). Any other argument is a syntax error. `from_uint64` is the constructor form only: `b.from_uint64(5)` on a variable is S0066 (the VM's library method would change `b`, the native one makes a new value).
* **Index**: `b[i]` (a bool), `b[i] = v` (v must be a bool); a negative index counts from the end; a constant index outside `-N .. N-1` is S0065, any other bad index raises `IndexError: BitSet index out of range` (the library class's text).
* **Operators**: `&& || ^^` between two bitsets of the same N (a different N is S0070), `!!b`, `b << k`, `b >> k` (logical: bits shifted out are dropped, a negative count is `ValueError`), `===` and `!==`; and the compound `&&= ||= ^^= <<= >>=`. `+ * < ==` and slices are S0066. A bitset is not a `list[bool]` (S0017) and not an element of a collection (S0069).
* **Methods**: `set(i) reset(i) flip(i)` (an index outside the set: S0065 for a constant, else `IndexError`), `flip_all()`, `count()`, `any() all() none()`, `copy()`, `to_uint64()` (N at most 64: S0066 otherwise), `from_uint64(x)`.
* **Also**: `length(b)` is N, `for bit in b` runs over bits 0 .. N-1, `string(b)` and f-strings give the `0b...` text. `typeof(b)` is not specified (the VM says `instance`).
* **Speed**: `tests/bench_native/bitset.ymm`, a sieve to 1 000 000 and 3 million 64-bit mask operations, native `-O2`: bitset 0.0036 s, `list[bool]` 0.0081 s, `Collections.BitSet` 0.024 s (see `report.md`).

## ordered_map[K, V]

A map sorted by key (the key order is `<`), O(log n) lookup, insert and delete. Natively a `std::map`; on the VM the library class `Collections.NativeOrderedMap` (an `OrderedMap` that copies on every binding). Use `dict` unless the order matters: a dict is 6 to 16 times faster.

```ymm
#mode=strict
define function main() -> None: {
   let m: ordered_map[str, int] = ordered_map[str, int]()
   m["pear"] = 3
   m["apple"] = 5
   m["fig"] = 1
   for const k in m do: { println(k, m[k]) }                 ~ apple 5, fig 1, pear 3: key order
   println(m, m.first_key(), m.last_key(), m.lower_bound("b"), m.upper_bound("pear"), m.range("a", "g"))
   let c: ordered_map[str, int] = m                            ~ a copy
   println(c.remove("fig"), length(c), length(m), "fig" is in m)
}
```

* **Types**: the key is `int`, `float` or `str` (S0068 otherwise: a tuple compares by its first element only, a list or an object has no order, `bool` and fixed-width keys are not in version 1); the value is `int`, `float`, `bool` or `str` (S0064 otherwise). Not an element of a collection (S0069).
* **Construction**: `ordered_map[K, V]()`. A dict literal is not one (`let m: ordered_map[str, int] = {}` is S0017).
* **Operations**: `m[k]` (a missing key is `KeyError: OrderedMap: key not found: k`), `m[k] = v`, `m[k] += v`, `k is in m`, `length(m)`, `for k in m` (the keys in order; the loop runs over a snapshot, so the body may change the map), `string(m)` and printing (`OrderedMap({"a": 1, "b": 2})`). Not built: `===`, `<`, `delete m[k]` (use `remove`), `for k, v in m` (use `for kv in m.items()`), slices.
* **Methods**: `get(k, default)`, `keys() values() items()` (lists, in key order), `first_key() last_key()` (`KeyError: OrderedMap: the map is empty`), `lower_bound(k)` (the first key >= k) and `upper_bound(k)` (the first key > k), both `K | None`; `range(lo, hi)` (the `(key, value)` pairs with `lo <= key < hi`), `pop_first() pop_last()` (a `(key, value)` tuple), `remove(k)` (returns the value), `clear()`, `copy()`.
* **nan**: a `float` key that is nan is `ValueError: OrderedMap: a nan key has no place in the order` for every operation.
* **Speed**: `tests/bench_native/ordered_map.ymm`, random int keys, native `-O2`: 5 000 inserts and lookups: `ordered_map` 0.0010 s, `Collections.OrderedMap` 0.76 s, `dict` 0.00017 s; 500 000: `ordered_map` 0.47 s, `dict` 0.029 s.

## What is left

| item | state |
|---|---|
| `for @x in s` over a span, `s.sub(a, b)`, `@xs[a:b]` | not built (a slice would have to alias storage; the VM copies slices) |
| stack_array of stack_array (matrix) | not in this version |
| `stack_array[T, N](list)` conversion, `T.MAX` / `T.BITS` in a size | not in this version |
| `bitset` / `ordered_map` in a collection or as a field of an object that is `$`-copied by the VM | not in this version (S0069 for the collections) |
| `ordered_map` with `bool` / fixed-width keys, values that are lists / objects, `===`, `delete m[k]` | not in this version |
| `typeof` of a bitset / ordered_map | VM says `instance`, not specified |

The dynamic-mode answer to the four types stays the library classes (`Collections.FixedArray`, `BitSet`, `OrderedMap`).
