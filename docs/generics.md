# Generics (versions 1 and 2)

A generic function or class is written once with type parameters and used with any type. Generics are part of strict mode (`#mode=strict`); a file without the pragma accepts the same text and ignores the brackets. Version 2 (constraints, generic methods, constructor inference, generics across `import`) is described in the sections marked "version 2". Design notes and the open questions that were ruled on: `docs/generics-design.md`.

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
let st := Stack[int]()               ~ a class takes its type arguments (version 2 also infers them: `Box(1)`)
let t: Stack[str] = Stack()          ~ ... or gets them from the declared type
let f := first[int]                  ~ a generic function as a value needs its type arguments
```

* **Inference** (functions): the arguments are matched against the parameter types; the first use of `T` binds it, later uses must fit. `int` widens to `float` as everywhere (`same(1, 2.5)` binds `float`). A parameter that cannot be bound (`make[T]() -> T`) must be written: `make[int]()`; the expected type of the call counts (`let xs: list[int] = make_empty()`).
* **Invariance**: `Stack[int]` is not a `Stack[int | str]`, as `list[int]` is not a `list[int | str]`. A subclass of an instance (`IntStack`) fits where `Stack[int]` or `Stack[T]` is wanted.
* Nested type arguments work: `Stack[list[int]]`, `Pair[str, Stack[int]]`.
* **Unconstrained `T`** (version 1 rules): inside the generic a `T` value can be stored, returned, passed on, printed, put in a collection of `T` and compared with `===` / `!==`. `a + b`, `a < b`, `a.size()`, `a[0]`, a call, a `for` over it, truthiness and type tests (`a is int`, `a is not None`) are refused. A function that needs an operation takes it as an argument: `fold[T, A](xs: list[T], start: A, f: function[(A, T) -> A]) -> A`, or gives `T` a constraint (below).
* A generic and another declaration cannot share a name (no overloads of a generic), and a method with type parameters cannot be overloaded.

## Version 2

### Constraints

```
define function total[T: int | float](const xs: list[T], const start: T) -> T: { ... }
define function names[S: Shape](const xs: list[S]) -> list[str]: { ... s.name ... s.describe() ... }
define class Acc[T: int | float]: { ... }
```

* `[T: int | float]` allows only those types (a union of allowed types); `[T: Shape]` allows `Shape` and its subclasses. The constraint is written after the type parameter name; each parameter has its own: `[K: str | int, V]`.
* A call site (inferred or explicit type arguments, `Acc[str]`, `inherits Base[Circle]`) must satisfy the constraint: S0047 generic-bound otherwise. An unconstrained `T` of another generic does not satisfy a constraint.
* Inside the body a value of a constrained `T` is checked as its constraint: an operation is allowed when it is valid for every allowed type. For `int | float`: `+ - * / // % **`, unary `-`, `< > <= >=`, `not`, conditions, `string(x)`. For a class bound: its fields and methods (what `Shape` declares, not what a subclass adds). `T op T` has the type `T` (`a + b` of two `T` is a `T`); `a + 1` has the constraint type (`int | float`), so it does not fit a `-> T` result.
* A literal does not fit `T` (`let t: T = 0` is refused: for `T = float` the VM would keep the int). Start from a parameter (`start: T`) or an element.
* Still refused for a constrained `T`: type tests (S0045), index, call, `for`, a method or field the constraint does not have.

### Generic methods

```
define class Box[T]: {
   #public:
      define function __construct__(const x: T) -> object: { let self.value: T = x }
      define function map[U](const f: function[(T) -> U]) -> Box[U]: { return Box[U](f(self.value)) }
      define function describe[U: int | float](const k: U) -> str: { ... }
}
let b := Box(10)
let s := b.map(to_str)             ~ U inferred from the argument: Box[str]
let t := b.map[float](half)        ~ explicit type arguments
```

* A method may declare its own type parameters (also in a class that is not generic). They may be constrained. Calls infer them from the arguments like a function does; `obj.m[int, str](...)` writes them.
* `obj.m[T](...)` with type arguments is read as a generic method call only when a method of that name is declared with `[...]` somewhere in the file (or an imported module); `.items[0](x)` stays an index and a call.
* A method with type parameters cannot be overloaded (S0046). A nested function cannot have type parameters (S0046).
* Native: every distinct type argument list gets an ordinary method (`map_str`), added to the class instance; reflection that lists method names (`__function_names__`, `__function_count__`) shows these instance methods on the native backend and not on the VM.

### Class type arguments from the constructor

`Box(1)` is `Box[int]`, `Pair("k", 3)` is `Pair[str, int]`, `Wrap([4, 5])` is `Wrap[int]`: the type arguments are inferred from the argument types and the constructor's parameter types when exactly one constructor accepts the arguments and binds every type parameter. The declared type still wins (`let t: Box[float] = Box(1)`). `Box()` with no argument that binds `T` still needs `Box[int]()` or a declared type (S0023). A class whose constructors are overloaded infers only when one of them fits.

### Generics across `import`

```
import first, Stack, Pair from "mod_generics.ymm"
let s := Stack[str]()
println(first[int]([1]))
```

* A generic function or class declared in a strict module is imported by name like any other name; its instances are made in the importing file (the module is checked once on its own, with its own generics). The VM is unaffected (erased).
* The importing file sees every generic of the module that has a name in the `import` list, and (so a generic method or a generic the first one uses can be written) the other generics of that module; names are file-wide, not scoped to a block.
* An instance is type-checked in the importing file. It may use built-in names, its type parameters and the generics of its own module; a helper function or class of the module that the importing file does not have is refused with one S0046 message at the `import` line. Pass the helper as an argument, or import it too (an instance is code of the importing file: any name it uses must exist there).
* `import "m.ymm"` (the namespace form) does not give access to generics: write the names in the import.

## Errors

| code | kind | when |
|---|---|---|
| S0042 | generic-arity | wrong number of type arguments (also for a method), or a generic class named without them |
| S0043 | generic-operation | an operation on a `T` value that its constraint (or, unconstrained, version 1) does not allow |
| S0044 | generic-conflict | the arguments give `T` two types (`same(1, "x")`) |
| S0045 | generic-narrow | a type test on a `T` value |
| S0046 | generic-unsupported | an overloaded generic or generic method, a nested generic function, a generic function as a value without type arguments, an instantiation that never ends (`f[T]` calling `f[list[T]]`), an imported generic that needs a name its importer does not have |
| S0047 | generic-bound | a type argument that does not satisfy the constraint of its type parameter |

A type that cannot be inferred is the existing `cannot-infer-type` (S0023) with the hint to write the type argument. `ymm explain S0043` has the long text.

## How it runs

* **VM and dynamic files**: type parameters are erased. The parser reads `[T]`, `Stack[int]`, `first[int](...)` and keeps them for the checker; the compiler drops them, a parameter typed `T` is not checked at run time (a `list[T]` is a `list`), and `Stack[int]` checks only that the value is a `Stack`. A program that passes the checker prints the same with or without the pragma. `.ymc` / `.yb` files need no change.
* **Native backend**: monomorphisation. Every distinct type argument list gets its own ordinary class or function: `Stack[int]` is `C_Stack_int`, `first[str]` is `f_first_str_0` (see `ymm --emit-cpp`). The generic itself is not emitted. The checker makes the instances: it parses the generic's tokens again with `T` bound to the written type, and checks the result like any class. A class names an instance by the written text with non-alphanumeric characters turned into `_` (`Stack[list[int]]` is `Stack_list_int`; a clash with another name adds `_2`).
* **Names at run time**: `__class_name__`, error messages, the `<Stack instance>` text and error traces show `Stack`, never `Stack_int` (the VM has one class). `typeof` of an instance is `instance`.
* **Cost**: code size grows with the number of distinct instances, and every method of a class instance is compiled even if the program calls only some. A generic that is checked once for the opaque `T` and once per instance reports each error once (same position and kind).
* The generic body is checked once with `T` opaque (`TK::Var`), so a mistake is found without any call; instances are checked again with real types. Because the checker repeats its pass until no instance is missing (a few passes for nested generics), a program with generics is checked slightly slower.

## Limits (ideas for later)

* variance for read-only views; a trait-like "has `__plus__`" constraint
* narrowing a `T` by a type test; an overloaded generic
* the native backend keeps its general limits for each instance: a result that is the very string or list of a collection and is kept as a list element, a receiver, an index base or a returned call (`[first(xs), 1]`, `first(xs).append(3)`) keeps the program on the old backend (`ymm --emit-cpp --strict-report` says why). A result that only goes into a `let` or a plain assignment is a copy in the VM, and native now.
* a typed field or variable of a type parameter that is `float` keeps an `int` stored in it as an int on the VM (type parameters are erased there) and as a float on the native backend (`Box[float](1)`): write `1.0`.
* instance methods of generic methods show in reflection on the native backend only; `Stack_int`-style instance names never appear in output, `map_str`-style method names can in an error trace on the native backend.

## v2 decisions (for the owner)

1. Constraint syntax `[T: int | float]` / `[T: Shape]` after the parameter name, one constraint per parameter, a union or a class (no generic-class bound, no `has __plus__`).
2. A literal never fits a constrained `T` (VM erasure would keep `0` an int for `T = float`); arithmetic on two `T` gives `T`, with anything else the constraint type.
3. Class bound: members of the bound class only; a subclass-only member needs a narrowing at the call site (not offered inside the body).
4. New code S0047 generic-bound after S0046; the constraint is checked at every instantiation point (call, explicit type arguments, a type `Box[Other]`, `inherits Base[X]`).
5. Generic methods: instances are methods named after the type arguments (`map_str`), added to the owning class; a plain class may have them too; no overloading of a generic method; no generic nested functions; type arguments on a call are written only for methods declared generic in the file or an imported module.
6. Constructor inference only when exactly one constructor fits and binds every parameter; no expected-type widening beyond the existing rule.
7. Across import: generics are registered file-wide by name from `import a, b from "file.ymm"`, all generics of the module become visible; an imported instance checks in the importing file and a failure is one S0046 at the import line; no namespace form.
8. Native result sharing (item 3): the rule keeps its meaning but `let v := f()` / `v = f()` (a plain variable) no longer counts as keeping the result, because the VM copies there; instances of an imported generic are not "risky because a module could call them".
