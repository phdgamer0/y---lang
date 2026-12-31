# Native container types (strict mode)

Status (D187, D191): **all four types are built** (parser, checker, VM, native): `stack_array[T, N]`, `span[T]`, `bitset[N]`, `ordered_map[K, V]`. D191 added the real `typeof` names, the ordered_map extras, `stack_array[T, N](list)` and matrices; see "What is left" at the end. The design is `docs/strict-native-types-design.md` (sections 5 to 7); this page says what exists and how it behaves.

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
* **Element type**: `int`, `float`, `bool`, `int8 .. uint64`, `float32`, `float64`, or another `stack_array` (a matrix, below). Anything else is S0064 `native-element` (strings, objects and collections are handle types).
* **Literals**: `[a, b, c]` with exactly N elements (S0070 `native-size-mismatch`), and `[v] * N` (the count must be the constant N). A comprehension, `list(...)` or a slice does not make one.
* **Indexing**: `a[i]`, `a[i] = v`, `a[i] += v`, `a[i]++`; a negative index counts from the end. A constant index outside the array is S0065 `native-index`. Any other index is checked at run time: `IndexError` with the same text as a list (`List index out of range`, `List assignment index out of range`).
* **Operations**: `length(a)` (the constant N), `for x in a`, `for @x in a`, `x is in a`, `a === b` (element by element; both the same type), `<` `>` (as lists), printing (`[1, 2, 3, 4]`), `string(a)`, `typeof(a)` (`"stack_array"`, on the VM too).
* **Methods**: `fill(v)`, `reverse()`, `sort()`, `swap(i, j)`, `to_list()` (a copy as a `list[T]`), `copy()`. The resizing methods and everything else are S0066 `native-operation` (`a.append(5)` says "a stack_array has a fixed size"). `a + b`, `a * 3` and slices `a[1:3]` are S0066 too: they would make a different length.
* **From a list**: `stack_array[T, N](xs)` copies a `list[T]` (the element type must be the same) into a new array; the length is checked at run time: `ValueError: stack_array[int, 3]: the list has 2 elements, not 3`, the same text on the VM and natively. A literal of the wrong length stays the compile error S0070 (`[1, 2]` where 3 are wanted); the conversion is for lengths the program learns at run time.
* **Not interchangeable with list**: a `list[T]` does not go where a `stack_array[T, N]` is wanted, and the other way round (S0017 type-mismatch). The library functions that take a list (`sum`, `sorted`, `map`, ...) refuse a stack_array: write `sum(a.to_list())`.
* **Not in collections**: `list[stack_array[int, 3]]`, a set, dict or tuple of them is S0069 `native-collection`. The owner's rule says putting a variable in a collection shares it; sharing an inline array would need a heap cell per element, which loses the point. Use a class with the fields, or one flat `list[T]` indexed `3 * i + k`.
* **Size limits**: a local variable or parameter at most 65 536 bytes (S0067 `native-too-big`), a global or a class field at most 16 MiB (the program runs on a large stack, but a call chain multiplies the frame).
* **Where it can live**: local variable, parameter (`a: stack_array[int, 4]` is a copy; `@a:` is a reference; `@const a:` a read-only reference), result type, class field (inline in the object), global.

### Matrices (D191)

`stack_array[stack_array[float, 3], 3]` is a matrix: a stack_array whose elements are stack_arrays of one size (three levels work too). Natively it is `ys::SA<ys::SA<double, 3>, 3>`, one block of memory with no heap cell per row; on the VM it is a list of lists.

```ymm
#mode=strict
define function trace(const m: stack_array[stack_array[float, 3], 3]) -> float: {
   let t: float = 0.0
   for let i = 0 if i < length(m) then i++ do: { t += m[i][i] }
   return t
}
define function main() -> None: {
   let m: stack_array[stack_array[float, 3], 3] = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]
   let z: stack_array[stack_array[float, 3], 3] = [[0.0] * 3] * 3      ~ three separate rows
   m[0][1] = 0.5
   let c: stack_array[stack_array[float, 3], 3] = m                    ~ a copy of every row
   c[2][2] = 9.0
   let row: stack_array[float, 3] = m[1]                               ~ a copy of the row
   m[2] = row                                                           ~ the row is copied in
   println(m, trace(m), c === m)
}
```

* **Operations**: `m[i][j]` (read, `=`, `+=`, ...; negative indexes count from the end), `m[i]` (the row: read, copy into a variable, `m[i] = row`, `m[i].fill(v)` and the other stack_array methods), `length(m)`, `length(m[0])`, `for row in m` (the variable is a copy of the row; `for @row` is not built), `for x in m[i]`, `===` and `!==` (same type), printing as nested lists, `typeof` (`"stack_array"`), copy on assignment, on a call and on a return, fields, globals.
* **Value semantics on both sides**: a binding copies every row (the copy of a const matrix is free, compiled `.ymc` and `.yb` files keep the kind). On the VM a copy of a list that was typed as a matrix copies the rows too, and `[row] * N` makes N separate rows (the plain list `[row] * N` does too). A row put into a matrix by a variable, a field, an element or a call (`[r1, r2]`, `m[i] = r`) is wrapped in a copy by the checker; `[[0.0] * 3] * 3` and literals are fresh.
* **Errors**: a constant index outside the matrix or outside the row is S0065; a literal whose row has the wrong length is S0070; the elements must be numbers, bool or stack_arrays (S0064); the size limit counts all levels (a local variable at most 65 536 bytes in total, S0067: `stack_array[stack_array[float, 100], 100]` is 80 000 bytes, so it is a global or a field); `m + m`, a slice, a resizing method are S0066; `list[stack_array[...]]` stays S0069.
* **Not built**: `for @row in m`, a span of a matrix (`span[stack_array[...]]` is S0064: a span views numbers), `m[i] += row`.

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
* **Not built**: the slice argument `@xs[a:b]` (the VM copies a slice, so a view of one would not alias; S0071 `span-position` "a slice cannot be passed as a span" at the call, pass the whole list and the bounds) and `s.sub(a, b)`. Why they are still refused (D191 tried): see the end of this page.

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
* **Also**: `length(b)` is N, `for bit in b` runs over bits 0 .. N-1, `string(b)` and f-strings give the `0b...` text. `typeof(b)` is `"bitset"`.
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
* **Operations**: `m[k]` (a missing key is `KeyError: OrderedMap: key not found: k`), `m[k] = v`, `m[k] += v`, `k is in m`, `length(m)`, `for k in m` (the keys in order; the loop runs over a snapshot, so the body may change the map), `string(m)` and printing (`OrderedMap({"a": 1, "b": 2})`). `m === n` / `m !== n` (the same keys with the same values; both of one type), `delete m[k]` (`KeyError: OrderedMap: key not found: k` when missing, like `remove`) and `for k, v in m` (the checker rewrites it to a loop over `m.items()`: a snapshot in key order, so the body may change the map; `for k, v, w in m` is S0066) are built (D191). Not built: `<` and the other orders, slices. `typeof(m)` is `"ordered_map"`.
* **Methods**: `get(k, default)`, `keys() values() items()` (lists, in key order), `first_key() last_key()` (`KeyError: OrderedMap: the map is empty`), `lower_bound(k)` (the first key >= k) and `upper_bound(k)` (the first key > k), both `K | None`; `range(lo, hi)` (the `(key, value)` pairs with `lo <= key < hi`), `pop_first() pop_last()` (a `(key, value)` tuple), `remove(k)` (returns the value), `clear()`, `copy()`.
* **nan**: a `float` key that is nan is `ValueError: OrderedMap: a nan key has no place in the order` for every operation.
* **Speed**: `tests/bench_native/ordered_map.ymm`, random int keys, native `-O2`: 5 000 inserts and lookups: `ordered_map` 0.0010 s, `Collections.OrderedMap` 0.76 s, `dict` 0.00017 s; 500 000: `ordered_map` 0.47 s, `dict` 0.029 s.

## What is left

| item | state |
|---|---|
| `s.sub(a, b)`, `@xs[a:b]` into a span | not built, S0071 (see "Span slices" below) |
| `T.MAX` / `T.BITS` in a size | not in this version |
| `for @row in m` over a matrix, a span of a matrix | not in this version |
| `bitset` / `ordered_map` in a collection or as a field of an object that is `$`-copied by the VM | not in this version (S0069 for the collections) |
| a program with `bitset` or `ordered_map` that the strict native backend refuses for another reason | refused by `ymm -t`: the older backend has no such types. It runs on the VM |
| `ordered_map` with `bool` / fixed-width keys, values that are lists / objects, `<` | not in this version |
| done in D191 | `typeof` names, ordered_map `===` / `delete` / `for k, v`, `stack_array[T, N](list)`, matrices |

### Span slices (D191: tried, left refused)

The wish: `total(@xs[1:3])` and `s.sub(a, b)` hand the callee a view that writes through to `xs`, on the VM and natively. Natively it is easy (`ys::Span<T>` is a pointer and a length: `Span(p + lo, n)`). The VM has no view object: a slice is a copy, a span parameter is typed as a list, and every operation on a span runs list code. A prototype in y-- (a class with `__at__`, `__put__`, `__count__`, `__traverse__` over the caller's list, which it holds as `[base]` so the list is shared, not copied) gave the right answers for `s[i]`, `s[i] = v`, `length(s)` and `for x in s`. What stopped it:

* `for @x in s` writes through the list that `__traverse__` returns, which is a copy for a view: the writes are lost silently. It could only be allowed if the checker refuses `for @x in span` in a program that passes a slice anywhere.
* `s.sub(a, b)` on a parameter that is a plain list needs a run-time choice (a list, or a view of a list) that creates a library class instance from a built-in; no built-in can instantiate a library class today, and the checker cannot pick at compile time because one span parameter receives both.
* The VM types a span parameter as a list (`TypeSpec` LIST); it would need the alternatives list or view, and the same for the `.yb` / `.ymc` forms.
* The native emitter needs the argument form `@xs[a:b]` (Python bounds: negative, open, clamped) in the span-argument path.

None of these is deep, but together they are a change to the parser, the library, the VM's parameter check, the checker and both emitters, and a half-done view would break the rule that matters most here: VM output equals native output. So S0071 stays, with its message.


The dynamic-mode answer to the four types stays the library classes (`Collections.FixedArray`, `BitSet`, `OrderedMap`).
