# Generics (version 1)

A generic function or class is written once with type parameters and used with any type. Generics are part of strict mode (`#mode=strict`); a file without the pragma accepts the same text and ignores the brackets. Design notes and the open questions that were ruled on: `docs/generics-design.md`.

## Writing a generic

```
define function first[T](const xs: list[T]) -> T: { return xs[0] }
define function pair_of[K, V](const k: K, const v: V) -> tuple[K, V]: { return (k, v) }

define class Stack[T]: {
   #public:
      define function __construct__() -> object: { let self.items: list[T] = [] }
      define function push(const x: T) -> Stack[T]: { self.items.append(x) return self }
      define function pop() -> T: { return self.items.pop() }
   #protected:
   #private:
}
define class IntStack: inherits Stack[int]: { #public: #protected: #private: }
```

* The type parameters are listed in `[...]` after the name: `first[T]`, `Pair[K, V]`. Use a name for each; they are visible in the whole declaration (parameters, result, field types, the body).
* A class may inherit an instance: `inherits Stack[int]`, `inherits Base[T]`.

## Using a generic

```
let n: int = first([3, 4])           ~ T is inferred from the argument: int
let s := first(["a", "b"])           ~ str
let m := first[int]([9])             ~ explicit type argument
let st := Stack[int]()               ~ a class always takes its type arguments
let t: Stack[str] = Stack()          ~ ... or gets them from the declared type
let f := first[int]                  ~ a generic function as a value needs its type arguments
```

* **Inference** (functions): the arguments are matched against the parameter types; the first use of `T` binds it, later uses must fit. `int` widens to `float` as everywhere (`same(1, 2.5)` binds `float`). A parameter that cannot be bound (`make[T]() -> T`) must be written: `make[int]()`; the expected type of the call counts (`let xs: list[int] = make_empty()`).
* **Invariance**: `Stack[int]` is not a `Stack[int | str]`, as `list[int]` is not a `list[int | str]`. A subclass of an instance (`IntStack`) fits where `Stack[int]` or `Stack[T]` is wanted.
* Nested type arguments work: `Stack[list[int]]`, `Pair[str, Stack[int]]`.
* **No constraints in version 1**: inside the generic a `T` value can be stored, returned, passed on, printed, put in a collection of `T` and compared with `===` / `!==`. `a + b`, `a < b`, `a.size()`, `a[0]`, a call, a `for` over it, truthiness and type tests (`a is int`, `a is not None`) are refused. A function that needs an operation takes it as an argument: `fold[T, A](xs: list[T], start: A, f: function[(A, T) -> A]) -> A`.
* A generic and another declaration cannot share a name (no overloads of a generic), a method may not declare type parameters of its own, and a generic cannot be imported from another file yet.

## Errors

| code | kind | when |
|---|---|---|
| S0042 | generic-arity | wrong number of type arguments, or a generic class named without them |
| S0043 | generic-operation | an operation on a `T` value that version 1 does not allow |
| S0044 | generic-conflict | the arguments give `T` two types (`same(1, "x")`) |
| S0045 | generic-narrow | a type test on a `T` value |
| S0046 | generic-unsupported | method type parameters, an overloaded generic, a generic in an imported module, a generic function as a value without type arguments, an instantiation that never ends (`f[T]` calling `f[list[T]]`) |

A type that cannot be inferred is the existing `cannot-infer-type` (S0023) with the hint to write the type argument. `ymm --explain S0043` has the long text.

## How it runs

* **VM and dynamic files**: type parameters are erased. The parser reads `[T]`, `Stack[int]`, `first[int](...)` and keeps them for the checker; the compiler drops them, a parameter typed `T` is not checked at run time (a `list[T]` is a `list`), and `Stack[int]` checks only that the value is a `Stack`. A program that passes the checker prints the same with or without the pragma. `.ymc` / `.yb` files need no change.
* **Native backend**: monomorphisation. Every distinct type argument list gets its own ordinary class or function: `Stack[int]` is `C_Stack_int`, `first[str]` is `f_first_str_0` (see `ymm --emit-cpp`). The generic itself is not emitted. The checker makes the instances: it parses the generic's tokens again with `T` bound to the written type, and checks the result like any class. A class names an instance by the written text with non-alphanumeric characters turned into `_` (`Stack[list[int]]` is `Stack_list_int`; a clash with another name adds `_2`).
* **Names at run time**: `__class_name__`, error messages, the `<Stack instance>` text and error traces show `Stack`, never `Stack_int` (the VM has one class). `typeof` of an instance is `instance`.
* **Cost**: code size grows with the number of distinct instances, and every method of a class instance is compiled even if the program calls only some. A generic that is checked once for the opaque `T` and once per instance reports each error once (same position and kind).
* The generic body is checked once with `T` opaque (`TK::Var`), so a mistake is found without any call; instances are checked again with real types. Because the checker repeats its pass until no instance is missing (a few passes for nested generics), a program with generics is checked slightly slower.

## Limits of version 1 (ideas for version 2)

* constraints: `[T: int | float]`, `[T: Shape]`, "has `__plus__`"
* generic methods (`map[U]`), explicit type arguments on a method call
* inference of a class's type arguments from the constructor arguments (`Box(1)`)
* generics across modules (`import`)
* variance for read-only views
* the native backend keeps its general limits for each instance: an instance whose method returns an element of a `list[str]` / `list[list[...]]` it shares with a caller may stay on the old backend (`ymm --emit-cpp --strict-report` says why)
