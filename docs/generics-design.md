# Generics for strict mode (design, 2026-12-19)

Status: **implemented as version 1 (version 3, 2026-12-20: narrowing of `T`, overloaded generics; variance analysed and refused, see docs/generics.md "Version 3"); version 2 (constraints, generic methods, constructor inference, generics across import) followed, see docs/generics.md "Version 2" and "v2 decisions"** (branch `strict/generics1`, D153). The user-facing description is `docs/generics.md`; this file stays as the design record. The owner's answers to section 7: 1 syntax as recommended; 2 explicit `Stack[int]()` and `first[int](xs)` accepted, and `let s: Stack[int] = Stack()` is wanted (done for classes); 3 no constraints in version 1; 4 no narrowing of `T`; 5 monomorphisation; 6 invariant; 7 `Stack` (never the mangled name); 8 dynamic files accept and ignore `[T]`; 9 overloads on the container type stay for `lookup(items, key)`-style functions; 10 done in one session. What differs from the plan below: an instance is made by parsing the generic's tokens again (no AST cloner), instances are classes named `Stack_int`, and the checker repeats its pass until no instance is missing; truthiness of a `T` is refused too; methods may not have type parameters of their own (version 2).

## Why

Open rows and dynamic rows that only generics (or a parameter overload) can express:

| row | what it needs |
|---|---|
| `example programs/stack_and_queue` | one `Stack` and one `Queue` class that hold `int` and `str` values: `Stack[T]` with `push(x: T) -> Stack[T]`, `pop() -> T` (the only open row that really needs generics) |
| `book/ch08/namedarg` | `apply(f, x)` called with an `int -> int` and a `str -> str` function: `apply[T](f: function[(T) -> T], x: T) -> T` |
| `example programs/errors_try_catch_finally` | `lookup(items, key)` on a list and on a dict. Not generic after all: two overloads on the container type are accepted today and the row is converted by hand (see docs/strict-gap.md). |
| `book/ch08/lambdarec2` | a function that takes itself: a recursive function type. Generics do not help; it stays dynamic. |

The checker already has the machinery in miniature: built-in signature rows are generic (`.max(iter[T]) -> T`, `.sorted(list[T]) -> list[T]`, `.dict(pair[K, V], *pair[K, V]) -> dict[K, V]`), with pattern variables (`Any` named `T`), `Bindings`, `strictUnify`, `strictSubst` (`src/strict_sigs.cpp`). User generics reuse those three functions; what is new is declaring a variable in the source, carrying it through class members, and the native side.

## 1. Syntax

### 1.1 Functions

Option A (recommended): type parameters in square brackets after the name.

```
define function first[T](const xs: list[T]) -> T: { return xs[0] }
define function apply[T](const f: function[(T) -> T], x: T) -> T: { return f(x) }
define function pairs_of[K, V](const d: dict[K, V]) -> list[tuple[K, V]]: { ... }
```

Option B: a prefix, `define function<T> first(...)`. Rejected: `function<<...>>` is already the capture-list syntax, and `<` after `function` would make the parser ambiguous.

Option C: no declaration, any single capital letter in a type position is a variable (what the built-in rows do). Rejected: a class named `T` exists in real programs (`ch09/ex128`), and the error for a misspelt class name would become a silent new variable.

`[T]` after a function name is free in the grammar today: a function name is followed by `(`. `list[T]` in a type position stays what it is. Dynamic (non-strict) files: the parser accepts the brackets and ignores them, so a generic function runs unchanged on the VM (see 5).

### 1.2 Classes

```
define class Stack[T]: {
   #public:
      define function __construct__() -> object: { let self.items: list[T] = [] }
      define function push(x: T) -> Stack[T]: { self.items.append(x) return self }
      define function pop() -> T: { ... }
   #protected:
   #private:
}
let s: Stack[int] = Stack[int]()
let t := Stack[str]()
```

`Stack[int]()` names the instance type at construction. Inference from arguments is not possible for `Stack()` with no arguments, so the call needs the brackets or a declared target type: `let s: Stack[int] = Stack()` takes the variable `T` from the declaration (the same rule `list()` already follows: "write the type where it is stored", E `cannot-infer-type`).

A class with a parent: `define class IntStack: inherits Stack[int]:` and `define class Box[T]: inherits Base[T]:`.

Methods may add their own variables: `define function map[U](f: function[(T) -> U]) -> Stack[U]`.

### 1.3 Constraints

Recommended first version: none, the variable ranges over every type. What a body may do with a `T` value is exactly what it may do with a value of an unknown type: store it, return it, pass it on, compare with `===`, print it, put it in a collection of `T`. Operators (`+`, `<`), methods (`x.size()`) and indexing are refused ("T has no `+`").

A constraint syntax can come second and reuses the existing shapes: `define function total[T: int | float](xs: list[T]) -> T` (a union bound: the body is checked once for every member, or as the union) and `[T: Shape]` (a class bound: members of Shape are visible). Hooks (`T has __plus__`) are not proposed: they would need a structural check the checker does not have.

## 2. Inference

Call `f(args)` where `f` has variables `T...`:

1. Evaluate every argument with the current expected type (variables not yet bound stay open, like the `expected` argument today).
2. `strictUnify(paramType, argType, bindings)` for each argument in order. First occurrence binds, later ones must be assignable to the bound type; an `int` after a `float` widens the binding to `float` (the existing rule of `strictUnify`), an `int` where `T` is already `str` is an error with the existing "argument n is X but the parameter is Y" text with `T` shown as its binding.
3. After all arguments: a variable that is still open and occurs in the result is taken from the expected type of the call (`let xs: list[int] = make_empty()`), else the error `cannot-infer-type` with the hint `write first[int](...)` (explicit instantiation, below).
4. The result is `strictSubst(ret, bindings)`.

Explicit instantiation: `first[int](xs)`, `Stack[int]()`. Only needed when inference fails.

Interaction with the rest of the type system:

- `None` and unions: `T` binds to a whole union (`list[int | None]` binds `T = int | None`). `x: T | None` is the union of the binding and None; if the binding already contains None, `T | None` is the same type. Narrowing with `is None` / `is T` is not offered inside the generic body in version 1 (a `T` value cannot be narrowed: `is int` on a `T` would need run-time dispatch). Narrowing at the call site works, because the result type is concrete.
- `json`: `json` is a type like `int`: `T = json` is fine. Nothing in the body may rely on it being a dict or a list.
- Numbers: `int` widens to `float` and `bigint` only inside one argument position (as today); two arguments `first_of[T](a: T, b: T)` called with `(1, 2.5)` bind `T = float` (the existing `strictUnify` rule), which is a copy of the VM's own widening for typed lists. Say so in the error text so the surprise has a name.
- Overloads: a generic and a plain function of one name are different overloads; the existing "most exact wins" scoring (`userCallArgs`) prefers the non-generic one on a tie.
- Function values: `let f = first[int]` is a `function[(list[int]) -> int]` (the instantiation, not a generic value). A generic function name used as a value without brackets is refused ("has type parameters: write `first[int]`"), the same answer ruling 1 gives for overloads.
- Closures and lambdas: lambdas are not generic. A lambda inside a generic function can use `T` in its types.

## 3. Checker implementation plan

Where it goes, in order (each step ends with a test pair `ok_generic_*` / `bad_generic_*`):

1. Parser: `FuncStmt::typeParams` and `ClassStmt::typeParams` (a `vector<string>`), parsed after the name; `TypeSpec` gets a `typeArgs` list for `Stack[int]` and for a bare variable (`T` resolves to an `INSTANCE` named `T` today: the parser already keeps unknown capitalised names as class names).
2. Type representation: a new `TK::Var` (name) for a variable inside a declaration. It is replaced by a binding before any value is typed, so only declarations and signatures contain it. For classes, `TK::Class` gets `args` (today empty): `Stack[int]` is `Class "Stack"` with `args {int}`; `intern` already hashes `args`.
3. `makeInfo` (`src/strict_types.cpp`) stores `FuncInfo::tparams`. A call goes through `userCallArgs`: for a generic candidate, run `strictUnify` per argument instead of `strictAssignable` (the generic row path of `sigCall` is the model), then substitute into the result. About 150 lines, all in `strict_calls.cpp`.
4. Checking a generic body once, with `T` as an opaque type (`TK::Var`): assignable only to itself and to `any`-like sinks (`println`, `string`, `===`), never to `int`. This is what refuses `x + 1` on a `T`. About 100 lines of special cases in `binaryTypes`, `get`, `index`, `methodCall` (one message: "a value of type T has no `...`": the type variable is not known there).
5. Classes: `findField` / `findMethods` substitute the receiver's `args` for the class's variables in every member type before returning it (one `substClassArgs(type, receiverType)` helper, used in `get`, `methodCall`, constructor calls, `__traverse__` element type, `__at__`). Subclass `inherits Stack[int]` substitutes through the parent chain.
6. Assignability: `Stack[int]` to `Stack[int]` only (invariant, like list). No variance annotations.
7. Messages: types print as written (`Stack[int]`); a failed unify names the variable (`T was bound to int by argument 1`).
8. `--dump-types`, the soundness script (`typeof` of a `Stack[int]` is `instance`) and the LSP hover need the new printing only.

Estimated size: parser 80 lines, types 60, calls 150, body check 100, classes 120, tests 25 programs. About two sessions.

## 4. Native emission

Two ways; the first is recommended.

**C++ templates.** `define function first[T](xs: list[T]) -> T` becomes `template <class T> T first(const std::vector<T> &xs)`; `define class Stack[T]` becomes `template <class T> struct C_Stack`. The emitter already produces typed C++ per type (`cppT`), so for an instantiation it only has to supply the C++ type of `T` where the template is used. Calls `first(xs)` deduce `T`; a class is named `C_Stack<long long>`.
Problems: the emitter keeps per-class static tables (`ys_cid_*`, class ids for `is` tests and reflection, `ys_cname()`), per-function analyses (pure functions, borrow analysis, reference parameters) that look at the declared types of the body, and kinds (`K::I`, `K::S`...) decided from the checker's type for each expression. Inside a template body those kinds are unknown (depends on `T`).

**Monomorphisation (recommended).** The emitter instantiates the generic once per distinct binding (`first<int>`, `first<str>`, `Stack<int>`) and emits each instance as an ordinary non-generic function or class with a mangled name (`first__int`, `C_Stack__int`), with the body re-typed under the binding. All existing per-class and per-function machinery then works unchanged because each instance is a plain function / class. Cost: the checker must keep a typed copy of the body per instantiation (it checks the body once with `T` opaque for errors, and once per binding to annotate `sty` for the emitter: re-run `checkFunc` with the bindings substituted, on a cloned AST). Code size grows with the number of instantiations; real programs have a handful.

Run-time identity: `typeof(s)` is `instance`; `__class_name__` of `Stack[int]` is `Stack` (the VM has one class). The mangled name must therefore never reach output: `ys_cname()` returns the generic's name.

Native test for each step is the existing `tests/strict/native` mechanism (native output equal to the VM).

## 5. VM impact

None. Type parameters are erased: the parser reads `[T]` and the checker uses it; the compiler drops it. A dynamic file or the VM run of a strict file sees ordinary functions and classes. The VM's own type checks of annotations (`list[int]` parameters) see `list[T]` only if the annotation survives into the bytecode: the generic parameter must compile to the unchecked form (`list` with no element check, or `NoType`) because `T` has no run-time test. Cost: a generic function checks its parameters less strictly on the VM than the strict checker does; a program that passed the checker cannot observe it. The `.ymc` / `.yb` formats need no change if `T` is written as NoType into the compiled parameter specs.

## 6. Migration of the open rows

- `stack_and_queue`: `Stack[T]`, `Queue[T]`; `balanced` uses `Stack[str]`, `bfs` uses `Queue[str | int]` (graph keys). Needs 1.2, 3.5, 4 (monomorphisation of a class with `__traverse__` and `__display__`).
- `namedarg`: `apply[T]`; needs 1.1 and 2.
- `errors_try_catch_finally`: already converted by overloads.
- `lambdarec2`: unchanged.
- Outside the open rows: `first`, `last`, `swap`-style helpers in the examples that are typed `list[int]` and a copy `list[str]` today would merge.

## 7. Questions for the owner

1. Syntax: `define function first[T](...)` and `define class Stack[T]` (recommended), or something else?
2. Explicit instantiation `Stack[int]()` and `first[int](xs)`: accepted syntax, and is `let s: Stack[int] = Stack()` (inference from the declaration) wanted?
3. Version 1 without constraints (a `T` value can only be stored, returned, passed on, printed and compared with `===`)? Or must `[T: int | float]` and `[T: Shape]` be in the first version?
4. Inside a generic body: may a `T` value be narrowed (`if x is int as n:`)? Recommended no (it would let a generic function behave differently per type, which is overloading).
5. Native: monomorphisation (recommended) or C++ templates? Monomorphisation needs the checker to type the body once per binding.
6. Variance: `Stack[int]` is not a `Stack[int | str]` (invariant, as `list` is). Keep?
7. Should a generic class's `__class_name__` / `typeof` / error messages show `Stack` (the VM's view) or `Stack[int]`? Recommended `Stack`: the VM cannot know the binding.
8. Dynamic files: accept and ignore `[T]`, or refuse it in a non-strict file? Recommended accept (erased), so a strict program with generics can still run when the pragma is removed (the "same output without the pragma" test).
9. Are parameter overloads on the container type (already supported) enough for `lookup(items, key)`-style functions, so generics stay for containers and callbacks only?
10. Priority against the rest of the long tail: about two sessions for checker plus native, one more for LSP and docs.
