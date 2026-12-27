# Generics (versions 1 to 7)

A generic function or class is written once with type parameters and used with any type. Generics are part of strict mode (`#mode=strict`); a file without the pragma accepts the same text and ignores the brackets. Version 2 (constraints, generic methods, constructor inference, generics across `import`) is described in the sections marked "version 2". Version 3 (narrowing a `T` value, overloaded generics, the `Box[float](1)` fix, and why there is no variance) is the last section before the errors. Version 4 (operator constraints `has`, type tests for collections and fixed-width types, downcasts, floats in `T` slots, reflection names, imports) is the section after it. Version 5 (the instance returns the element cell, helper classes of a module, default type arguments, named constraints) is the last section before the errors. Version 5 (the instance returns the element cell, helper classes of a module, default type arguments, named constraints) is the last section before the errors. Version 6 (method constraints `has size() -> int`, element type tests `x is list[int]`, string results of methods, default type arguments on generic methods, 5a for plain classes) is the section before the errors. Version 7 (`define type` names for types and constraints, `not` exclusion, the module `Types`) is the section before the errors. Design notes and the open questions that were ruled on: `docs/generics-design.md`.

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
* An instance is type-checked in the importing file. It may use built-in names, its type parameters, the generics of its own module and (version 4, "6. Imports", and version 5) the helper functions and helper classes of the module, found in the module.
* `import "m.ymm"` (the namespace form) gives access to generic functions as `m.first(xs)` since version 4 (see "6. Imports").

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

## Version 4

Everything here is decided while the program is checked or when an instance is made. The VM runs the same erased code as before (it is not slower: the checker only rewrites a few int literals into float literals), and an instance is still an ordinary function or class in the native backend: no boxing, no virtual call, no run-time type dispatch is added.

### 1. Operator constraints: `[T: has __plus__ and __less__]`

```
define function total[T: has __plus__](xs: list[T], start: T) -> T: {
   let acc: T = start
   for const x in xs do: { acc = acc + x }
   return acc
}
define function biggest[T: has __less__](const a: T, const b: T) -> T: { if a < b: { return b } return a }
total([1, 2, 3], 0)                    ~ 6
total(["a", "b"], "")                  ~ "ab"
total([Vec(1, 2), Vec(3, 4)], Vec(0, 0))    ~ a class with __plus__
```

Options considered: (a) a `define protocol` declaration with method signatures (new statement, a second place to look, a signature language); (b) built-in names `Addable`, `Ordered`, `Hashable` (a closed list, and a name says nothing about which operator the body uses); (c) `T: has` followed by the operator methods. Chosen (c). The names are the operator methods the language already has (`__plus__`, `__less__` ...: what a class writes to overload `+`, `<`), so there is nothing new to learn, a body that uses `a + b` has an obvious line to add, and the error says which name is missing. `and` joins the names (a comma separates type parameters: `[T: has __plus__ and __less__, U]`).

* The names: `__plus__ __minus__ __times__ __divide__ __int_divide__ __modulo__ __power__ __bit_and__ __bit_or__ __bit_xor__ __bit_shl__ __bit_shr__` (`a op b`: a `T`), `__less__` (`< > <= >=`), `__greater__` (`> <`), `__less_eq__`, `__greater_eq__` (a `bool`), `__negative__` (`-a`: a `T`). `__less__` is enough for all four comparisons, as for a class.
* **Checked structurally at every instantiation** (call, explicit type arguments, `Acc[Vec]`, `inherits Base[Vec]`): the type argument must make `a op b` valid with both operands of that type, and an arithmetic result must be that type again. So `int` has `__plus__` and `__int_divide__` but not `__divide__` (`int / int` is a float), `float` has `__divide__`, `str` has `__plus__` and `__less__`, a class has what it defines. Otherwise S0047 generic-bound names the missing method. An unknown name is S0047 at the constraint.
* Inside the body `a op b` needs both operands to be the same type parameter (a literal does not fit a `T`) and gives `T` (or `bool`); also `t += a`. Anything the constraint does not name is S0043 and the help line says which `has` to add.
* **Native**: nothing is added. For `T = Vec` `acc + x` is the class's `__plus__` call, for `T = int` the native `+`; the instance is chosen when it is made, exactly as if the function had been written for that type.
* Constraints by a method with a signature (`has size() -> int`) came in version 6. A body that needs a class's own members still takes a class bound (`[S: Shape]`).

### 2 and 3. Type tests for collections and fixed-width types, downcasts

```
define function kind[T](const x: T) -> str: {
   if x is list: { return "list of " + string(length(x)) }
   elif x is uint8: { return "byte" }
   elif x is Circle as const c: { return "circle " + string(c.radius()) }   ~ T = Shape
   return "other"
}
```

* `x is list`, `x is dict`, `x is set`, `x is tuple`, `x is vector`, `x is bytes`, `x is bigint`, `x is uint8` (every fixed-width type) and `typeof(x) === "list"` are accepted for a `T` value (they were S0045).
* While `T` is opaque the generic is checked once and the branch of such a test is **not checked** (its value has no type yet: the element type depends on `T`). Every instance where the test is decided true checks the branch with the real type (`T = list[int]`: `x` is a `list[int]` there), a dead branch is dropped as before (version 3). The price: a mistake inside the branch is reported for the instance that reaches it, not at the declaration.
* A downcast (`T = Shape`, `x is Circle`) is an ordinary run-time class test in the instance: `x` is a `Shape` and the test narrows it like any other class value. A union argument (`kind[int | list[int]]`) is a run-time test with the union narrowing of strict mode.
* The element type itself cannot be tested (`x is list[int]` is not y--: the VM keeps no element type on a list). What the instance knows is already there: with `T = list[int]` the narrowed value has type `list[int]`.
* Still refused (S0045): a test that is not a type test of `T` at all.
* Native limits that are not generic ones: an `as` binding of a list or fixed-width value keeps the program on the old backend (use the value itself after the test).

### 4. Floats in `T` slots

An int that reaches a slot written `T` of an instance where `T` is float is a float on the VM as well: besides the call arguments of version 3, an assignment to a `T` field (`b.value = 3`), to an element of a `list[T]` field (`b.items[0] = 5`, `b.items = [1, 2]`) and the elements of a literal list, set, dict or tuple passed for `list[T]`, `dict[K, T]` ... are converted by the checker. An int literal becomes the float literal (`3` is `3.0` in the program), any other int expression is wrapped in `float(...)`. Cost: none for a literal, one conversion call for an int variable (what a typed `float` binding does anyway). A float value, or `T = int`, is not touched. What stays: a method call that stores into the erased collection (`b.items.append(4)`) keeps the int on the VM: write `4.0`; and a field whose first value is `None` locks its type on the VM (`Box[float | None](None)` then `b.value = 1.5` is a TypeError there).

### 5b. Variance: `Box[Circle]` for `Box[Shape]`

Options considered: (a) declaration-site variance (`Box[out T]`): sound only for a class with `const` fields and no mutating method, and still impossible natively (`Box_Circle` and `Box_Shape` are unrelated C++ classes; a copy loses identity and later changes); (b) read-only conversion at the call (`Box[Shape](bc)`): a copy, not the same object, and `Box[int]` as `Box[float]` makes the VM/native divergence of version 3 systematic; (c) keep invariance and make the refusal teach the ways out. Chosen (c), with its own code S0058 generic-variance (it was a plain type mismatch) whose message names both types and the two fixes that are sound and cost nothing:

```
define function show[S: Shape](const b: Box[S]) -> str: { ... }     ~ takes Box[Circle], Box[Shape], lists of them: one instance per type
let b: Box[Shape] = Box(Circle(2.0))                                  ~ a fresh value takes T from the declaration
show(Box(Circle(3.0)))                                                  ~ so does a fresh argument
```

What is refused is only an existing variable or field of one instance passed or assigned where the other is wanted: it can be changed through either name, so no zero-cost conversion exists. `list`, `dict`, `set` stay invariant.

### 6. Imports

```
import "mod_generics.ymm"                       ~ the namespace form
println(mod_generics.first([3, 4]), mod_generics.twice(2.5), mod_generics.first[float]([1.5]))
import loud from "mod_gen_helper.ymm"           ~ loud calls shout() of its module: the instance finds it there
```

* **Namespace form**: `m.first(xs)` and `m.first[float](xs)` infer, check and instantiate like a named import; the instance is a function of the importing file (`m_first_int` natively; `m.first[int]` in messages) and a call is the ordinary call of that instance. The VM runs the erased original through the module object as before. Overloaded generic functions of the module work (`m.show(...)`). Generic classes of the module: `m.Stack[int]` as a type and a constructor since version 4.1 (see below); since version 5.1 only that form works: the bare `Stack` after `import "m.ymm"` is an error (see "Version 5.1").
* **Helper functions**: an instance is the module's code, so a name of the module's top level resolves in the module before the importing file's own: an instance of `loud` calls the module's `shout` even when the importing file defines another `shout`, and needs no `import shout`. The helper is visible to instances only: the importing file's own code still needs the import. Helper *classes* of the module and generics of the module called by another generic of the module work since version 5 (see "Version 5").
* Cost: none at run time; the checker loads the module's function table once per import.

### 5a. Results that the VM shares (done in version 5)

A generic call whose result is the very string or list of a collection and is kept as a list element, a receiver, an index base or a returned call (`[first(xs), 1]`, `first(xs).append(3)`) still keeps the program on the old backend (`ymm --emit-cpp --strict-report` says why). Version 5 builds the cell-returning instance (see "Version 5", item 1); this paragraph is the old problem statement.

### 7. Names

The program sees the name it wrote everywhere at run time: `__class_name__` (also `Box[int].__class_name__`), `<Box instance>`, error messages and the names of generic methods (`map`, never `map_str`). Reflection tables (`__function_names__`, `__function_count__`) list a generic method once under the name written, for every instance, whether or not that instance made one; the native backend now gives the same text as the VM. Compile-time messages print the source form `Stack[int]`. The VM cannot print `Stack[int]` at run time (it has no type arguments), so run-time text is `Stack` on both.

## Version 4.1

Everything here is decided by the checker; the VM runs the same erased code and gets no slower (`tests/bench` before and after: within noise).

### Generic classes through the namespace import

```
import "gstack.ymm"                              ~ gstack.ymm (a #module file): define class Stack[T]: { ... }
define function fill(s: gstack.Stack[int]) -> None: { s.push(1) }
let s: gstack.Stack[int] = gstack.Stack()        ~ T from the declared type
let t := gstack.Stack[str]()                     ~ or written
```

`m.Stack[int]` is a type wherever a type is written; `m.Stack[int](args)` and `m.Stack(args)` construct it, in the checker, on the VM (the type arguments are erased, the call is the module's `m.Stack(args)`) and natively (the instance `Stack_int` is a class of the importing file, made from the module's code). The bare name `Stack` worked for a namespace import in version 4.1 (kept for compatibility); version 5.1 removed it (see "Version 5.1"). Helper functions of the module now resolve for an instance in the namespace form too (`m.tagged(5)` calling the module's `tag()`; before, only the named import found the helper). A `#private:` generic of the module is called by instances of the module's public generics and refused (S0062) in the importer's own code. See `docs/modules.md`.

### A `T` field that starts as `None`

```
let b: Box[int | None] = Box(None)
b.value = 5            ~ a TypeError on the VM before 4.1 ("locked field 'value': it holds None"), native always worked
```

A field typed `T` in a `#mode=strict` file is no longer locked to the type of its first value on the VM: the parser marks the type parameter in strict files (`TypeSpec::strictTvar`) and the compiler does not set the "locked" bit of a field declared `let self.value: T = x`. The checker already enforces `T` statically, so the lock only ever blocked correct programs. Cost: none at run time (one bit at compile time); dynamic files (no pragma) keep the lock. This also settles the `Box[float | None](None)` case of version 4.

### 5a was open in version 4.1

Built in version 5.

## Version 5

Everything here is decided by the checker or the native emitter. The VM runs the same erased code (no change in the VM, the compiler or the runtime: `tests/bench` before and after is within noise).

### 1. The instance returns the cell (5a)

```
define function first[T](xs: list[T]) -> T: { return xs[0] }
let xs: list[list[int]] = [[1, 2], [3]]
first(xs).append(9)            ~ the VM appends to xs[0]
let ys := [first(xs), [7]]     ~ ys[0] is xs[0] itself
first(xs)[0] = 55              ~ a store through the result
```

The VM hands back the very list (or string) of `xs`; a native instance used to return a copy, so these programs stayed on the old backend ("return of a string or list that is shared with a list"). Now an instance whose result is an element of a list of cells (also a variable that is held in a list, or the shared result of another such instance) gets a second C++ function, `<name>__cell`, that returns the element cell (`ys::Cp<T>`, what `ys::at` gives). The value version stays as it was and is what every ordinary use calls; the cell version is called only where the VM shares:

* as an element of a list literal (`[first(xs), 1]`): the list takes the cell, so `ys[0]` and `xs[0]` are one object;
* as the receiver of a method (`first(xs).append(3)`, `first(sx).trim()`): the call is made once and the method works on the element;
* as the base of an index (`first(xs)[0]`, `first(xs)[0] = 5`, `pick(pick(n, 1), 0).append(9)`);
* as the `return` of another generic instance (`via[T](xs) -> T: { return first(xs) }`): that instance gets a cell version too.

Cost: one more C++ function for an instance that needs it (and only when a call of that name is used in such a position); nothing for any other program, and nothing at run time for the value version. Version 5.1 did the remaining positions (dict value, `?:`, `and` / `or`, a plain function's return, methods of a generic class): see "Version 5.1".

### 2. Helper classes of a module

```
~ m.ymm
define class Node: { ... }
define function make[T](const x: T) -> str: { let n := Node(1) ... }
~ importer
import make from "m.ymm"           ~ Node is not imported: the instance of make still uses the module's Node
define class Node: { ... }          ~ this file's own Node (another shape) is untouched
```

An instance is the module's code, so a class of the module's top level resolves in the module before the importer's own, exactly as helper functions do: the importer needs no `import Node` for the instance, and an importer class of the same name does not hide it. A `#private:` helper class works the same. The importer's own code still needs `import Node` (a private class cannot be imported at all: S0062). Limits: the two classes are told apart by the checker only inside the instance (types are named by class name, so a value of the importer's `Node` passed where the module's `Node` is wanted is not caught); the strict native backend refuses a program whose file and module both declare a class `Node` ("name 'Node' declared by the file and a module", as for any such clash), the VM and the checker accept it.

### 3. Generics of a module calling each other

A generic of module `m` that calls another generic of `m` by its bare name (`first(xs)`, `first[T](xs)`, overloaded `show(x)` / `show(x, y)`) works with the named import (`import firstt from "m.ymm"`, as before) and now with the namespace form (`import "m.ymm"`, `m.firstt(xs)`): the instance finds `first` as `m.first`. Inside the module the generic is always written by its bare name: a module has no name for itself, so `m.first(xs)` in `m.ymm` is an undefined name (the checker says so when the module is checked on its own, the VM has no binding for it).

### 4. Generic methods

Already there since version 2 (see "Generic methods"): `define function map[U](const f: function[(T) -> U]) -> Box[U]` inside `define class Box[T]`, inferred like a generic function, explicit with `b.map[float](f)`, constrained, overloaded since version 3. Nothing to add.

### 5. Default type arguments

```
define class Cell[K, V = int]: { ... }
define class Pairish[A, B = A]: { ... }            ~ a default may name an earlier parameter
define function convert[T, U = str](const x: T, const f: function[(T) -> U]) -> U: { ... }
let a := Cell[str]("a")          ~ Cell[str, int]
let b: Cell[str, float] = Cell("k")
let c := Cell("k")               ~ V is bound by nothing: its default, Cell[str, int]
class Wide: inherits Cell[str]   ~ also in `inherits`
```

* `[K, V = int]`: a parameter may have a default (after its constraint: `[T: Num = int]`); once one has a default every later one has one (a syntax error otherwise). A use writes the parameters without a default and may leave out the rest: `Cell[str]`, `convert[int](...)`. A type written with too few or too many type arguments is S0042 and says the range (`takes 1 to 2`).
* Inference binds first: a parameter that the arguments (or the expected type) bind keeps that type, an unbound one takes its default (`make_default[T, U = int](x)` is `list[int]` unless the context says otherwise); without a default an unbound parameter is the old "cannot infer" error.
* The default is a type of the usual kind (also `list[int]`, a class, another parameter of the same declaration); it must satisfy the constraint of its parameter (checked at every use, S0047).
* Defaults on the type parameters of a generic *method* came in version 6 (see "Version 6"). `ymm` still erases all of it (the VM, the compiled files and dynamic files are untouched).
* Native: nothing is added, an instance made from a default is the instance of those type arguments (`Cell[str, int]` is the same class as `Cell[str]`).

### 6. Named constraints

```
#constraint Num = has __plus__, __minus__
#constraint Ord = has __less__
#constraint Small = int | float
define function span[T: Num](const a: T, const b: T) -> T: { return b - a }
define function spread[T: Num and Ord](const a: T, const b: T) -> T: { ... }
```

`#constraint Name = <constraint>` names a constraint: `has` followed by operator method names (separated by `,` or `and`), or a type constraint (`int | float`, a class). It goes on a line of its own at the top level, anywhere in the file (a generic above it can use the name). `[T: Num]` is exactly `[T: has __plus__ and __minus__]`; `[T: Num and Ord]` joins two `has` constraints. Everything else about `has` is unchanged (checked structurally at every instantiation, S0047, the same messages; an unknown operator name is reported at the `#constraint` line). The name is local to the file (an imported generic carries its constraint, written out); a second definition of a name is a syntax error, and so is a name that is already a class or a type. Spelling: `#constraint` follows `#module` / `#public:` (a `#` line of the file head or top level); `=` and the `has` list are the existing `has` syntax. Native and VM: nothing changes, the constraint exists only in the checker.

## Version 5.1

### 1. 5a everywhere

Version 5 gave a generic *function* instance a cell twin. Version 5.1 extends it to the shapes that were still refused natively. The VM is unchanged; the output equals the VM on every program below (`tests/strict/native/generic_cell_methods`, `generic_cell_shapes`, `generic_cell_more`).

```
define class Box[T]: { ... define function get() -> T: { return self.value } }     ~ T = list[int]
define class Holder[T]: { ... define function nth(const i: int) -> T: { return self.items[i] } }
define function plain(xs: list[list[int]]) -> list[int]: { return first(xs) }       ~ a plain function
box.get().append(3)                          ~ changes the stored list, as on the VM
holder.nth(1)[0] = 9                         ~ store through the result
[holder.nth(0), [1]]   {"k": holder.nth(0)}   d["k"] = holder.nth(0)
(first(xs) if c else first(ys)).append(1)    first(xs) and first(ys)    first(xs) or first(ys)
plain(xs).append(14)                         [plain(xs), [0]]
```

* **Methods of a generic class instance** get one of two twins, by what the method returns. `return self.items[i]` where the field is a list of lists or strings (an element cell) gets the same `__cell` twin as a function: the call site holds the cell. `return self.value` where the field is a list (not a string) gets a `__ref` twin that returns the field by C++ reference: an in-place method, an index base or a store target works on the field itself. Both are used only at the sites that need sharing (a receiver, an index base, a store target; the cell version also a list element, a dict value, a `?:` branch, an `and` / `or` operand, a returned call); every other use calls the value version as before.
* **Dict values** (`{"k": first(xs)}`, `d[k] = first(xs)`), **`a if c else b`** and **`x and y` / `x or y`** with a shared result: the dict, the list element or the receiver is the cell of the operand the VM would pick (the condition and the left operand are evaluated once, as on the VM). Used as a plain value (`let e := first(xs) or first(ys)`) the result is a copy, as on the VM.
* **A plain function** whose `return` is a shared call (`return first(xs)`, `return pick(xs, 1)`, or `return xs[0] if c else xs[1]`) gets the twin too, and so do its callers when they return its result.
* **Still refused natively** (the old backend runs the program, `--strict-report` names the reason): a method result that is a *field* put where the VM shares it (a list element, a dict value, a `?:` branch, an `and` / `or` operand: the field is a plain C++ member, not a cell, so the list cannot hold the field itself); a twin call with an `@` or `$` argument, a spread, a reference parameter or through a function value; a method that is overridden (virtual) or in a class family; a receiver that can be `None`; methods of classes that are not instances of a generic class; a plain function of an imported module.

### 2. After `import "m.ymm"` only `m.Stack` works

The bare name of a generic class no longer leaks into the importing file when the module is imported in the namespace form. `Stack[int]`, `Stack()` and `let k = Stack` give `'Stack' is in the namespace 'm': write m.Stack` (S0018 unknown-name); the VM says the same in the help of its NameError ("Undefined variable 'Stack'"). The named import (`import Stack from "m.ymm"`) and `import *` bring the bare name as before. Inside the module, and in the instances made from the module's code, the bare name is still the way to write it. Generic *functions* never leaked (`first(xs)` after `import "m.ymm"` has been an error since version 4).

## Version 6

The VM runs the same erased code as before; the compiler gets one new form (the element test) and everything else is the checker and the native emitter. Tests: `tests/strict/*generic_v6*` and `tests/strict/native/generic_v6_*` (native output equals the VM output on every program).

### 1. Method constraints: `has size() -> int`

```
define function total[T: has size() -> int](const xs: list[T]) -> int: {
   let acc: int = 0
   for const x in xs do: { acc += x.size() }
   return acc
}
define function grown[T: has size() -> int and grow(int) -> int](b: T, const by: int) -> int: { return b.grow(by) + b.size() }
#constraint Sized = has size() -> int
define function both[T: Sized and __plus__](const a: T, const b: T) -> int: { return (a + b).size() }
define function join_with[T: has combine(T) -> T](const a: T, const b: T) -> T: { return a.combine(b) }
total([Bag(3), Bag(4)])          ~ any class with `size() -> int`
shout("abc")                     ~ [T: has upper() -> str]: a built-in type has the method too
```

* A method requirement is `name(parameter types) -> result type` after `has`, joined with `and` (or `,` in a `#constraint` line) to operator names and other methods; a named constraint may be joined to anything (`Sized and __plus__`). The parameter and result types are types of the usual kind; `T` itself may appear (`combine(T) -> T`).
* **Structural.** A type argument passes when `x.name(...)` works on a value of that type with arguments of the listed types (the checker runs that call quietly: a class method, an inherited one, a built-in method of `str` / `list` / ... , or a method that the argument's own constraint declares when a generic passes its `T` on) and the result fits the listed result type. A required `-> None` accepts any result (the body discards it; the built-in mutating methods return their receiver). A `#private:` / `#protected:` method does not count (S0047 says so).
* **In the body** `x.size()` on a `T` value is typed by the constraint: the arguments are checked against the listed parameter types (`S0019` wrong count, `S0017` wrong type), the result is the listed type (a `T` in it is the constrained `T`). A method the constraint does not list is still S0043.
* **Instances** are made from the real type: the call is an ordinary method call (native: static dispatch, no boxing). Errors: `S0047` names the missing method, or the signature the type has instead, or the result it gives (`the type argument Bag for T of 'counted' has no method `count(int) -> int`: the method of 'Bag' is count(k: str) -> int`).
* Not offered: a method requirement with named or default parameters, keyword arguments in a call of a required method (S0019), a required *field*, a required *static* method.
* Native / VM: nothing is added; the constraint exists only in the checker.

### 2. Element type tests: `x is list[int]`

```
define function kind(const x: list[int] | list[str] | int | None) -> str: {
   if x is list[int]: { return "ints " + string(sum(x)) }          ~ x is a list[int] here
   if x is list[str] as const s: { return "strs" }
   return "other"
}
define function widen(const x: list[int | str]) -> str: {
   if x is list[int] as const ints: { return string(sum(ints)) }    ~ every element is an int: ints is a list[int]
   return "mixed or empty"
}
```

`list[T]`, `set[T]`, `dict[K, V]`, `vector[T]`, `tuple[A, B]` and `tuple[T, ...]` are accepted after `is` / `is not`; the element types may be numbers, `str`, `bool`, `bigint`, `None`, fixed-width kinds, `bytes`, classes (the class or a subclass), unions of those and containers of those. Function types, generic class instances (`Box[int]`) and `any` are S0045 (the test could not tell them apart at run time).

* **Meaning.** `x is list[T]` is true when `x` is a list, it is **not empty** and every element is a `T`, exactly (`int` is not `float`, a bigint is not an `int8`, a subclass instance is a `Shape`). It is a test on the *value*, the VM keeps no element types.
* **An empty collection fails every element test** (`[] is list[int]` and `[] is list[str]` are both false; `[] is list` is still true). Chosen because the strict native backend holds a list in a union by the alternative that was chosen when it was bound: an empty list is `list[int]` there and could never be a `list[str]`, so "vacuously true" would give different answers on the two backends and a narrowing that is not sound. "Not empty" is the same everywhere. `x is not list[int]` is the plain negation (also true for an empty list).
* **Cost.** The VM checks the elements at the test: O(n) for a flat container, O(total size) for nested ones, and only for this form (`x is list` is as cheap as before; one `strchr` on the tag of every type test is the whole extra cost of the others). The text of the type is parsed once and cached. The native backend does not look at the elements for a union alternative or a variable whose static type is exact: the held alternative decides, so the test costs one `holds_alternative` and an `empty()` check.
* **Narrowing.** In the true branch the value has the tested type where that is narrower (`list[int | str]` that passes `list[int]` is a `list[int]`), a union keeps the members that can pass (a `list[str]` member can never pass `list[int]` and is dropped), and `as n` binds the narrowed value. The false branch keeps every member (a member that always has the right elements still fails when empty). On a `T` value in a generic the branch is not checked until an instance reaches it; an instance whose type is another kind of value (`T = str`, `x is list[int]`) drops the branch like any decided test.
* **Native.** A union member with the exact tested type (flat lists and tuples, `dict[str, scalar]`), or a variable of such a static type, is taken. A member whose elements are *wider* than the tested type (`list[int | str]` tested for `list[int]`) is refused with a reason (the narrowed value would need a converted copy); the program runs on the old backend or the VM. An `as` binding of a list or dict stays refused (general native limit).

### 3. Results of methods that the VM shares

* **A returned string field is a copy.** `h.name.upper()` changes the field (ruling 2026-12-25, D234: also after `self.name = "ab"`; before, a field that held a string literal ignored in-place methods). `h.label().upper()` where `label()` returns `self.name` edits a copy on the VM and the field is not changed (a string element of a list, `return self.words[i]`, *is* the very string: `h.word(0).upper()` changes the list). Both are done natively now: before, any in-place method on a string a user call returned was refused. Kept refusals: a callee that returns a parameter (a const parameter stays const on the VM), a virtual method, an element or a variable held in a list when the method has no twin.
* **A list field in a shared position is native (N1, D196); a dict field is still refused.** `[h.get(), [7]]`, `{"k": h.get()}`, `(h.get() if c else x)`, `h.get() or x`, with `get()` returning `self.items` (a list): the field is held in a `ys::FCell`, a cell of its own, and the method has a cell twin that hands the very cell out, like the VM. A whole-field store keeps the cell when nobody else holds it and makes a new one otherwise (the old holders keep the old list); an object copy and `$x` make a new cell. The field is a cell only when some method of a non-virtual class returns it as `return self.f` (decided by field name and kind, so unrelated programs compile as before). Still refused natively, and `ymm -t` then stops with an error instead of building the old backend's wrong program: a dict field handed out by a method and put in a collection, a field assigned a list that a local variable or another field holds, union fields, virtual and family methods returning a field.
* The VM is the reference: the returned field string is a copy (since D234 for every string; before, only a literal was, and a field set from a variable was handed out itself) and the returned list is the field itself (the cheat sheet's "a return copies the container" describes a local variable, not a field), the element string is the element itself. That is the rule `docs/closures.md` / 5a already follow for elements.

### 4. Default type arguments on generic methods

```
define class Box[T]: {
   #public:
      define function map[U = str](const f: function[(T) -> U]) -> list[U]: { return [f(self.value)] }
      define function blank[K, V = int](const k: K) -> list[V]: { let r: list[V] = [] return r }
      define function same[U = T](const f: function[(T) -> U]) -> U: { return f(self.value) }
}
b.map(to_str)            ~ U inferred (str)
b.blank("a")             ~ V is bound by nothing: its default, list[int]
b.blank[int, float](1)   ~ both written
b.blank[str]("k")        ~ the rest from the defaults
```

The same rules as for functions and classes (version 5): after a default every later parameter has one (a syntax error otherwise), inference binds first and the default fills what nothing binds, a default may name an earlier parameter or a parameter of the class, the default must satisfy its constraint (S0047), too few or too many type arguments is S0042 and gives the range (`takes 0 to 1`). Overloaded generic methods use the same completion.

### 5. 5a for plain classes

The cell and reference twins of version 5.1 were made for methods of instances of generic classes only. They are now made for every non-virtual method of every class (`return self.rows[i]`, `return self.items`), so the shapes of 5.1 work for a plain class as well: a list element, a dict value, a `?:` branch, an `and` / `or` operand, a receiver, an index base, a store target. A method that is overridden (virtual), a class of a multiple-inheritance family, a call with `@` / `$` / spread / named arguments, a receiver that can be `None`, and a program that imports modules (the callers of a module function are unknown) are refused with a reason, as before. An inherited method (`Child` calling `Rows.row`) is fine: the twin is a member of the base.

## Version 7

### 1. `define type`: a name for a type

```
define type Num = int | float
define type Pt = tuple[int, int]
define type Table[V] = dict[str, list[V]]          ~ with a parameter: Table[int]
define type Later = Early | None                    ~ may use a name declared below
define type Early = list[Pt]

let a: Num = 3                                      ~ variable, parameter, result, field, element, cast, `is` ...
let ws: list[Num] = [1, 2.5]
let t: Table[int] = {"a": [1, 2]}
if a is Num: { ... }       if w is Num as n: { ... }
define function twice[T: Num](const x: T) -> T: { return x + x }
let b := Box[Num](4)                                ~ as a type argument
```

* A line of its own at the top level (one line; a name written below its use is fine). It is **only a name**: `Num` and `int | float` are the same type for overloads, invariance and `is`; a union named inside another union joins it (`Num | str` is `int | float | str`, a repeated member is dropped). The parser replaces the name by its right side while the file is compiled: nothing exists at run time and no backend sees the name (`ymm --emit-cpp` shows it in no place; the checker's messages show the type itself).
* It works in files with and without `#mode=strict` (a declared `let x: Num` is checked at run time in a dynamic file exactly as `let x: int | float` is), in `.ymc` / `.yb` files (they store the type) and natively.
* A name may use other names. A cycle (`A = B`, `B = A`, or `L[T] = list[L[T]]`) is a syntax error that prints the chain (`A -> B -> A`): this version has no recursive types. A name that is a class, a built-in type, `json`, `pair` or defined twice is a syntax error. A type parameter of the enclosing generic shadows a name.
* `type` is not a reserved word: `let type = 1`, a field `type` and `define function type()` all work (the parser looks for `define type Name =` / `define type Name[`).
* **Constraints**: when the right side starts with `has`, contains `not`, or joins with `and`, the name is a constraint. It works only in `[T: Name]` (and in the right side of another `define type`); `let x: Ord` is a syntax error that says why.
* **Import**: `import Num from "m.ymm"`, `import "m.ymm"` then `m.Num` (also `m.Table[int]`), `import *`, `#module` files. In a module a name after `#private:` cannot be imported (syntax error "is private in the module"; a `#private:` name that a generic uses inside the module is fine). An import that names only type names loads nothing at run time. A name from a module can only use names the importer can see (built-in types and the module's other type names; a class of the module must be imported too).
* The type names of a block-level `import` are file-wide (decision, below).

### 2. `not`: every type but this one

```
define function show[T: not int](const x: T) -> str: { ... }
define function g[T: Number and not float](const x: T) -> T: { ... }
define function h[T: not int and not str](const x: T) -> None: { ... }
define function k[T: not (int | float)](const x: T) -> None: { ... }
```

* `not X` goes alone or after `and` behind a type, a type name or a `has` list. `X` is one type or a parenthesised union. It is checked at every instantiation (S0047, "which the constraint excludes", and a help line that names the excluded type).
* **Subclasses**: `not Shape` excludes `Shape` and its subclasses (`Circle`). A `Shape` argument for `not Circle` passes (static type; a value may be a Circle at run time).
* **Unions**: a union type argument that contains an excluded member is refused (`int | str` for `not int`).
* **Fixed-width kinds**: no widening counts: `not int` excludes `int` only; `int32`, `bigint`, `bool`, `float` and an enum are other types. `not float` does not exclude `int`.
* **Opaque inside the body**: a `T` with only `not` constraints is as opaque as an unconstrained one (store, return, pass on, print, `===`). `Number and not float` is the union without `float`, so arithmetic works. A type parameter of another generic is a valid argument only when it is limited by a type that excludes the type, else S0047 "may be int" (give it the same `not`).
* `not` also works in a `define type` line (`define type Plain = not int and not str`).

### 3. The module `Types`

`import Number, Integral from Types` or `import Types` then `Types.Number`. Written in y-- (`src/stdymm/types.ymm`, `define type` lines).

| name | meaning |
|---|---|
| Integral | `int \| bigint \| int8 \| int16 \| int32 \| int64 \| uint8 \| uint16 \| uint32 \| uint64 \| byte` |
| Floating | `float \| float32 \| float64` |
| Number | `Integral \| Floating` |
| Signed | `int \| bigint`, the signed fixed-width ints, the floats |
| Unsigned | `uint8 \| uint16 \| uint32 \| uint64 \| byte` |
| FixedWidth | the fixed-width kinds: `int8 .. uint64`, `byte`, `float32`, `float64` |
| Scalar | `Number \| bool \| str` |
| Hashable | `Scalar \| None` (what a dict key or set member may be; tuples are not listed) |
| Ordered | constraint `has __less__` (only in `[T: Ordered]`) |
| Iterable[T] | `list[T] \| set[T] \| tuple[T, ...] \| vector[T]` |
| Collection[T] | `list[T] \| set[T] \| vector[T]` |

`bool` is **not** a Number: it does not fit an `int` parameter, so a function that takes any Number should not take `True`. `str` is Ordered and Scalar, not a Number. `dict`, `range` and `str` iterate in a `for`, but their element type is not the `T` of the alias, so they are not in Iterable.

### 4. `#constraint`

Still valid. `ymm` (and `ymm fix`, which rewrites the line) reports the hint `old-constraint`: `#constraint Num = has __plus__, __minus__` becomes `define type Num = has __plus__ and __minus__`. It is a warning that `--release` does not turn into an error.

## v7 decisions (for the owner)

1. Names are substituted by the parser (tokens of the right side are parsed again at each use, with the parameters bound), so the checker, VM, compiler and both native backends needed no change. Cost: none at run time.
2. A `define type` is one line (the right side ends at the line end).
3. An imported name is found by reading the module file's text while the importer is parsed (up to 4 files deep); the right side may use only names the importer can see.
4. Type names are file-wide, not scoped to a block (an `import` inside a block still makes them visible everywhere in the file).
5. Constraint names are separate from types: `[T: Ordered]` only. `Number and Ordered` (a type with a `has` constraint) is refused with a message: use `not` after either one, or write the `has` list.
6. `bool` is not a Number; `Hashable` excludes tuples; `Iterable` does not list str, dict and range.
7. A private name is refused by the parser (E0008 syntax error with the module name), not by the checker code S0062.
8. A type parameter that is only limited by another `not` is not accepted for a `not` constraint of another generic (it could be the excluded type).

## Errors

| code | kind | when |
|---|---|---|
| S0042 | generic-arity | wrong number of type arguments (also for a method; with defaults the message gives the range), or a generic class named without them |
| S0043 | generic-operation | an operation on a `T` value that its constraint (or, unconstrained, version 1) does not allow; with `has`, an operator the constraint does not name or a mixed operand |
| S0044 | generic-conflict | the arguments give `T` two types (`same(1, "x")`) |
| S0045 | generic-narrow | a test on a `T` value that is not a type test the checker can read (collections, fixed-width types and downcasts are accepted since version 4); an element type test (`x is list[T]`) with a type the VM cannot check at run time (function types, generic class instances) |
| S0046 | generic-unsupported | an overload of a generic that the VM could not tell apart from it, a generic class defined twice, a nested generic function, several generic functions behind one function value, a generic function as a value without type arguments, an instantiation that never ends (`f[T]` calling `f[list[T]]`), an imported generic that needs a name its importer does not have |
| S0047 | generic-bound | a type argument that does not satisfy the constraint of its type parameter (a type, a class, `has` operators or `has` methods with signatures), an unknown name in `has` |
| S0062 | private-name | (modules) a `#private:` name of a module used by the importing file, also a private generic |
| S0058 | generic-variance | an instance of a generic class where another instance of the same class is wanted (`Box[Circle]` for `Box[Shape]`) |

A type that cannot be inferred is the existing `cannot-infer-type` (S0023) with the hint to write the type argument. `ymm explain S0043` has the long text.

## How it runs

* **VM and dynamic files**: type parameters are erased. The parser reads `[T]`, `Stack[int]`, `first[int](...)` and keeps them for the checker; the compiler drops them, a parameter typed `T` is not checked at run time (a `list[T]` is a `list`), and `Stack[int]` checks only that the value is a `Stack`. A program that passes the checker prints the same with or without the pragma. `.ymc` / `.yb` files need no change.
* **Native backend**: monomorphisation. Every distinct type argument list gets its own ordinary class or function: `Stack[int]` is `Stack_int`, `first[str]` is `first_str` (see `ymm --emit-cpp`; a clash with a C++ or runtime name, or with another name of the program, adds a `_`). The generic itself is not emitted. The checker makes the instances: it parses the generic's tokens again with `T` bound to the written type, and checks the result like any class. A class names an instance by the written text with non-alphanumeric characters turned into `_` (`Stack[list[int]]` is `Stack_list_int`; a clash with another name adds `_2`).
* **Names at run time**: `__class_name__`, error messages, the `<Stack instance>` text and error traces show `Stack`, never `Stack_int` (the VM has one class). `typeof` of an instance is `instance`.
* **Cost**: code size grows with the number of distinct instances, and every method of a class instance is compiled even if the program calls only some. A generic that is checked once for the opaque `T` and once per instance reports each error once (same position and kind).
* The generic body is checked once with `T` opaque (`TK::Var`), so a mistake is found without any call; instances are checked again with real types. Because the checker repeats its pass until no instance is missing (a few passes for nested generics), a program with generics is checked slightly slower.

## Limits (what is still not offered)

* variance (`Box[Circle]` for `Box[Shape]`): refused with S0058 and the ways out (above).
* a method result that is a list or dict *field* of the object (`return self.value`) put where the VM shares it (a list element, a dict value, a `?:` branch, an `and` / `or` operand) keeps the program on the old backend (`--strict-report` says which): the field is a plain C++ member, not a cell (version 6, "Results of methods that the VM shares", says how it could be lifted). Everything else that the VM shares (function results, methods that return an element of a list field, dict values, `?:`, `and` / `or`, a plain function's `return first(xs)`, methods of plain and generic classes, string results) is done natively.
* an element test `x is list[int]` on a native union member whose elements are wider than the tested type, and an `as` binding of a list, dict or fixed-width value, stay native-refused.
* a method constraint with named or default parameters, a required field or a required static method.
* a method that stores into an erased collection (`b.items.append(4)` of a `Box[float]`) keeps the int on the VM: write `4.0`; a `T` field whose first value is `None` locks its type on the VM.
* a module cannot call its own generics by `m.g()` (a module has no name for itself, the bare `g()` is the form).
* a method returning a dict is refused natively (general native limit, not a generic one).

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

## v4 decisions (for the owner)

1. Operator constraints are written `[T: has __plus__ and __less__]` (the language's own operator method names), checked structurally at each instantiation, one instance per type argument. Not offered: constraints with method signatures.
2. A type test of a collection or fixed-width type on a `T` value is accepted; while `T` is opaque its branch is not checked, every instance that reaches it checks it (errors inside such a branch show per instance). The downcast `x is Circle` for `T = Shape` is a run-time class test (S0045 is left for tests the checker cannot read).
3. `x is list[int]` is not offered (the VM keeps no element type).
4. An int that reaches a `T` slot of an instance where `T` is float is converted by the checker (field assignment, element store of a field list, literal collections passed for `list[T]` / `dict[K, T]` / tuples). Int literals become float literals. The method-call stores into an erased collection and the `None`-locked field are not covered.
5. Variance stays refused (S0058 generic-variance, a better message, no new feature): it is the only sound answer on the native backend without copies.
6. Namespace-form imports reach generic functions (`m.f(xs)`); helper functions of the module resolve in the module for an instance. Helper classes and namespaced generic classes are not done.
7. Reflection tables and `__class_name__` agree on both backends: the program's own names (`Box`, `map`), a generic method listed once whether or not an instance exists; `__function_count__` is native now (the other count and name tables are still VM-only and keep the program on the old backend instead of producing invalid C++).
8. 5a (kept generic results the VM shares) is not done: two ways exist and both change an observable: return the element cell from the instance (an extra function per instance), or make the VM copy a generic result at the kept use. Owner: which?

## v5 decisions (for the owner)

1. 5a: the instance returns the element cell (a second C++ function `<name>__cell`), the VM is unchanged. Only generic function instances, not methods of generic classes; any kept position that the four sites do not take is refused natively with a reason (never silently copied).
2. Helper classes: resolved in the module for the instance, same name in the importer allowed for the checker and the VM, refused by the native backend (existing class-name clash rule).
3. A module calls its own generics by the bare name in both import forms; `m.g()` inside `m` is not offered (no self name).
4. Generic methods: already in version 2, nothing built.
5. Default type arguments `[K, V = int]` for classes and functions (not methods); inference binds first, the default fills the rest; a default may name an earlier parameter.
6. Named constraints `#constraint Num = has __plus__, __minus__`, used as `[T: Num]` / `[T: Num and Ord]`; also `= int | float` and `= Shape`; file-local.

## v5.1 decisions (for the owner)

1. Methods: an element cell twin (`__cell`) and, for a field returned by `return self.field`, a reference twin (`__ref`); only for instances of a generic class (non-generic classes keep the old refusal).
2. A field returned by a method cannot be shared into a list element, dict value, `?:` branch or `and` / `or` operand natively (the field is not a cell): refused with a reason. A returned string field is a copy, so it is native (version 6, D234).
3. The bare `Stack` of a namespace import is removed (S0018 with a helpful message); the VM gets the same hint in the help of its NameError. No new code.

## v4.1 decisions (for the owner)

1. `m.Stack[int]` is a type and a constructor through the namespace import; the bare `Stack` of a namespace import is kept (book 4.5.18 and `tests/strict/native/generic_namespace.ymm`-style programs use it). Removing it is a later, breaking, one-line change in `gen::addImported` (register classes under `m.Stack` only).
2. A `T` field is not type-locked on the VM in strict files. A dynamic file keeps the lock (it has no checker to replace it).
3. 5a (kept generic results the VM shares) is open: return the element cell from the instance (one extra C++ function per instance, or one function returning a cell and a dereference at ordinary uses) needs a cell-aware `handle()`, receiver and index-base path in `strict_emit.cpp`; not built.


## v6 decisions (for the owner)

1. Method constraints are `has name(types) -> result`, structural, checked by running the call quietly on the type argument; `-> None` accepts any result. The marker lives in the existing `has` list (the SType of the constrained `T` carries one marker per name, a method marker keeps its signature).
2. `x is list[int]` tests the elements on the VM (O(n), only for this form, cached type text); an empty collection fails every element test, on every backend. Narrowing replaces a wider member by the tested type; the false branch narrows nothing.
3. Native element tests: the held union alternative decides (flat lists, tuples, `dict[str, scalar]`); wider member element types are refused.
4. String results of methods and functions: the VM hands back a copy of a field string, so in-place methods on such a result are native. A list field in a shared position is native since N1 (cell-backed fields, see Limits); a dict field there stays refused.
5. Default type arguments on methods follow the function rules (no new syntax); the obsolete refusal test `bad_generic_v5_method_default` was removed.
6. The twins of 5.1 apply to every non-virtual method (one condition in the twin loop of `strict_emit_program.cpp`); virtual and family cases keep the clear refusal.
