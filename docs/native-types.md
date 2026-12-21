# Native container types (strict mode)

Status (D187): **`stack_array[T, N]` and `span[T]` are built** (parser, checker, VM, native). `bitset[N]` and `ordered_map[K, V]` are parsed and refused by the checker with "not built yet"; see "What is left" at the end. The design is `docs/strict-native-types-design.md` (sections 5 to 7); this page says what exists and how it behaves.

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
* **Not built**: the slice argument `@xs[a:b]` (the VM copies a slice, so a view of one would not alias; refused until the VM has views), `s.sub(a, b)`, `for @x in s`.

## What is left

| type | state |
|---|---|
| `bitset[N]` | parsed; the checker has its rules written (S0063, S0065, S0066, S0069 apply) but they are untested, and the type is refused; VM and native not built. Plan: the VM runs the library class `Collections.BitSet` (the parser turns `bitset[N]()` into its constructor), the native backend a `std::bitset<N>` behind `ys::BS<N>`; see section 7.2 of the design |
| `ordered_map[K, V]` | parsed; the checker has its method set and key rule written (S0068, untested), and the type is refused; VM and native not built. Plan: the VM runs `Collections.OrderedMap`, native a `std::map`; section 7.1 of the design |
| `span[T]` slices | `@xs[a:b]`, `s.sub(a, b)`, `for @x in s` are not built |
| stack_array of stack_array | not in this version |
| `stack_array[T, N](list)` conversion, `T.MAX` / `T.BITS` in a size | not in this version |

Until they are built, use `Collections.BitSet` and `Collections.OrderedMap`.
