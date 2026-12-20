# Generics (versions 1 to 3)

A generic function or class is written once with type parameters and used with any type. Generics are part of strict mode (`#mode=strict`); a file without the pragma accepts the same text and ignores the brackets. Version 2 (constraints, generic methods, constructor inference, generics across `import`) is described in the sections marked "version 2". Version 3 (narrowing a `T` value, overloaded generics, the `Box[float](1)` fix, and why there is no variance) is the last section before the errors. Design notes and the open questions that were ruled on: `docs/generics-design.md`.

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
* **Invariance**: `Stack[int]` is not a `Stack[int | str]`, as `list[int]` is not a `list[int | str]`. A subclass of an instance (`IntStack`) fits where `Stack[int]` or `Stack[T]` is wanted. Declaration-site variance is not offered (see "Variance" in version 3: it is unsound for y--); a constrained type parameter does the same job.
* Nested type arguments work: `Stack[list[int]]`, `Pair[str, Stack[int]]`.
* **Unconstrained `T`** (version 1 rules): inside the generic a `T` value can be stored, returned, passed on, printed, put in a collection of `T` and compared with `===` / `!==`. `a + b`, `a < b`, `a.size()`, `a[0]`, a call, a `for` over it and truthiness are refused; type tests narrow it (version 3). A function that needs an operation takes it as an argument: `fold[T, A](xs: list[T], start: A, f: function[(A, T) -> A]) -> A`, or gives `T` a constraint (below).
* Generic functions and methods may be overloaded (version 3); a generic class cannot share its name with another declaration.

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
* Still refused for a constrained `T`: index, call, `for`, a method or field the constraint does not have (a type test narrows it, version 3).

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
* A nested function cannot have type parameters (S0046). Generic methods may be overloaded (version 3).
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

## Version 3

### Narrowing a `T` value

```
define function describe[T](const x: T) -> str: {
   if x is int as const i: { return "int " + string(i + 1) }
   elif x is Circle as const c: { return "circle " + string(c.area()) }
   elif x is str or x is bool: { return "text or flag" }
   return "other"
}
```

* A type test on a `T` value (`x is int`, `x is not None`, `typeof(x) === "string"`, `x is Circle`, `and` / `or` / `not` of them, and the `as` binding) narrows `x` (or the binding) in the branch where the test holds. The tested type may be `int`, `float`, `bool`, `str`, `None` or a class. The false branch keeps `T` (a type parameter has no "T without int"). `x is int as const i` gives `i` the type `int`, not `T`: `return i` from a `-> T` function is a type error, `return x` is fine.
* The generic body is checked once with the narrowed type, as it is checked once with `T` opaque. In an instance the test is decided by the concrete type: for `T = str`, `x is int` is false and its branch is dead code, neither checked nor emitted (the native emitter never sees `let i: int = x` with `x` a `str`); for `T = int`, `x is int` is true and the rest of the `if` / `elif` / `else` chain is dead. A union argument (`describe[int | str](7)`) stays an ordinary run-time test with the union narrowing of strict mode. `elif` branches and the right side of `and` / `or` are pruned the same way, and "every path returns" sees only the live branch.
* Still refused (S0045): a test for a collection or a fixed-width type (`x is list`, `x is uint8`: the element types are not known) and, in an instance, a class test that would need a downcast (`T = Shape` and `x is Circle`: the instance reports it; test where the type is known, or take the narrowing as an argument). `while x is int` is not pruned in instances (use an `if` inside the loop).
* `T = bigint`: `x is int` is true there (the test means "an integer") and the branch is checked with `bigint`; a body that needs a real `int` reports it for that instance.

### Overloaded generics

```
define function show[T](const x: T) -> str: { ... }
define function show[T](const x: T, const y: T) -> str: { ... }
define function show[A, B, C](const a: A, const b: B, const c: C) -> str: { ... }
define function size_of[T](const xs: list[T]) -> int: { ... }
define function size_of[K, V](const d: dict[K, V]) -> int: { ... }
define class Box[T]: { ... define function tag[U](const u: U) -> str: ...  define function tag[U, V](const u: U, const v: V) -> str: ... }
```

* Several generic functions (and generic methods of a class, also next to plain methods) may share a name. A call resolves like any overload: every generic whose type parameters can be inferred from the arguments (or are written: `show[int, str, int](...)` considers the overloads with three type parameters), whose constraints hold and whose instance accepts the arguments is a candidate; plain functions of the name are candidates too; the most exact argument types win; a tie is S0028 "ambiguous" listing the instances; no fit is S0028 "no overload of 'show' takes (...)" listing the definitions.
* **Overloads must be told apart by the VM as well.** The VM erases type parameters: a `T` parameter fits any value, `list[T]` is a `list`. Two overloads of which one is generic are accepted when no call can fit both on the VM: the parameter counts differ (no defaults or variadics) or, at some position, both parameters have a definite and different kind: list, dict, vector, set, tuple, str, a number, function, or a class against a non-class. `show[T](x: T)` next to `show(x: str)`, or `f[T](x: T)` next to `f[T](x: list[T])`, fit one call on the VM, so they are refused (S0046) at the later definition: the checker and the VM would otherwise choose differently (measured: the VM prefers a typed parameter over an erased one even when the typed one needs an int to float conversion, and calls with two exact fits are a run-time TypeError). Parameter lists of identical kinds are the old duplicate-definition error.
* A generic function used as a value needs its type arguments (`let f := size_of[str, int]`); when several generic functions have that many type parameters it is S0046 "names several generic functions".
* Native: every instance has its own name as before (`show_int`; the second generic named `show` gets `show_2_...`; a clash adds `_2`); the instances of overloaded generic methods are told apart by the position of the declaration.
* A generic class cannot be overloaded (S0046).

### Variance: not offered

`Stack[int]` stays invariant; there is no `class Box[out T]` / `[in T]`. The analysis (owner GO 2026-12-20: only if it is sound for y--):

* y-- collections share elements and every alias can mutate. `Box[out T]` is sound only if `T` occurs in output positions alone: results, `const` fields, `function[() -> T]`. But the fields of a class are writable by default (`b.value = x` is an input position), a field `items: list[T]` hands out an invariant `list[T]` (T is then in an invariant position: `b.items.append(shape)` writes through the alias), and every container of `T` (`list[T]`, `dict[K, T]`, `set[T]`) is mutable and shared (`[b] * 3` shares `b`). A checker pass that proves "T is only read" must reject all of that; what remains is a class with `const` fields and no mutating method: an immutable value holder.
* Even for such a class the **native backend** cannot accept it: instances are monomorphised into unrelated C++ classes (`Box_Circle`, `Box_Shape`); a `Box[Circle]` is not a `Box[Shape]` there. Passing one where the other is wanted needs a copy, and a copy has another identity (`a === b`) and loses later changes of the original's other state (a counter field, a cache) that the `Box[Shape]` alias must see. Making `Box_Circle` derive from `Box_Shape` does not work either (the field storage is `Cp<Circle>` against `Cp<Shape>`, a different layout).
* The numbers are worse: `Box[int]` as `Box[float]` (the VM keeps an int, the native instance holds a double) is the divergence of the `Box[float](1)` limit below, made systematic.
* `in T` (contravariance, `Sink[Shape]` as `Sink[Circle]`) fails the same way natively and, like `out T`, on any class with mutable state of type `T`.
* What the use cases need is written today with a constrained type parameter: `define function describe[S: Shape](const b: Box[S]) -> str` and `total[S: Shape](const bs: list[Box[S]])` accept a `Box[Circle]`, a `Box[Shape]` and a list of either, checked once, instantiated per type (test `ok_generic_views`). Built-in `list`, `dict`, `set` stay invariant for the same reasons.

### `Box[float](1)` (the old limit)

A parameter written `T` whose type argument is `float` used to keep an int on the VM (erased) and become a float natively. The checker now converts at the call: an `int` argument for a parameter of an instance that was written `T` (`Box[float](1)`, `put(2)` on a `Box[float]`, `same(1, 2.5)`, `let b: Box[float] = Box(3)`, also named arguments) is wrapped in `float(...)` in the program, so the VM and the native backend both print `1.0`. This is what `let x: float = 1` does everywhere else (the typed binding converts), done at the call because the VM has no type argument at run time and cannot convert by itself. Not covered: an int stored into a `T` field of a `Box[float]` from outside (`b.value = 3`), an int in a list literal passed for `list[T]` with `T = float`, an int returned through a `T` result: write `3.0`. A dynamic file (no pragma) has no checker and keeps the int, as for every type parameter.

## Errors

| code | kind | when |
|---|---|---|
| S0042 | generic-arity | wrong number of type arguments (also for a method), or a generic class named without them |
| S0043 | generic-operation | an operation on a `T` value that its constraint (or, unconstrained, version 1) does not allow |
| S0044 | generic-conflict | the arguments give `T` two types (`same(1, "x")`) |
| S0045 | generic-narrow | a type test on a `T` value that cannot be narrowed (a collection, a fixed-width type, a downcast to a subclass of the argument) |
| S0046 | generic-unsupported | an overload of a generic that the VM could not tell apart from it, a generic class defined twice, a nested generic function, several generic functions behind one function value, a generic function as a value without type arguments, an instantiation that never ends (`f[T]` calling `f[list[T]]`), an imported generic that needs a name its importer does not have |
| S0047 | generic-bound | a type argument that does not satisfy the constraint of its type parameter |

A type that cannot be inferred is the existing `cannot-infer-type` (S0023) with the hint to write the type argument. `ymm explain S0043` has the long text.

## How it runs

* **VM and dynamic files**: type parameters are erased. The parser reads `[T]`, `Stack[int]`, `first[int](...)` and keeps them for the checker; the compiler drops them, a parameter typed `T` is not checked at run time (a `list[T]` is a `list`), and `Stack[int]` checks only that the value is a `Stack`. A program that passes the checker prints the same with or without the pragma. `.ymc` / `.yb` files need no change.
* **Native backend**: monomorphisation. Every distinct type argument list gets its own ordinary class or function: `Stack[int]` is `C_Stack_int`, `first[str]` is `f_first_str_0` (see `ymm --emit-cpp`). The generic itself is not emitted. The checker makes the instances: it parses the generic's tokens again with `T` bound to the written type, and checks the result like any class. A class names an instance by the written text with non-alphanumeric characters turned into `_` (`Stack[list[int]]` is `Stack_list_int`; a clash with another name adds `_2`).
* **Names at run time**: `__class_name__`, error messages, the `<Stack instance>` text and error traces show `Stack`, never `Stack_int` (the VM has one class). `typeof` of an instance is `instance`.
* **Cost**: code size grows with the number of distinct instances, and every method of a class instance is compiled even if the program calls only some. A generic that is checked once for the opaque `T` and once per instance reports each error once (same position and kind).
* The generic body is checked once with `T` opaque (`TK::Var`), so a mistake is found without any call; instances are checked again with real types. Because the checker repeats its pass until no instance is missing (a few passes for nested generics), a program with generics is checked slightly slower.

## Limits (ideas for later)

* a trait-like "has `__plus__`" constraint; a downcast narrowing (`T = Shape`, `x is Circle`); narrowing a collection type from `T`
* the native backend keeps its general limits for each instance: a result that is the very string or list of a collection and is kept as a list element, a receiver, an index base or a returned call (`[first(xs), 1]`, `first(xs).append(3)`) keeps the program on the old backend (`ymm --emit-cpp --strict-report` says why). A result that only goes into a `let` or a plain assignment is a copy in the VM, and native now.
* an int stored into a `T` field of a `Box[float]` or a `list[T]` literal with `T = float` keeps the int on the VM and widens natively: the call-argument case is fixed in version 3, the rest is not (write `1.0`).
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

## v3 decisions (for the owner)

1. Variance: not implemented. Unsound for mutable shared state and unworkable with monomorphised native classes; a constrained type parameter covers the use cases (analysis above).
2. Narrowing: checked once with the narrowed type; instances decide the test statically and drop the dead branch (a checker rewrite of the instance, so the native emitter never sees it). Tested types: int, float, bool, str, None, classes; collections, fixed-width types and downcasts stay S0045.
3. Overloaded generics: allowed when told apart by arity or by parameter kind (the VM erases type parameters and must make the same choice as the checker); a generic and a plain function of one name follow the same rule. No tie-break rules for erased overlaps: they are refused at the declaration.
4. `Box[float](1)`: the checker converts an int argument for a `T`-written parameter of an instance whose type argument is float (`float(x)` inserted in the program), because the VM cannot. Not complete (fields, literals, results).
