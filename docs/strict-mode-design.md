# Strict mode (`#mode=strict`): design

Status: design only. No source was changed. Syntax marked **(proposed)** does not exist yet. Everything marked
"runs today" was run with `ymm` built from this commit (the transcripts are real; warnings are cut).
Base commit: `f71b45a`. Branch: `strict/design`.

Contents: 1 Goal | 2 Rules | 3 What stays allowed, `any` | 4 Inference | 5 Where it is checked | 6 Generated C++ |
7 Speed | 8 Stages | 9 Open decisions | 10 Risks | Appendix A prior art | Appendix B facts about y-- found while researching

---

## 1. Goal and non-goals

### 1.1 Goal

A file that starts with `#mode=strict` is a **closed-world, statically typed** y-- program. The compiler knows the
type of every name, every field, every call target and every operator. So `ymm -t` / `ymm --emit-cpp` can write C++
that has:

- no boxed `Value`, no `Env`, no lookup of a name by string at run time;
- no hash lookup of a field or a method;
- no run-time type check where the compiler already proved the type;
- no reference count on values that cannot be shared (numbers, bools, fixed tuples of them, strings held by one owner);
- direct calls (a C++ call, or a virtual call only where a method is really overridden).

The same file still runs on the VM, with the same output. The VM is the reference. Strict mode must not make a
program mean something different. It may only (a) reject programs, and (b) turn some run-time errors into compile-time
errors. The few places where strict mode changes run-time behaviour are listed in 5.4. Each is an owner decision in
section 9.

### 1.2 Why the present transpiler cannot just "go faster"

Today the generated C++ is built on the VM's data model (`docs/transpiler-status.md`). A real typed program shows it.
This is the C++ that `ymm --emit-cpp` writes today for a function whose every variable is typed (runs today):

```ymm
define function sum_list(xs: list[int]) -> int: {
   let total: int = 0
   for i in range(0, length(xs)) do: {
      total += xs[i]
   }
   return total
}
```

```cpp
// generated today (cut)
inline auto yf_sum_list(Value a_xs) -> long long {
    __YFrame __y_frame;
    __y_check_param(a_xs, static_cast<ValueType>(6), "xs");
    { static auto _sp = parseTypeSpecText("list()[int()]"); Value _c = a_xs; enforceType(_c, _sp, "'xs'", 0, 0); }
    auto current_env = std::make_shared<Env>();
    current_env->set("xs", a_xs, true, false);
    { Value _tv = __y_val(Value::Int(0LL)); enforceType(_tv, ..."int()"..., "'total'", 2, 4);
      current_env->set("total", _tv, false, false); }
    ...
    __y_assign(current_env, "total", __y_iadd(__y_get(current_env, "total"),
        __y_val(__y_get_index(__y_val(__y_get_site(__y_site<__COUNTER__>(), current_env, "xs")), y_i_0, 4, 18))));
    ...
    return __y_arg_int(__y_get_site(__y_site<__COUNTER__>(), current_env, "total"), "^sum_list");
}
```

Even with every type declared, `total` lives in an `Env` and is read and written by name. The reason is not laziness.
It is the language: a declared type is a *run-time lock* on a *dynamic* variable, a name can be rebound or deleted
(`delete total`), a function can be reassigned, a field can be added to an object, and a typed collection forgets its
type when copied. The analysis in `src/transpiler/analysis.cpp` must prove none of that happens, and 73% of locals in
the example programs (`docs/transpiler-review.md` section 3) fail the proof. Strict mode makes the proof a
**language rule**: the programs where it could fail are rejected.

### 1.3 What "native" means: the C++ type of each y-- type

| y-- type | C++ type (strict) | Shared with other holders? | Reference count? |
|---|---|---|---|
| `int` | `int64_t` | no (value) | no |
| `bigint` | `y::BigInt` (value class, heap digits inside) | no (immutable) | no (own digits) |
| `float` | `double` | no | no |
| `bool` | `bool` | no | no |
| `str` | `std::string` (value) | only as an element, see 1.4 | no, except in a cell |
| `None` | only inside `T \| None` | | |
| `T \| None`, `T` a number or `str` | `std::optional<T>` | no | no |
| `T \| None`, `T` a class | `y::Ref<T>` (null pointer is `None`) | yes (objects are shared) | yes |
| `tuple[A, B]` | `std::tuple<A, B>` (fixed size, in the type) | as its elements | as its elements |
| `list[T]`, `T` a number or bool | `std::vector<T>` | no (assignment is a shallow copy) | no |
| `list[T]`, `T` a handle type (1.4) | `std::vector<y::Cell<T>>` | elements shared | per cell |
| `dict[K, V]`, `set[T]` | `y::Dict<K, V>`, `y::Set<T>` (hash table; same cell rule for values) | | |
| `range` | `struct { int64_t start, stop, step; }` | no | no |
| class `C` | `struct C : y::Object` (typed fields, virtual only where overridden); held as `y::Ref<C>` | yes | intrusive count |
| enum `E` | `int64_t` (an enum member is a plain int in y--) | no | no |
| `function[(A, B) -> R]` (proposed) | `R (*)(A, B)` (no closures, so a plain function pointer) | no | no |
| `any` (proposed) | `Value` from `libylang_core` | per the VM | per the VM |

The only things that keep a reference count are **class instances** and **cells**. Everything else is a C++ value.

### 1.4 The sharing rule fixes which types are "handle types"

Owner's rule: `let l = [t]` then `l[0].upper()` changes `t`, even for a string; `[$t]` copies. Plain `let b = a` of a
list is a shallow copy (the container is new, the elements are shared). I checked what is observable (runs today):

```ymm
define function main(): {
   let t = 1
   let l = [t]
   l[0] += 1            ~ rebinds the slot: t is unchanged
   let s = "ab"
   let m = [s]
   m[0] += "c"          ~ builds a new string and stores it in the slot: s is unchanged
   let u = "abc"
   let n = [u]
   n[0].upper()         ~ in-place method on the shared string: u changes
   println(t, l, s, m, u, n)
}
```

```text
1 [2] ab ["abc"] ABC ["ABC"]
```

So sharing is observable **only** when something mutates a heap value in place: an in-place method of a string, list,
dict or set, or a field write on an object. Numbers, bools and enum members cannot be mutated in place, so for them
"shared" and "copied" look the same. **Handle types** are `str`, `list`, `dict`, `set`, and class instances (a
`tuple` is immutable but its elements may be handles). The rule for native code:

- an element of a collection whose type is a handle type is stored as a `y::Cell<T>` (an intrusive shared pointer to
  the value). `[t]` stores the cell of `t`; `[$t]` stores a new cell holding a copy;
- a variable that is put into a collection (`[t]`, `l.append(t)`, `d[k] = t`, `l.insert(i, t)`, ...) is declared as
  a `y::Cell<T>` too, found by a syntactic scan of the function (a *sharing site* is an lvalue name in one of those
  positions). Other variables stay plain C++ values;
- class instances are always shared, so they need no extra cell: `y::Ref<C>` is the handle.

This keeps the owner's rule exactly. It has a cost for `list[str]`, `list[list[int]]`, `dict[str, str]`: one more
pointer per element. I measured the cost (section 7.2). Open decision D2 offers two ways to remove it.

### 1.5 Speed target

Against hand-written C++ at the same optimisation level (`-O2`):

| kind of code | target |
|---|---|
| integer/float loops, `list[int]` / `list[float]`, direct calls | 1.0 to 1.3 times the time of hand-written C++ |
| recursion on numbers (`fib`) | 1.2 to 2 times |
| objects in lists (struct, fields, method calls) | 1.5 to 3 times |
| `dict[str, int]`, string building, string library calls | 1.0 to 1.5 times of a hand-written C++ that uses `std::unordered_map` and `std::string`. A hand-written C++ with a better hash table or small-string tricks can win by 2 to 3 |
| exceptions, I/O | no better than today; `throw` is still a C++ throw |

Today it is 20 to 100 times slower than hand-written C++ on untyped programs (`docs/transpiler-review.md`). The
numbers in section 7 are estimates from the measurements cited there, not promises.

### 1.6 Non-goals

- No change to non-strict files. A file without the pragma behaves exactly as today.
- No JIT, no gradual speed-up of dynamic code. Dynamic code stays on the VM or on the boxed transpiler.
- No new memory model (no borrow checker, no ownership types). `@` and `$` keep their meaning.
- No new numeric types in the first release (no `i32`, `u8`). Only `int` (64 bit) and `bigint`.
- No guarantee that the output order of a `dict` or `set` equals the VM's. The book says the order is unspecified
  (BOOK 6.5). The checker for strict files compares them as sets (see 8, S3).
- `cppCompile` is not part of strict v1 (R29).

---

## 2. The rules, one by one

Format of each rule: **Rule** (required / forbidden), accepted example, rejected example with the proposed message,
**Removes** (the run-time mechanism that disappears), **Costs** (what the programmer loses). Error messages are
proposed. A strict error has the form `error[S00nn StrictError]: ...`. It is a compile-time error: no code runs.

Naming: R1..R32. A table at the end of the section lists them in one line each.

### R1. Every variable has one static type, fixed at its declaration

**Rule.** Every `let` (also `let const`, multi-let, typed or not) declares a variable with a type the compiler knows:
written (`let x: int = 1`) or inferred from the initialiser (section 4). The type never changes. This is the
existing `:=` lock, made a compile-time fact for every variable.
`let x` with no value and no type is rejected (it would hold `NoType`).

```ymm
~ proposed
#mode=strict
define function main(): {
   let n: int = 5          ~ written
   let m = 6               ~ inferred int (recommended, section 4)
   let none_yet: int | None = None
}
```

```ymm
~ proposed, rejected
let x                      ~ error[S0001 StrictError]: 'x' has no type and no value to infer one from
                           ~  = help: write `let x: int = 0`, or `let x: int | None = None`
let y = 1
y = "one"                  ~ error[S0002 StrictError]: cannot assign str to 'y' (declared int)
```

**Removes.** The `Env` entry, the per-store type check (`enforceType`), the dynamic-lock bookkeeping. The variable becomes a C++ local of the right type.
**Costs.** A variable cannot be reused for a different type (`x = 1` then `x = "a"`). `NoType` as a value is gone.

### R2. Loop variables, comprehension variables, catch variables, destructuring take the type of their source

**Rule.** These variables cannot be annotated today (`for let i: int = 0 if ...` is a syntax error: I tried it). In
strict mode they are inferred, always, and fixed:

| form | type of the variable |
|---|---|
| `for let i = 0 if i < n then i++ do:` | type of the initialiser (`int`) |
| `for x in xs` | element type of `xs`; `for k, v in d`: key and value types |
| `for i, x in enumerate(xs)` | `int`, element type |
| `for a, b in range(10), xs` (two collections) | each one's element type |
| `[f(x) for x in xs]` | `x`: element type; result `list[return type of f]` |
| `catch ValueError as e` | `ValueError` (a list of classes: their nearest common base class) |
| `let lo, hi = pair` | the tuple element types; a `tuple` of known size must match the number of names at compile time |
| `let a, b = some_list` | element type for both; the length is checked at run time (`ValueError`, as today) |
| `let xs := [1, 2]` | `list[int]`, checked like a declared one: storing a value that outgrew 64 bits raises (30 Dec 2026; also dicts and sets of scalars, and names unpacked from a list of lists) |

```ymm
~ proposed, rejected
define function f(t: tuple[int, int, int]): {
   let a, b = t       ~ error[S0003 StrictError]: cannot unpack tuple[int, int, int] into 2 names
}
```

**Removes.** A boxed loop variable (`__YRangeLoop` makes it a boxed local today), the unpack type checks.
**Costs.** None for correct programs. A loop over a list of mixed values needs a union (R14).

### R3. Every function parameter and return value has a type

**Rule.** `define function f(a: int, b: float = 1.5) -> float:`. A parameter with no type is an error, also in a
lambda. A function with no `->` returns nothing (type `None`, no `return value` allowed). A function that returns a
value must say `-> T`. `-> T(default)` (today's "default return value") is allowed: it is a constant of type `T`.
`main` may be `main()` or `main(args: list[str])`.

```ymm
~ proposed, rejected
define function add(a, b): {              ~ error[S0004 StrictError]: parameter 'a' of 'add' needs a type
   return a + b                           ~ error[S0005 StrictError]: 'add' returns a value but has no return type
}
```

**Removes.** The `Value` parameter, the call-time type check and conversion (`__y_check_param`, `enforceType`), the
return conversion (`__y_arg_int`, `__y_finish_return`), the lock of the parameter inside the body. Calls are plain
C++ calls with plain C++ types.
**Costs.** Every function needs its types written. Generic code (`swap(a, b)` for any type) cannot be written in strict
mode (no generics in v1; see 3.3).

### R4. Defaults, named arguments, variable arguments, `omit`

**Rule.**
- A default value must have the parameter's type (checked once, at the definition). It is evaluated at each call
  that omits it, as today (a default may call a function).
- Named arguments (`f(b=2, a=1)`) are matched to parameters at compile time. An unknown or repeated name is a compile
  error. Evaluation order stays "source order" (as `docs/transpiler-status.md` says).
- `*rest: int` has a type and becomes `std::vector<int64_t>`; `**opts: float` becomes `y::Dict<std::string, double>`.
  The spread `f(*xs)` needs `xs` to be a `list[T]` with `T` matching `*rest`'s type (the count is a run-time fact).
- `omit` stays allowed as a statement part of `for omit if ... do:` (control flow only). As an argument it means "use
  the default" and is resolved at compile time.

```ymm
~ proposed, rejected
define function f(a: int = "x"): { }      ~ error[S0006 StrictError]: default of 'a' is str, expected int
f(1, c=2)                                 ~ error[S0007 StrictError]: 'f' has no parameter named 'c'
```

**Removes.** The run-time binder (the VM binds arguments at call time for defaults, keywords, `omit`, `$`, typed
parameters: `docs/transpiler-status.md` "Calls through function values"). In native code the binder runs in the compiler.
**Costs.** `f(**d)` with a dict built at run time cannot select parameters by name (the names are not known). It
is allowed only for a function that declares `**opts`.

### R5. References `@`, copies `$`, `const` parameters

**Rule.** The call-site mark and the parameter mark must agree at compile time (today a mismatch is a run-time
`OwnershipError`). A mismatch is `error[S0008]`.
- `@x` parameter: C++ `T&`. The argument must be a variable (an lvalue) of exactly type `T`.
- `$x` parameter: a by-value C++ parameter (a deep copy).
- plain parameter: shallow copy semantics. C++ passes `const T&` when the callee never mutates the parameter (the
  mutation check is syntactic and now sound: with static types no operator can run user code behind our back, which
  was bug B1 in `docs/transpiler-review-2.md` for the untyped version), otherwise by value.
- `const` parameter: `const T&`; "nothing reachable through it can change" is a **compile-time** check (see R21).

```ymm
~ proposed, rejected
define function bump(@n: int): { n += 1 }
bump(5)                  ~ error[S0008 StrictError]: 'bump' takes a reference; pass a variable: bump(@x)
```

**Removes.** The `StackRefObject` / reference-binding machinery, the run-time ownership check, the defensive copy of
a list argument that is only read.
**Costs.** A reference to something that outlives its target ("dangling reference", BOOK 5.7) is a run-time
`OwnershipError` today. Native code must keep the same rule or reject the program. v1 rule: `@` references are
allowed only as parameters, `for @x in`, and locals that cannot outlive the target (a local `let r = @x` where `x` is
in the same or an outer scope of the same function). A returned reference (`-> @T`, BOOK 5.9) is rejected in v1.

### R6. Function values and lambdas have signature types

**Rule.** A variable that holds a function has a **function type** (proposed syntax):
`function[(int, int) -> int]`. A lambda has fully typed parameters and return type and is checked against the
expected function type. y-- has no closures (BOOK 8.12), so a lambda is a plain C++ function pointer: no allocation,
no capture, no `std::function`. A named function is a constant binding: `greet = shout` (reassigning a function
name, allowed today) is rejected. The untyped `function` / `lambda` spec is rejected.

```ymm
~ proposed
define function apply(f: function[(int) -> int], x: int) -> int: { return f(x) }
define function main(): {
   let sq = define lambda function(a: int) -> int: { return a * a }
   println(apply(sq, 7))                   ~ 49
}
```

```ymm
~ proposed, rejected
define function apply(f: function, x: int) -> int: { return f(x) }
   ~ error[S0009 StrictError]: 'function' has no signature; write function[(int) -> int]
```

**Removes.** `FunctionObject`, `__y_call(__y_get(env, name), {args})`, the run-time argument binder and the VM nested run
for callbacks (`list.map(f)`, `sorted_by(f)` call a C++ pointer instead of re-entering the VM).
**Costs.** A new type syntax. A function value cannot be rebound by name.

### R7. Overloads are chosen at compile time, and must be unambiguous there

**Rule.** The VM picks an overload at run time from the actual argument types. In strict mode the compiler picks it
from the static types. The set must satisfy:
- no untyped fallback (`describe(_x)` with no type is already rejected by R3);
- two overloads whose parameters are class types **related by inheritance** at the same position are rejected in v1
  (`describe(s: Shape)` and `describe(c: Circle)`): the VM would choose `Circle` for a `Shape` variable that holds a
  `Circle` and a static choice would not. Stage S7 can add run-time dispatch (a `dynamic_cast` chain) and lift this.
- a call that matches no overload, or matches two equally well, is a compile error.

```ymm
~ proposed, rejected
define function describe(s: Shape) -> str: { return "shape" }
define function describe(c: Circle) -> str: { return "circle" }
   ~ error[S0010 StrictError]: overloads 'describe' on related classes Shape and Circle need a run-time choice
   ~  = help: give them different names, or use one function and a method
```

**Removes.** The `OVERLOAD` object and the run-time resolver.
**Costs.** The related-class case, until S7.

### R8. Collections: the element type is part of the variable's type

**Rule.**
- `list[T]`, `set[T]`, `dict[K, V]`, `tuple[A, B, ...]` with all parameters given. A bare `list` is rejected.
- A literal takes its type from context or its elements: `[1, 2]` is `list[int]`; `[1, 2.5]` is `list[float]` (an `int` widens
  to `float`, as the book says, 4.5.2); `[1, "a"]` is rejected unless the context says `list[int | str]` (R14).
- `[]`, `{}`, `set()` need context: a declared type, a parameter type, a return type. `let xs = []` is rejected.
- Dict keys must be hashable **value** types: `int`, `str`, `bool`, `float`, a `tuple` of those, an enum. A class
  as a key is rejected in v1 (its hash and equality would run user code: `__equals__`).
- The element type is a **static** property of the variable. A copy keeps it (`let b = a` gives `list[int]`). Today a
  copy of a typed list is an untyped list (BOOK 4.5.5: `alias.append("z")` works). In strict mode that program does not
  compile, because `alias` is a `list[int]`. This is a deliberate change (5.4).

```ymm
~ runs today (non-strict): the copy loses the element rule
let xs: list[int] = [1, 2]
let ys = xs
ys.append("z")
println(xs, ys)              ~ [1, 2] [1, 2, "z"]
```

```ymm
~ proposed, rejected
let ys = xs
ys.append("z")               ~ error[S0011 StrictError]: cannot append str to list[int]
let e = []                   ~ error[S0012 StrictError]: cannot infer the element type of []; write `let e: list[int] = []`
```

**Removes.** The element check on every write (`enforceType` per `append`, per `l[i] = v`; BOOK 4.5.4 says "it costs
some time"), the boxed element (`Value`) in the vector, the per-element hash of a `Value`.
**Costs.** No mixed lists without naming the union. A typed list's checks at run time are gone because they are
done once, at compile time.

### R9. Sharing of elements (`[t]` shares, `[$t]` copies): what strict keeps

**Rule.** Strict mode keeps the owner's rule (see 1.4 and D2). The C++ representation is a `y::Cell<T>` for elements
of handle types and for variables found at a sharing site. `[$t]`, `$` arguments and temporaries (a literal, a
function result) create a fresh cell, so nobody else can see the sharing.

```ymm
~ proposed, runs the same today without the pragma
define function main(): {
   let t: str = "abc"
   let l: list[str] = [t]
   l[0].upper()
   println(t)          ~ ABC   (t is a Cell<std::string> in the C++, because [t] is a sharing site)
   let u: str = "abc"
   let m: list[str] = [$u]
   m[0].upper()
   println(u)          ~ abc
}
```

**Removes.** The generic `Value` box and its reference count for every other value.
**Costs.** `list[str]` reads cost an extra pointer chase (measured 2 times for a pure read loop, section 7.2). A variable
at a sharing site is a heap cell. The checker needs the sharing-site scan (S5).

### R10. Strings

**Rule.** `str` is a value type with in-place methods, exactly as today: `s.upper()` changes `s`, `s.upper(false)`
returns a changed copy (owner's rule; most methods take that optional bool). The flag may be a run-time `bool`:
both branches return `str`, so the type is stable. Editing methods return the receiver. A string is bytes (UTF-8):
`length("héllo")` is 6.
- `str + x` with `x` of any displayable static type stays allowed (`"#" + n` is in the book) and has type `str`.
- Indexing and slicing give `str`.
- `str` is not a number: `"1" + 1` as a number is not a thing; `"a" * 3` is allowed (returns `str`).

```ymm
~ runs today
let s = "hi"
println(s.upper(false), s)       ~ HI hi
```

**Removes.** Boxed strings, the method lookup by name (`__y_method_call` -> `Resolve_methods` -> `extDispatch`, 14% of
`b_strings` in the review), the per-call `ValueExpr` allocation for the flag.
**Costs.** Nothing visible. A string-method-heavy program is still limited by the library (section 7.4).

### R11. Integers: 64 bits, overflow is an error, `bigint` is a separate type

**Rule.** `int` is `int64_t`. The result of `+ - * unary- ** << abs` that does not fit is an `OverflowError`
(proposed default, D1). Today a *locked* int raises `TypeError` ("an int() stays an int(); no growing into a BigInt")
and an *unlocked* int becomes a BigInt (runs today: `9223372036854775807 + 1` gives `9223372036854775808`). In strict
mode there are no unlocked ints, so only the first behaviour is left, with the more exact error class.
`bigint` is its own declared type. `int` widens to `bigint` implicitly; `bigint` to `int` needs `int(x)`, which raises
`OverflowError` when it does not fit.
- `/` on two ints gives `float` (as today: `7 / 2` is `3.5`). `//` and `%` use floor semantics (as today: `-7 // 2` is
  `-4`, `-7 % 2` is `1`, `7 % -2` is `-1`; runs today). The native code uses a floor helper (two instructions more
  than C `/`).
- `int ** int` is `int`, and a negative exponent is a compile error if the exponent is a literal and a `ValueError` otherwise.
  Today `2 ** -1` is `0.5` and `2 ** 3` is `8`: the result *type depends on the value of the exponent*. That is a type
  instability and it has to go. `float ** int` and `x ** 0.5` give `float`.
- `1 << 63` becomes a BigInt today (runs today). In strict mode a shift that loses bits is an `OverflowError`.

```ymm
~ proposed, rejected
let a: int = 2 ** x_neg_or_not      ~ allowed: ValueError at run time if x_neg_or_not < 0
let b: int = 2 ** -1                ~ error[S0013 StrictError]: int ** negative exponent is not an int; use 2.0 ** -1
let c: int = 2 ** 80                ~ error[S0014 StrictError]: constant 2 ** 80 does not fit int; declare it bigint
```

**Removes.** The BigInt-promotion branch after every int operation, the demotion of untyped int locals to boxed
`Value` ("an untyped int stays boxed whenever any store could overflow": the first cause in the review), the
`4e18` literal heuristics that produced bugs B2 and B3.
**Costs.** Code that relied on silent growth must declare `bigint`. Checked arithmetic is slightly slower than raw
(measured +18% on a vectorisable sum loop, ~0% elsewhere, 7.2).

### R12. Numbers mix only in one direction

**Rule.** `int` to `float` is implicit in arithmetic, in assignment to a `float` variable, in arguments and returns for
`float` parameters (as today, BOOK 4.5.2). `float` to `int` is never implicit (`let n: int = 2.5` is a `TypeError` today
and a compile error in strict mode). `bool` is not a number: `true + 1` is rejected (proposed; I did not verify what
the VM does today). `int` and `bigint` mix; the result is `bigint`. `float` and `bigint` mix; the result is `float`.
Comparisons between int and float compare as numbers.

**Removes.** The dynamic type dispatch of every arithmetic operator (`__y_iadd` overload set on `Value`).
**Costs.** None for sensible programs.

### R13. Equality: `==` on non-bool operands is rejected; `===` needs comparable static types

**Rule.** In y-- `==` means "both truthy or both falsy": `2 == 5` is true (BOOK 3.7; the linter already warns
W0018 `truthiness-comparison`; I confirmed `1 == 1.0` warns). It is almost always a bug and, in native code, it
needs a truthiness function for every type. Strict mode:
- `==` and `!=` are accepted only when **both operands are `bool`**. Otherwise the error says to use `===` or `if x:`.
- `===` / `!==` (same type and same value) need two operands of the same type (or int/float, or related classes).
  Comparing statically different types is a compile error, because the answer is always false (`1 === 1.0` is false
  today: same value, different type).
- `<  >  <=  >=`: numbers with numbers, `str` with `str`, `tuple` with `tuple` (first element only: owner's rule, so the
  second elements are not compared), `list` with `list` (lexicographic). Anything else is a compile error (a
  run-time `TypeError` today). Objects use their `__less__` etc., resolved statically (R19).
- Truthiness of a condition (`if x:`, `while x:`, `x and y`) stays allowed for every type: it is static
  (`x != 0`, `!s.empty()`, `p != nullptr`, `__to_bool__` for a class). It is cheap, see section 3.

```ymm
~ proposed, rejected
if a == b: { }          ~ error[S0015 StrictError]: '==' on int compares truthiness, not values; use ===
if 1 === 1.0: { }       ~ error[S0016 StrictError]: '===' between int and float is always false
```

**Removes.** The generic `looseEquals`/`strictEquals` on boxed values; the dead `==` trap.
**Costs.** The programmer who really wants "both truthy" writes `bool(a) == bool(b)`.

### R14. `None` and optional types; unions

**Rule.**
- `None` is a value only of the type `T | None`. A plain `T` is never `None`. `x is None` / `x is not None` narrow the
  type of a *local* variable in the branch (the variable must not be assigned in the branch).
- Using a `T | None` where a `T` is needed without narrowing is a compile error. The run-time `NoneError`-style
  failures of dynamic code become compile errors.
- Unions `A | B` (A, B different, not `any`) are allowed as **tagged unions** (`std::variant<A, B>`) with a limit of
  four alternatives in v1. Narrowing uses `is` (proposed: `x is int`, `x is str`, `x is Circle`; today `is C` works for classes only, and for
  primitives `is` means identity). A `switch` over a union with `case int as n` is a possible later syntax. A heterogeneous list is
  `list[int | str]`; today's `list[int, str]` spelling is accepted as the same thing.
- A union is not the same as `any` (3.3): the compiler knows the finite set of types, so a tag test is one compare.

```ymm
~ proposed
define function find(xs: list[int], v: int) -> int | None: {
   for i in range(0, length(xs)) do: { if xs[i] === v: { return i } }
   return None
}
define function main(): {
   let r = find([4, 5, 6], 5)
   if r is not None: { println(r + 1) }      ~ r is int here: 2
   println(r + 1)                            ~ error[S0017 StrictError]: r may be None (int | None); test `r is not None` first
}
```

**Removes.** The `NoType`/`None` tag test on every use, the dynamic "is this a number?" dispatch. `T | None` for classes is a nullable pointer: zero cost.
**Costs.** A union is a tag plus the largest alternative; reading it costs one compare. Programs with many ad-hoc
type tests become longer.

### R15. Classes: fixed typed fields, no run-time reshaping

**Rule.**
- Every field is **declared in the class body** with a type and a default (today: `let self.x = value` under a section
  label is a per-object default, BOOK 9.3.4) or is assigned in the constructor with `let self.x: T = ...`. The set of
  fields is the union of the two and is fixed.
- Forbidden: adding a field (`p.extra = 3`, `let self.badge = ...` outside the constructor or the body), `delete obj.field`,
  replacing a method (`p.get = 7`), and assigning a class name. Today all four work; I confirmed on `p.extra = 3`
  and `p.get = 7` (runs today: both succeed and print `3` and `7`).
- Reading or writing a field that does not exist is a compile error (`AttributeError` today).
- Field types are fixed (typed, `:=` locked, or const; as today, BOOK 4.5.10) and checked at compile time.
- Access sections `#public`, `#protected`, `#private` are enforced **at compile time** and erased in the C++ (public).
- A class is a C++ `struct` deriving from `y::Object`. Fields are members in declaration order. A method is a member
  function. A method is `virtual` only if some class in the program overrides it (the whole strict program is
  compiled together; for a module that other files may extend, every non-private method is virtual).
- Inheritance: single inheritance in v1. Multiple inheritance (BOOK 9.9, method resolution order) is rejected until S7
  (C++ multiple inheritance does not linearise like y--'s MRO). `super().method()` is a static call to the parent.
- `Class(args)` is `y::make<Class>(args)`: the constructor body runs in C++ and field defaults run first, as in the VM.

```ymm
~ proposed
#mode=strict
define class Particle: {
   #public:
      let self.x: float = 0.0
      let self.v: float = 0.0
      define function __construct__(x: float, v: float): { self.x = x  self.v = v }
      define function step(dt: float) -> float: { self.x += self.v * dt  return self.x }
   #private:
   #protected:
}
```

```ymm
~ proposed, rejected
let p = Particle(0.0, 1.0)
p.extra = 3          ~ error[S0018 StrictError]: class Particle has no field 'extra'; declare it in the class
p.step = 7           ~ error[S0019 StrictError]: 'step' is a method of Particle; methods cannot be replaced
```

**Removes.** The per-object hash map of fields (`InstanceObject`), the `__YOp` per-site cache and `g_classEpoch`, the
method lookup by name at every call, the run-time access check, `__y_get_prop`/`__y_set_prop`. A field read is a load
at a fixed offset; a non-virtual method call is a direct call (and can be inlined).
**Costs.** No monkey patching, no dynamic attributes, no "add a field when needed" (BOOK 9.3.2 shows it as a feature,
with its own warning). Multiple inheritance waits.

### R16. Constructors, destructors and when they run

**Rule.** Constructor semantics stay (`__construct__`, `super().__construct__(...)`, field defaults first). A class
whose hierarchy has **no** `__destruct__` needs no ordering code: the C++ destructor frees memory only. A class
with a `__destruct__` is known statically (the program is closed). Only a function that has a local of such a class,
or of a type containing one, emits explicit release code. The y-- order is "locals die oldest first at scope end;
newest first while an error unwinds towards an open `try`" (`docs/transpiler-status.md`), the opposite of C++'s
automatic order. So these functions release their locals by hand in the y-- order and the others use plain C++ scope exit.
`delete obj` runs the destructor if this was the last reference (R20). Cycles of objects are not collected during the
run; their destructors run at exit (same as the boxed transpiler today).

**Removes.** The global destructor tracking and `programHasDelete` that turns *every* local into an Env variable today.
**Costs.** Reference counting stays for instances. A program that depends on a cycle collector run during execution
differs (documented limit, B8 in `docs/transpiler-review-2.md`).

### R17. Magic methods are static operator overloads

**Rule.** `a + b` with `a: A` a class resolves at compile time to `A.__plus__` (or `B.__r_plus__` if the left side is
not a class), chosen by the static type of `b` (BOOK 10.11 overloading dunders by type; the same overload rule as R7).
The dunder must be declared with typed parameters and a return type. The set of operator dunders is closed (BOOK 10.16).
- `__display__`, `__to_string__`, `__inspect__`: used by `println`, f-strings, `string(x)`: static call.
- `__to_int__`, `__to_float__`, `__to_bool__`, `__to_list__`...: static, return type is fixed by the name (`__to_int__` -> `int`).
- `__count__`, `__at__`, `__put__`, `__has__`, `__delete__`: `length(x)`, `x[k]`, `x[k] = v`, `v is in x`, `delete x[k]` on a class type
  call them statically. The key and value types come from the dunder's signature.
- `__traverse__`: must return a collection (type known: element type is the loop variable's type) or an object with
  `__advance__` (static).
- `__call__`: `obj(args)` is a static call.
- There is no `__getattr__`-like hook in y--; if one is ever added it is rejected in strict mode (it would make a
  field access a run-time dispatch).
- `__copy__`, `__clone__`, `__ref__`: called at the exact places the VM calls them (plain assignment of a held object,
  deep copy, `@x`); statically known.

**Removes.** `__y_via_dunder`, `__YOp` instruction objects, the VM nested run (`__y_call_nested`) for operators on objects.
**Costs.** An operator on a union of two classes dispatches through the tag. A dunder with the wrong signature is a
compile error, not a late `TypeError`.

### R18. Enums are int constants with a type name

**Rule.** `define class Color: inherits Enum:` stays. Members are `int` constants (BOOK 10.12: `Color.RED + 10` is `10`).
`Color` as a type annotation is accepted and means `int` (v1). Members become `static constexpr int64_t`.
`Color.names()`, `values()`, `name(i)`, `value(s)`, `has(i)`, `count()`, `items()` are generated static tables.

**Removes.** Class-attribute lookup by name. **Costs.** None.

### R19. Reflection

**Rule.**
- `typeof(x)`: folded at compile time when the static type is a single type; a tag lookup for a union; always the
  same strings as the VM (`integer`, `float`, `boolean`, `string`, `None`, `list`, `tuple`, `set`, `dictionary`,
  `range`, `function`, `instance`...).
- `isConst(x)`, `isLocked(x)`: compile-time constants (everything in strict mode is locked).
- `__function_names__`, `__parents__`, `__class_name__`, `__mro__`, `__super__`, `__variable_names__`: generated static
  tables of `str` / `list[str]` / `dict[str, list[str]]`.
- `__variable_pairs__`, `__var_values__`, `__var_pairs__` (names with live values): rejected in v1 because the result
  mixes types (`dict[str, any]`). Allowed once `any` exists and the user writes the `any`.
- Anything that looks up a member by a run-time string is rejected (there is no `getattr` in y-- today, so nothing is lost).

**Removes.** The class object at run time (no `ClassObject` needed by the generated code) and the member-table scans.
**Costs.** Generic "walk all fields" helper functions need `any`.

### R20. `delete`

**Rule.** `delete xs[i]` and `delete d[k]` stay (they remove an element/entry; the element types do not change).
`delete x` on a variable is rejected, except for a variable of type `T | None`, where it means `x = None` and runs the
destructor if the last reference goes. `delete obj.field` is rejected (R15). Today `delete x` leaves the variable holding
`NoType` and the name stays alive; there is no such state in strict mode.

**Removes.** The "every local must be findable by name because of `delete`" rule (`programHasDelete`) that puts all
locals in the Env today. **Costs.** `delete` as "free it now" for a plain variable: use `T | None` and assign `None`.

### R21. `const`

**Rule.** `let const x: T = v` and `const` parameters are compile-time facts. `const` means "nothing reachable through
`x` can change" (BOOK 4.8), so the compiler tracks a const flag in the type: `const list[int]` has no mutating method;
`const list[Particle]` gives `const Particle` elements (no field writes). In C++: `const` plus a read-only view
(`y::ConstRef<C>`) for objects reached through a const container.
- Violations are **compile errors** (they are `ConstError` at run time today). A program that catches `ConstError`
  on purpose (the book does this in examples) does not compile in strict mode. D7 lists this.

**Removes.** The run-time const flag on every heap object and the check on every mutating method.
**Costs.** The compile-time check has to be implemented for every mutating built-in method (a table, S5).

### R22. Exceptions

**Rule.** Errors are class instances (BOOK 11). `throw ValueError, "msg"`, `throw MyError(...)` need an `Error` subclass.
`catch Type as e`: `e` has that static type; a list of types gives the nearest common base. `try/catch/else/finally`
keep their meaning. In C++: `throw y::ValueError{...}` (a C++ exception object of the matching C++ class, the strict
runtime mirrors the hierarchy) and `catch (const y::ValueError& e)`. A catch of a user error class `E` catches `E`
and subclasses, with the same C++ semantic. `finally` and `return`/`break`/`continue` inside `try` are emitted with
a scope guard or by structured code, as the boxed transpiler does today (`wrapReturn`).
Cost model: a `throw` costs about 1 to 2 microseconds per frame it crosses (the review measured 15% in
`_Unwind_Find_FDE` for `b_trycatch`; a try/catch/finally loop with a throw in a third of the iterations was 3 times
slower than the VM). A `throw` that is caught in the same function is emitted as a `goto` (S8). Everything else keeps
throwing C++ exceptions. Run-time errors the compiler cannot exclude (`IndexError`, `KeyError`, `DivisionByZeroError`,
`OverflowError`, `ValueError` from conversions, `RecursionError`) go through cold non-inlined `[[noreturn]]` functions.

**Removes.** The `__y_try_depth` approximation of "a try that has a typed catch" and the position-0:0 error tricks (positions
come from static call sites). **Costs.** Exceptions are still slow. That is not changed (section 7.4).

### R23. The recursion limit (20,000 frames, `RecursionError`)

**Rule.** The limit stays. A depth counter is incremented and checked only in functions that can be part of a call
cycle. The compiler knows this: calls are direct, virtual calls and function-pointer calls count as "may reach any
function with the matching signature". A function in no cycle cannot exceed the limit (the call graph is acyclic: its
depth is at most the number of functions). `RecursionError` is raised by the counter. The program runs on a thread with
a large stack as today (1 GB; native frames are smaller than VM frames, so the same 20,000 calls fit).

**Removes.** The `__YFrame` object in every function (today one per call). **Costs.** One counter increment and compare in
recursive functions (about 1 ns).
Note: the exact depth at which the VM raises (it counts a few extra frames for calls through values) cannot be matched
by static code without the same bookkeeping. A strict program that probes the exact limit may differ by a few frames
(`ch14/depth4` is already marked `BY_NATURE` in the checker).

### R24. `cached` functions

**Rule.** `define cached function f(a: int, b: str) -> int` is allowed when every parameter is a hashable value type (R8
key rule). The cache is a `y::Dict<std::tuple<int64_t, std::string>, R>` in a function-level `static`. The VM
stores `None` under the key while the function runs and replaces it with the result (docs: round 7); the native code
does the same by a sentinel flag. A cached function with a list or object parameter is rejected.

**Removes.** The key built as a boxed tuple of `Value`s. **Costs.** No unhashable parameters.

### R25. Imports

**Rule.** The owner's rules hold: a named import of a function (or class) is const, an import inside a scope is local
to that scope (they are the reason name resolution is static, so they are an advantage here).

| importer | imported | what happens |
|---|---|---|
| strict | strict `.ymm` | the importer type-checks against the imported file's declared signatures; compile both together into one C++ unit; direct calls. A module variable imported by name is a copy taken at import time (BOOK 13.2.7), so a plain C++ copy at the start of the scope. |
| strict | built-in module (`Math`, `Random`, `Time`, `System`, `Os`, `FileStream`, `Regex`, `Vector`) | static signatures from a declaration table (R27). `Events`, `Serial`, `Socket`, `Raylib` are loaded from disk at run time: not strict-importable in v1. |
| strict | non-strict `.ymm` | **boundary** (D4, recommended option B): the importing line must give a signature for each name used, `import f from "legacy.ymm" as function[(int) -> str]` (proposed). The call goes through the boxed runtime: arguments are boxed to `Value`, the VM-compatible function runs, the result is checked with `as T` (a `TypeError` on mismatch) and unboxed. Cost: tens to a few hundred ns per call plus allocation for strings/lists; keep such calls coarse. This path links `libylang_core.so`. |
| non-strict | strict `.ymm` | no work. A strict file is a valid y-- file. In the VM it just runs. In a transpiled program the strict file keeps its native functions and registers a boxed wrapper (the typed parameters check their arguments, the result is boxed) so the non-strict side calls it like any function. |
| `.ymc` / `.yb` | | the strict flag and the exported signatures are in the file (section 5.5). |

**Removes.** The run-time module dictionary lookups for strict-to-strict calls. **Costs.** Mixed programs pay at the
boundary. D4 has the alternatives.

### R26. Built-ins, methods and the standard library need static signatures

**Rule.** Every built-in function, every method of `str`, `list`, `dict`, `set`, `tuple`, `range`, and every function
of the stdlib modules used in a strict file needs a declared signature. Many are generic (`length(x)`, `sorted(xs)`,
`list.map(f)`, `max(a, b)`, `println(...)`). So the compiler holds a **signature table** with a small generic notation,
not just plain types: `T`, `K`, `V`, `U`, "any displayable", "any sized". Example rows (proposed notation):

```text
println(*values: any, sep: str = " ") -> None
length(x: Sized)                   -> int
abs(x: int)  -> int ;  abs(x: float) -> float          ~ two overloads, statically chosen
list[T].append(x: T, mutate: bool = true) -> list[T]
list[T].map(f: function[(T) -> U])        -> list[U]
dict[K, V].keys()                  -> list[K]
str.upper(mutate: bool = true)     -> str
str.split(sep: str)                -> list[str]
Math.Sqrt(x: float)                -> float
```

Where the table lives: in the compiler (C++ data), generated from a **declaration file** in y-- syntax
(`stdlib/strict/*.ymmi`, proposed: `declare function Sqrt(x: float) -> float`, with `Native` implementations bound by name),
so the signatures are readable and checked by the same parser. The extended method vocabulary (about 80 list methods,
50 string methods; BOOK 6.2.11, 6.8.9) is large: v1 declares the ones used by the example programs (corpus scan decides),
the rest are rejected with `error[S0020]: 'list.windows' has no strict signature yet`. A method that is declared must
have **one return type independent of values**. Methods whose return type depends on run-time values (none are known;
this is what the table audit in S5 must prove for each) stay rejected.

**Removes.** `__y_method_call` and the resolver by name; each method becomes a template function call.
**Costs.** A signature table to write and keep in step with the library (the largest piece of work in the plan).

### R27. `input`, conversions, f-strings

**Rule.** `input()` returns `str` (and `None` is not a possible result: end of input raises `EOFError`, as today
"`input()` at EOF" is an error). `int(s)`, `float(s)`, `bool(x)`, `string(x)`, `list(x)`...: typed overloads. A failing
`int("x")` is `ValueError` (run time). `int(f)` truncates toward zero. f-strings `f"{x:>8.2f}"`: the format spec is a string
literal, parsed at **compile time** into direct formatting code for the static type of `x`; a spec that cannot apply to that
type is a compile error (a run-time error today).

**Removes.** Parsing the spec at each execution. **Costs.** A non-literal format spec is rejected.

### R28. Generators and iterators

**Rule.** There are no generator functions in y-- (iteration is `__traverse__`/`__advance__`, R17), so there is nothing to
transform. `for x in obj` over a class type is static. Comprehensions are loops that push into a typed vector.

### R29. FFI: `cppCompile`

**Rule.** Rejected in strict v1. It takes a dict of arbitrary y-- values and returns a value whose type is the type of a
sample: dynamic by design (BOOK 13.13). Proposed later (S9): a typed inline C++ function,
`define cpp function dot(xs: list[float], ys: list[float]) -> float: """..."""`, whose body is pasted into the generated C++ with the
parameters as `const std::vector<double>&`. This is natural in a transpiler and removes the `g++` call at run time. For
the VM the same declaration falls back to `cppCompile` with the typed arguments in a dict.

### R30. Top-level code and globals

**Rule.** Only `let`, `define` and `import` are allowed at the top level today (verified: other statements are a
syntax error "Only 'let', 'define' (functions and classes) and 'import' may appear at the top level"). That is already
the strict shape. In strict mode a top-level `let` must be typed (R1). It becomes a C++ `inline` global initialised in
source order inside a generated `y_init()` before `main` (as the VM runs the top level before `main`). A global that
a function reads is a plain global; no Env. A `let const` global with a literal initialiser becomes `constexpr`.
Names resolve at compile time: a use of an undeclared name is a compile error (a run-time `NameError` plus a W0002 warning today).
Forward references to later top-level functions and classes stay legal, as today.

### R31. Scoping features that are already static

Cheap or free in strict mode, listed so nobody removes them: no closures (nested functions see only globals, BOOK 8.12), block
scoping of `let` and imports, `skip`/`break`/`continue`, `switch` on a static type, `do-while`, macros `<<replace>>`
(text-level, before the lexer's tokens exist, so unaffected).

### R32. Statements and expressions that stay forbidden because they need a dynamic name

None in y-- as of this commit: there is no `eval`, `getattr`, `setattr`, `exec`, dynamic `import` by string expression
(an import path is a literal; I did not find a computed one in the parser). If the language adds one, strict mode rejects it
unless its type is static.

### One line per rule

| # | Rule | Removes |
|---|---|---|
| R1 | every variable has one fixed static type (written or inferred) | Env entry, store type checks |
| R2 | loop, comprehension, catch, destructuring variables are inferred and fixed | boxed loop vars |
| R3 | every parameter and return type is written | `Value` params, call-time checks and conversions |
| R4 | defaults typed; named arguments, `*rest`, `**opts` resolved at compile time | run-time argument binder |
| R5 | `@`, `$`, `const` marks checked at compile time; plain params by `const&` when read-only | reference objects, defensive copies |
| R6 | function values have signature types; lambdas typed; no closures so plain pointers; function names const | `FunctionObject`, call by name |
| R7 | overloads chosen at compile time; related-class overloads rejected until run-time dispatch exists | overload object and resolver |
| R8 | collection element types are static and survive copies; empty literals need context; keys hashable values | per-write element checks, boxed elements |
| R9 | `[t]` shares, `[$t]` copies: kept, using cells for handle types | (adds cells where sharing is possible) |
| R10 | `str` keeps in-place methods and the mutate flag; typed | boxed strings, name lookup of methods |
| R11 | `int` is 64-bit, overflow is `OverflowError`, `bigint` separate, `**` and `<<` are type-stable | BigInt promotion branch, boxed untyped ints |
| R12 | int to float widens; float to int never; bool is not a number | dynamic arithmetic dispatch |
| R13 | `==` only on bools; `===` needs comparable types; ordering needs comparable types | generic loose/strict equality |
| R14 | `None` only in `T \| None`; narrowing by `is`; unions are tagged | None tests everywhere, dynamic tag dispatch |
| R15 | fixed typed fields; no adding fields, no method replace, no class reassign; access checked at compile time | field hash map, name lookup, `__YOp` caches |
| R16 | constructors as today; destructor order code only where a destructor exists | `programHasDelete` Env everywhere |
| R17 | magic methods are static operator overloads with typed signatures | `__y_via_dunder`, nested VM runs |
| R18 | enums are int constants; `Color` as a type means `int` | class-attribute lookup |
| R19 | reflection that is a type or a name table is allowed; run-time-valued reflection needs `any` | class objects at run time |
| R20 | `delete x` only for `T \| None`; `delete xs[i]`, `delete d[k]` stay | "locals must be findable by name" |
| R21 | `const` is a compile-time check | const flag on every object |
| R22 | typed catch maps to C++ catch; same-function throw becomes `goto` later | try-depth approximation |
| R23 | 20,000-frame limit kept, counter only in functions on a call cycle | `__YFrame` in every function |
| R24 | `cached` with hashable value parameters | boxed keys |
| R25 | strict imports strict directly; strict imports non-strict through a typed boundary | module dictionary lookups |
| R26 | every built-in, method and stdlib function has a static signature | name-based method dispatch |
| R27 | `input()` is `str`; conversions typed; f-string specs parsed at compile time | spec parsing at run time |
| R28 | iteration protocol is static | n/a |
| R29 | `cppCompile` rejected in v1; typed inline C++ later | n/a |
| R30 | top level is typed `let`/`define`/`import`; globals are C++ globals; undeclared name is a compile error | global Env lookups |
| R31 | what is already static stays | n/a |
| R32 | no dynamic-name features exist; none may be added without a static type | n/a |

---

## 3. What stays allowed that looks dynamic but is cheap, and the escape hatch

### 3.1 Cheap and kept

| feature | why it is cheap in strict mode |
|---|---|
| Truthiness conditions `if xs:`, `while s:`, `x and y` | The static type picks the test: `x != 0`, `!v.empty()`, `p != nullptr`, `__to_bool__`. No tag. |
| `for` over a list, string, dict, set, range, object with `__traverse__` | A C++ range loop; the loop variable is a copy (`const T&` when it is not assigned). |
| `a, b = b, a` multi-assignment, multi-`let`, returning tuples | `std::tuple` and structured bindings. |
| Plain list assignment as a shallow copy | A vector copy. Free when the source is dead (move) or the callee only reads (const&). |
| Lambdas and function values | Plain pointers (no closures). |
| `switch` on `int`/`str`/enum | `switch` or `if` chain. |
| `typeof(x)`, `isConst`, `isLocked` | Compile-time constants. |
| Polymorphism through a base-class variable | One virtual call. |
| `try/catch/finally` | Zero cost when no error is thrown. |
| `str + number` | Static `to_string` plus append. |
| Slices and negative indexes | A bounds-checked helper; no allocation for `xs[1:3]` on a `const` view in a later stage. |
| `x is Circle` | `dynamic_cast` or a tag compare. |
| Named arguments, defaults | Resolved by the compiler. |
| Macros | Text-level. |

### 3.2 What is *not* cheap even in strict mode (be honest)

`str`/`list`/`dict` handle elements (cells), exceptions, deep copies `$`, `bigint` arithmetic, string library calls, I/O.
These are in section 7.

### 3.3 No generics in v1; generic needs are met by built-ins and by `any`

The built-ins are generic inside the compiler (R26). User code is not: `define function swap(a: T, b: T)` is not part of
this design. If the owner wants it, the clean answer is C++ templates (monomorphisation: one copy per type, zero cost).
That is a language feature of its own; I list it as D10 and leave it out.

### 3.4 An escape hatch: `any` (proposed, recommended)

`any` is a declared type whose value is a boxed `Value` of the existing VM runtime. It is the one place where the file may be dynamic.

```ymm
~ proposed
#mode=strict
define function show(v: any): { println(typeof(v)) }
define function main(): {
   let n: int = 5
   show(n)                          ~ int -> any: boxes (a Value::Int; no heap)
   let v: any = [1, "a", 2.5]       ~ a boxed list
   let k: int = v[0] as int         ~ index on any gives any; `as int` checks and raises TypeError on mismatch
   v.append(3)                      ~ error[S0021 StrictError]: methods of an 'any' value need `v as list`
}
```

Rules for `any`:
- Everything converts **to** `any` implicitly (boxing). A conversion **from** `any` needs `as T`, a checked cast
  (`TypeError` at run time on mismatch; a `T | None` target accepts `None`).
- On an `any` value only these are allowed: `typeof`, `println`/f-strings (display), `is None`, `===` with another `any`, `as T`, `is T` narrowing.
  No arithmetic, no method call, no field access, no indexing without `as`.
- An `any` inside a collection type (`list[any]`) is allowed.
- Cost: boxing and reference count as in the VM today; a file that uses `any` links `libylang_core.so` and the VM header
  (compile time as today). A file with no `any`, no non-strict import and no `cppCompile` needs only the small
  `strict_rt.hpp` (a standalone binary; compile time falls from seconds to well under one second).
- The linter reports the count of `any` uses per file (`W: 3 uses of any`), so "strict" stays honest.

Why recommend it: reflection (`__variable_pairs__`), the typed boundary to non-strict code (R25), JSON-like data, and
user code written before generics exist all need one place for "I do not know". Without `any` people will push
data through `str` or leave strict mode. See D5.

---

## 4. Type inference or not

The owner said every variable needs a type. Two options, shown on the same program.

**Option 1: fully explicit.** Every `let` has `: T`. Loop variables cannot be annotated in today's grammar, so this
option **requires new grammar** for them (`for let i: int = 0 ...`, `for x: str in xs`, `catch E as e: E`).

```ymm
~ proposed, fully explicit
#mode=strict
define function longest(words: list[str]) -> str: {
   let best: str = ""
   let n: int = length(words)
   for let i: int = 0 if i < n then i++ do: {
      let w: str = words[i]
      if length(w) > length(best): { best = w }
   }
   let counts: dict[str, int] = {}
   for w2: str in words do: {
      counts[w2] = counts.get(w2, 0) + 1
   }
   return best
}
```

**Option 2: local inference.** Explicit types on function signatures, fields, globals, and wherever the initialiser
does not give the type (`[]`, `{}`, `None`, `let x: T` with no value). Everything else is inferred from the initialiser with
the `:=` lock (a variable never changes type).

```ymm
~ proposed, local inference
#mode=strict
define function longest(words: list[str]) -> str: {
   let best = ""                       ~ str
   let n = length(words)               ~ int  (built-in signature)
   for let i = 0 if i < n then i++ do: {   ~ i: int
      let w = words[i]                 ~ str
      if length(w) > length(best): { best = w }
   }
   let counts: dict[str, int] = {}     ~ explicit: {} gives no type
   for w2 in words do: {               ~ w2: str
      counts[w2] = counts.get(w2, 0) + 1
   }
   return best
}
```

Inference rule (small, local, one pass, no unification): the type of `let x = e` is the static type of `e`. The static
type of `e` is built bottom-up from literals, variables, calls of functions with declared types, fields with declared
types, operators (R11-R13), and built-ins (R26). No inference across function boundaries and none of "the type
from later uses" (that is what makes Crystal and Nim inference hard to read, and Codon's global inference a source of
slow compiles). `let x = 5` is `int`; `let x = 5.0` is `float`; `let x = [1, 2]` is `list[int]`.

What the prior art does (Appendix A): mypyc, Crystal (locals), Nim (`let x = ...`), Mojo (`var`), Codon and Shed Skin
all infer locals from the initialiser. The ones that insist on full annotation (Hack strict, Luau strict
for function signatures) still infer locals. Nobody writes the type of every local.

**Recommendation: Option 2.**
1. It matches the language already: `let k := 5` locks to int today; strict `let x = e` means `let x := e`. The VM
   needs no new mechanism for it.
2. Option 1 needs new grammar for loop, comprehension and catch variables (I confirmed the loop one is a syntax
   error today), so it is more work, not less.
3. All the speed comes from knowing types, not from seeing them written. Option 2 gives the compiler the same facts.
4. Reading cost: the rule is small enough to explain in two lines (the type of a `let` is the type of its right side).
5. The explicit form stays available everywhere (`let best: str = ""` is always legal), so a team can require it
   with a lint (`strict-explicit`) if it wants Option 1's readability.

One catch: an inferred type can surprise. `let x = 1` is `int`, and `x = 2.5` later is an error. That is the point.
And `let big = 2 ** 80` is a compile error (constant does not fit `int`; R11): the message must say "declare `let big: bigint`".

---

## 5. Where the mode is checked

### 5.1 One checker, shared by the VM and the transpiler

Add a `StrictChecker` (new files `src/strict_check.cpp`, `include/ylang/strict_check.hpp`). It walks the AST that the
parser already produces, **after parsing and before** `ByteCodeCompiler` and before `CppTranspiler::prePass`, in
`src/yrun.cpp` (the one driver that all of `ymm file`, `ymm -c`, `ymm --emit-cpp` and `ymm -t` use: the code around
line 450-520 compiles the top-level statements in a loop; the checker call goes before that loop). It produces
`Diagnostic`s through the existing machinery (`src/diagnostics.cpp`, `toDiagnostic`), so error rendering,
`ymm explain`, and the exit code are unchanged. Because the VM and the transpiler call the **same** function on the **same**
AST, they accept and reject exactly the same programs by construction. There is no second implementation to keep in step.

The checker is a *typed* pass in two steps: S1 does the syntactic rules (no types of expressions needed), S2 adds the full
static type computation and annotates every expression node with its static type (`Expr::sty`, a new field). The
transpiler's own guesswork (`exprType`, `LocalDecl`, `NATIVE/VALUE/ENV`, `joinType`) is then replaced for strict
files by reading `sty`. Non-strict files use the old analysis unchanged.

### 5.2 Compile-time checks (no code runs)

All of R1-R9, R13-R15, R17-R21, R24-R27, R30 and the type part of R10-R12: missing types, wrong types, unknown
names/fields/methods/parameters, forbidden constructs, access violations, const violations, `None` use without narrowing,
overload ambiguity, unhashable keys, missing signatures for built-ins.

### 5.3 Run-time checks that remain (VM and native raise the same errors)

| check | error | how it is done natively |
|---|---|---|
| index out of range | `IndexError` | `y::at` helper; elided when a loop bound proves it (S8) |
| missing dict key | `KeyError` | `Dict::get` |
| division / modulo by zero | `DivisionByZeroError` | compare + cold throw |
| integer overflow | `OverflowError` | `__builtin_*_overflow` + cold throw |
| `int()`/`float()` of a bad string, `ValueError` on unpack of a list of the wrong length | `ValueError` | library |
| conversion `as T`, `int(bigint)` | `TypeError` / `OverflowError` | tag test |
| recursion depth | `RecursionError` | counter in recursive functions |
| user `throw`, `assert` | as written | C++ throw |
| dangling `@` reference (the cases not excluded in R5) | `OwnershipError` | rejected at compile time in v1 |
| boundary to non-strict code (R25) | `TypeError` | check on the way in and out |

### 5.4 Where strict mode changes run-time behaviour (so the VM must change too, for strict files only)

| change | today | strict (VM and native) |
|---|---|---|
| int overflow | unlocked: grows to BigInt; locked: `TypeError` | `OverflowError` for `int` (D1) |
| `**` with a negative exponent on ints | float result | compile error (literal) / `ValueError` |
| shifts that lose bits | BigInt | `OverflowError` |
| copy of a typed collection | untyped | keeps the type (static) |
| errors that were `TypeError`/`ConstError`/`AttributeError`/`NameError` at run time and are now provable | run-time | compile-time `StrictError` |
| methods, fields, functions rebound at run time | allowed | rejected |

The VM implements the first four as a **per-chunk flag** `strict` that the bytecode compiler sets for strict
files: it emits the checked integer opcodes (or a prefix opcode) for operations whose static type is `int` and uses
the keep-type copy. Cost for non-strict files: zero (the flag is off).

### 5.5 The pragma: syntax and placement

Exact syntax: `#mode=strict` on its own line. Also accepted: `#mode=dynamic` (the default, to switch a copy-pasted file
back). Whitespace around `=` is allowed (`#mode = strict`). Anything else after `mode=` is an error:
`error[S0030 StrictError]: unknown mode 'fast'; known: strict, dynamic`.

Placement rule: it must come **before any token of the program**. Allowed before it: a shebang line (`#!...`, the lexer
already skips it at `lexer.cpp:135`), blank lines, `~` line comments, backtick block comments. A second pragma is an
error. A `#mode` anywhere else is an error with a clear message (`#mode must come before any code`), not the generic "found
'#'" error.

Lexer conflicts (checked in `src/lexer.cpp` and `src/parser.cpp`):
- `~` starts a comment and a backtick starts a block comment. A line `~#mode=strict` is a comment, not a pragma. Right:
  you can comment it out.
- `#` today produces a `HASHTAG` token and is used only in the parser at `src/parser.cpp:1478` for `#public:`,
  `#private:`, `#protected:` inside a class body. A `#` at the top level is a syntax error today (verified: `#mode=strict`
  at line 1 gives "Only 'let', 'define' ... may appear at the top level ... found '#'"). So there is no existing meaning to
  collide with. That also means an **old `ymm` rejects a strict file** instead of silently ignoring the pragma. Good:
  the failure is loud (JavaScript's `"use strict"` does the opposite: an old engine ignores it).
- Inside a class body `#mode` cannot be confused with `#public`: the parser sees `#` then an identifier that is not one of the
  three section keywords. The pragma scan never runs inside a class: it only looks at the head of the file.
- `<<replace>>` macros are expanded in the lexer. The pragma scan runs on the raw text first, and ignores text that comes
  from a macro expansion (`expandingMacros` non-empty).

Implementation: `scanPragma(const string& src)` in `lexer.cpp` before tokenising. It returns the mode and replaces the pragma line
by an empty line (line numbers stay right). The mode goes into the `Program` (a new field `ProgramInfo { bool strict; }`
next to `vector<Stmt*>`; the parser returns it). The REPL rejects the pragma (`#mode only works in files`).
Importing a file: `resolveImport` lexes the file with the same function, so **each file has its own mode**. A strict file's checker
errors name that file.

### 5.6 `.ymc` and `.yb` compiled files

`ymm -c` runs the checker, then writes the bytecode as today. The strict flag goes into the `.ymc` header together
with the **export table** (name, kind, signature text in the `TypeSpec::str()` form the format already uses for parsed-back
specs). `YMC_FORMAT_VERSION` is incremented (a new `ymm` refuses an old `.ymc` and says to recompile; the loader at
`src/serialization.cpp:71` already does that). Running a `.ymc` does **not** re-check (the program was checked when
compiled); it applies the per-chunk `strict` flag for the run-time behaviour in 5.4. A strict file that imports a `.ymc`
module reads the export table instead of the source, so type checking works without the source. `.yb` (readable assembly)
gets a `.mode strict` directive and the export lines; the assembler (`src/assembler.cpp`) must read them. `ymm -t` needs the
source (it transpiles from the AST), as today.

---

## 6. Generated C++ shape

The three programs below were written to be what the strict emitter should produce, then **compiled with g++ -O2 and run**
against a 70-line stub of the runtime pieces (`y::add`, `y::Ref`, `y::Dict`, ...; kept in the scratchpad of this task, not
in the repo). Outputs equal the VM's: `285`, `6.0`, `3 2 1 3`. The y-- sources below run on today's `ymm` without the pragma, with
these outputs.

### 6.1 Numeric loop with a typed list

```ymm
#mode=strict
define function sum_squares(xs: list[int]) -> int: {
   let total: int = 0
   for i in range(0, length(xs)) do: {
      total += xs[i] * xs[i]
   }
   return total
}
define function main(): {
   let data: list[int] = []
   for let i = 0 if i < 10 then i++ do: {
      data.append(i)
   }
   println(sum_squares(data))
}
```

```cpp
static int64_t yf_sum_squares(const std::vector<int64_t>& xs) {     // read-only parameter: const&, no copy
    int64_t total = 0;
    for (int64_t i = 0, n = (int64_t)xs.size(); i < n; ++i)         // range bounds evaluated once; xs is const: index proven in range
        total = y::add(total, y::mul(xs[i], xs[i]));                // overflow-checked, inlined
    return total;
}
static void yf_main() {
    std::vector<int64_t> data;
    for (int64_t i = 0; i < 10; ++i)                                // i < 10 proves ++i cannot overflow
        data.push_back(i);
    y::println(yf_sum_squares(data));
}
```

Needed from the runtime: `y::add`, `y::mul` (inline, `__builtin_*_overflow`, cold `throw_overflow`), `y::println` and number
formatting. If the loop index could not be proven (the list is a mutable local changed in the loop), `y::at(xs, i)` is used
(`IndexError` with the VM's message).

### 6.2 A class with typed fields and methods, used in a list

```ymm
#mode=strict
define class Particle: {
   #public:
      let self.x: float = 0.0
      let self.v: float = 0.0
      define function __construct__(x: float, v: float): {
         self.x = x
         self.v = v
      }
      define function step(dt: float) -> float: {
         self.x += self.v * dt
         return self.x
      }
   #private:
   #protected:
}
define function main(): {
   let ps: list[Particle] = []
   for let i = 0 if i < 3 then i++ do: {
      ps.append(Particle(i * 1.0, 2.0))
   }
   let total: float = 0.0
   for p in ps do: {
      total += p.step(0.5)
   }
   println(total)
}
```

```cpp
struct Particle : y::Object {                                       // no subclass overrides step: non-virtual
    double x = 0.0;                                                 // field defaults run before the constructor body
    double v = 0.0;
    Particle(double x_, double v_) { x = x_; v = v_; }
    double step(double dt) { x += v * dt; return x; }
};
static void yf_main() {
    std::vector<y::Ref<Particle>> ps;                               // objects are shared: Ref is the handle, no extra cell
    for (int64_t i = 0; i < 3; ++i)
        ps.push_back(y::make<Particle>((double)i * 1.0, 2.0));      // int to float widening done by the compiler
    double total = 0.0;
    for (const auto& p : ps)                                        // p is not assigned: const& (a Ref copy would count)
        total += p->step(0.5);
    y::println(total);                                              // 6.0
}
```

Needed: `y::Object` (an intrusive count and a virtual destructor), `y::Ref<T>`, `y::make`. No class object, no field table, no hash. No
`__destruct__` in the program, so no release code. With a `__destruct__` the function that owns such locals releases them in y-- order.

### 6.3 String processing with a dict

```ymm
#mode=strict
define function count_words(text: str) -> dict[str, int]: {
   let counts: dict[str, int] = {}
   for w in text.split(" ") do: {
      if w is in counts: {
         counts[w] += 1
      } else: {
         counts[w] = 1
      }
   }
   return counts
}
define function main(): {
   let c: dict[str, int] = count_words("a b a c b a")
   println(c["a"], c["b"], c["c"], length(c))
}
```

```cpp
static y::Dict<std::string, int64_t> yf_count_words(const std::string& text) {
    y::Dict<std::string, int64_t> counts;
    for (const auto& w : y::split(text, " ")) {                     // list[str] temporary; w read-only
        if (counts.has(w)) { int64_t& s = counts.get(w); s = y::add(s, 1); }
        else counts.put(w, 1);
    }
    return counts;                                                   // moved
}
static void yf_main() {
    y::Dict<std::string, int64_t> c = yf_count_words("a b a c b a");
    y::println(c.get("a"), c.get("b"), c.get("c"), c.size());       // 3 2 1 3
}
```

In this program no `str` is shared with a collection, so `std::vector<std::string>` is a plain vector. If the program did
`let l = [t]` the vector would hold `y::Cell<std::string>` (R9).

### 6.4 Run-time library still needed

A small header-only library, **independent of the VM headers** (today's `transpiler_runtime.hpp` pulls in the whole VM:
176,000 preprocessed lines for a 59-line program, 2.7 to 4.0 s at `-O0`):

| piece | contents |
|---|---|
| errors | `y::Error` hierarchy mirroring BOOK 11.2 (kind, message, code), uncaught-error report with the VM's header line and exit status |
| arithmetic | checked `int` ops, floor `//` and `%`, `**`, shifts, `abs`; `y::BigInt` (reuse the VM's BigInt code if it is separable, else a small one) |
| strings | `str` helpers for the signature table (split, replace, trim, case, find, pad, format), UTF-8 byte semantics, f-string formatting with Python-style float printing (`2.0`, shortest round-trip) |
| collections | `Cell<T>`, `Ref<T>`, `Object`, `Dict`, `Set`, slices, sort with the VM's comparison rules (tuples by first element only) |
| I/O | `println`, `print`, `input`, `exit` |
| depth counter | `y::Depth` guard for recursive functions |
| optional | `libylang_core.so` only when `any`, a non-strict import, or a stdlib module with no strict port is used |

---

## 7. Expected speed

### 7.1 Starting numbers (from the repository, not mine)

`docs/transpiler-review.md` and `-2`, `scripts/transpile_bench.sh`, `-O3`:

| program | VM s | transpiler today s | hand C++ |
|---|---:|---:|---|
| typed loop, 30M steps | 0.93 to 1.54 | 0.02 to 0.06 | about the same as today (it is already native) |
| fib(35) typed | 1.30 to 2.24 | 0.11 to 0.16 | `fib(35)` and sieve together 0.008 (the review's figure; gcc simplifies `fib`, so treat it as a lower bound) |
| fib(32) untyped | 0.31 to 0.42 | 0.11 to 0.14 | |
| sieve 2,000,000 | 0.46 to 0.80 | 0.22 to 0.89 | |
| method calls, 1M | 0.21 to 0.35 | 0.10 to 0.25 | |
| 1,000 objects x 2,000 `step()` | 0.91 | 0.49 | |
| tree of objects, depth 14 x10 | 0.32 | 0.59 (slower than the VM) | |
| 300,000 try/catch/finally | 0.20 | 0.63 (slower) | |
| dict, 200,000 entries | 0.39 to 0.80 | 0.18 to 0.46 | |
| string methods, 20,000 words x 20 | 0.52 | 0.50 | |

### 7.2 Two cost measurements made for this design

C++ micro-benchmark on this machine (`g++ -O2`; sum of 20M `int64` x10, 2M strings x20), best of 3 runs:

| measurement | time | note |
|---|---:|---|
| plain `s += v[i] ^ k` | 0.19 s | |
| with `__builtin_add_overflow` + cold throw | 0.23 s | +18% (the checked loop is not vectorised; in non-vector loops the difference is lost in noise) |
| with a bounds check on `v[i]` | 0.17 s | within noise: the branch is predicted |
| read `vector<std::string>` size, 40M reads | 0.10 to 0.12 s | |
| read `vector<shared_ptr<string>>` (a cell), 40M reads | 0.21 to 0.24 s | 2 times: one more pointer chase |
| same, copying the `shared_ptr` each time (refcount traffic) | 0.45 to 0.50 s | 4 times; why the emitter uses `const auto&` |

So: overflow checks and bounds checks are cheap (D1 option (a) is affordable); cells for string elements cost a
real but bounded 2 times on reads (D2).

### 7.3 Estimates for strict mode

| kind of code | vs VM | vs transpiler today | vs hand C++ -O2 | reasoning |
|---|---|---|---|---|
| numeric loops, scalars | 30 to 40 times | about 1 to 1.5 times | 1.0 to 1.2 | already native; overflow check +0 to 18% |
| `list[int]` / `list[float]` indexing loops (sieve, prefix sums, matrix) | 40 to 100 times | 10 to 40 times | 1.0 to 1.5 | no Env, no `__y_get_index`, no refcount, no `Value`; bounds proven or predicted |
| recursion on numbers (fib) | 12 to 20 times | 2 to 3 times | 1.2 to 2 | no `__YFrame`, no return conversion; the depth counter and checked add remain |
| objects: fields, method calls | 50 to 150 times | 20 to 60 times | 1.5 to 3 | struct fields at offsets, direct calls; intrusive count on `Ref` copies; `make` allocates |
| object-heavy allocation (trees) | 20 to 60 times | 30 to 100 times (today slower than the VM) | 1.5 to 3 | one `new` per object, no VM constructor run |
| `dict[str, int]` | 5 to 15 times | 3 to 5 times | 1.0 to 1.5 (vs `std::unordered_map`) | no `Value` hashing, no boxing; string hash remains |
| string building and methods | 1.5 to 3 times | 1.5 to 2 times | 1.0 to 2 | the work is `std::string`; saved: method lookup by name, `ValueExpr` allocation |
| `list[str]` reads | | | 2 times vs vector of strings | cells (D2) |
| exceptions (a throw in a loop) | 0.3 to 1 times (C++ throw is slower than a VM throw) | 1 times | 1 times | unchanged until the `goto` optimisation (S8) |
| I/O (`println`) | 1 times | 1 times | 1 times | iostream bound |
| compile time of the generated C++ | | 3 to 10 times faster | | no VM header; target under 1 s at `-O2` for a small program |

### 7.4 What will not get faster

- Printing and reading: limited by the iostream/syscalls.
- String library work: `split`, `replace`, formatting are already C++. Typed code removes the call overhead, not the algorithm.
- Exceptions: a C++ `throw` costs 1 to 2 microseconds per frame. A program that uses exceptions for control flow in a hot
  loop will be slower than the VM until the same-function `goto`.
- Programs dominated by `bigint`.
- Anything that goes through the boundary to non-strict code, or through `any` (the same speed as today, plus the
  boundary check).
- Dict and set iteration order, since a different hash table may reorder (the book says the order is unspecified).

### 7.5 Prior-art numbers that support the estimates

(Appendix A has sources.) mypyc reports 1.5 to 5 times for annotated code and 5 to 10 times when tuned; that is the
*unboxed int plus native classes in a CPython runtime* regime and is the conservative bound for the cases where we still
keep cells. Codon reports 10 to 100 times over CPython (`fib(40)` 17.98 s to 0.276 s: 65 times) with full static
typing and 64-bit ints, our regime for numeric code. Shed Skin reports 2 to 200 times. The LuaJIT FFI example (array of fixed structs)
is 20 times (9.57 s to 0.48 s), our `list[Particle]`-like code. Cython: typed loops 4 times in the tutorial integration
example and up to 150 times in another; it also warns that typing can *slow* code when the compiler cannot optimise but must still check a type
(our boundary). Typed Racket anecdotes of 2 to 10 times slowdown at typed/untyped boundaries are the warning for D4.

---

## 8. Staged plan

Each stage ends with something usable and tested. Sizes: S = a day or two, M = about a week, L = several weeks.
The existing checker `scripts/transpile_check.py` compares VM output with native output (stdout, exit status, error header);
`scripts/transpile_opt_check.sh` compares `-O0` with `-O3` (finds undefined behaviour); `scripts/transpile_bench.sh` times.

### S1. Pragma plus the syntactic checks (S to M). No speed change.

Deliver: `#mode=strict` is recognised (5.5). A file in strict mode is run through `StrictChecker` v0, which needs no
expression types: R3 (typed parameters and returns), R1 for declarations with a written type or a literal / constructor /
typed-call initialiser (else "needs a type"), R15 field declarations (no `let self.x` outside body and constructor; no field
or method assignment through an object when the receiver is a variable of known class: syntactic part only), R20 (`delete x`),
R13 (`==` with non-bool *literal* operands and the W0018 cases the linter already finds), R30 (typed globals), R6 untyped
`function`, `NoType`, bare `list`/`dict` specs, R29. The VM and `ymm -t` both call the checker; if it passes, the program
runs exactly as today (VM) and transpiles exactly as today. No codegen change.
Files: `src/lexer.cpp` (scanPragma), `include/ylang/parser.hpp` / `src/parser.cpp` (carry the mode), new
`src/strict_check.cpp` + header, `src/yrun.cpp` (call it), `src/diagnostics.cpp` + `src/explain_text.cpp` (new codes `S00nn`,
`ymm explain S0004`), `CMakeLists.txt`, `src/serialization.cpp` (flag in header + format version bump, so a `.ymc` remembers it).
Tests: `tests/strict/ok_*.ymm` with `.expected` (run on VM; also through `transpile_check.py`: must be `pass`); `tests/strict/bad_*.ymm`
one per rule with the expected error text; a script that runs each bad file with `ymm file`, `ymm -c file`, `ymm --emit-cpp file` and asserts the
**same diagnostics and exit status** from all three; pragma edge cases (after shebang, after comments, inside a comment,
in the middle, twice, unknown mode, `#public` in a class unaffected, old behaviour without pragma).
Agreement check: VM and native accept/reject the same list (by construction, single checker) and print the same output on accepted files.

### S2. Static type checker for expressions (L). Still no new codegen.

Deliver: full R1-R14, R17-R21 checks with expression types: `Expr::sty` on every node; inference (section 4); operator typing;
call and overload resolution; field and method resolution; `None` narrowing; const tracking; built-in signatures for a first
subset (the ones in the corpus of strict-ready examples). Strict VM semantics (5.4) via the per-chunk flag: checked ints,
keep-type copy, `**`/shift rules. Types become input for S3.
Files: `src/strict_check.cpp` split into `strict_types.cpp`, `strict_expr.cpp`, `strict_sigs.cpp`; `include/ylang/ast.hpp` (field `sty`);
`src/compiler.cpp` (strict flag, checked opcodes), `src/vm.cpp`/`src/vm_ops.cpp` (the checked-int opcodes), `src/serialization.cpp`/`src/assembler.cpp` (opcodes).
Tests: a reject test per message; a differential test: every accepted strict program run through the VM with the strict flag and
without it must print the same (except the documented 5.4 cases); fuzz the checker with the corpus rewritten to strict by a
script.

### S3. Native backend v1: scalars, functions, `list[scalar]`, strings as values (L)

Deliver: `strict_rt.hpp` (no VM include) and an emitter (`src/transpiler/strict_emit.cpp`, new, next to the old one; the old
emitter stays for non-strict files). Functions with typed parameters/returns as direct C++ calls (R3-R5), `int`/`float`/`bool`/`str`,
checked arithmetic, `list[int|float|bool|str]` as `std::vector` (no cells yet: `list[str]` allowed only if the checker proves no
sharing site, otherwise "not yet supported"), ranges and all loops, `if/switch`, recursion counter, errors and uncaught-error report,
`println`/f-strings/`input`, globals, `main(args)`. Anything else: `error[unsupported]` as today. Programs 6.1 compile and run.
Tests: `tests/strict/native/*.ymm` (20 to 40 programs, expected output files); `transpile_check.py --strict` on them:
all `pass`; `transpile_opt_check.sh` on them (must show 0 differences); `transpile_bench.sh` rows for a typed loop, `fib`,
sieve; the checker compares `dict`/`set` print order as sets.
Agreement: the checker's unit is already "same output as the VM".

### S4. Classes and exceptions (L)

Deliver: R15, R16, R17 (operators, display, `__call__`), R22. Structs, `Ref`, constructors with field defaults, single
inheritance, virtual where overridden, `super()`, access checks (compile time), static fields, enums (R18), error classes and
typed catch, `finally`, destructor order code. Program 6.2 works.
Tests: the existing example programs `classes_*`, `destructors_lifetime`, `errors_*`, `enums` rewritten to strict (kept under
`tests/strict/`), plus destructor-order and unwinding tests copied from `tests/transpile/rev_*.ymm`; the `__YOp` code is *not* needed. Bench: `b_objlist`, `b_recobj`.

### S5. Collections, sharing, the signature table (L)

Deliver: `dict`, `set`, `tuple`, comprehensions, slices, `Cell<T>` and the sharing-site scan (R9) so `list[str]`,
`list[list[int]]` keep the owner's rule, deep copy `$`, const (R21), the generic signature table with the methods the corpus uses,
`str` methods (R10), `cached` (R24). Program 6.3 works.
Tests: `collections_share_elements`-style tests (both `[t]` and `[$t]`, strings, lists, objects), typed_collections.ymm rewritten,
the `tests/transpile/` corpus subset that is strict-convertible; checker passes; a table audit script that lists every
method used in `example programs/` and reports which lack a signature.

### S6. Imports, interop, `.ymc`/`.yb` (M)

Deliver: R25 (strict to strict direct; stdlib modules `Math`, `Random`, `Time`, `System`, `Os`, `FileStream`, `Regex` with
`stdlib/strict/*.ymmi` declarations; strict to non-strict through the typed `as` import and the boxed runtime; non-strict to strict
through wrappers); export table in `.ymc`, `.mode strict` in `.yb`.
Tests: the `bugfix2_modules_*` and `ch13` tests, in strict and mixed arrangements; a test that imports a `.ymc` from a strict file;
boundary error tests (wrong result type from a non-strict function is a `TypeError`).

### S7. Unions, optional, `any`, function types and lambdas, overload dispatch, multiple inheritance (L)

Deliver: R6, R7 (related-class dispatch), R14, `any`, R17 on unions, MRO-compatible multiple inheritance (or a documented permanent ban).
Tests: `functions_overloads_typed`, lambdas, `cached_functions_and_lambdas`, optional narrowing, a union `switch`.

### S8. Performance passes (M)

Bounds-check elision from loop bounds, `final` devirtualisation, `const&` and move analysis, same-function `throw` as `goto`,
refcount elision for non-escaping `Ref`s, `reserve` for `append` loops, small-string and `-O3` flags, `-march` option. Each pass has a bench row
(`scripts/transpile_bench.sh`) and an `-O0` against `-O3` run; a pass stays only if it wins and finds no difference.

### S9. Typed inline C++ (`define cpp function`), `bigint` port, `vector` module (M)

R29 and the `Vector` module with `vector[float]`, if the owner wants them.

Order: S1 first (small, ships the pragma and the rejection rules with VM and native agreeing), S2 next (every later stage reads types),
then S3 to S5 (each gives programs that run fast), S6 to S8 as needed.

---

## 9. Open decisions for the owner

### D1. What happens when an `int` overflows in a strict file?

- **(a) `OverflowError`** (checked, a cold branch). Same spirit as today's locked-int `TypeError`. Costs 0 to 18% on integer loops
  (7.2). Programs that need big numbers declare `bigint`. VM and native agree by a per-chunk flag.
- **(b) Wrap around** like C. Fastest and simplest. Silent wrong answers; the VM must wrap too (a new opcode set), and `int`
  differs from non-strict `int` in a way that does not raise.
- **(c) Keep BigInt promotion for `int`**. Then `int` is a tagged small-int-or-big union: every add is check + branch + possible allocation and
  the type is not `int64_t`. This destroys most of the speed.
**Recommendation: (a).** It keeps the "no silent overflow" promise of BOOK 2.6 and 4.4, it costs little, and `bigint` already
exists as a type.

### D2. The sharing rule for strict collections

- **(a) Keep it exactly** (`[t]` shares, `[$t]` copies, for strings too). Cells for handle-type elements and for variables at sharing sites. VM and native agree. `list[str]` reads are 2 times slower than a vector of strings, plus one allocation per element.
- **(b) Keep it for objects, lists, dicts, sets; copy strings when they are put into a collection** (so `[t]` copies a `str`). `list[str]` becomes `vector<std::string>`: fast. Breaks the owner's explicit "even for a string" case in strict files, so it must be a stated difference.
- **(c) Make `str` immutable in strict files** (in-place methods return a new string; `s.upper()` no longer changes `s`). Sharing becomes unobservable, strings can be shared and interned freely. Biggest win for string code; changes the language (the mutate flag).
**Recommendation: (a)** now, because the rule is yours and strict mode must not silently change meaning. Measure after S5; if `list[str]` is a hot spot in real programs, come back with (b) as an opt-in. (c) is a different language and not needed for the speed goal.

### D3. Explicit types everywhere, or local inference

- **(a) Fully explicit.** Needs new grammar for loop, comprehension and catch variables.
- **(b) Local inference** from the initialiser; explicit on signatures, fields, globals, empty literals and `None`.
- **(c) Inference everywhere including parameters** (Codon/Shed Skin style). Not allowed by "every function needs a type" and needs whole-program analysis.
**Recommendation: (b)**, with an opt-in lint `strict-explicit` for teams that want (a). Section 4 has the reasons.

### D4. Strict/non-strict interop

- **(a) Strict files may import only strict files and built-in modules.** Cleanest, no boundary. Splits the ecosystem: nothing old can be used.
- **(b) A typed facade at the import**: `import f from "legacy.ymm" as function[(int) -> str]`. The call is boxed and checked both ways. Cost per call is high but explicit and local.
- **(c) Everything non-strict imports as `any`**. Easy to write; infects code with `any` and `as`.
**Recommendation: (b)**, with (a) as the default behaviour of an import with no facade (the error message suggests the facade). Non-strict importing strict stays free in all options.

### D5. Union types and `any` in strict mode

- **(a) Neither.** Smallest. `T | None` impossible; heterogeneous data impossible; the boundary and reflection are blocked.
- **(b) `T | None` and closed unions only** (tagged). No `any`.
- **(c) Unions and `any`.**
**Recommendation: (c), in this order of delivery: `T | None` first, general unions next, `any` with S7.** `any` is the honest escape hatch and its cost is local and visible (3.4). Without it people will leave strict mode.

### D6. `==` in strict mode

- **(a) Reject `==` on non-bool operands** (R13).
- **(b) Keep the truthiness meaning.**
- **(c) Change `==` to value equality in strict files only.** Two meanings of the same symbol by mode: a trap.
**Recommendation: (a).** If the owner ever wants (c), it must be for the whole language, in a versioned change.

### D7. ConstError, TypeError and NameError becoming compile errors

- **(a) Yes** (strict reports them at compile time; programs that rely on catching them do not compile).
- **(b) Keep them as run-time errors by compiling a throw** where the violation is. Program behaviour equals non-strict, but the code is still not native-fast (the const flag has to stay) and the checker rule list loses meaning.
**Recommendation: (a).**

### D8. Dict and set order

- **(a) Not specified** (as the book says). The strict hash table may differ from the VM's order. The checker compares as sets.
- **(b) Insertion order in strict files**, in the VM and native (needs a VM change; a dict that keeps order is slower).
- **(c) Same order as the VM by using the same hash functions and `std::unordered_map`** (matches today's transpiler by luck of using the same library).
**Recommendation: (a).** Do not promise what the book says not to rely on. Use (c) while the VM and the runtime share the standard library, to keep tests easy, but do not depend on it.

### D9. Multiple inheritance

- **(a) Ban in strict.** **(b) Support with a generated MRO table and non-virtual dispatch through it.** **(c) Map to C++ multiple inheritance (differs in diamonds).**
**Recommendation: (a) for v1, (b) later only if example programs need it.**

### D10. Generics for user code

- **(a) None in v1.** **(b) A `template`-like feature later, mapped to C++ templates.**
**Recommendation: (a).** Out of scope for this mode; revisit after S7.

### D11. Pragma name and versioning

- **(a) `#mode=strict`** as asked. **(b) `#mode=strict1`** (a version number so later tightening does not break old files). 
**Recommendation: (a) now**, and reserve `#mode=strict2` as an error message ("unknown mode") so a version can be added without changing syntax.

---

## 10. Risks

1. **The boundary can eat the gain.** Typed Racket's contracts cost 2 to 10 times in the worst anecdotal cases; Cython warns that typing can slow code
   that cannot be optimised but must still be checked. Strict-to-non-strict calls box, check and unbox. If the standard library is not ported to strict signatures
   (the largest piece of the plan, R26), real programs will call the boundary all the time and the mode will look slow.
   Mitigation: port the most used library surface first (S5/S6) and measure the corpus: how many calls cross.
2. **Too many restrictions.** The mode forbids reshaping objects, untyped parameters, `==` on numbers, silent growth to BigInt, `cppCompile`,
   related-class overloads, multiple inheritance, `**` with negative exponents, mixed lists without a union. Each is justified, but together they may make a port
   of an existing program long. Mitigation: the checker's messages carry the fix; `ymm fix` could apply the mechanical ones (add inferred types, `==` to `===`); keep a table of what the example programs needed.
3. **Two dialects.** Strict files are a subset with a few different run-time rules (5.4). A reader must know which one a file is in. The pragma is the
   first line, and the first line of the error message names the mode. Keep 5.4 short; every extra difference makes the VM check harder.
   Drift risk: if only one of VM and transpiler learns a rule. Mitigation: one checker (5.1), the three-way test of S1, and a differential test of the strict flag.
4. **The VM must change.** Checked ints, keep-type copy and a per-chunk flag touch `compiler.cpp`, `vm.cpp`, `serialization.cpp`, `assembler.cpp`. The review says the VM capture mechanism
   of the existing transpiler is fragile (`transpiler-review-2.md` section 5): the strict backend must not depend on it, which is why it has its own runtime and no VM include.
5. **Sharing cells complexity.** The sharing-site scan is syntactic; a variable passed to a function that then puts its parameter into a collection shares the
   *callee's copy*, which is fine, but code like `let a = [t]` inside a loop with `t` reassigned needs care. Wrong analysis = silent wrong output. Mitigation: always
   test both `[t]` and `[$t]` in `tests/strict`, run `-O0`/`-O3` and ASan.
6. **Destructor order and exceptions.** C++ unwinding order differs from y--'s; the plan makes the compiler emit explicit release code only where a destructor exists. A bug here is silent; the existing
   `rev_*` destructor tests must be ported first (S4).
7. **Signature table size and drift.** About 130 methods plus the stdlib. A method added to the VM without a signature silently becomes "not strict". The audit script in S5 must run in CI.
8. **Compile time.** If `strict_rt.hpp` grows toward the VM header, the compile-time win disappears. Keep it separate and measure it in CI (a budget: under 1 s for the three programs in 6).
9. **Error positions and messages.** Strict compile errors replace run-time errors. Native uncaught-error reports already lack source excerpts (`docs/transpiler-status.md`); keep the same header so the checker still compares.
10. **Stack depth.** The 20,000-frame limit holds only if native frames are smaller than the 1 GB stack allows; large `std::array` locals could break that (strict has no fixed arrays, so low risk).
11. **Owner rules that interact.** Tuple ordering by first element only must be reproduced by the strict runtime's `<` and `sort` (R13), not `std::tuple`'s lexicographic `<`: a classic silent bug. Import rules (const functions, block-scoped imports) are an advantage but must be mirrored in the checker.

---

## Appendix A. Prior art

Facts below come from pages I fetched in this session unless marked **(memory)**: those are from my knowledge of the project and not re-checked.

| System | Rule set | What stays dynamic | Typed/untyped boundary | Reported speed |
|---|---|---|---|---|
| **mypyc** | compiles type-annotated Python to C extensions; "strict, gradually typed" Python variant; names and functions bound early; compiled functions and classes are immutable (no monkey patching); native classes; unboxed `int` (arbitrary precision still), unboxed fixed-size tuples; no nested classes, no generator expressions, no `__getattribute__`, no `inspect`. Code with mypy errors does not compile | any code not compiled; `Any` | annotations are **enforced at run time**, `TypeError` at the boundary between dynamic and typed code | 1.5 to 5 times for annotated code, 5 to 10 times when tuned |
| **Cython** | `cdef` C types, typed memoryviews, pure-Python mode with `cython.int` | everything not declared stays a Python object | assignment from an object to a typed variable converts and checks; docs warn typing can slow code when it cannot optimise but still checks | 4 times in the tutorial integration example; one other example reports 150 times; 35% from compiling with no types |
| **Codon** | compiles a Python-like language ahead of time with static types (inference); 64-bit ints **(memory)**; "some aspects of Python are not suitable for static compilation" | nothing dynamic; a Python bridge (`from python import`) for CPython code | the bridge converts values | 10 to 100 times over CPython; `fib(40)`: 17.98 s to 0.276 s |
| **Shed Skin** | restricted Python to C++; variables implicitly statically typed (one type each); collection elements one type; no `eval`, `getattr`, `isinstance`-style dynamics; about 25 stdlib modules | none | extension modules only | 2 to 200 times (57 programs) |
| **RPython** | restricted Python for building VMs; a variable holds one type at each flow point; dict keys one hashable type; single inheritance; no variable-length tuples as one type; class methods and attributes do not change after startup; sets not supported | none inside RPython | translated whole-program | (no figure fetched) |
| **Mojo** | `def` and `fn`; current manual: `def` requires declared argument types, is non-raising unless `raises`; ownership conventions (`mut`, `var`, `out`); `struct` is static and `class` is not yet like Python's **(memory)** | Python objects via interop | calls Python through an interop layer | (no figure fetched) |
| **Static Hermes** | JS plus a typed subset; typed code gets inlining and object elision; some JS semantics modified to allow sound types; types must be sound for speed | untyped JS | typed and unmodified code can interoperate | typed code "dramatically" faster, untyped modest (no figure) |
| **Static TypeScript** | subset of TypeScript for microcontrollers, own compiler to ARM Thumb; nominal class typing; no prototype inheritance, no `arguments`, no `.apply` | none | n/a | compact and faster than interpreters (no figure) |
| **AssemblyScript** | TypeScript syntax to WebAssembly; no `any`, no `undefined`; parameters must be typed; union types not supported; no ad hoc object literals; sized int types `i32` etc.; null checks limited to locals | none | JS glue | (no figure fetched) |
| **Porffor** | AOT JS/TS to Wasm/C; `--parse-types` and `--opt-types` use annotations as hints (not a type check) | JS semantics kept | n/a | project claim: typed input narrows the gap to JITs; no figure verified |
| **Luau** | per-file `--!nocheck`, `--!nonstrict` (default; unknown types are `any`), `--!strict`; native code generation opt-in per script (`--!native`) or function (`@native`); it uses annotations to specialise code; wrong annotations should not break correctness but can slow it | untyped code | no check at the boundary; the type system is a checker, not a guarantee | the docs give no JIT figure; a community post reports a wrongly typed function about 4 times slower than a correctly typed one |
| **Dart (sound null safety, AOT)** | sound types; null cannot appear in a non-nullable type | `dynamic` | whole program must be migrated for the guarantee | a field-load example compiles to 3 instructions instead of 10 on x64 |
| **Crystal** | static typing with inference; instance variables must be inferable or annotated; types from literals, `Type.new`, typed parameters; nilable types add `Nil` | none | C bindings via `lib` | native; no figure fetched |
| **Nim** | static types; `let x = ...` infers; proc parameters need types (default values infer) | none | C FFI | native; no figure fetched |
| **Julia** | no annotation needed; type stability: a function whose return type depends on values is slow; avoid abstract field types; do not change a variable's type in a loop; put hot code in functions | everything is dynamic until compiled per call signature | specialisation per argument types | (no single figure) |
| **Typed Racket** | typed modules with `require/typed`; types enforced by contracts at module boundaries | untyped Racket | **contract wrappers at each crossing**; higher-order values are wrapped (cost grows with crossings) | anecdotal 2 to 10 times slowdown at heavy boundaries; research on collapsing contracts |
| **Hack** | modes `strict` (requires annotations; most top-level code forbidden **(memory/secondary source)**), `partial` (default; annotations optional, may call non-Hack code), decl; gradual typing | untyped PHP | partial files may call anything | HHVM JIT; no figure |
| **PHP `declare(strict_types=1)`** | per file; scalar type declarations are not coerced; `int` to `float` allowed; **applies to calls made *from* the file**, not to functions defined in it | the language is dynamic | a non-strict caller of a strict file's function is coerced | no speed claim |
| **Perl `use strict`** | `refs` (no symbolic references), `vars` (declare variables), `subs` (no barewords); lexically scoped | everything else | n/a | not stated |
| **JavaScript `"use strict"`** | silent errors throw; undeclared assignment is an error; `with` banned; `this` not boxed; scope = script or function; old engines treat it as a no-op string; modules and classes strict by default | everything else | n/a | MDN: strict code "can sometimes be made to run faster" |
| **LuaJIT FFI** | `ffi.cdef` declares C structs; `cdata` objects are native-layout, garbage collected | the rest of Lua | explicit conversion between Lua values and cdata | 9.57 s to 0.48 s (20 times) for an array of fixed structs vs tables of tables; much slower if code falls back to the interpreter |

Lessons used in the design:
1. A file-level pragma works when it changes **what is accepted** (PHP, Perl, Hack, Luau) more than what an old reader does: JavaScript's silent no-op is the thing we avoid by failing loudly (5.5).
2. Sound types give speed only if the typed region is **closed** (Dart: "fully migrated"; Static Hermes: sound types): hence rejecting `any`-free-fall inside strict code, and a typed boundary (mypyc enforces annotations at the boundary).
3. Everyone infers locals (Crystal, Nim, mypyc, Codon, Shed Skin); nobody annotates every local (section 4).
4. What they forbid is the same list: reshaping classes, monkey patching, dynamic names, type-unstable variables and operators (Julia, RPython, Shed Skin), untyped parameters (AssemblyScript, Nim).
5. The boundary is where the costs hide (Typed Racket, Cython's warning): design it explicitly (D4).

Sources:
- mypyc introduction: https://mypyc.readthedocs.io/en/latest/introduction.html
- mypyc differences from Python: https://mypyc.readthedocs.io/en/latest/differences_from_python.html
- Cython typed memoryviews / static typing: https://cython.readthedocs.io/en/3.1.x/src/userguide/memoryviews.html , https://cython.readthedocs.io/en/3.1.x/src/quickstart/cythonize.html , https://cython.readthedocs.io/en/3.1.x/src/userguide/language_basics.html
- Codon: https://github.com/exaloop/codon
- Shed Skin: https://shedskin.readthedocs.io/en/latest/documentation.html
- RPython: https://rpython.readthedocs.io/en/latest/rpython.html
- Mojo functions: https://mojolang.org/docs/manual/functions
- Static Hermes: https://github.com/facebook/hermes (README, `static_h` branch) and the talks at https://speakerdeck.com/tmikov2023
- Static TypeScript: https://www.microsoft.com/en-us/research/publication/static-typescript/ , https://www.infoq.com/news/2019/09/static-typescript-msft-paper/
- AssemblyScript concepts: https://www.assemblyscript.org/concepts.html
- Porffor: https://github.com/CanadaHonk/porffor
- Luau types and modes: https://luau.org/types ; Luau performance: https://luau.org/performance/ ; native code generation: https://create.roblox.com/docs/luau/native-code-gen ; https://devforum.roblox.com/t/luau-native-code-generation-preview-update/2961746
- Dart: https://dart.cn/blog/dart-and-the-performance-benefits-of-sound-types
- Crystal type inference: https://crystal-lang.org/reference/latest/syntax_and_semantics/type_inference.html
- Nim tutorial: https://nim-lang.org/docs/tut1.html
- Julia performance tips: https://docs.julialang.org/en/v1/manual/performance-tips
- Typed Racket / gradual typing performance: https://par.nsf.gov/servlets/purl/10106028 , https://par.nsf.gov/servlets/purl/10097741 , https://docs.racket-lang.org/gtp-benchmarks/
- Hack modes: https://docs.hhvm.com/hack/typechecker/modes (page not retrievable in this session; modes summarised from search results and https://www.oreilly.com/library/view/hack-and-hhvm/9781491920862/ch01.html)
- PHP: https://www.php.net/manual/en/language.types.declarations.php
- Perl strict: https://perldoc.perl.org/strict
- JavaScript strict mode: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Strict_mode
- LuaJIT FFI: https://luajit.org/ext_ffi.html , https://luajit.org/ext_ffi_semantics.html

## Appendix B. Facts about y-- found while researching (all checked on this build)

- `==` is truthiness equality (`2 == 5` is true); `===` is same type and value; `1 === 1.0` is false (BOOK 3.7).
- `//` and `%` floor; `/` always gives float; `2 ** -1` is `0.5` and `2 ** 3` is the int `8` (value-dependent result type).
- `1 << 63` and `9223372036854775807 + 1` become BigInts; a `let a: int` at the maximum gets `TypeError: Type mismatch for 'a': expected int(), got bigint()` on `a += 1`.
- A copy of a typed list is untyped (`let ys = xs; ys.append("z")` works).
- `p.extra = 3` adds a field; `p.get = 7` replaces a method on the instance only; the other instances keep the method.
- Tuples compare by first element only: `(1, 9) < (1, 0)` is false and `(1, 9) < (2, 0)` is true.
- `for let i: int = 0 if ...` is a syntax error; typed loop variables do not exist. `let k := 5` locks to the type of the value.
- Top level accepts only `let`, `define`, `import`. `#mode=strict` at line 1 is a syntax error today.
- Assigning to an undeclared name is a run-time `NameError` (plus a W0002 warning), not an implicit declaration.
- `-7 // 2` is `-4`, `-7 % 2` is `1`, `7 % -2` is `-1`, `-7.5 // 2` is `-4`.
- A dict prints in table order, not insertion order (`{"bob" : 25, "ann" : 31}` after inserting `ann` then `bob`).
- `"a" + 1` is `"a1"`; `"ab" * 3` is `"ababab"`.
- The current transpiler emits `Env` access even for fully typed programs (section 1.2).

## Const values stored in collections (D189, D190)

On the VM a list, dict, set or object reached through a const value (a `const` name or parameter, `xs[0]` of one, a const field, the result of a function that returns a const parameter, a method that returns state of a const receiver) keeps its const mark when it is put into another collection (`[zs]`, `d[k] = f(xs)`, `l.append(xs[0])`, `l[i] = xs[1]`, `items.append(x)` with `const x`) or returned: a later `outer[0].append(..)` or `items[0].n = 5` is a `ConstError`. Strict refuses the write, not the storing (D190):

* The checker marks the stored expression (`gConstSrc`). When the program stores or returns one, the native handles (`ys::op` for objects, `ys::Cp` for list and dict cells) carry a const bit in their low pointer bit: the storing site copies the handle with the bit set (`ys::ctag`), a copy of a handle keeps it, a fresh object has none. The bit belongs to the reference, as on the VM (the object itself stays writable through its own non-const name).
* A write checks the bit where the target is built: an element store, an in-place list method, a property store, a method that provably writes to `self` (`gMutCalls`, the text and position of the first write in the method). The texts are the VM's (`Cannot call mutating method 'append' on const object`, `Cannot change property 'n' of a const object`, `Cannot modify a const value`). The checks are emitted only in a program that stores or returns a const source (`Emitter::constTags`), so other programs only pay the mask on each handle access.
* When the checker can see the write (a variable bound from a const source) it is `S0026`. That check is flow-aware since D190: `holdsConst` is kept per path, forked at `if` / `elif` / `else` / `switch` / `try` and joined at the end (const if either path leaves it const; a branch that returns or throws does not reach the join); a loop body is checked again with the marks its own assignments set, so a write before the assignment sees the mark of the previous iteration. A variable rebound to a fresh object inside a branch may be written there.

Still taken by the old backend (it raises the same ConstError): a call whose result is a const list or element stored in a collection (`d[k] = first(xs)`: the VM shares the very list, the native call returns a copy), a method that returns a list held by the object, and the copy of a whole const collection of lists, strings or objects (`let c = constXs`, the VM marks the inner values const).

