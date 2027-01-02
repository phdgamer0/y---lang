#include "ylang/explain.hpp"
#include <unordered_map>

// Long texts for `ymm explain <code|name>`: one entry per error type and per lint.
const char *explainText(const std::string &kind) {
	static const std::unordered_map<std::string, const char *> texts = {
		{"untyped-declaration", R"TXT(In a file that starts with #mode=strict every variable has one type, known before the
program runs. A plain `let x = value` leaves the type open (the variable may later hold
anything), so strict mode refuses it. Write the type, or ask for the type of the value
with `:=`. The loop variable of a `for`, comprehension variables, `catch ... as e` and
`let a, b = pair` (unpacking) have no place for a type and are not checked.

Example:
    #mode=strict
    define function main() -> None: {
        let n = 5
        println(n)
    }

ymm says: variable 'n' has no type

How to fix:
`ymm fix file.ymm` rewrites `=` to `:=`. You can also write the type yourself:
    let n := 5
    let n: int = 5
    let items: list[int] = []
`:=` fixes the type to the type of the value, so `n = "five"` later is a TypeError. A
variable with no value needs a written type: `let r: int | None = None`.
)TXT"},
		{"untyped-field", R"TXT(A strict file declares every field of a class with a type: `let self.x: int = 0` or
`let self.x := 0`. A field written `let self.x = 0` has no fixed type.

Example:
    #mode=strict
    define class P: {
        #public:
            let self.x = 0
        #private:
        #protected:
    }

ymm says: field 'self.x' has no type

How to fix:
`ymm fix file.ymm` rewrites `=` to `:=`, or write `let self.x: int = 0`.
)TXT"},
		{"untyped-global", R"TXT(A top-level `let` of a strict file needs a type, like any other variable: write
`let limit := 10` or `let limit: int = 10`. `let const limit := 10` and
`let const limit: int = 10` are the constant forms.

Example:
    #mode=strict
    let limit = 10

ymm says: global 'limit' has no type

How to fix:
`ymm fix file.ymm` rewrites `=` to `:=`.
)TXT"},
		{"untyped-parameter", R"TXT(Every parameter of a function, method or lambda in a strict file has a written type,
`*rest` and `**opts` included. The type is what lets the compiler know every call target
and every value without running the program.

Example:
    #mode=strict
    define function add(a, b: int) -> int: { return a + b }

ymm says: parameter 'a' of 'add' has no type

How to fix:
Write the type after the name: `a: int`. A default value goes after the type:
`step: int = 1`. A lambda is written `define lambda function(a: int) -> int: { ... }`.
A function value has a type with its signature: `f: function[(int, int) -> int]`.
)TXT"},
		{"missing-return-type", R"TXT(Every function, method and lambda of a strict file says what it returns. A function that
returns nothing is written `-> None`. A constructor is written `-> object` (or
`-> ClassName`): the VM refuses `-> None` on `__construct__`, because a constructor gives
back the new object.

Example:
    #mode=strict
    define function hello(): { println("hi") }

ymm says: 'hello' has no return type

How to fix:
    define function hello() -> None: { println("hi") }
    define function double(n: int) -> int: { return n * 2 }
)TXT"},
		{"notype-written", R"TXT(`NoType` is the type of "any value". A strict file has no `any`: every variable,
parameter and result has a real type. `NoType` written as a type (`x: NoType`,
`-> NoType`, `list[NoType]`) is refused.

Example:
    #mode=strict
    define function show(x: NoType) -> None: { println(x) }

ymm says: the type of parameter 'x' of 'show' is written as NoType

How to fix:
Write the real type (`int`, `str`, a class name, a union such as `int | str`).
)TXT"},
		{"bare-collection-type", R"TXT(A strict file gives the element types of every collection type. `list`, `set`, `dict`,
`tuple` and `vector` without `[...]` do not say what they hold. The typed forms already
exist: `list[int]`, `set[str]`, `dict[str, int]`, `tuple[int, str]`, `vector[float]`
(`list()[int()]` is the same thing written the long way).

Example:
    #mode=strict
    define function total(xs: list) -> int: { return 0 }

ymm says: the type of parameter 'xs' of 'total' is a bare 'list'

How to fix:
    define function total(xs: list[int]) -> int: { return 0 }
)TXT"},
		{"field-outside-constructor", R"TXT(`let self.x` adds a field to the object that runs it. In a strict file the fields of a
class are fixed: they are declared in the class body or in `__construct__`. A `let self.x`
in any other method would add a field while the program runs.

Example:
    #mode=strict
    define class C: {
        #public:
            define function grow() -> None: { let self.size: int = 1 }
        #private:
        #protected:
    }

ymm says: 'let self.size' adds a field outside the class body and the constructor

How to fix:
Declare it in the class body (`let self.size: int = 0`) and assign it in the method
(`self.size = 1`).
)TXT"},
		{"undeclared-field-assignment", R"TXT(`obj.name = value` on an object that has no field `name` adds one (it works in y--).
A strict class has a fixed set of fields. The check is syntactic: it fires on `self.name`
inside the class, and on a variable declared in the same function as `let p := C(...)`
or `let p: C`, when `C`, its parents (all defined in the same file) and its subclasses
declare no such field. When that cannot be decided without types, the check is silent.

Example:
    #mode=strict
    define function main() -> None: {
        let p := Point(1, 2)
        p.z = 3
    }

ymm says: class 'Point' does not declare a field 'z': this assignment would add one

How to fix:
Declare the field in the class: `let self.z: int = 0`.
)TXT"},
		{"method-assignment", R"TXT(`obj.method = value` replaces a method on that one object (it works in y--, the other
instances keep the old method). A strict class has fixed methods. The check is syntactic,
like undeclared-field-assignment.

How to fix:
Do not assign to a method name. Keep a function in a field of its own if you need a
changeable behaviour.
)TXT"},
		{"delete-variable", R"TXT(`delete x` on a plain variable leaves the name alive with no value. A strict variable
always has its type. `delete xs[i]` and `delete d[k]` (removing an element) stay allowed.
A variable declared with a union that includes None (`let x: int | None = 1`) may be
deleted: that is how a value is dropped.

Example:
    #mode=strict
    define function main() -> None: {
        let x := 1
        delete x
    }

ymm says: 'delete x' leaves the name with no value

How to fix:
Declare `let x: int | None = 1` and write `x = None`, or leave the variable alone.
)TXT"},
		{"delete-field", R"TXT(`delete obj.field` removes a field from one object. The fields of a strict class are
fixed.

How to fix:
Assign a neutral value, or declare the field `T | None` and assign None.
)TXT"},
		{"cpp-compile", R"TXT(`cppCompile` builds C++ code while the program runs and returns a value whose type depends
on its arguments. A strict file knows the type of everything beforehand, so it cannot use it.

How to fix:
Put the call in a file without `#mode=strict` and import that file. (A typed foreign
function is planned as a later stage of strict mode.)
)TXT"},
		{"type-mismatch", R"TXT(Every variable, parameter, field and result has one type. A value of another type may not be stored there. The only implicit conversions are int to float and int to bigint.

Example:
    let n: int = 2.5
    let s: str = 5

ymm says: cannot initialise 'n': found float, expected int

How to fix:
Change the declared type, or convert the value (`int(x)`, `float(x)`, `string(x)`).
)TXT"},
		{"unknown-name", R"TXT(A strict file resolves every name before it runs. A name must be declared before it is used (functions and classes may come later in the file).

Example:
    define function main() -> None: { println(count) }

ymm says: 'count' is not defined

How to fix:
Declare the variable (`let count := 0`) or fix the spelling.
)TXT"},
		{"bad-call", R"TXT(Calls are matched to the definition when the file is checked: positional arguments, named arguments, defaults, `*rest` and `**opts`.

Example:
    define function f(a: int, b: int = 1) -> int: { return a + b }
    f(1, 2, 3)

ymm says: cannot call 'f': 'f' takes 2 arguments, got more

How to fix:
Fix the argument list; the message shows the definition.
)TXT"},
		{"no-such-member", R"TXT(The type of the receiver is known, so a field or method that does not exist is an error before the program runs.

Example:
    let p := Point(1, 2)
    println(p.z)

ymm says: class 'Point' has no field 'z'

How to fix:
Declare the field in the class, or fix the name (the message suggests the closest one).
)TXT"},
		{"access-violation", R"TXT(#private members may be used only by methods of the class that declares them; #protected ones also by subclasses. This is checked when the file is compiled.

Example:
    acct.audit()   ~ audit is #private

ymm says: 'audit' is private in class 'Account'

How to fix:
Move the call into the class, or make the member #public.
)TXT"},
		{"operator-type", R"TXT(Each operator has a result type for its operand types. Where the VM would raise TypeError for those types, strict mode refuses the file.

Example:
    let s := "a" - 1

ymm says: '-' does not work on str and int

How to fix:
Convert an operand, or call a method; for classes, define the magic method (`__plus__` ...).
Fixed-width numbers: two kinds do not mix (`uint8 + int16`), nor does a fixed-width number with a plain int or float
variable. Cast one side: `int16(a) + b`. A literal that fits (`a + 1`) needs no cast; ordering with `<` is exact across kinds.
)TXT"},
		{"cannot-infer-type", R"TXT(An empty `[]`, `{}`, `{,}`, `list()`, a list of mixed types, or a result that depends on run-time values has no single type.

Example:
    let xs := []

ymm says: the element type of `[]` cannot be inferred

How to fix:
Write the type: `let xs: list[int] = []`.
)TXT"},
		{"possibly-none", R"TXT(A value of type `T | None` may be None. Test it first with `x is not None`; inside the test it has the type `T`.

Example:
    define function f(x: int | None) -> int: { return x + 1 }

ymm says: '+' on a value that may be None (int | None)

How to fix:
Test `if x is not None:` first, or return early with `if x is None: { return 0 }`.
)TXT"},
		{"missing-return-value", R"TXT(A function declared `-> T` must return a T on every path (as far as the checker can see); a `-> None` function returns no value.

Example:
    define function f(a: int) -> int: { if a > 0: { return 1 } }

ymm says: 'f' is declared `-> int` but can reach its end without returning a value

How to fix:
Add the missing return, or change the declared result type.
)TXT"},
		{"const-write", R"TXT(`const` things never change. The VM raises ConstError when one is written; strict mode refuses the file instead.

Example:
    let const n := 1
    n = 2

ymm says: cannot assign to 'n': it is const

How to fix:
Remove `const`, or do not write to it.
)TXT"},
		{"unsafe-narrowing", R"TXT(`if x is int:` makes `x` an int inside the block. That is only true while nothing else can change `x` behind the test: a global (any function can write it), a reference parameter (`@x`, its owner can write it), or a local that has `@x` taken somewhere in the function (the other name can write it). Strict mode refuses to narrow such a name; the same holds for `typeof(x) === "integer"` and `x !== None`.

Example:
    define function clear(@n: int | None) -> None: { n = None }
    define function main() -> None: {
        let x: int | None = 5
        if x is not None: {
            clear(@x)
            println(x + 1)
        }
    }

ymm says: 'x' cannot be narrowed by this test: a reference to it is taken in this function

How to fix:
Bind the checked value with `as` and use the new name: `if x is not None as n: { println(n + 1) }`. `as n` is a copy, `as const n` a copy that cannot change, `as @n` a reference into x (writes go to x), `as @const n` a reference that cannot write, `as $n` a deep copy.
)TXT"},
		{"narrow-alias", R"TXT(`if v is int as @n:` makes `n` a reference into `v`, typed int. While it is in scope nothing may make `v` hold another alternative, or `n` would lie. Strict mode refuses: assigning `v` a value of another type, passing `@v` to a parameter that could store another type, a second reference to `v`, a reference to a global, a field or an element, and a `v` that already has another alias (`r := @v`).

Example:
    let v: int | str = 5
    if v is int as @n: {
        v = "text"
        println(n)
    }

ymm says: 'v' is assigned a str while a reference holds it as int

How to fix:
Copy instead (`as n`, `as const n`), or end the block before changing `v`. A reference is only for writing through (`n = n + 1` changes `v`) or reading what `v` becomes.
)TXT"},
		{"capture-unknown", R"TXT(A capture list `function<<a, @b, $c>>(...)` names a variable that does not exist where the lambda or nested function is made. Captures are taken when the function value is created, so every name must be a local variable, a parameter or a top-level `let` that is visible there.

Example:
    let f = define lambda function<<total>>(x: int) -> int: { return x + total }

ymm says: cannot capture 'total': no variable of that name is visible here

How to fix:
Declare the variable before the function, or remove the name from the capture list.
)TXT"},
		{"instance-method-on-class", R"TXT(A method whose body uses `self` needs an object. Called on the class (`Who.me()`) there is no object, and the VM raises TypeError.

Example:
    Who.me()

ymm says: instance method 'me' of class 'Who' called on the class (no instance)

How to fix:
Call it on an object (`Who().me()`), or write it without `self` (it may use `obj`, the class) to call it on the class.
)TXT"},
		{"capture-name", R"TXT(A name cannot be both a parameter and a capture: the body would not know which one `a` means.

Example:
    define lambda function<<a>>(a: int) -> int: { return a }

ymm says: 'a' is both a parameter and a capture

How to fix:
Rename the parameter or remove the name from the capture list.
)TXT"},
		{"no-signature", R"TXT(Every value of a strict file has a type that is known before the program runs. A bare `function` says only that the value can be called: not with what, and not what comes back. The same error names a built-in function or method whose signature the checker does not know.

Example:
    #mode=strict
    define function twice(const f: function, const x: int) -> int: { return f(f(x)) }

ymm says: the type of parameter 'f' of 'twice' is a bare 'function': it has no signature

How to fix:
Write the signature: `f: function[(int) -> int]`. For a built-in without one use another function, or keep this code in a file without `#mode=strict`.
)TXT"},
		{"overload-resolution", R"TXT(Overloads are chosen when the file is compiled, from the static argument types.

Example:
    describe(1, 2)   ~ no describe takes two arguments

ymm says: no overload of 'describe' takes (int, int)

How to fix:
Change the arguments, or add a matching overload.
)TXT"},
		{"bad-throw", R"TXT(Only Error and its subclasses can be thrown.

Example:
    throw 5

ymm says: cannot throw a value of type int

How to fix:
Throw an error: `throw ValueError, "message"`.
)TXT"},
		{"interop-import", R"TXT(A strict file imports names with known types. Importing from a file without `#mode=strict` (interop) comes in a later stage.

Example:
    import triple from "legacy.ymm"

ymm says: "legacy.ymm" is not a strict file

How to fix:
Add `#mode=strict` and the types to the module.
)TXT"},
		{"unsupported-in-strict", R"TXT(A few things have no single static type. The common one: a built-in function with several signatures (`abs` takes an int and gives an int, or takes a float and gives a float) used as a value.

Example:
    #mode=strict
    define function main() -> None: {
        let f := abs
        println(f(-1))
    }

ymm says: the built-in function 'abs' has several signatures: it cannot be used as a value in a strict file

How to fix:
Say which signature you want with a lambda: `let f := define lambda function(const x: int) -> int: { return abs(x) }`. Where the parameter has a function type (`xs.map(abs)`) the built-in can be passed as it is.
)TXT"},
		{"bad-subscript", R"TXT(Index types, slice bounds, the number of names in an unpack and the thing looped over are checked against the static type.

Example:
    let t := (1, 2)
    let a, b, c = t

ymm says: cannot unpack tuple[int, int] into 3 names

How to fix:
Fix the index or the number of names.
)TXT"},
		{"not-callable", R"TXT(Only functions, function values, classes and objects with `__call__` can be called.

Example:
    let n := 5
    n(1)

ymm says: 'n' is a int, not a function

How to fix:
Call a function.
)TXT"},
		{"override-result", R"TXT(A method that overrides another keeps its result type: a caller that holds the base class relies on it.

Example:
    define class A: { #public: define function area() -> None: { } #private: #protected: }
    define class B: inherits A: { #public: define function area() -> int: { return 1 } #private: #protected: }

ymm says: 'area' of 'B' returns int, but the method it overrides in 'A' returns None

How to fix:
Declare the same result type in both methods.
)TXT"},
		{"unnarrowed-object", R"TXT(An `object()` is any class instance, so the static type has no members. Narrow it to a class first.

Example:
    define function f(o: object()) -> int: { return o.x }

ymm says: '.x' on an `object()`: its class is not known; narrow it first with `if o is C as v:`

How to fix:
    if o is C as v: { return v.x }
)TXT"},
		{"generic-arity", R"TXT(A generic declaration takes exactly the type arguments it lists, and a generic class must always be named with them.

Example:
    define class Stack[T]: { ... }
    let s: Stack = Stack[int]()

ymm says: 'Stack' takes 1 type argument(s): write Stack[T]

How to fix:
Write `Stack[int]`, one type argument for each name in the brackets of the declaration.
)TXT"},
		{"generic-operation", R"TXT(Inside a generic declaration a value of type `T` can be stored, returned, passed on, printed and compared with `===` and `!==`. Nothing else is allowed, because T may be any type. Give the type parameter a constraint to allow more: `[T: int | float]` (arithmetic and comparison), `[S: Shape]` (the members of a class), `[T: has __plus__ and __less__]` (exactly those operators between two values of T).

Example:
    define function add[T](a: T, b: T) -> T: { return a + b }

ymm says: '+' on a value of type T: a type parameter can only be stored, returned, passed on, printed and compared with `===`

How to fix:
Write the function for the concrete types (two overloads), or take a function argument that does the work: `define function fold[T](xs: list[T], f: function[(T, T) -> T]) -> T`.
)TXT"},
		{"generic-conflict", R"TXT(The arguments of a call to a generic function must give each type parameter one type.

Example:
    define function same[T](a: T, b: T) -> T: { return a }
    same(1, "x")

ymm says: the arguments give T both int and str

How to fix:
Pass values of one type, or write the type argument: `same[str](...)`.
)TXT"},
		{"generic-narrow", R"TXT(A type test on a value of type `T` narrows it in the branch where the test is true: `if x is int as const i:`, `x is list`, `x is uint8`, `x is Circle` (a class, also a subclass of the type argument), `typeof(x) === "string"`. The generic is checked once with T opaque (the branch of a collection or fixed-width test is checked in each instance that reaches it, with the real type) and the test is decided for each instance. Refused: a test the checker cannot read as a type test of the value.

Example:
    define function f[T](x: T) -> bool: { return x is whatever }

ymm says: a type test on a value of type T: only a type test (`x is int`, `x is list`, `x is Circle`, `typeof(x) === "string"`) narrows a type parameter

How to fix:
Test where the type is known (at the call site), or write one function per type (overloads).
)TXT"},
		{"generic-bound", R"TXT(A type parameter can carry a constraint: `[T: int | float]` allows only those types, `[T: Shape]` allows Shape and its subclasses. A call or a type argument that gives T another type breaks it.

Example:
    define function total[T: int | float](const xs: list[T], const start: T) -> T: { let t: T = start for x in xs do: { t = t + x } return t }
    println(total(["a"], "b"))

ymm says: the type argument str for T of 'total' is not one of int | float

How to fix:
Pass a type the constraint allows, or widen the constraint in the declaration. Inside the generic, an operation is allowed when it is valid for every allowed type; an unconstrained T still only stores, returns, passes on, prints and compares with `===`.

A `has` constraint names operators (`[T: has __plus__ and __less__]`) and methods with a signature (`[T: has size() -> int and push(int) -> None]`). It is checked structurally: any type argument whose method fits passes (a class that defines it, or a built-in type that has it, with parameters that accept the listed types and a result that fits). The message names the missing method, or the signature the type has instead. A method that must return `None` accepts any result.

`not` excludes types: `[T: not int]` accepts every type but int, `[T: Number and not float]`, `[T: not int and not str]`, `[T: not (int | float)]`. `not Shape` excludes Shape and its subclasses (a `Shape` or `Circle` argument is refused), a union argument that contains an excluded type is refused (`int | str` for `not int`), `not int` excludes `int` only (`int32`, `bool` and `float` are other types). A type parameter of another generic that is not itself limited by the same `not` may be the excluded type, so it is refused too. The message names the excluded type.

A constraint can be named: `define type Num = int | float`, `define type Ord = has __less__`, `define type Plain = not int and not str`; `[T: Num]` uses it. The ready-made names are in the module Types (`import Number, Integral from Types`).
)TXT"},
		{"transfer-reference", R"TXT(A task owns its data. What it gets is a copy (`x`, `$x`), a shared `let const` value (`@const x`), or a handle of a Mutex, Atomic, Channel or Task (`@x`). Any other `@x` given to `spawn` (a capture or an argument) would let two tasks write one object, so the VM raises TransferError; a strict file refuses it when the type shows it.

Example:
    let xs: list[int] = [1, 2]
    let t := spawn<<@xs>>: { xs.append(3) return 1 }

ymm says: cannot capture 'xs' by reference into a task: it is a list[int]; only a Mutex, Atomic, Channel, Task or a `let const` value can be shared

How to fix:
Capture a copy (`spawn<<xs>>`), make the value `let const` and write `@const xs`, or put it in a `Mutex[list[int]]` and share the Mutex with `@m`.
)TXT"},
		{"transfer-file", R"TXT(A FileStream belongs to the task that opened it: it cannot be captured by a task or sent through a channel (also not inside a list or a tuple).

Example:
    let f := FileStream.open("data.txt")
    let t := spawn<<f>>: { return 1 }

ymm says: 'f' is a file: a FileStream cannot be captured by a task, it belongs to the task that opened it

How to fix:
Open the file inside the task body, or send the path or the data that was read.
)TXT"},
		{"ffi-type", R"TXT(An `extern` signature is the only description C has of a function, so every type in it must be one C understands: int8..int64, uint8..uint64, byte, float32, float64, the platform aliases (c_int, c_long, c_size, ...), bool, str, owned_str (a result), bytes, ptr, ptr[T], list of scalars, an `extern struct` and callback(...). A dict, a set, a class, or a union other than `T | None` cannot cross the boundary.

Example:
    extern "c": {
       define function f(m: dict[str, int]) -> int32
    }

ymm says: extern f(): 'dict' cannot cross the C boundary

How to fix:
Pass what C takes: a ptr to memory you filled with Ffi.write_*, a bytes buffer, or a list of scalars.
)TXT"},
		{"ffi-plain-number", R"TXT(C `int` is 32 bits and y-- `int` is 64 bits (and can grow into a bigint). A declaration with plain `int` or `float` would be a guess, and a wrong guess breaks results and struct fields silently. Both modes refuse them in `extern` signatures; a dynamic program may still pass a plain int value where the declared parameter is int32 and the value fits.

Example:
    extern "c": {
       define function abs(x: int) -> int
    }

ymm says: plain `int` is not allowed in an extern signature

How to fix:
Write the C type: int32 (c_int), int64, c_long, c_size, float32 or float64.
)TXT"},
		{"ffi-callback", R"TXT(A callback parameter is a y-- function C can call. It is `callback(a: ptr, b: ptr) -> int32`, with the C types of section ffi-type. A callback cannot return str, owned_str, bytes or a list: C would not know who frees the memory. A callback the library keeps after the call returns is marked `retained` and must be made with Ffi.callback(fn, "(ptr) -> None"); a bare function there is refused because its trampoline would be freed under the library.

Example:
    extern "c": {
       define function qsort(base: ptr, n: c_size, size: c_size, cmp: callback(a: ptr, b: ptr) -> str) -> None
    }

ymm says: a callback cannot return 'str'

How to fix:
Return int32, a scalar, bool, ptr or None.
)TXT"},
		{"ffi-struct", R"TXT(`extern struct` describes C layout: fields in order with natural alignment, `packed(n)` and `align(n)`. A field is a scalar, a ptr, a fixed array `T[n]` or another extern struct. Unions and bit-fields are not expressible in version 1 (read a union through Ffi.read_* on a pointer).

Example:
    extern struct Bad: { flags: int }

ymm says: extern struct Bad: field 'flags' has a plain int

How to fix:
Write the exact C type of every field.
)TXT"},
		{"ffi-unavailable-platform", R"TXT(`extern` loads shared libraries with dlopen / LoadLibrary. A WASM build has no such loader, so the block is a compile error there.

How to fix:
Run the program with a desktop ymm, or bind the function from JavaScript or WASI.
)TXT"},
		{"ffi-call", R"TXT(A call of an extern function must match what was declared: an out-parameter `@int32` takes a variable written `@name`, and a variadic argument needs a fixed-width type because C promotes small integers and floats and y-- cannot guess.

Example:
    ft_divmod(17, 5, rem)

ymm says: parameter 'rem' is an out-parameter: pass a variable written `@name`

How to fix:
Write `@rem`; for varargs write printf("%d", int32(7)).
)TXT"},
		{"transfer-closure", R"TXT(A lambda that leaves its task (sent through a channel, handed to a task) cannot hold a reference: its `@x` capture would be a second way to reach the sender's variable.

Example:
    let n: int = 1
    ch.send(define lambda function<<@n>>() -> int: { return n })

ymm says: this lambda captures 'n' by reference (@n) and is sent through a channel

How to fix:
Capture by value (`<<n>>`), or `@const n` of a `let const` value.
)TXT"},
		{"read-guard-write", R"TXT(`rw.read()` gives a guard that is a const view of the value inside a RwLock: many readers hold one at the same time, so none of them may change it. A write through it (an assignment, a changing method such as `append`, `r[i] = ...`) is a ConstError at run time and a compile error in a strict file.

Example:
    let const rw := RwLock[list[int]]([1, 2, 3])
    let r := rw.read()
    r.append(4)

ymm says: list[int].append() changes its receiver, which is a read guard of a RwLock

How to fix:
Take the lock with `rw.write()` to change the value (there is no upgrade from read to write: ask for write() from the start), or only read through the guard.
)TXT"},
		{"generic-variance", R"TXT(`Box[Circle]` is not a `Box[Shape]`, and a `Box[Shape]` is not a `Box[Circle]`: an instance of a generic class only fits the same instance (a subclass of that instance fits too). Generic classes are invariant for the same reason `list[Circle]` is not a `list[Shape]`: both can be changed through any alias (`b.item = Shape()` would put a plain Shape into the Box[Circle]), and the native backend makes `Box[Circle]` and `Box[Shape]` two unrelated C++ classes.

Example:
    define class Box[T]: { #public: define function __construct__(x: T) -> object: { let self.item: T = x } #protected: #private: }
    define function show(const b: Box[Shape]) -> None: { println(b.item.name) }
    let c := Box[Circle](Circle(1.0))
    show(c)

ymm says: cannot pass this to 'show': found Box[Circle], expected Box[Shape]: a generic class is invariant

How to fix:
Make the value as a `Box[Shape]` (`let b: Box[Shape] = Box(Circle(1.0))` takes T from the declared type), or write the function for any shape: `define function show[S: Shape](const b: Box[S]) -> None:` accepts a Box[Circle], a Box[Shape] and a list of either, and is instantiated once per type.
)TXT"},
		{"module-pragma", R"TXT(A file is marked as a module by one line at its head: `#module`, or `#module name` where the name is the file name without `.ymm`. It goes with the other pragma lines (`#mode=strict`): only a shebang line, blank lines and comments may come before it. Nothing else may follow on the line, and a file has one.

Example:
    #module geometry extra

ymm says: malformed '#module' line

How to fix:
Write `#module` or `#module geometry` on a line of its own, once.
)TXT"},
		{"module-main", R"TXT(A `#module` file is imported by programs; the program has the `main()`. A module with a main() would have two meanings, so it is an error. ymm checks and compiles a module on its own (`ymm -c geometry.ymm`) but refuses to run or build it.

Example:
    #module
    #public:
    define function main() -> None: { }

ymm says: a module has no main()

How to fix:
Rename the function, or remove `#module` if the file is a program.
)TXT"},
		{"module-name", R"TXT(`#module name` is a statement of what the file is called, so a reader can check it. Importers use the file name (`import "geometry.ymm"` gives the namespace `geometry`), so the name written must be that file name without `.ymm`.

Example:
    ~ in geometry.ymm
    #module shapes

ymm says: the module is named 'shapes' but the file is 'geometry.ymm'

How to fix:
Write `#module geometry` or just `#module`.
)TXT"},
		{"private-name", R"TXT(In a `#module` file the top level has two sections, written like the sections of a class: `#public:` (what importers may use) and `#private:` (the module's own helpers). A file with no section has everything public. A name under `#private:` is not visible to `import name from "m.ymm"`, to `m.name` and to `import * from "m.ymm"` (which skips it); the module's own functions, and generic functions of the module instantiated in the importing file, still use it.

Example:
    ~ geometry.ymm
    #module
    #public:
    define function area(r: float) -> float: { return square(r) * 3.14 }
    #private:
    define function square(x: float) -> float: { return x * x }
    ~ program.ymm
    import square from "geometry.ymm"

ymm says: 'square' is private in the module "geometry.ymm"

How to fix:
Use a public name of the module, or move the helper above `#public:` in the module if importers should use it.
)TXT"},
		{"native-size", R"TXT(The size of a stack_array[T, N] or a bitset[N] is part of its type (the C++ `std::array<T, N>`), so it must be known when the program is written: an integer literal, or a `let const` name, combined with + - * // % and parentheses. A parameter, a variable that changes or `length(xs)` is not a constant. The size is at least 1.

Example:
    #mode=strict
    let n: int = 4
    let a: stack_array[int, n] = [1, 2, 3, 4]

ymm says: the size of stack_array must be a constant integer >= 1

How to fix:
Write `let const N: int = 4` and `stack_array[int, N]`, or use a list[int] when the size is only known at run time.
)TXT"},
		{"native-element", R"TXT(stack_array and span hold plain numbers: int, float, bool, int8 .. uint64, float32, float64. An ordered_map holds int, float, bool or str values (version 1) and has keys with a total order. Strings, lists, objects and other collections are handle types (the VM shares them), which a block of inline storage cannot hold.

Example:
    #mode=strict
    let names: stack_array[str, 3] = ["a", "b", "c"]

ymm says: stack_array holds numbers and bool (int, float, bool, int8 ... uint64, float32, float64) or another stack_array (a matrix), not str

How to fix:
Use list[str] for strings, or a class with fields for a record.
)TXT"},
		{"native-index", R"TXT(An index that is a constant (a literal, or a `let const` name) and lies outside a stack_array or a bitset would raise IndexError every time it runs, so strict mode reports it before the program runs. Negative indexes count from the end (-N .. -1), for a stack_array and a bitset alike.

Example:
    #mode=strict
    define function main() -> None: {
        let a: stack_array[int, 4] = [1, 2, 3, 4]
        println(a[4])
    }

ymm says: the index 4 is outside stack_array[int, 4] (0 .. 3)

How to fix:
Use an index inside the array, or make the array bigger.
)TXT"},
		{"native-operation", R"TXT(A stack_array, bitset, span or ordered_map has a fixed set of operations. A stack_array and a bitset have a fixed size: no append, pop, insert, extend, clear, remove or resize, no `+` or `*` that would make a longer one, and no slice (a slice has a run-time length). A method outside the type's own list is refused. The other list functions take a list: `a.to_list()` makes a copy.

Example:
    #mode=strict
    define function main() -> None: {
        let a: stack_array[int, 4] = [1, 2, 3, 4]
        a.append(5)
    }

ymm says: a stack_array has a fixed size: it has no 'append'

How to fix:
Use list[int] for a container that grows, or `a.to_list()` to work on a copy as a list.
)TXT"},
		{"native-too-big", R"TXT(A stack_array or bitset lives inline: in the stack frame of a function, inside an object, or in static storage. A local variable may hold at most 65536 bytes (the program's stack is large but a call chain multiplies the frame), a global or a field at most 16 MiB.

Example:
    #mode=strict
    define function main() -> None: {
        let big: stack_array[int, 100000] = [0] * 100000
    }

ymm says: stack_array[int, 100000] is 800000 bytes: a local variable may hold at most 65536

How to fix:
Use a list[int] (it lives on the heap), or make the array a global.
)TXT"},
		{"native-key", R"TXT(An ordered_map keeps its keys sorted, so a key type needs a total order: int, float (a nan key raises ValueError) or str. A tuple does not qualify: y-- compares tuples by their first element only, so two different tuples can be equal keys.

Example:
    #mode=strict
    let m: ordered_map[tuple[int, int], int] = ordered_map[tuple[int, int], int]()

ymm says: an ordered_map key needs a total order

How to fix:
Use dict[tuple[int, int], int] (it hashes) or a str key.
)TXT"},
		{"native-collection", R"TXT(Putting a variable in a list, set, dict or tuple shares it (owner's rule), which for a stack_array, bitset or ordered_map would need one heap cell per element and lose the point of the type (inline storage). Version 1 keeps them out of collections.

Example:
    #mode=strict
    let rows: list[stack_array[int, 3]] = []

ymm says: a stack_array[int, 3] cannot be an element of a collection

How to fix:
Use a class with the fields, one flat list[int] indexed 3 * i + k, or a stack_array of plain numbers of a constant size.
)TXT"},
		{"native-size-mismatch", R"TXT(A stack_array holds exactly N elements, and a list literal or `[v] * N` written where one is wanted must have N. The operators && || ^^ and === !== of two bitsets need the same N as well (a bitset[8] and a bitset[16] are different types).

Example:
    #mode=strict
    define function main() -> None: {
        let a: stack_array[int, 4] = [1, 2, 3]
    }

ymm says: this list has 3 elements, stack_array[int, 4] holds exactly 4

How to fix:
Write all 4 elements, or `[0] * 4` for four equal ones.
)TXT"},
		{"span-position", R"TXT(A span[T] is a view of a list or a stack_array that cannot outlive the call: it is only a parameter type, written with the reference mark, `@xs: span[T]` (elements writable, length fixed) or `@const xs: span[T]` (read only). It cannot be a variable, a field, an element type or a result type.

Example:
    #mode=strict
    let s: span[int] = [1, 2, 3]

ymm says: a span[T] is only a parameter type: it is a view that cannot outlive the call

How to fix:
Pass the list or array to a function that takes `@const xs: span[int]`.
)TXT"},
		{"span-resize", R"TXT(A function with a span parameter must not resize a list it did not create, directly or through the functions it calls: the view points into the list's storage, and a resize could move it. Reading, writing elements, sorting and reversing are fine; append, pop, insert, extend, clear, remove and assigning a whole list are not.

Example:
    #mode=strict
    define function f(@const xs: span[int], @out: list[int]) -> None: { out.append(xs[0]) }

ymm says: 'f' has a span parameter, so it must not resize a list it does not own

How to fix:
Split it in two: one function that takes the span, one that appends.
)TXT"},
		{"generic-unsupported", R"TXT(Generics have: generic functions, classes and methods, constraints, explicit type arguments, inference from the call and from a constructor, generics across import. Generic functions and methods may be overloaded when the VM can tell the overloads apart (different numbers of parameters, or parameters of different kinds: list, dict, str, number, class). They do not have: an overload the VM could not tell apart from a generic (`f[T](x: T)` next to `f(x: str)`), a generic class defined twice, a generic nested function, one function value for several generic functions, an imported generic whose body needs a name only its module has.

Example:
    define function first[T](xs: list[T]) -> T: { return xs[0] }
    let f = first

ymm says: 'first' has type parameters: write the type arguments, `first[int]`

How to fix:
Write the type arguments (`first[int]`), give the generic its own name, or (for an imported generic that uses a helper of its module) pass the helper as an argument or move the generic into the file that uses it.
)TXT"},
		{"duplicate-overload", R"TXT(Overloads differ in their parameter types; a second definition with the same types can never be chosen.

Example:
    define function f(a: int) -> int: { ... }
    define function f(b: int) -> int: { ... }

ymm says: 'f' is defined twice with the same parameter types

How to fix:
Remove one, or change a parameter type.
)TXT"},
		{"unknown-mode", R"TXT(The first line of a file may be `#mode=strict` or `#mode=dynamic` (the default). Anything
else after `mode=` is an error, as is a `#mode` line with no `=`.

Example:
    #mode=fast

ymm says: unknown mode 'fast'

How to fix:
Write `#mode=strict` or remove the line.
)TXT"},
		{"duplicate-mode-pragma", R"TXT(A file has one mode. A second `#mode=...` line (even after comments) is an error.

How to fix:
Remove one of the lines.
)TXT"},
		{"misplaced-mode-pragma", R"TXT(`#mode=strict` must come before any code. Only a shebang line (`#!...`), blank lines and
comments (`~ ...` and backtick blocks) may come before it. It is not accepted in the middle
of a file, inside a class, or in the interactive shell.

Example:
    define function main() -> None: { }
    #mode=strict

ymm says: '#mode' must come before any code

How to fix:
Move the line to the top of the file.
)TXT"},
		{"Error", R"TXT(Error is the root of every error type. A program or the interpreter raises an error,
execution leaves the current function, and if nothing catches it the program ends with
'Program crashed' and exit status 1. Your own error types are classes that inherit
Error. A catch for Error takes every error, including built-in ones, so use it only at
the edge of a program, for example to log and exit.

Example:
    define class MyError: inherits Error: {
        #public:
            define function __construct__(msg): { super().__construct__(msg) }
        #protected:
        #private:
    }
    define function main(): {
        throw MyError("bad")
    }

ymm says: bad   (reported as an error of type MyError)

How to fix:
Throw the most specific type that fits, and catch that type, not Error. Define your own
class when no built-in type describes the failure; inherit a built-in such as ValueError
when callers should be able to catch it by that name too.

To catch everything: try: { ... } catch Error as e do: { println(e.message) }
Nothing is above Error, so only a catch for Error itself or for the exact type takes it.
)TXT"},
		{"InternalError", R"TXT(InternalError means a bug inside ymm itself: a state the interpreter believes cannot
happen. Your program did not do anything wrong in the language's terms, but ymm could
not continue. It is not meant to be thrown or caught by programs; catching it only hides
the bug. If you see one, keep the program and the exact message and report it.

Example:
    define function main(): {
        throw InternalError, "internal state is inconsistent"
    }

ymm says: internal state is inconsistent

How to fix:
Nothing in your program can repair it. Reduce the program to the smallest one that still
fails and report it together with the message. A work-around is to change the construct
the error points at.

To catch it: try: { ... } catch InternalError as e do: { ... }
It derives directly from the root, so only catch Error or catch InternalError takes it.
)TXT"},
		{"ControlFlowError", R"TXT(ControlFlowError is raised when break, continue or return is used where it has nothing
to act on, for example a break outside any loop or switch; ymm reports it while
compiling, so the program does not start. It is also the parent of the internal types
ReturnSignal, BreakSignal and ContinueSignal that ymm uses to unwind the stack.

Example:
    define function main(): {
        break
    }

ymm says: break outside of loop

How to fix:
Move the break or continue inside the loop it belongs to, and the return inside a
function. If a helper function needs to stop the caller's loop, return a value and let
the caller decide:
    define function done(x): { return x > 3 }
    define function main(): {
        for i in 0..10 do: {
            if done(i): { break }
        }
    }

To catch it: try: { ... } catch ControlFlowError as e do: { ... }
It derives directly from the root: only catch Error or catch ControlFlowError takes it.
)TXT"},
		{"ReturnSignal", R"TXT(ReturnSignal is internal. When a function executes `return value`, ymm may carry the
value up the stack as a ReturnSignal. It is a child of ControlFlowError. A program never
sees one unless it throws one by hand, which has no useful effect: the signal is
consumed by the nearest function boundary.

Example:
    define function main(): {
        throw ReturnSignal, "carries a return value"
    }

ymm says: carries a return value

How to fix:
Use the return statement to give a value back, and do not throw or catch this type. A
`catch Error` clause could intercept a signal on its way out of a function, which is one
more reason to catch specific types.
    define function twice(n): {
        return n * 2
    }

To catch it: try: { ... } catch ReturnSignal as e do: { ... }
Caught by ControlFlowError and Error (never write a catch for it).
Also caught by: ControlFlowError, Error.
)TXT"},
		{"BreakSignal", R"TXT(BreakSignal is internal. A `break` statement unwinds to the nearest loop or switch using
this type. It is a child of ControlFlowError. Programs never need to catch it; a catch
that names it would only match a signal thrown by hand.

Example:
    define function main(): {
        throw BreakSignal, "carries a break"
    }

ymm says: carries a break

How to fix:
Write `break` inside the loop. If you want to leave several loops, set a flag the outer
loop tests, or put the loops in a function and return from it.
    define function find(grid, want): {
        for row in grid do: {
            for x in row do: {
                if x === want: { return true }
            }
        }
        return false
    }

To catch it: try: { ... } catch BreakSignal as e do: { ... }
Caught by ControlFlowError and Error.
Also caught by: ControlFlowError, Error.
)TXT"},
		{"ContinueSignal", R"TXT(ContinueSignal is internal. A `continue` statement unwinds to the nearest loop with this
type. It is a child of ControlFlowError. Programs never need to catch it; the type
exists so the interpreter and the compiled code treat all three flow signals the same
way.

Example:
    define function main(): {
        throw ContinueSignal, "carries a continue"
    }

ymm says: carries a continue

How to fix:
Write `continue` inside the loop body. Inside a switch, a continue goes on with the
enclosing loop.
    define function main(): {
        for i in 0..5 do: {
            if i === 2: { continue }
            println(i)
        }
    }

To catch it: try: { ... } catch ContinueSignal as e do: { ... }
Caught by ControlFlowError and Error.
Also caught by: ControlFlowError, Error.
)TXT"},
		{"ParseError", R"TXT(ParseError is the parent of every error found while reading the source text, before any
code runs: SyntaxError, IndentationError, UnexpectedTokenError and
UnterminatedLiteralError. ymm reports all of them at once and refuses to run the program
('could not compile'), so a running program can only meet one by compiling text at run
time. ymm raises ParseError itself when none of the specific types fits.

Example:
    define function main(): {
        throw ParseError, "cannot read this text"
    }

ymm says: cannot read this text

How to fix:
Read the line and column ymm points to; the mistake is usually on that line or the one
before it (a missing brace or colon). The specific types below give more detail.

To catch it: try: { ... } catch ParseError as e do: { ... }
Also caught by: Error.
)TXT"},
		{"SyntaxError", R"TXT(SyntaxError means the program breaks a grammar rule: a statement ymm cannot read, such
as `let` without a name, `if` without its colon, or a missing parenthesis. Nothing runs.
ymm prints the line, a marker under the place it gave up, and usually a help line.

Example:
    define function main(): {
        let = 5
    }

ymm says: Expected variable name

How to fix:
Write the statement the way the grammar wants it. `if` and `elif` need a colon before
the brace, and every `{` needs its `}`:
    define function main(): {
        let n = 5
        if n > 3: { println(n) }
    }

To catch it (only possible for text compiled at run time): try: { ... } catch
SyntaxError as e do: { ... }
Also caught by: ParseError, Error.
)TXT"},
		{"IndentationError", R"TXT(IndentationError is declared for inconsistent indentation. y-- blocks are delimited by
braces, not by indentation, so the compiler does not raise it for ordinary source files
and badly aligned lines still run. The type exists so tools and your own code can report
layout problems with a precise name.

Example:
    define function main(): {
        throw IndentationError, "unexpected indent"
    }

ymm says: unexpected indent

How to fix:
Indent consistently for readability (4 spaces here), and keep every `{` matched by a
`}`; that is what the compiler checks.
    define function main(): {
        let n = 1
        if n > 0: {
            println(n)
        }
    }

To catch it: try: { ... } catch IndentationError as e do: { ... }
Also caught by: ParseError, Error.
)TXT"},
		{"UnexpectedTokenError", R"TXT(UnexpectedTokenError is raised by the lexer when a character or token cannot start
anything: a semicolon, a stray symbol, or non-ASCII text outside a string. y-- has no
statement separator, so each statement goes on its own line. The program is not run.

Example:
    define function main(): {
        let x = 1;
    }

ymm says: y-- has no statement separator, so ';' is not allowed

How to fix:
Remove the character. Put each statement on its own line, and put non-ASCII text inside
a string literal.
    define function main(): {
        let x = 1
        println(x)
    }

To catch it: try: { ... } catch UnexpectedTokenError as e do: { ... }
Also caught by: ParseError, Error.
)TXT"},
		{"UnterminatedLiteralError", R"TXT(UnterminatedLiteralError means a string or a comment starts but never ends: the closing
quote is missing before the end of the line or file. ymm points at the opening quote.

Example:
    define function main(): {
        println("abc)
    }

ymm says: string is never closed

How to fix:
Add the closing quote. For text that spans lines, write it as several strings, or use
`\n` inside one string. A quote inside a string needs a backslash.
    define function main(): {
        println("abc")
        println("say \"hi\"")
    }

To catch it: try: { ... } catch UnterminatedLiteralError as e do: { ... }
Also caught by: ParseError, Error.
)TXT"},
		{"RuntimeError", R"TXT(RuntimeError is the parent of nearly every error that happens while a program runs:
NameError, TypeError, ValueError, IndexError and many more. ymm throws a plain
RuntimeError rarely; programs use it to signal a failure that fits no more precise type.
Catching it takes all of those children but not the parse errors.

Example:
    define function main(): {
        throw RuntimeError, "plain"
    }

ymm says: plain

How to fix:
Prefer a specific type: ValueError for a bad value, KeyError for a missing key, your own
class for a domain failure. Catch RuntimeError only when you handle any failure the same
way:
    define function main(): {
        try: {
            println(int("x"))
        } catch RuntimeError as e do: {
            println(e.message)
        }
    }

To catch it: try: { ... } catch RuntimeError as e do: { ... }
Also caught by: Error.
)TXT"},
		{"NameError", R"TXT(NameError means the program used a name that nothing defines in the current scope: a
variable that was never declared with `let`, a misspelling, or a local of another
function. ymm usually warns about this before running (lint undefined-name) and suggests
the closest known name.

Example:
    define function main(): {
        let total = 1
        println(totl)
    }

ymm says: Undefined variable 'totl'

How to fix:
Fix the spelling or declare the name first. Functions do not see the locals of the
function that called them; pass the value as an argument.
    define function main(): {
        let total = 1
        println(total)
    }

To catch it: try: { ... } catch NameError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"UnboundLocalError", R"TXT(UnboundLocalError is a NameError for a local that exists but has not received a value
yet. The interpreter does not produce it today: reading a name before its `let` gives a
NameError, and a `let` inside an unexecuted branch does not exist afterwards. The type
is available for your own code and for future checks.

Example:
    define function main(): {
        throw UnboundLocalError, "'y' is read before it is assigned"
    }

ymm says: 'y' is read before it is assigned

How to fix:
Declare the variable before the branch and assign inside it:
    define function main(): {
        let y = 0
        if 1 > 5: { y = 2 }
        println(y)
    }

To catch it: try: { ... } catch UnboundLocalError as e do: { ... }
Also caught by: NameError, RuntimeError, Error.
)TXT"},
		{"AttributeError", R"TXT(AttributeError means an object has no field or method with that name. Typical causes: a
typo, a field never created with `let self.name`, or a method called on the wrong kind
of value. ymm names the type and suggests close names.

Example:
    define class P: {
        #public:
            define function __construct__(): { let self.x = 1 }
        #protected:
        #private:
    }
    define function main(): {
        let p = P()
        println(p.y)
    }

ymm says: Instance of 'P' has no attribute 'y'

How to fix:
Use the field that exists, or create the field in the constructor with `let self.y =
...`. To test first, use `x is SomeClass` or give the class a method that answers the
question.

To catch it: try: { ... } catch AttributeError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"AccessError", R"TXT(AccessError means a private or protected member was used from where it is not allowed.
Fields and methods declared under #private are visible inside the class only; #protected
ones inside the class and its subclasses; #public ones everywhere. The access of a
member is fixed when it is declared.

Example:
    define class Wallet: {
        #public:
            define function __construct__(cash): { let private self.cash = cash }
        #protected:
        #private:
    }
    define function main(): {
        let w = Wallet(5)
        println(w.cash)
    }

ymm says: Cannot access private field 'cash' of 'Wallet'

How to fix:
Give the class a public method that returns the value, and call that. Or declare the
member public if outside code is meant to use it.
        define function balance(): { return self.cash }   ~ in #public:

To catch it: try: { ... } catch AccessError as e do: { ... }
Also caught by: AttributeError, RuntimeError, Error.
)TXT"},
		{"TypeError", R"TXT(TypeError means a value has the wrong type for the operation: arithmetic on text,
ordering unrelated types, calling something that is not a function, or assigning a value
of another type to a variable locked with `:=` or a type annotation. The message names
both types.

Example:
    define function main(): {
        println("a" - 1)
    }

ymm says: Unsupported operand types for -: string() and int()

How to fix:
Convert first with int(), float() or string(), or fix the value that has the wrong type.
To join text and numbers use an f-string.
    define function main(): {
        let n = 3
        println(f"a{n}")
        println(int("5") - 1)
    }

To catch it: try: { ... } catch TypeError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"NotCallableError", R"TXT(NotCallableError is the TypeError for calling a value that is not a function. Catching
TypeError covers it too.

Example:
    define function main(): {
        let n = 5
        println(n(2))
    }

ymm says: Object is not callable: int()

How to fix:
Remove the call parentheses, or store a function in the variable. A variable holds a
function when it is a lambda or a function name.
    define function main(): {
        let double = define lambda function(x): { return x * 2 }
        println(double(2))
    }

To catch it: try: { ... } catch NotCallableError as e do: { ... }
Also caught by: TypeError, RuntimeError, Error.
)TXT"},
		{"ArgumentError", R"TXT(ArgumentError is the parent of the three mistakes in calling a function:
MissingArgumentError, TooManyArgumentsError and UnknownArgumentError. ymm raises it
itself when a built-in function rejects its arguments, for example the wrong count.

Example:
    define function main(): {
        println(length(1, 2))
    }

ymm says: length() takes at most 1 argument

How to fix:
Call the function with the arguments it documents. Check the parameter list of your own
functions with the definition.
    define function main(): {
        println(length([1, 2]))
    }

To catch it: try: { ... } catch ArgumentError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"MissingArgumentError", R"TXT(MissingArgumentError means a call left out a parameter that has no default value. The
message names the first missing parameter. ymm's linter also warns when a call matches
no definition (lint argument-count).

Example:
    define function add(a, b): { return a + b }
    define function main(): {
        println(add(1))
    }

ymm says: Missing required argument 'b'

How to fix:
Pass every argument, or give the parameter a default value:
    define function add(a, b = 0): { return a + b }

To catch it: try: { ... } catch MissingArgumentError as e do: { ... }
Also caught by: ArgumentError, RuntimeError, Error.
)TXT"},
		{"TooManyArgumentsError", R"TXT(TooManyArgumentsError means a call passed more arguments than the function has
parameters. A function that should accept any number takes `*args`. The same error
appears when a class without a constructor is called with arguments.

Example:
    define function add(a, b): { return a + b }
    define function main(): {
        println(add(1, 2, 3))
    }

ymm says: Too many arguments: 'add' takes 2 but 3 were given

How to fix:
Remove the extra argument, or add a parameter. For any number of arguments collect them
with `*`:
    define function add(*nums): {
        let total = 0
        for n in nums do: { total += n }
        return total
    }

To catch it: try: { ... } catch TooManyArgumentsError as e do: { ... }
Also caught by: ArgumentError, RuntimeError, Error.
)TXT"},
		{"UnknownArgumentError", R"TXT(UnknownArgumentError means a call used a keyword argument (`name = value`) that names no
parameter of the function. Usually a spelling mistake in the keyword.

Example:
    define function add(a, b): { return a + b }
    define function main(): {
        println(add(1, 2, c = 3))
    }

ymm says: Unknown keyword argument 'c' for 'add'

How to fix:
Use the real parameter name, or accept extra keywords with `**kwargs` in the definition:
    define function add(a, b, **extra): { return a + b }

To catch it: try: { ... } catch UnknownArgumentError as e do: { ... }
Also caught by: ArgumentError, RuntimeError, Error.
)TXT"},
		{"ValueError", R"TXT(ValueError means a value has the right type but its content is invalid for the
operation: converting text that is not a number, taking the square root of a negative
number, looking up an item that is not in a list, or asking for the max of an empty
collection.

Example:
    define function main(): {
        println(int("12abc"))
    }

ymm says: Invalid literal for int(): '12abc'

How to fix:
Check the value before using it, or catch the error and use a fallback:
    define function main(): {
        try: {
            println(int("12abc"))
        } catch ValueError as e do: {
            println(e.message)
        }
    }

To catch it: try: { ... } catch ValueError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"EmptyContainerError", R"TXT(EmptyContainerError means an operation needs at least one element but the container is
empty, such as pop() on an empty list. Note that min() and max() of an empty collection
currently raise a plain ValueError.

Example:
    define function main(): {
        let xs = []
        println(xs.pop())
    }

ymm says: pop from empty list

How to fix:
Test the container first:
    define function main(): {
        let xs = []
        if length(xs) > 0: { println(xs.pop()) }
    }

To catch it: try: { ... } catch EmptyContainerError as e do: { ... }
Also caught by: ValueError, RuntimeError, Error.
)TXT"},
		{"FormatError", R"TXT(FormatError means a format string or format spec is malformed or does not fit the value,
as in an f-string field `{x:q}` or `{name:.2f}` applied to text. The spec after the
colon follows the usual rules: width, alignment, precision and a type letter.

Example:
    define function main(): {
        let x = 3
        println(f"{x:q}")
    }

ymm says: Invalid format specifier 'q': format code 'q' cannot be used with an integer

How to fix:
Use a spec that fits the value: `d` or `,` for ints, `.2f` or `%` for floats, `>10` for
width and alignment.
    define function main(): {
        let x = 3.14159
        println(f"{x:.2f}")
    }

To catch it: try: { ... } catch FormatError as e do: { ... }
Also caught by: ValueError, RuntimeError, Error.
)TXT"},
		{"EncodingError", R"TXT(EncodingError means text could not be encoded or decoded, for example a byte string that
is not valid in the requested encoding. Built-in code rarely raises it; throw it from
your own conversion code when input is malformed.

Example:
    define function main(): {
        throw EncodingError, "invalid byte at position 3"
    }

ymm says: invalid byte at position 3

How to fix:
Decode with the encoding the data really uses, and catch the error where you read
external data:
    define function main(): {
        try: {
            throw EncodingError, "bad bytes"
        } catch EncodingError as e do: {
            println(e.message)
        }
    }

To catch it: try: { ... } catch EncodingError as e do: { ... }
Also caught by: ValueError, RuntimeError, Error.
)TXT"},
		{"ConstError", R"TXT(ConstError means a const value was changed. Variables declared `let const` cannot be
assigned again, and a const list, dict or set cannot be changed by mutating methods such
as append. Copies of a const container keep their inner containers const.

Example:
    define function main(): {
        let const n = 1
        n = 2
    }

ymm says: Cannot assign to const variable

How to fix:
Drop `const` if the value must change, or make a changed copy and use that:
    define function main(): {
        let const xs = [1, 2]
        let ys = $xs
        ys.append(3)
        println(ys)
    }

To catch it: try: { ... } catch ConstError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"MutationError", R"TXT(MutationError means a container was changed while it could not be: assigning to an
element of a tuple, or of another object that does not support item assignment. Tuples
are fixed once created. (Calling append on a const list raises ConstError.)

Example:
    define function main(): {
        let t = (1, 2, 3)
        t[0] = 9
        println(t)
    }

ymm says: Tuple object does not support item assignment

How to fix:
Use a list when the elements change, or build a new tuple:
    define function main(): {
        let xs = [1, 2, 3]
        xs[0] = 9
        let t = (9, 2, 3)
        println(xs)
        println(t)
    }

To catch it: try: { ... } catch MutationError as e do: { ... }
Also caught by: ConstError, RuntimeError, Error.
)TXT"},
		{"OwnershipError", R"TXT(OwnershipError means a value was used after its owner gave it up, or an ownership rule
was broken: a reference `@` taken of something that is not a variable, element or field,
or a loop over the keys of a dict by reference. ymm reports these when it compiles the
program.

Example:
    define function main(): {
        let r = @5
    }

ymm says:
    Cannot take reference of non-lvalue (only variables, list/dict elements and
    properties can be referenced)

How to fix:
Take a reference only of a name or element. If you need an independent value, copy with
`$`. A reference to a deleted variable reads as NoType; do not use it afterwards.
    define function main(): {
        let n = 5
        let r = @n
        r += 1
        println(n)
    }

To catch it: try: { ... } catch OwnershipError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"LookupError", R"TXT(LookupError is the parent of IndexError and KeyError: a key or index does not exist.
Catch it to handle a failed lookup in lists and dicts with one clause. ymm raises a
plain LookupError only when your code throws one.

Example:
    define function main(): {
        throw LookupError, "no such entry"
    }

ymm says: no such entry

How to fix:
Check with `is in` before indexing, or catch LookupError around code that may use a list
or a dict:
    define function main(): {
        let d = {"a": 1}
        try: {
            println(d["b"])
        } catch LookupError as e do: {
            println(e.message)
        }
    }

To catch it: try: { ... } catch LookupError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"IndexError", R"TXT(IndexError means an index is outside the list, string or tuple. Valid indexes run from 0
to length-1, and negative indexes count from the end (-1 is the last element).

Example:
    define function main(): {
        let xs = [1, 2]
        println(xs[5])
    }

ymm says: List index out of range

How to fix:
Check the length first, or use a valid index:
    define function main(): {
        let xs = [1, 2]
        if 5 < length(xs): { println(xs[5]) }
        println(xs[-1])
    }

To catch it: try: { ... } catch IndexError as e do: { ... }
Also caught by: LookupError, RuntimeError, Error.
)TXT"},
		{"KeyError", R"TXT(KeyError means a dictionary has no entry for the key. Reading a missing key is an error;
writing to it creates the entry.

Example:
    define function main(): {
        let d = {"a": 1}
        println(d["b"])
    }

ymm says: Key not found: b

How to fix:
Test the key with `is in`, or store it before reading:
    define function main(): {
        let d = {"a": 1}
        if "b" is in d: { println(d["b"]) }
        d["b"] = 2
    }

To catch it: try: { ... } catch KeyError as e do: { ... }
Also caught by: LookupError, RuntimeError, Error.
)TXT"},
		{"RangeError", R"TXT(RangeError means a number is outside the allowed range: a limit of the language or of a
function's argument. ymm raises it for internal limits such as too many default values.
Throw it from your own functions to reject numbers outside a valid interval.

Example:
    define function main(): {
        throw RangeError, "percent must be 0 to 100"
    }

ymm says: percent must be 0 to 100

How to fix:
Check the argument in the function and give a clear message:
    define function percent(n): {
        if n < 0 | n > 100: { throw RangeError, "percent must be 0 to 100" }
        return n
    }

To catch it: try: { ... } catch RangeError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"AssertionError", R"TXT(AssertionError means an `assert` statement failed. `assert cond, "message"` checks a
condition that must hold at that point; the optional message goes into the error. Use it
for conditions that indicate a bug, not for input that can be wrong.

Example:
    define function main(): {
        assert 1 > 2, "math broke"
    }

ymm says: math broke

How to fix:
Find why the condition is false and correct the code before the assert. For invalid user
input, test it with `if` and throw a ValueError instead.
    define function main(): {
        let n = 3
        assert n > 2, "n must be above 2"
    }

To catch it: try: { ... } catch AssertionError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"RecursionError", R"TXT(RecursionError means the call stack grew too deep: a function called itself (directly or
through others) more than 20000 times without finishing. This almost always means the
recursion has no base case, or the base case is never reached.

Example:
    define function f(n): { return f(n + 1) }
    define function main(): {
        println(f(0))
    }

ymm says:
    Maximum recursion depth exceeded (20000 nested calls). Check the base case of the
    recursive function.

How to fix:
Give the function a case that returns without recursing, and move the arguments towards
it. For very deep problems use a loop, or raise the limit: `ymm --max-depth 100000 file.ymm`, a
"max_call_depth" entry in ymm.json next to the program, or the environment variable
YMM_MAX_DEPTH (compiled native programs read only YMM_MAX_DEPTH). The default is 20000.
    define function count(n): {
        if n >= 10: { return n }
        return count(n + 1)
    }

To catch it: try: { ... } catch RecursionError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"ReferenceError", R"TXT(ReferenceError means a reference cannot be used. In y-- a reference made with `@` names
a variable, a list element, a dictionary entry or an object field. When what it names no longer
exists (the list got shorter, was cleared or replaced, the key or field was deleted, the variable
went out of scope) the reference is dead, and reading or writing it raises ReferenceError. A
reference does not keep the list or dict it points into alive.

Example:
    define function main(): {
        let xs = [1, 2, 3]
        let r = @xs[2]
        xs.pop()
        println(r)
    }

ymm says: the reference is dead: the element, field, key or variable it pointed to no longer exists

How to fix:
Do not use a reference after the thing it names is gone, or take a new reference after the change.
    define function main(): {
        let xs = [1, 2, 3]
        xs.pop()
        let r = @xs[1]
        println(r)
    }

To catch it: try: { ... } catch ReferenceError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"NullReferenceError", R"TXT(NullReferenceError means a null reference was dereferenced: a value that stands for
'nothing' was used as if it held an object. In y-- a missing value is `None`; operations
on it raise TypeError or AttributeError. Throw this type when your code decides that a
missing object is the cause.

Example:
    define function main(): {
        throw NullReferenceError, "owner is None"
    }

ymm says: owner is None

How to fix:
Test for None before use:
    define function name_of(owner): {
        if owner === None: { throw NullReferenceError, "owner is None" }
        return owner.name
    }

To catch it: try: { ... } catch NullReferenceError as e do: { ... }
Also caught by: ReferenceError, RuntimeError, Error.
)TXT"},
		{"NotImplementedError", R"TXT(NotImplementedError marks a feature or method that is not written yet. Use it in a
base-class method that subclasses must override, or as a placeholder while a program is
built. ymm does not raise it by itself for user code.

Example:
    define function main(): {
        throw NotImplementedError, "todo"
    }

ymm says: todo

How to fix:
Write the body, or override the method in the subclass. A base-class method keeps the
throw:
    define class Shape: {
        #public:
            define function area(): { throw NotImplementedError, "area" }
        #protected:
        #private:
    }

To catch it: try: { ... } catch NotImplementedError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"InvalidStateError", R"TXT(InvalidStateError means an object is not in a state that allows the call: reading from
something not yet opened, a second start of a finished job. ymm does not raise it for
built-in values; throw it from your own classes when a method is called at the wrong
time.

Example:
    define function main(): {
        throw InvalidStateError, "closed"
    }

ymm says: closed

How to fix:
Check the state in the method and give a message that names what to do first. Keep a
field such as `self.open` and test it:
        define function send(msg): {
            if !self.open: { throw InvalidStateError, "connection is closed" }
        }

To catch it: try: { ... } catch InvalidStateError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"ImportError", R"TXT(ImportError is the parent of the three module-loading failures: ModuleNotFoundError,
CircularImportError and InvalidImportError. Catch it to handle any failed import in one
clause. ymm raises a plain ImportError only when your code throws one.

Example:
    define function main(): {
        throw ImportError, "cannot load plugin"
    }

ymm says: cannot load plugin

How to fix:
Fix the cause named by the specific child type. To make an import optional, catch the
parent around the code that needs the module.

To catch it: try: { ... } catch ImportError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"ModuleNotFoundError", R"TXT(ModuleNotFoundError means no module with that name or path exists. Standard modules
(Math, Os, Time, ...) are imported by name; your own files by a path string, relative to
the directory the program is run from. ymm suggests a close name when it can.

Example:
    import "nothere.ymm"
    define function main(): { }

ymm says: Module file not found: nothere.ymm

How to fix:
Check the spelling, the case of the name, and the directory you run ymm from. Use a path
that exists:
    import "helpers.ymm"
    import Math

To catch it: try: { ... } catch ModuleNotFoundError as e do: { ... }
Also caught by: ImportError, RuntimeError, Error.
)TXT"},
		{"CircularImportError", R"TXT(CircularImportError means modules import each other in a cycle: a imports b while b
imports a. A module cannot import one that is still being loaded.

Example:
    ~ a.ymm
    import "b.ymm"
    ~ b.ymm
    import "a.ymm"

ymm says: Circular import detected: b.ymm

How to fix:
Move the shared code to a third module that both import, or pass what the other needs as
an argument.
    ~ a.ymm and b.ymm
    import "shared.ymm"

To catch it: try: { ... } catch CircularImportError as e do: { ... }
Also caught by: ImportError, RuntimeError, Error.
)TXT"},
		{"InvalidImportError", R"TXT(InvalidImportError means an import statement names something the module does not
provide: `import Nope from "mod.ymm"` where mod.ymm defines no Nope.

Example:
    import Nope from "mod_a.ymm"   ~ mod_a.ymm defines only hi()
    define function main(): { }

ymm says: Module 'mod_a.ymm' does not export 'Nope'

How to fix:
Import a name the module really defines, or import the whole module:
    import hi from "mod_a.ymm"

To catch it: try: { ... } catch InvalidImportError as e do: { ... }
Also caught by: ImportError, RuntimeError, Error.
)TXT"},
		{"ModuleError", R"TXT(ModuleError means a `#module` file was used as something else: run or built as a program (a module is imported by programs), or one of its `#private:` names was used from another file.

Example:
    ~ geometry.ymm starts with #module
    ymm geometry.ymm

ymm says: this file is a module ('#module'): it cannot be run as a program

How to fix:
Import the module from a program and run that program. For a private name, use the module's public names, or move the name above `#private:`.

To catch it: try: { ... } catch ModuleError as e do: { ... }
Also caught by: ImportError, RuntimeError, Error.
)TXT"},
		{"IOError", R"TXT(IOError is the parent of failures when reading or writing outside the program:
FileNotFoundError, PermissionError, EOFError and FileClosedError. Catch it to handle any
such failure with one clause.

Example:
    define function main(): {
        throw IOError, "disk is full"
    }

ymm says: disk is full

How to fix:
Catch IOError around file work and report the file name; check Os.Exists first when a
missing file is normal.
    import Os
    define function main(): {
        try: {
            println(Os.FileSize("data.txt"))
        } catch IOError as e do: {
            println(e.message)
        }
    }

To catch it: try: { ... } catch IOError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"FileNotFoundError", R"TXT(FileNotFoundError means a file or folder does not exist. The functions of the Os module
and FileStream raise it for a path that is not there. Paths are relative to the
directory the program is run from.

Example:
    import Os
    define function main(): {
        println(Os.FileSize("nope.txt"))
    }

ymm says: cannot access 'nope.txt': No such file or directory

How to fix:
Check the path, or test with Os.Exists before use:
    import Os
    define function main(): {
        if Os.Exists("nope.txt", "x"): { println(Os.FileSize("nope.txt")) }
    }

To catch it: try: { ... } catch FileNotFoundError as e do: { ... }
Also caught by: IOError, RuntimeError, Error.
)TXT"},
		{"PermissionError", R"TXT(PermissionError means the program may not access a file: it cannot create, read or write
it. The operating system refused. Typical causes are a protected folder or a file owned
by another user.

Example:
    import Os
    define function main(): {
        Os.Make("/proc", "x")
    }

ymm says: cannot create file '/proc/x': Permission denied

How to fix:
Use a folder you may write to, or change the permissions outside the program.
    import Os
    define function main(): {
        Os.Make(".", "x.txt")
    }

A file handle can also refuse by itself: one opened with FileStream.Direction.READ cannot be
written ("file was not opened for writing"), one opened with WRITE cannot be read. Open it
with READ_WRITE, or leave the direction out (read and write). Permissions of a file are read
and changed with f.permissions() (a FileStream.Permission object: println shows rw-r--r--, to_octal()
gives 0o644) and f.set_permissions(FileStream.Permission.OWNER_READ, ...), which also takes an octal
number such as 0o644 or a Permission(0o644). Permission bits go from 0 to 0o7777 (the setuid, setgid and
sticky bits are Permission.SETUID, SETGID and STICKY).

To catch it: try: { ... } catch PermissionError as e do: { ... }
Also caught by: IOError, RuntimeError, Error.
)TXT"},
		{"EOFError", R"TXT(EOFError means input ended early: a read hit the end of the input before it got what it
needed. input() on a closed or empty stdin returns None today, so ymm does not raise it
from there; throw it from your own reading code.

Example:
    define function main(): {
        throw EOFError, "input ended before the number"
    }

ymm says: input ended before the number

How to fix:
Test the result of input() for None before use:
    define function main(): {
        let line = input()
        if line === None: { throw EOFError, "no more input" }
        println(line)
    }

To catch it: try: { ... } catch EOFError as e do: { ... }
Also caught by: IOError, RuntimeError, Error.
)TXT"},
		{"FileClosedError", R"TXT(FileClosedError means a file object was used after close(). Every operation on the
closed file raises it.

Example:
    import FileStream
    import Os
    define function main(): {
        Os.Make(".", "tmp_out.txt")
        let f = FileStream.open("tmp_out.txt")
        f.close()
        f.write("x")
    }

ymm says: Cannot perform operation on closed file

close() is optional: a file closes by itself when the last variable that holds it goes away
(the end of the function that opened it, or the variable set to None). Only an explicit
close(), or remove(), makes the handle unusable while it is still reachable.

How to fix:
Close the file after the last use, or open it again:
    import FileStream
    import Os
    define function main(): {
        Os.Make(".", "tmp_out.txt")
        let f = FileStream.open("tmp_out.txt")
        f.write("x")
        f.close()
    }

To catch it: try: { ... } catch FileClosedError as e do: { ... }
Also caught by: IOError, RuntimeError, Error.
)TXT"},
		{"MathError", R"TXT(MathError is the parent of arithmetic failures: DivisionByZeroError, OverflowError,
UnderflowError and DomainError. Catch it to handle any numeric failure with one clause.

Example:
    define function main(): {
        throw MathError, "result is not defined"
    }

ymm says: result is not defined

How to fix:
Check the inputs of the computation, or catch MathError around it:
    define function main(): {
        try: {
            println(10 / int("0"))
        } catch MathError as e do: {
            println(e.message)
        }
    }

To catch it: try: { ... } catch MathError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"DivisionByZeroError", R"TXT(DivisionByZeroError means a number was divided by zero with `/`, `//` or `%`. ymm also
warns when it sees a literal zero divisor (lint division-by-zero).

Example:
    define function main(): {
        let z = 0
        println(10 / z)
    }

ymm says: Division by zero

How to fix:
Test the divisor first:
    define function main(): {
        let z = 0
        if z !== 0: { println(10 / z) }
    }

To catch it: try: { ... } catch DivisionByZeroError as e do: { ... }
Also caught by: MathError, RuntimeError, Error.
)TXT"},
		{"OverflowError", R"TXT(OverflowError means a result is too large to represent. Plain integers grow into BigInt
automatically, but a variable locked as `int()` or declared with `:=` cannot: adding
past the 64-bit limit raises a TypeError ('Cannot change type of locked variable')
today. Throw OverflowError from your own bounded arithmetic.

Example:
    define function main(): {
        throw OverflowError, "too big"
    }

ymm says: too big

How to fix:
Fixed-width numbers (int8 .. uint64, byte) raise it as soon as a result does not fit the
type: `uint8(200) + uint8(56)` is "uint8 overflow: 200 + 56 does not fit uint8 (0 to 255)",
and so are `uint8(300)`, `-uint8(1)` and `uint8(1) << 8`. They never wrap and never become a
BigInt by themselves. Only a variable declared `T | bigint` (`let x: uint8 | bigint = 250`)
widens step by step (uint8, uint16, uint32, uint64, then BigInt) instead of raising.

Use an unlocked `let` so the value can become a BigInt, or check the size first:
    define function main(): {
        let x = 9223372036854775807
        x = x + 1
        println(x)
    }

To catch it: try: { ... } catch OverflowError as e do: { ... }
Also caught by: MathError, RuntimeError, Error.
)TXT"},
		{"UnderflowError", R"TXT(UnderflowError means a result is too small to represent. ymm raises it only for an
internal condition (a stack with too few values); no ordinary arithmetic reaches it.
Throw it from your own code for values that round to zero when that is a failure.

Example:
    define function main(): {
        throw UnderflowError, "value too small to keep"
    }

ymm says: value too small to keep

How to fix:
Scale the numbers, or test for the lower limit before dividing.
    define function scale(x): {
        if x < 0.000001: { throw UnderflowError, "too small" }
        return x
    }

To catch it: try: { ... } catch UnderflowError as e do: { ... }
Also caught by: MathError, RuntimeError, Error.
)TXT"},
		{"DomainError", R"TXT(DomainError means a math function got an argument outside its domain, such as the
logarithm of zero. The Math functions of ymm currently raise a ValueError for bad
arguments (Math.Sqrt(-1) gives 'argument cannot be negative'); DomainError is for your
own functions.

Example:
    define function main(): {
        throw DomainError, "log of a non-positive number"
    }

ymm says: log of a non-positive number

How to fix:
Check the argument first:
    import Math
    define function safe_log(x): {
        if x <= 0: { throw DomainError, "x must be positive" }
        return Math.Log(x)
    }

To catch it: try: { ... } catch DomainError as e do: { ... }
Also caught by: MathError, RuntimeError, Error.
)TXT"},
		{"CastError", R"TXT(CastError means a value cannot be converted to the requested type. The conversion
functions int(), float() and string() currently raise TypeError for a value of the wrong
kind and ValueError for bad text, so this type comes from your own code.

Example:
    define function main(): {
        throw CastError, "cannot read 'x' as a color"
    }

ymm says: cannot read 'x' as a color

How to fix:
Validate before converting, and catch TypeError and ValueError for the built-ins:
    define function main(): {
        try: {
            println(int([1]))
        } catch TypeError as e do: {
            println(e.message)
        }
    }

To catch it: try: { ... } catch CastError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"IteratorError", R"TXT(IteratorError means iteration failed or ended: advancing an iterator that has no more
values. The for loops of y-- stop by themselves, so ymm rarely raises it. Throw it from
your own iterator, for example from a `__traverse__` method.

Example:
    define function main(): {
        throw IteratorError, "no more values"
    }

ymm says: no more values

How to fix:
Use a for loop, which stops at the end by itself:
    define function main(): {
        for x in [1, 2] do: { println(x) }
    }

To catch it: try: { ... } catch IteratorError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"TimeoutError", R"TXT(TimeoutError means an operation took too long. Built-in code does not raise it; throw it
from your own loop when a limit is exceeded, for example by comparing Time functions
with a deadline.

Example:
    define function main(): {
        throw TimeoutError, "no answer after 5 seconds"
    }

ymm says: no answer after 5 seconds

How to fix:
Check elapsed time inside the loop that waits, and throw when it passes the limit.

To catch it: try: { ... } catch TimeoutError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"ClosedError", R"TXT(ClosedError means a channel was used after it was closed: send on a closed channel, or
recv on a channel that is closed and has nothing left in it. A `for v in ch do:` loop ends
quietly at that point instead.

Example:
    define function main(): {
        let ch = Channel[int](1)
        ch.close()
        ch.send(1)
    }

ymm says: channel is closed

How to fix:
Check `ch.is_closed()`, or loop with `for v in ch do:` so the end of the data ends the loop.

To catch it: try: { ... } catch ClosedError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"TransferError", R"TXT(TransferError means a value cannot cross a task boundary: `spawn`, `Channel.send`, a task result.
A reference (`@x`) to a local, a closure that captures by reference, a FileStream and a
frozen value holding an object with __destruct__ or __copy__ never cross. Everything else is
copied for the receiving task; `let const` values and sync objects (Channel, Mutex, Atomic,
Task) are shared.

Example:
    define function main(): {
        let items = [1, 2, 3]
        spawn<<@items>>: { items.append(4) }
    }

ymm says: cannot capture 'items' by reference into a task: it is a list; ...

How to fix:
Capture the value (`spawn<<items>>: ...`) to give the task its own copy, capture a `let const` value
with `@const`, or share a Mutex[T] / Channel[T] / Atomic[T] instead.

To catch it: try: { ... } catch TransferError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"DeadlockError", R"TXT(DeadlockError means no task can ever run again: a join or lock cycle among known tasks, or
every task is blocked and nothing (timer, I/O) can wake any of them. It is raised in the task
that would close the cycle, or in the main task.

Example:
    define function main(): {
        let ch = Channel[int](1)
        ch.recv()
    }

ymm says: all tasks are blocked and no timer, I/O or thread can wake them: main (line 3) in Channel.recv

How to fix:
Make sure somebody sends (or closes the channel), or give the wait a timeout: ch.recv(timeout: 1.0).

To catch it: try: { ... } catch DeadlockError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"TaskFailedError", R"TXT(TaskFailedError is what `join()` raises when the task failed with an error that cannot cross a task
boundary (its fields hold a closure that captures by reference, for example). The original class
is lost; the message names it. In a strict file `join()` raises it as well when the task was cancelled
and has a result type: a cancelled `Task[int]` has no int to give (a `-> None` task just ends).

Example:
    task 'task 1' failed with MyErr
    task 'task 1' was cancelled: it has no result

How to fix:
Do not store references or by-reference closures in the fields of an error that leaves a task. Join a task
that may be cancelled inside a `try`, or ask `t.cancelled()` first.

To catch it: try: { ... } catch TaskFailedError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"AggregateError", R"TXT(AggregateError is raised at the end of a scope when several tasks started in it failed. `e.errors` is
the list of the errors, in the order the tasks were spawned. One failure is raised as itself.

Example:
    define function main(): {
        try: {
            let _a = spawn failing(1)
            let _b = spawn failing(2)
        } catch AggregateError as e do: {
            println(length(e.errors))
        }
    }

How to fix:
Handle the errors of the tasks (`t.join()` raises a task own error) or catch AggregateError around the scope.

To catch it: try: { ... } catch AggregateError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"CancelledError", R"TXT(CancelledError is delivered to a task that was cancelled (`t.cancel()`, or its scope ended by an error)
at its next wait or loop turn. It is NOT an Error: `catch Error` does not see it, only
`catch CancelledError` and `finally` do. Cancellation is sticky: a task that caught it gets it again at
its next wait. Cleanup (finally, the body of `catch CancelledError`) may block.

Example:
    define function main(): {
        let ch = Channel[int](1)
        let t = spawn<<@ch>>: { ch.recv() }
        yield()
        t.cancel()
        println(t.join())
    }

ymm says: None (the cancelled task ended quietly; in a strict file `join()` raises TaskFailedError when the task has a result type)

How to fix:
Let it unwind (do cleanup in `finally`), or catch it only to stop cleanly and return.

To catch it: try: { ... } catch CancelledError as e do: { ... }
Not caught by: Error.
)TXT"},
		{"DeadlineError", R"TXT(DeadlineError is a CancelledError that a task gets when the deadline set with `t.cancel_after(seconds)` passes
before the task ended. It is not an Error either: `catch Error` does not see it; `catch DeadlineError` sees only deadlines,
`catch CancelledError` sees deadlines and manual cancels. (`TimeoutError`, which Channel timeouts raise, is an ordinary
Error and unrelated.) Like any cancellation it is sticky, and cleanup (finally, the body of the catch) may block.

Example:
    define function main(): {
        let t = spawn<<>>: {
            try: { sleep(10) } catch DeadlineError do: { println("deadline") }
        }
        t.cancel_after(0.1)
        t.join()
        println(t.timed_out())
    }

ymm says: deadline, then true

How to fix:
Let it unwind, or catch it to clean up. Raise the deadline, or make the work faster.

To catch it: try: { ... } catch DeadlineError as e do: { ... }
Also caught by: CancelledError. Not caught by: Error.
)TXT"},
		{"SocketError", R"TXT(SocketError is an IOError that the Socket library raises when a network call fails: a connection that is refused or reset, a host name
that cannot be found, an address already in use, a TLS handshake that fails. `e.code` is the system's error number (errno, 0 when there is none, for example for a TLS
failure) and `e.message` its text. A call that runs out of its time (`timeout:`, `set_timeout`) raises TimeoutError, a task that is cancelled gets CancelledError.

Example:
    import Socket
    define function main(): {
        try: { Socket.connect_tcp("127.0.0.1", 1) } catch SocketError as e do: { println("refused", e.code) }
    }

ymm says: refused 111 (on Linux, when nothing listens on that port)

How to fix:
Check the address and port, that the server runs, and the firewall. Retry a connection that was reset.

To catch it: try: { ... } catch SocketError as e do: { ... }
Also caught by: IOError, RuntimeError, Error.
)TXT"},
		{"ThreadAffinityError", R"TXT(ThreadAffinityError is an FFIError that means a foreign function was called from a thread other than the one it is pinned to. An `extern` block that runs inside a
`Thread.start` thread opens its library there: the functions it declares belong to that thread (some C libraries, such as OpenGL or audio back ends, only work on the thread that
created their context). The thread, and the tasks it spawns, may call them; the main program and every other thread get this error. An `extern` block outside any thread is not
pinned.

Example:
    define function open_lib() -> function: {
        extern "m": { define function cos(x: float64) -> float64 }
        return cos
    }
    define function main(): {
        let t = Thread.start(open_lib)
        let f = t.join()
        f(0.0)
    }

ymm says: ThreadAffinityError: extern cos() was opened in thread 1 and is pinned to it; it was called from main

The names count every `Thread.start` and `spawn` of the run in the order they were started (`thread 1`, `task 2`, ... as in the traces of failed tasks); `main` is the main program.
Two `extern` blocks with the same text bind the same declaration: it names all the threads that ran one ("opened in thread 1 and thread 2").

How to fix:
Call the function from the thread that opened it (do the work there and send the result through a Channel), or move the `extern` block out of the thread so it is not pinned.

To catch it: try: { ... } catch ThreadAffinityError as e do: { ... }
Also caught by: FFIError, SystemError, RuntimeError, Error.
)TXT"},
		{"MemoryError", R"TXT(MemoryError means memory ran out or a size limit was passed. ymm raises it for absurd
sizes, such as repeating a string so many times the result cannot exist, and when one
chunk would need more than 65535 constants.

Example:
    define function main(): {
        let s = "ab" * 100000000000
    }

ymm says: String repetition too large

How to fix:
Use smaller sizes, build the result in pieces, or process data in chunks. Check the size
before the operation.
    define function main(): {
        let s = "ab" * 1000
        println(length(s))
    }

To catch it: try: { ... } catch MemoryError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"SystemError", R"TXT(SystemError is the parent of failures reported by the operating system: OSError,
EnvironmentError and SignalError. Catch it to handle any of them with one clause.

Example:
    define function main(): {
        throw SystemError, "the system call failed"
    }

ymm says: the system call failed

How to fix:
Read the message, which carries the system's wording. Retry, or report the failure.

To catch it: try: { ... } catch SystemError as e do: { ... }
Also caught by: RuntimeError, Error.
)TXT"},
		{"OSError", R"TXT(OSError means an operating system call failed in a way no more specific type covers.
Built-in code raises the IOError family for files; throw OSError for other system calls
in your own code.

Example:
    define function main(): {
        throw OSError, "cannot start the process"
    }

ymm says: cannot start the process

How to fix:
Check the command and the permissions. Os.Console returns the exit status of a command
so you can test it.

To catch it: try: { ... } catch OSError as e do: { ... }
Also caught by: SystemError, RuntimeError, Error.
)TXT"},
		{"EnvironmentError", R"TXT(EnvironmentError means an environment variable is missing or invalid, or the
interpreter's environment is wrongly set up. ymm raises it itself when an internal link
(for example the import resolver) is not set up.

Example:
    define function main(): {
        throw EnvironmentError, "HOME is not set"
    }

ymm says: HOME is not set

How to fix:
Set the variable before starting ymm, or give your program a default:
    ~ Os.SetEnv(name, value) sets a variable for the program

To catch it: try: { ... } catch EnvironmentError as e do: { ... }
Also caught by: SystemError, RuntimeError, Error.
)TXT"},
		{"FFIError", R"TXT(FFIError means a foreign function could not be declared, loaded or called: the program was built without libffi, an extern signature is wrong, a callback came from a thread that does not own the interpreter, or the runtime refused an unsafe request (Ffi.free of memory that Ffi.alloc did not return). A library or symbol that cannot be found is an ImportError instead.

Example:
    import Ffi
    Ffi.free(Ffi.alloc(8))
    Ffi.free(Ffi.null)

ymm says: nothing: freeing a null pointer is allowed; Ffi.free(Ffi.offset(p, 1)) raises FFIError

How to fix:
Check the declaration against the C header, and free only what Ffi.alloc returned.

To catch it: try: { ... } catch FFIError as e do: { ... }
Also caught by: SystemError, RuntimeError, Error.
)TXT"},
		{"SignalError", R"TXT(SignalError means the process received a signal, such as an interrupt from the keyboard.
Built-in code does not raise it from y-- code; throw it from your own handlers.

Example:
    define function main(): {
        throw SignalError, "interrupted"
    }

ymm says: interrupted

How to fix:
Clean up in a `finally` block so files and state are left in order whatever happens.
    define function main(): {
        try: {
            println(1)
        } finally do: {
            println("cleanup")
        }
    }

To catch it: try: { ... } catch SignalError as e do: { ... }
Also caught by: SystemError, RuntimeError, Error.
)TXT"},
		{"Warning", R"TXT(Warning is not an error: it marks something that looks wrong. An uncaught warning is
printed and the program goes on. A warning can still be caught with `catch Warning`.
Throw a subclass when your code wants to say 'suspicious, but not fatal'.

Example:
    define function main(): {
        throw Warning, "check this"
        println("still running")
    }

ymm says: check this   (printed, then 'still running')

How to fix:
Read the message and decide whether the code needs a change. To react in code:
    define function main(): {
        try: {
            throw Warning, "check this"
        } catch Warning as w do: {
            println(w.message)
        }
    }

To catch it: try: { ... } catch Warning as e do: { ... }
)TXT"},
		{"DeprecationWarning", R"TXT(DeprecationWarning means a feature is going away. ymm prints it, for example, when
resize() makes a container smaller than its length, which can lose data. The program
continues.

Example:
    define function main(): {
        let xs = [1, 2, 3, 4]
        xs.resize(2)
    }

ymm says:
    Using a value smaller than the length of the container might cause loss of data...

How to fix:
Use the replacement the message suggests, or accept the effect on purpose and catch the
warning:
    define function main(): {
        try: {
            let xs = [1, 2, 3]
            xs.resize(1)
        } catch DeprecationWarning as w do: {
            println(w.message)
        }
    }

To catch it: try: { ... } catch DeprecationWarning as e do: { ... }
Also caught by: Warning, Error.
)TXT"},
		{"RuntimeWarning", R"TXT(RuntimeWarning means suspicious behaviour at run time. ymm prints it, for example, for a
reserve() call that reserves what is already allocated. It is not an error and the
program continues. A second case: arithmetic that mixes fixed-width kinds (`uint8(1) + int16(2)`)
or a fixed-width number with a plain int or float whose value does not fit; it is computed in the
wider kind and the warning is printed once per mix. Write an explicit cast (`int16(x)`) to silence
it; strict mode refuses such a mix.

Example:
    define function main(): {
        let xs = [1, 2, 3]
        xs.reserve(1)
    }

ymm says: reserve() has no effect: the container already has at least the requested capacity

How to fix:
Remove the redundant call, or catch the warning if it is expected.

To catch it: try: { ... } catch RuntimeWarning as e do: { ... }
Also caught by: Warning, Error.
)TXT"},
		{"ImportWarning", R"TXT(ImportWarning means a suspicious import: one that works but is probably not what you
meant. Built-in code does not raise it today; throw it from your own tooling. An
uncaught warning is printed and execution continues.

Example:
    define function main(): {
        throw ImportWarning, "odd import"
        println("still running")
    }

ymm says: odd import   (printed, then 'still running')

How to fix:
Review the import named in the message and remove it if it is not needed.

To catch it: try: { ... } catch ImportWarning as e do: { ... }
Also caught by: Warning, Error.
)TXT"},
		{"unused-variable", R"TXT(A variable is declared with `let` and never read afterwards. Often the name was mistyped
later, or the code that used it was removed. A plain assignment `x = 1` does not count
as a read. ymm reports it when the scope ends.

Example:
    define function main(): {
        let count = 0
        println("hi")
    }

ymm says: 'count' is never read

How to fix:
Remove the variable, or use it. `ymm fix file.ymm` renames it with a leading `_`. If the
name has to stay (for example a catch binding you do not need), start it with an
underscore yourself:
    define function main(): {
        let _count = 0
        println("hi")
    }

False alarm: A name that starts with `_` is never reported.
)TXT"},
		{"undefined-name", R"TXT(A name is used that no declaration defines: no `let`, parameter, function, class, import
or built-in has it. At run time the same code raises NameError, so this lint catches the
typo before the program starts. ymm suggests the closest known name.

Example:
    define function main(): {
        let total = 1
        println(totl)
    }

ymm says: 'totl' is not defined

How to fix:
Correct the spelling or declare the name before the line that uses it. When a close name
exists, `ymm fix file.ymm` applies the suggestion.
    define function main(): {
        let total = 1
        println(total)
    }

False alarm: A program that imports names with `import *` can get names from anywhere,
so ymm stops reporting this lint for it. Names created only at run time cannot be seen.
)TXT"},
		{"ffi-raw-pointer", R"TXT(A raw `ptr`, or a variadic call such as printf, is memory-unsafe: nothing checks that the address is alive or that the format string matches its arguments. The rule of thumb is to keep such calls inside a class that owns the resource and frees it in `__destruct__`, so the rest of the program only sees safe methods. Functions with only numbers, strings and buffers (cos, strlen) never trigger it.

Example:
    extern "c": {
       define function malloc(n: c_size) -> ptr
    }
    define function main() -> None: {
       let p = malloc(16)
    }

ymm says: 'malloc' returns a raw ptr: wrap it in a class method

How to fix:
Move the call into a method of a class that owns the pointer and releases it in __destruct__.
)TXT"},
		{"dropped-mutation", R"TXT(A parameter is a copy of what the caller passed. A function that only changes a list, set or
dict parameter (`xs.append(..)`, `xs.sort()`, `xs[i] = ..`, `delete xs[i]`) and never reads, returns, stores
or passes it on throws the change away when it returns: the caller's collection is as it was.

Example:
    define function add_item(items, x): {
       items.append(x)
    }

ymm says: 'items' is a copy: the change made with .append() is lost when 'add_item' returns

How to fix:
Return the changed collection and use the result (`return items`; `items = add_item(items, 1)`), or take the
parameter by reference (`define function add_item(@items, x)` and call `add_item(@items, 1)`), or keep the
data in a field of an object. The lint is silent when the name is used in any other way (read, returned,
stored, passed on, captured), so a parameter used as scratch space is not reported.
)TXT"},
		{"reference-cycle", R"TXT(A native program (`ymm -t`) has no garbage collector. Objects are freed the moment the last handle to them goes,
which cannot happen for objects that hold each other: a child with a `parent` field and a parent with a list of
children keep one another alive until the program ends. The check looks at the class definitions of a strict file
(own and inherited fields, inside list / dict / set / tuple / optional / union types, subclasses of a field's class,
and fields of type `object` or a function, which can hold anything) and reports a class that can reach itself.
It is a warning, and an error with `--release`. It appears when a program is built natively, never when it runs
on the VM (the VM has a collector).

Example:
    #mode=strict
    define class Node: {
       #public:
          define function __construct__() -> object: {
             let self.parent: Node | None = None
             let self.kids: list[Node] = []
          }
       #protected:
       #private:
    }

ymm says: objects of 'Node' can reach themselves (Node.parent -> Node.kids -> Node): a native program frees such a cycle only when it ends

How to fix:
Make the field that points back weak: `let weak self.parent: Node | None = None`. A weak field does not keep its
object alive and reads None once the object is gone. If no circle is ever built through a field (a singly linked
list, a tree whose children never point up), say so on the field: `let acyclic self.next: Node | None = None`. The
warning skips that field; it is a promise, nothing checks it at run time.
)TXT"},
		{"weak-field", R"TXT(A `weak` field reads None once the object it points at is gone, so its type has to say so: one class and None.

Example:
    let weak self.parent: Node | None = None     ~ right
    let weak self.parent: Node = Node()          ~ E0008 SyntaxError, in every file: no None in the type
    let weak self.parent: Node | int | None = 1  ~ S0073 weak-field: more than one class and None

How to fix:
Write the type as `Class | None`, give the field an initial value of None (or an object), and keep it an instance
field (`let weak self.name`, not `let weak obj.name`). Only fields can be weak: a list or dict element cannot.
)TXT"},
		{"copied-task-items", R"TXT(Task.each, Task.map and Task.fold run their function on helper tasks. A task owns its data, so the
list given as `items` is deep-copied once for the helpers, unless it is a `let const` value, which they
share. A list of numbers or strings is cheap to copy; a list of lists or of objects is copied element by element.
The warning appears only in strict files, only when the elements are not plain numbers, strings or booleans.

Example:
    let rows: list[list[int]] = load()
    let sums := Task.map(rows, lambda(const r: list[int]) -> int: { return sum(r) })

ymm says: 'items' is deeply copied for Task.map: the tasks get their own copy of every element

How to fix:
Declare the collection `let const rows` and pass it as it is: the helpers read the same data and nothing is copied.
If the copy is what you want, keep the code: the warning changes nothing at run time.
)TXT"},
		{"float-int-lookup", R"TXT(In a strict file a list[float] or set[float] holds floats only, and `1 === 1.0` is false: an int is never
equal to a float element. A search for an int literal or an int variable (`fs.contains(1)`, `fs.index(2)`,
`fs.count(3)`, `fs.remove(1)`, `fs.discard(1)`, `1 is in fs`) therefore never finds anything: `contains` and
`is in` are always false, `index` and `remove` raise, `count` is 0.

Example:
    #mode=strict
    define function main() -> None: {
        let fs: list[float] = [1.0, 2.5]
        println(fs.contains(1))
    }

ymm says: an int is never found in this list[float], so .contains(...) never matches

How to fix:
Search for a float: `fs.contains(1.0)`, or `fs.contains(float(n))` for a variable. `ymm fix file.ymm` writes `1.0`
for an int literal. With --release this warning is an error.
)TXT"},
		{"hidden-overload", R"TXT(A method can be overloaded: several definitions with the same name and different parameters. When a
subclass defines a method of that name, it replaces the parent's whole set: the parent's other overloads can no
longer be called on the subclass. A strict file refuses the calls that this breaks; a dynamic file fails at run
time with "Type mismatch". ymm warns where the subclass defines the method and names the overloads that are hidden.

Example:
    define class Base: {
        #public:
            define function show(x: int) -> str: { return "int" }
            define function show(x: str) -> str: { return "str" }
        #protected:
        #private:
    }
    define class Sub: inherits Base: {
        #public:
            define function show(x: int) -> str: { return "sub int" }
        #protected:
        #private:
    }

ymm says: 'Sub.show' hides an overload of the parent class: show(x: str)

How to fix:
Define the hidden overloads in the subclass too (call the parent's with `super().show(x)`), or give the new
method another name. With --release this warning is an error.
)TXT"},
		{"bare-named-argument", R"TXT(A named argument is written with a `%` in front of the name: `f(%size = 3)`. The older form `f(size = 3)` still
works for your own functions, constructors and methods, but it looks like an assignment and, for the built-in
functions and methods, it means a pair, not a name. One form that always means a name is easier to read.
`ymm fix` rewrites the call.

Example:
    define function box(w, h): { return w * h }
    println(box(h = 2, w = 3))

ymm says: 'h = 2' names a parameter of 'box': write it `%h = 2`

How to fix:
Put a `%` in front of the name: `box(%h = 2, %w = 3)`, or run `ymm fix file.ymm`.
With --release this warning is an error.
)TXT"},
		{"shadowed-builtin", R"TXT(A declaration (variable, parameter, function, class or global) has the name of a
built-in function or class, such as list, length, string or max. While it exists, calls
to the built-in reach your value instead, and `list(...)` fails with an error about
calling a non-function.

Example:
    define function main(): {
        let list = [1, 2]
        println(list)
    }

ymm says: 'list' hides the built-in of the same name

How to fix:
Rename it. The built-in keeps working everywhere:
    define function main(): {
        let items = [1, 2]
        println(list(items))
    }

False alarm: Intended when you replace a built-in on purpose; there is no switch for
that, so rename it if the warning bothers you.
)TXT"},
		{"redeclared-variable", R"TXT(A second `let` for the same name in the same scope. The second `let` replaces the first
instead of changing it, which is rarely what was meant, and the value of the first is
lost. Declaring the same name in an inner block is a different lint, shadowed-variable.

Example:
    define function main(): {
        let x = 1
        let x = 2
        println(x)
    }

ymm says: 'x' is declared again in the same scope

How to fix:
Assign with `x = ...` to change the value, or give the second variable another name:
    define function main(): {
        let x = 1
        x = 2
        println(x)
    }
)TXT"},
		{"self-comparison", R"TXT(A variable is compared with itself using ==, !=, ===, !==, <, >, <= or >=. The result is
the same whatever the value is, so the test is dead or a typo for another name.

Example:
    define function main(): {
        let x = 1
        if x === x: { println("same") }
    }

ymm says: 'x' is compared with itself

How to fix:
Compare it with the value you meant:
    define function main(): {
        let x = 1
        let y = 2
        if x === y: { println("same") }
    }

False alarm: A float value that may be NaN is the one case where `x !== x` is
meaningful; write a comment or use a helper function to make the intent clear.
)TXT"},
		{"self-assignment", R"TXT(A variable, field or element with a constant index is assigned to itself: `x = x`,
`self.n = self.n`, `b[0] = b[0]`. It does nothing. The usual cause is a constructor
where the parameter and the field were given the same name and the right-hand side
should have been the parameter.

Example:
    define function main(): {
        let x = 1
        x = x
        println(x)
    }

ymm says: 'x' is assigned to itself

How to fix:
Remove the line, or assign the value you meant:
    define function main(): {
        let x = 1
        x = x + 1
        println(x)
    }
)TXT"},
		{"use-before-definition", R"TXT(A top-level initialiser (a `let` outside any function) calls a function that is defined
further down the file. Functions are not hoisted: the top level runs line by line, so
the function does not exist yet and the call fails with NameError. Calls inside
functions are fine in any order.

Example:
    let a = twice(2)
    define function twice(n): { return n * 2 }
    define function main(): { println(a) }

ymm says: 'twice' is called before it is defined

How to fix:
Move the definition above the line that calls it, or set the variable inside main:
    define function twice(n): { return n * 2 }
    let a = twice(2)
    define function main(): { println(a) }
)TXT"},
		{"unreachable-code", R"TXT(Code follows a statement that always leaves the block: return, throw, break, continue,
or an if/else whose every branch does one of these. The code never runs. ymm reports it
once per block, at its first statement. An uncaught Warning does not count: code after
`throw SomeWarning` still runs.

Example:
    define function f(): {
        return 1
        println("never")
    }
    define function main(): { println(f()) }

ymm says: this code never runs

How to fix:
Delete the dead lines, or move them before the statement that leaves the block:
    define function f(): {
        println("before")
        return 1
    }
)TXT"},
		{"constant-condition", R"TXT(An if, elif or while condition is a literal that is always true or always false, such as
`if true:` or `while 0:`. One branch is dead, or the condition does nothing. `while
true` is not reported: it is the normal way to write a loop left with break.

Example:
    define function main(): {
        if true: { println(1) } else: { println(2) }
    }

ymm says: this if condition is always true

How to fix:
Remove the condition and keep the branch that runs, or put the real test in:
    define function main(): {
        let ready = true
        if ready: { println(1) } else: { println(2) }
    }

False alarm: A temporary `if false:` to switch code off is deliberate; delete the code
when it is no longer needed, since the warning stays.
)TXT"},
		{"switch-without-exit", R"TXT(A switch re-evaluates its target after each case body that does not leave it, so a `case
1 then do:` body that neither ends with break or return nor changes the value being
switched on matches again forever. ymm warns for the case or default body.

Example:
    define function main(): {
        let x = 1
        switch x: {
            case 1 then do: { println("one") }
            default do: { break }
        }
    }

ymm says:
    this case body never leaves the switch or changes its value, so it repeats forever

How to fix:
End the body with `break` or `return`, or change the variable being switched on:
    define function main(): {
        let x = 1
        switch x: {
            case 1 then do: { println("one") break }
            default do: { break }
        }
    }

False alarm: A body that calls a function can change a global variable; ymm assumes it
may and stays silent when the switch value is global or contains a call.
)TXT"},
		{"duplicate-definition", R"TXT(One function (with the same parameters) or one class is defined twice at top level. The
program is rejected with an error for a function; a repeated class is a warning, and
the program then stops with a NameError ("Cannot redefine class") when it reaches
the second definition. Functions with different parameter lists are
overloads, and are fine. Two `main` functions are also reported.

Example:
    define function f(): { return 1 }
    define function f(): { return 2 }
    define function main(): { println(f()) }

ymm says: 'f' is defined twice with the same parameters

How to fix:
Remove one of them, rename it, or give it different parameters (an overload):
    define function f(): { return 1 }
    define function f(n): { return n }
)TXT"},
		{"missing-main", R"TXT(The program has no `main()` function. Only the top-level declarations are executed, so
nothing visible happens. When the file has `Main` or `MAIN`, ymm says that the name must
be lower case.

Example:
    define function helper(): { println(1) }

ymm says: this program has no main() function

How to fix:
Add a main function; it is the program's entry point:
    define function helper(): { println(1) }
    define function main(): { helper() }

False alarm: A file meant only to be imported by other programs needs no main; the
warning is harmless there.
)TXT"},
		{"unknown-error-type", R"TXT(A catch names something that is not a built-in error type, not a class of the program
that inherits Error, and not an imported name. Such a catch never matches. A typo is the
usual cause; ymm suggests the closest error name.

Example:
    define function main(): {
        try: { println(1) } catch ValuError as e do: { println(e) }
    }

ymm says: 'ValuError' is not an error type, so this catch never matches it

How to fix:
Spell the type correctly, or define a class that inherits Error:
    define function main(): {
        try: { println(1) } catch ValueError as e do: { println(e) }
    }

False alarm: A class created at run time, or one whose module ymm cannot see, cannot be
checked.
)TXT"},
		{"unreachable-catch", R"TXT(A catch clause comes after a catch that already takes everything it takes, because the
earlier type is the same or a parent. The later clause never runs. In y-- the first
clause that matches wins, and a clause written `catch T do:` is final, so the earlier
clause must use `then do:` for this to compile.

Example:
    define function main(): {
        try: { println(int("x")) }
        catch RuntimeError then do: { println("a") }
        catch ValueError do: { println("b") }
    }

ymm says: 'catch ValueError' can never run

How to fix:
Put the more specific catch first:
    define function main(): {
        try: { println(int("x")) }
        catch ValueError then do: { println("b") }
        catch RuntimeError do: { println("a") }
    }
)TXT"},
		{"empty-catch", R"TXT(A catch clause has an empty body, so the error is swallowed and the program goes on as
if nothing happened. That hides bugs and makes failures hard to find.

Example:
    define function main(): {
        try: { println(int("x")) } catch ValueError do: { }
    }

ymm says: errors caught here are silently ignored

How to fix:
Handle the error, or at least print it:
    define function main(): {
        try: {
            println(int("x"))
        } catch ValueError as e do: {
            println(e.message)
        }
    }

False alarm: Ignoring one failure on purpose is legitimate (for example a missing
optional file); put a statement with a comment in the body to show it is deliberate.
)TXT"},
		{"useless-expression", R"TXT(An expression statement that has no effect: a bare name, a number, a string, a
comparison or arithmetic whose result is dropped. Usually an assignment or a call was
meant, or the keyword `return` was misspelt (`retrun x`).

Example:
    define function main(): {
        let x = 1
        x + 1
        println(x)
    }

ymm says: this expression has no effect

How to fix:
Use the value or remove the line:
    define function main(): {
        let x = 1
        x = x + 1
        println(x)
    }
)TXT"},
		{"duplicate-case", R"TXT(Two `case` values in one switch are equal. The first one wins; the body of the second
never runs. It is usually a copy-and-paste mistake where one value should differ.

Example:
    define function main(): {
        let x = 1
        switch x: {
            case 1 then do: { println("a") break }
            case 1 then do: { println("b") break }
            default do: { break }
        }
    }

How to fix:
Change the value of the second case, or merge the two bodies into one case:
    define function main(): {
        let x = 1
        switch x: {
            case 1 then do: { println("a") break }
            case 2 then do: { println("b") break }
            default do: { break }
        }
    }
)TXT"},
		{"truthiness-comparison", R"TXT(In y-- `==` and `!=` compare truthiness: both sides are turned into true or false first.
So `2 == 5` is true, because both numbers are non-zero. `===` and `!==` compare values.
The lint fires when `==` or `!=` has a literal such as a number, string or None on one
side, where a value comparison is almost certainly meant.

Example:
    define function main(): {
        let x = 2
        if x == 5: { println("five") }
    }

ymm says: `==` compares truthiness, not values

How to fix:
Use the strict operators. `ymm fix file.ymm` applies the rewrite:
    define function main(): {
        let x = 2
        if x === 5: { println("five") }
    }

False alarm: Comparing truthiness on purpose (`flag == true`) is valid; use `if flag:`
instead.
)TXT"},
		{"bitwise-on-conditions", R"TXT(In y-- `&&`, `||` and `^^` are BITWISE operators; the logical ones are `&`, `|`, `^` or
the words `and`, `or`, `xor`. Writing `a > 1 && b < 2` combines two booleans as numbers,
which usually gives a wrong answer without an error. The lint fires when a bitwise
operator joins comparisons or boolean values.

Example:
    define function main(): {
        let a = 3
        let b = 1
        if a > 1 && b < 2: { println("both") }
    }

ymm says: `&&` is the bitwise operator

How to fix:
Use the logical operators. `ymm fix file.ymm` applies the rewrite:
    define function main(): {
        let a = 3
        let b = 1
        if a > 1 & b < 2: { println("both") }
        if a > 1 and b < 2: { println("both") }
    }

False alarm: Bitwise operators on integers (`flags && mask`) are what they are made for;
the lint does not fire when the operands are not conditions.
)TXT"},
		{"chained-comparison", R"TXT(`a < b < c` is read as `(a < b) < c`: the first comparison gives true or false, and that
is compared with c. It is not a range check as in some other languages. The lint fires
on two comparison operators in a row.

Example:
    define function main(): {
        let x = 15
        println(0 < x < 10)
    }

ymm says: a chained comparison does not test a range

How to fix:
Write both comparisons and join them with a logical `&` (or `and`):
    define function main(): {
        let x = 15
        println(0 < x & x < 10)
    }
)TXT"},
		{"float-comparison", R"TXT(Exact equality against a float literal: `x === 0.1`. Floating-point numbers store binary
approximations, so the result of a calculation is rarely exactly the decimal literal
(`0.1 + 0.2` is `0.30000000000000004`).

Example:
    define function main(): {
        let x = 0.1 + 0.2
        println(x === 0.3)
    }

ymm says: exact comparison with the float 0.3

How to fix:
Compare with a tolerance:
    import Math
    define function main(): {
        let x = 0.1 + 0.2
        println(Math.Abs(x - 0.3) < 0.000001)
    }

False alarm: Comparing with a value you stored without any calculation (`let x = 0.5`)
is exact; the lint cannot see that and warns anyway.
)TXT"},
		{"inplace-result", R"TXT(Collection and string methods change the receiver IN PLACE and return it. So in `let t =
s.upper()` the variable `s` becomes upper case too, and `t` is the same string, not a
copy. The lint fires when the result of such a method is stored while the receiver is a
plain variable.

Example:
    define function main(): {
        let s = "abc"
        let t = s.upper()
        println(s)
        println(t)
    }

ymm says: 'upper' also changes 's' itself

How to fix:
Work on a copy: `$` makes a deep copy. `ymm fix file.ymm` inserts it. The copy has to be
parenthesised before a method call:
    define function main(): {
        let s = "abc"
        let t = ($s).upper()
        println(s)
        println(t)
    }

False alarm: When you want `s` to change, call the method as a statement (`s.upper()`)
and do not store the result.
)TXT"},
		{"unused-result", R"TXT(A call that only computes a value is used as a statement, so the value is thrown away:
`length(xs)` alone on a line. Nothing observable happens, so the line is almost
certainly missing an assignment or a print.

Example:
    define function main(): {
        let xs = [1, 2]
        length(xs)
    }

ymm says: the result of length() is thrown away

How to fix:
Store or print the value:
    define function main(): {
        let xs = [1, 2]
        println(length(xs))
    }
)TXT"},
		{"unused-parameter", R"TXT(A parameter of a top-level function is never read in the body. Either the code that used it was
removed, or the body uses a different name by mistake.

Example:
    define function area(w, h): { return w * w }
    define function main(): {
        println(area(2, 3))
    }

ymm says: parameter 'h' is never read

How to fix:
Remove the parameter and update the callers, or use it. Start the name with `_` if it
has to stay:
    define function area(w, _h): { return w * w }

False alarm: A parameter required by a fixed signature (a callback or an override) is
legitimate; an underscore prefix silences the warning. Methods, constructors, lambdas and stubs are not checked.
)TXT"},
		{"unused-import", R"TXT(An imported module or name is never used in the file. Importing costs load time and
hides what the program depends on.

Example:
    import Math
    define function main(): {
        println(1)
    }

ymm says: 'Math' is imported but never used

How to fix:
Delete the import, or use it:
    import Math
    define function main(): {
        println(Math.Sqrt(16))
    }

False alarm: A module imported only for its side effects at load time looks unused; keep
it and add a comment.
)TXT"},
		{"shadowed-variable", R"TXT(A `let` in an inner block (if, loop, try) has the name of a variable of an outer block
of the same function. Inside the block the outer one is hidden, and changes to the inner
one do not reach it. Code after the block sees the outer value unchanged, which
surprises readers.

Example:
    define function main(): {
        let n = 1
        if n > 0: {
            let n = 2
            println(n)
        }
        println(n)
    }

ymm says: 'n' hides the variable of the same name

How to fix:
Assign to the outer variable, or give the inner one another name:
    define function main(): {
        let n = 1
        if n > 0: {
            n = 2
        }
        println(n)
    }

False alarm: Shadowing on purpose in a small block is valid; rename the inner variable
to make the intent obvious.
)TXT"},
		{"empty-block", R"TXT(An if or loop has an empty body `{ }`. It is often a placeholder that was
forgotten, or code that was deleted without removing the statement around it.

Example:
    define function main(): {
        let n = 3
        if n > 2: { }
    }

ymm says: this if has an empty body

How to fix:
Fill in the body or remove the statement. For a deliberate placeholder in a function,
throw NotImplementedError so a call is not silent:
    define function todo(): { throw NotImplementedError, "todo" }

False alarm: Empty bodies in catch are covered by the separate lint empty-catch.
)TXT"},
		{"duplicate-condition", R"TXT(The same condition appears twice in one if/elif chain. The second branch can never run,
because the first one with that condition is taken. It is usually a copied line with a
value left unchanged.

Example:
    define function main(): {
        let n = 3
        if n === 1: { println("a") }
        elif n === 1: { println("b") }
    }

ymm says: this elif repeats an earlier condition of the chain

How to fix:
Correct the condition of the second branch:
    define function main(): {
        let n = 3
        if n === 1: { println("a") }
        elif n === 2: { println("b") }
    }
)TXT"},
		{"duplicate-key", R"TXT(A dict or set literal lists the same key twice: `{"a": 1, "a": 2}`. The later entry
replaces the earlier one, so one of the values is lost.

Example:
    define function main(): {
        let d = {"a": 1, "a": 2}
        println(d)
    }

ymm says: key "a" appears twice in this literal

How to fix:
Remove the repeated key or correct its name:
    define function main(): {
        let d = {"a": 1, "b": 2}
        println(d)
    }
)TXT"},
		{"division-by-zero", R"TXT(A division or modulo by a literal zero: `x / 0`, `x // 0`, `x % 0`. The program raises
DivisionByZeroError whenever the expression runs.

Example:
    define function main(): {
        let x = 10
        println(x / 0)
    }

ymm says: division by zero

How to fix:
Use the real divisor. If the divisor is a variable that can be zero, test it first:
    define function main(): {
        let x = 10
        let d = 2
        if d !== 0: { println(x / d) }
    }
)TXT"},
		{"redundant-bool-comparison", R"TXT(A value is compared with `true` or `false`: `x == true`. The comparison adds nothing,
and with `==` it compares truthiness, so `5 == true` is true as well.

Example:
    define function main(): {
        let ok = true
        if ok == true: { println("yes") }
    }

ymm says: comparing with a boolean literal adds nothing

How to fix:
Use the value itself, and `!` for the negation:
    define function main(): {
        let ok = true
        if ok: { println("yes") }
        if !ok: { println("no") }
    }
)TXT"},
		{"constant-assert", R"TXT(An `assert` whose condition is a literal that is always true, such as `assert true` or
`assert 1`, can never fail, so it checks nothing. It is usually a leftover from
debugging, or the real condition was replaced by a constant by mistake.

Example:
    define function main(): {
        assert true, "never fails"
        println(1)
    }

ymm says: this assert can never fail

How to fix:
Assert the real condition, or remove the line:
    define function main(): {
        let n = 3
        assert n > 2, "n must be above 2"
        println(n)
    }

False alarm: An `assert false` always fails and is not reported; it marks a place that
must not be reached.
)TXT"},
		{"inconsistent-return", R"TXT(Some returns of a function give a value and some give none (a bare `return`). The caller
sometimes gets None and must test for it. ymm points at the bare return.

Example:
    define function sign(n): {
        if n > 0: { return 1 }
        return
    }

ymm says: this `return` gives no value, but other returns of the function do

How to fix:
Return a value on every path:
    define function sign(n): {
        if n > 0: { return 1 }
        return 0
    }

False alarm: A function that returns None on purpose, for example a search that finds
nothing, is valid; write `return None` so the intent is visible.
)TXT"},
		{"return-in-finally", R"TXT(A return inside a `finally` block swallows any error that is pending: the error that was
about to leave the function is dropped and the function returns normally. This hides
failures.

Example:
    define function f(): {
        try: {
            throw ValueError, "boom"
        } finally do: {
            return 1
        }
    }
    define function main(): {
        println(f())
    }

ymm says: a return inside finally discards any error on its way out

How to fix:
Move the return out of finally; use finally only for cleanup:
    define function f(): {
        try: {
            throw ValueError, "boom"
        } catch ValueError do: {
            return 1
        } finally do: {
            println("cleanup")
        }
    }
)TXT"},
		{"infinite-loop", R"TXT(A `while true` loop has no break, return or throw that can leave it. The program never
goes past the loop. ymm reports it when no statement of the body can exit it.

Example:
    define function main(): {
        let n = 0
        while true do: {
            n += 1
        }
    }

How to fix:
Add a condition or a break:
    define function main(): {
        let n = 0
        while true do: {
            n += 1
            if n > 10: { break }
        }
    }

False alarm: A server loop that runs for the life of the program is deliberate. The loop
then usually reads input or sleeps; the warning still shows unless a break exists.
)TXT"},
		{"argument-count", R"TXT(A call to a function of the program passes a number of arguments that none of its
definitions accepts, counting defaults and `*args`. At run time the call raises
MissingArgumentError or TooManyArgumentsError.

Example:
    define function add(a, b): { return a + b }
    define function main(): {
        println(add(1))
    }

ymm says: 'add' is called with 1 argument, but it takes 2

How to fix:
Pass the right number of arguments, or add a default value to the parameter:
    define function add(a, b = 0): { return a + b }
)TXT"},
		{"useless-fstring", R"TXT(An f-string with no `{...}` field: `f"text"`. It is a plain string with a useless
prefix, and often a sign that the field was forgotten.

Example:
    define function main(): {
        println(f"n is three")
    }

ymm says: this f-string has no `{...}` field

How to fix:
Remove the `f` (`ymm fix file.ymm` does it), or add the field:
    define function main(): {
        let n = 3
        println(f"n is {n}")
    }
)TXT"},
		{"missing-super-call", R"TXT(The constructor of a subclass never calls `super()`, so the parent's constructor does
not run and its fields are never created. Reading them later raises AttributeError.

Example:
    define class Base: {
        #public:
            define function __construct__(): { let self.x = 1 }
        #protected:
        #private:
    }
    define class Kid: inherits Base: {
        #public:
            define function __construct__(): { let self.y = 2 }
        #protected:
        #private:
    }

ymm says: this constructor never calls the constructor of 'Base'

How to fix:
Call the parent's constructor first:
        define function __construct__(): {
            super().__construct__()
            let self.y = 2
        }

False alarm: a parent whose constructor sets up nothing that the child needs. A parent without a constructor is never reported.
)TXT"},
		{"const-reassignment", R"TXT(A name declared with `let const` is assigned again. At run time the assignment raises
ConstError, so the program stops there.

Example:
    define function main(): {
        let const n = 1
        n = 2
        println(n)
    }

ymm says: 'n' is const and cannot be assigned

How to fix:
Drop `const` if the value must change, or use a new name:
    define function main(): {
        let n = 1
        n = 2
        println(n)
    }
)TXT"},
		{"loop-variable-reassigned", R"TXT(The loop variable of a for-each is assigned inside the body: `for x in xs do: { x = 0
}`. Without `@` the variable is a copy of the element, so the change is lost at the next
round and the list is not modified.

Example:
    define function main(): {
        let xs = [1, 2, 3]
        for x in xs do: {
            x = x * 2
        }
        println(xs)
    }

ymm says: the loop variable 'x' is overwritten

How to fix:
To change the elements make the loop variable a reference with `@`:
    define function main(): {
        let xs = [1, 2, 3]
        for @x in xs do: {
            x = x * 2
        }
        println(xs)
    }
)TXT"},
		{"identical-branches", R"TXT(Both branches of a ternary expression are the same expression: `c ? a : a` (written in
y-- as `a if c else a`). The condition has no effect, which usually means one branch was
meant to differ.

Example:
    define function main(): {
        let n = 3
        let r = 1 if n > 2 else 1
        println(r)
    }

ymm says: both results of this conditional expression are the same

How to fix:
Correct the branch, or drop the condition:
    define function main(): {
        let n = 3
        let r = 1 if n > 2 else 0
        println(r)
    }
)TXT"},
		{"nested-function-clash", R"TXT(A function defined inside another function has the same name as a function
defined at the top level of the file. A nested function is local to the function around
it, so the two cannot be overloads of each other, and a call by that name would be
unclear to the reader. ymm reports this as an error and the program does not start.
(A duplicate top-level definition is reported as duplicate-definition, W0011.)

Example:
    define function speak(): { return "global" }
    define function main(): {
        define function speak(n): { return n }
        println(speak(1))
    }

ymm says: nested function 'speak' has the same name as a global function

How to fix:
Give the nested function its own name, or move it to the top level, where functions
with different parameters are overloads:
    define function speak(): { return "global" }
    define function speak(n): { return n }
    define function main(): {
        println(speak(1), speak())
    }
Methods of a class are not affected: a method may share its name with a function.
)TXT"},
		{"old-constraint", R"TXT(`#constraint Name = ...` is the older spelling of `define type Name = ...`. Both name a type or a constraint for `[T: Name]`; `define type` also lets the name be used as a type where it names one (`let x: Name = ...`). This is a hint: it is not an error under `--release`, and `ymm fix` rewrites the line (commas between `has` items become `and`).

Example:
    #constraint Num = has __plus__, __minus__

becomes

    define type Num = has __plus__ and __minus__
)TXT"},
		{"never-changed", R"TXT(A variable, parameter, loop variable or `as` binding that the program only reads. Marking it
`const` states that, and a later write is then an error: the checker of a strict file refuses it, in
other files it is a ConstError when the line runs. This is the counterpart of Rust's unused `mut`.

Example:
    define function main(): {
        let limit = 10
        let total = 0
        for i in 1..limit do: { total += i }
        println(total)
    }

ymm says: 'limit' is never changed

How to fix:
Declare it const (`ymm fix file.ymm` applies it):
    let const limit = 10
    define function area(const w, const h): { return w * h }
    for const v in items do: { println(v) }
    for @const v in items do: { println(v) }
    if value is int as const n: { println(n) }
A variable counts as changed when it is assigned, indexed or field-assigned, incremented,
passed as `@x`, given to user code (an argument of your own function or method, which could
change the object), stored in another variable, a list or a field, or returned. A method
that is not known to be read-only counts as a write too.

False alarm: The check works without types. A name that starts with `_` is never reported.
)TXT"},
		{"unmutated-ref-capture", R"TXT(A closure captures a variable by reference (`<<@a>>`), which lets it change the variable,
but its body never does. `<<@const a>>` says what it really does: the closure sees every later change
of the outer variable, and the compiler refuses a write to it inside the closure.

Example:
    define function main(): {
        let total = 10
        let show = define lambda function<<@total>>() -> None: { println(total) }
        total = 20
        show()
    }

ymm says: 'total' is captured by reference but the closure never changes it

How to fix:
Capture it with `@const` (`ymm fix file.ymm` applies it):
    define lambda function<<@const total>>() -> None: { println(total) }
The check is conservative: a name that the body assigns, increments, indexes for a write, passes on
as `@x` or to user code, or calls a method that is not known to be read-only on counts as changed.
Of a wildcard capture (`@*`) it names the variables that the body only reads.
In a `#mode=strict` file, and under `--release`, this is an error; elsewhere a warning.

False alarm: none known; write `@a` only when the body writes `a`.
)TXT"},
		{"removed-file-name", R"TXT(FileStream and its file handles used to have PascalCase names. They were renamed to
snake_case like every other library name, and the old names were removed (no aliases):

    FileStream.Open      -> FileStream.open
    FileStream.SafeOpen  -> FileStream.safe_open
    f.IsOpen() f.Write() f.Clear() f.Read() f.ReadLines() f.Close()
                         -> f.is_open() f.write() f.clear() f.read() f.read_lines() f.close()

Example:
    import FileStream
    define function main(): {
        let f = FileStream.Open("notes.txt")
        println(f.ReadLines())
    }

ymm says: 'Open' was renamed 'open'

How to fix:
Use the new name (`ymm fix file.ymm` applies it to FileStream.Open / SafeOpen calls and to the
methods of variables that hold the result of FileStream.open(...)):
    import FileStream
    define function main(): {
        let f = FileStream.open("notes.txt")
        println(f.read_lines())
    }
A program that still runs the old name stops with an AttributeError (or an InvalidImportError
for `import Open from FileStream`) whose help line names the new name.

Two more changes came with the rename. safe_open takes the failure value first and the flags after
it: FileStream.safe_open(path, fail, *flags) (a Path has path.safe_open(fail, *flags)). And write(x)
and write_bytes(x) write at the current file position: 0 after open (the end for a file opened with
Direction.APPEND, which always writes at the end), moved by reads and by seek(). Programs that open an
existing file and write without seeking used to append; add Direction.APPEND to keep that. Reads
follow the same position: read() and read_lines() start where the last read or write left the
handle (they used to go back to 0 first); call rewind() before reading a handle again.

The check goes by the type of the receiver, which ymm works out from the code (the strict checker
infers it, also for files that are not strict): a handle from FileStream.open(...), from a function that
returns one, from a list of handles or from a field that holds one. A value whose type is not known,
and a class of your own with a method called Read or Write, are never reported.

False alarm: none expected. The check stays silent when it cannot be sure: a file with a type
problem of its own (a list of handles that also gets another object, a variable that changes type) is
not checked, and the run-time AttributeError still names the new name.
)TXT"},
		{"negative-step-range", R"TXT(A literal range whose bounds make it empty: `5..1` goes from 5 up to 1 and has no
elements, so a loop over it never runs. `..` excludes the end, `...` includes it.

Example:
    define function main(): {
        for i in 5..1 do: { println(i) }
    }

ymm says: this range is empty

How to fix:
Write the bounds in order (start below end):
    define function main(): {
        for i in 1..5 do: { println(i) }
    }

False alarm: A range that depends on variables is not checked; if emptiness is intended,
write a comment.
)TXT"},
	};
	auto it = texts.find(kind);
	return it == texts.end() ? nullptr : it->second;
}
