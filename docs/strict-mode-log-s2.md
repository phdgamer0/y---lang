# Strict mode, stage S2: log

Branch `strict/s2`, base `8cbaa90`. Design: `docs/strict-mode-design.md`; stage S1: `docs/strict-mode-log-s1.md`.
This stage adds the static type checker for expressions. It adds compile-time **rejections only**: an accepted strict
file runs exactly as it does without the pragma (the VM and the transpiler's generated code are untouched, no new opcodes).

## Owner decisions applied (they override the design document)

1. Strict mode forces types and never changes what code means: no "strict VM semantics" (5.4), no checked-int opcodes.
2. Declarations are `let x := v` or `let x: T = v`.
3. `==` keeps its meaning and is allowed on anything; `&`, `|` stay logical. An operator is refused only when the VM would raise for those
   operand types, or when its result has no single static type.
4. Int overflow: a typed `int` raises at run time today; nothing implemented. `bigint` is its own type.
5. No `any`, no generics, no multiple inheritance in strict files (S0031).
6. `__construct__` / `__destruct__` need no written result type (S0005 changed). `let a, b = pair` stays accepted; `a`, `b` get the tuple's element types.
7. Loop, comprehension and catch variables are inferred and fixed.

## Files

| file | content |
|---|---|
| `include/ylang/strict_types.hpp` | `SType` (interned, compare pointers), `Resolved`, `StrictOptions`, `strictTypeCheck` |
| `include/ylang/strict_sigs.hpp`, `src/strict_sigs.cpp` | type constructors, assignability, unification, the signature table (text rows) |
| `src/strict_types.cpp` | declarations, classes, scopes, narrowing, statements, modules, error table |
| `src/strict_expr.cpp` | expression typing, literals, indexing, fields, operators, lambdas |
| `src/strict_calls.cpp` | calls: functions, overloads, methods, constructors, built-ins, function values |
| `src/strict_internal.hpp` | checker data structures (not an API) |
| `src/strict_check.cpp` | S1 checks; `strictCheckAll` = S1 + S2 merged and sorted |
| `scripts/strict_soundness.py`, `scripts/strict_sigcheck.py` | test tools (below) |
| `tests/strict/` | tests; `tests/strict/ported/` the ported programs |

The checker runs in `ymm file`, `-c`, `-c -h`, `--emit-cpp`, `-t` and when a strict module is imported at run time. `ymm --dump-types file.ymm`
(undocumented) prints the types and stops. `ymm --dump-methods` (undocumented) lists the VM's built-in method names.

## Type representation

`SType { TK k; args; ret; name; flex }`, interned: equal types are the same pointer.

| kind | spelling | notes |
|---|---|---|
| Int Float Bool Str Bigint None | `int float bool str bigint None` | `string` is written `str` in dumps (both are accepted in source) |
| List Set Vector | `list[T]` `set[T]` `vector[T]` | `list[int, str]` (the old spelling) is `list[int \| str]` |
| Dict | `dict[K, V]` | |
| Tuple | `tuple[A, B, ...]` | the length is part of the type |
| Range | `range` | `0..n` |
| Class | the class name | user classes, built-in error classes (`Error`, `ValueError`...), `object` (any instance) |
| Union | `A \| B` | flattened, sorted, deduplicated. `flex`: an `int \| float` that came from `**` with a run-time exponent: assignable to `int` or `float` (the VM checks the store) |
| Func | `function[(A, B) -> R]` | new syntax, below |
| ClassObj, Module | `class C`, `module Math` | a class or library used as a value (`Ticket.issued`, `Math.PI`) |
| Any | patterns in the signature table only | never a type of a user expression |
| Invalid | `<error>` | after an error was reported; compatible with everything, so one mistake gives one message |

Enums have no type of their own: the VM refuses `let c: Color = Color.RED` ("expected Color, got int()"), so a member is an `int` (or `str`
for a string-valued enum) and an enum name written as a type is refused (S0031, the design's R18 "`Color` means int" is wrong for this VM).

### Function type syntax

`function[(int, str) -> bool]` in every position a type can be written (parameter, result, variable, field, element type, union alternative).
`TypeSpec` got `hasSig`, `fnParams`, `fnRet`; `str()` prints `function()[(int(), str()) -> bool()]`, which parses back (so `.ymc`/`.yb` work). The VM ignores
the signature (it sees a plain `function`). The bare `function` is refused in strict files (S0027). `isPlain()` returns false when a signature is present so
the parser keeps the spec. `ymm -c` over all `example programs` and `tests/*.ymm` gives byte-identical `.ymc` files before and after (268 files).

## Recorded results (what S3 can rely on)

Header `ylang/strict_types.hpp`; after `strictCheckAll` returned no error:

- `Expr::sty` (type pointer) is set on **every** expression node of the file, including nodes inside lambdas, defaults, f-string parts, keyword-argument values.
  A keyword argument node (`BinExpr` with `COLON`) carries the type of its value.
- `Expr::res` (`const Resolved *`), set on: `CallExpr` (UserFunction, ImportedFunction, Constructor, Builtin, ModuleFunction, FunctionValue, Magic for `__call__`),
  `MethodCallExpr` (Method, StaticMethod, SuperCall, BuiltinMethod with `sig` = the matched signature row, ModuleFunction, FunctionValue for a function-valued field),
  `BinExpr` on class operands (Magic / MagicReverse with the dunder name and declaring class; also `__negative__`, `__invert__`, `__has__`), `IndexExpr` (Magic `__at__`),
  `GetExpr` on an enum member (EnumMember), `VarExpr` naming a function (UserFunction). `Resolved::decl` is the `FuncStmt` that will run; `overload` its index among the
  overloads of that name in that class/file.
- Declarations: `LetStmt::sty`, `MultiLetStmt::stys`, `ParamSpec::sty`, `FuncStmt::sty` (function type) and `retSty`, `LambdaExpr::retSty`, `ForEachStmt::varStys`,
  `CompExpr::varStys` (all comprehension variables in order), `CatchBlock::sty`.
- Fields: not in the AST; the checker's class table is internal. S3 reads a field's type from `GetExpr::sty` and from the `let self.x: T` statements.
- Every `Resolved` is allocated with `new` and lives as long as the AST.

Caveats S3 must handle (all are the VM's own behaviour that the checker cannot remove):

- `int` operations (`+ - * ** <<` and the library functions that return "integer") are typed `int`, but the VM grows into a BigInt when the value does not fit 64
  bits. A store into a typed `int` then raises `TypeError` at run time (decision 4). Literal-only `**` that cannot fit (`2 ** 80`) is typed `bigint`.
- `bigint` and `int` differ at run time under `===` (a typed `bigint` parameter or variable holds a BigInt even for 5): `5 === big` is false. The ports show it (below).
- `x := e` locks the variable to the run-time type of `e`: the checker refuses a union-typed `:=` (S0023) so the static and the dynamic type agree. For a class type the VM
  locks to "an instance" only, so `let a := f()` where `f` returns a `Shape` and later `a = Circle()` behave as the VM does, not as a C++ `Shape*` would for a subclass.
- `T | None` where `T` is a class: **the VM refuses to store None into a variable or field that holds an instance** (`TypeError: Cannot change type of locked variable:
  it holds object(), got None`), although the declared type allows it. Found while porting `linked_list`. With `int | None` or `list[int] | None` it works. This is a VM bug
  (the declared union is not honoured once the variable holds an instance); the checker accepts the program as the type rules say. See "Findings for the owner".

## Checks and error codes

All errors of a file are reported in one run (S1 and S2 merged, sorted by position). One message per position and kind; an expression whose type is already an error is silent.

| code | kind | fires on |
|---|---|---|
| S0017 | type-mismatch | a value that does not fit the declared type: initialiser, assignment, argument, return, field store, default value, list/dict/set element in a typed literal, return of a value from `-> None` |
| S0018 | unknown-name | a name that is not a variable, function, class, import or built-in; an unknown type name; a missing module file; a missing name in a module |
| S0019 | bad-call | wrong argument count, unknown / repeated parameter name, missing argument, `omit` without a default, a non-variable passed to `@x`, bad `*`/`**`, positional-only function value |
| S0020 | no-such-member | a field or method the static class (or built-in type, or library) does not have; "did you mean" help |
| S0021 | access-violation | `#private` / `#protected` member used from where it is not allowed (field read, method call) |
| S0022 | operator-type | an operator on operand types the VM rejects (table below), `+=` result that does not fit the target |
| S0023 | cannot-infer-type | empty `[]` `{}` `{,}` `list()` without context, mixed element types, `:= None`, `:=` with a union value |
| S0024 | possibly-none | an operator, index, field or method use on `T \| None` |
| S0025 | missing-return-value | a path of a `-> T` function that ends without `return` (simple analysis), a value returned from `-> None`, a bare `return` in `-> T` |
| S0026 | const-write | assignment, `++`, `delete` through a const name/parameter/field, a mutating built-in method on a const receiver |
| S0027 | no-signature | a built-in function, method or library without a row in the table; a bare `function` type; a library not covered |
| S0028 | overload-resolution | no overload fits, several fit equally well, a duplicate overload; built-in signatures that do not match |
| S0029 | bad-throw | `throw` of a value that is not an `Error` instance / a class that is not an error |
| S0030 | interop-import | importing from a file without `#mode=strict` (a later stage), or from a strict module that has errors |
| S0031 | unsupported-in-strict | multiple inheritance; an enum written as a type; a method used as a value; a tuple comprehension; a built-in function used as a value |
| S0032 | bad-subscript | an index / slice bound that is not an int, a tuple index out of range, slicing a tuple, unpacking into the wrong number of names, looping over a non-iterable |
| S0033 | not-callable | a call of a value that is not a function |
| S0034 | duplicate-overload | two definitions with the same name and the same parameter types, or a class defined twice |

`ymm explain S0017` ... `S0034` have pages. S0005 no longer fires for constructors and destructors. S0002 no longer fires for the members of an enum class (`let RED`).

### Narrowing (R14)

`x is None`, `x is not None`, `x === None`, `x !== None`, `!c`, `a and b`, `a or b`, ternaries, `if`/`elif`/`else`, `while`, and the early exit
`if x is None: { return ... }` (the rest of the block sees `x` as not None). A union of classes narrows with `x is C`. Only **plain variables** narrow: `a.next is not None`
does not narrow `a.next` (design R14 says locals; the port of `linked_list` needs local copies). An assignment to the variable, and any assignment inside a loop body
that mentions it, drops the narrowing.

## Operator typing table (checked against the VM)

Evidence: `ok_operators.ymm` runs every row on the VM and prints `typeof`; `scripts/strict_soundness.py` compares those with the static types. Probes of the VM
(`1 + true` is 2, `s * 3` works and `3 * s` does not, `&`/`|` return an operand, `//` with a float gives an int, ...) are the reason for each row.
`B` = bool counts as a number in arithmetic (as in the VM): `true + 1` is 2, `-true` is -1.

| operator | operands | result |
|---|---|---|
| `+ - *` | int,int / bool | `int` |
| | with a float | `float` |
| | with a bigint (no float) | `bigint` |
| `/` | any two numbers | `float` (also `bigint / int`) |
| `//` | int,int | `int`; bigint operand: `bigint`; **a float operand: `int`** (`7.5 // 2` is 3, the VM gives an integer even for `1e30 // 1.0`) |
| `%` | int,int | `int`; float operand: `float`; bigint: `bigint` |
| `**` | float involved | `float` |
| | int ** non-negative int literal | `int` (`bigint` for a literal pair that does not fit 64 bits: `2 ** 80`) |
| | int ** negative literal | `float` (`2 ** -1` is 0.5) |
| | int ** anything else | `int \| float`, flagged *flex*: assignable to `int` or `float` (the VM checks the store), but `:=` is refused (S0023) |
| `<< >> && \|\| ^^` | int / bigint / bool (a float is a TypeError) | `int` / `bigint` |
| `+` | str with anything either way (`"a" + 1`, `1 + "a"`, `s + [1]`, `None + s`) | `str` |
| | list+list (same element type), set+set, tuple+tuple (concatenated type), vector+vector | that type; different list element types are refused (the VM would build a mixed list) |
| `-` | set-set, vector-vector | that type |
| `*` | str * int/bool, list * int/bool, vector * number, number * vector | `str`, list, vector (`3 * "ab"` is refused: the VM raises) |
| unary `-` | int, bool | `int`; float, bigint: same |
| `!x` | anything | `bool` |
| `!!x` | int, bool / bigint | `int` / `bigint` |
| `and or & \|` | any two types | the operand types as a union (the VM returns one of the operands: `7 and 2.5` is 2.5, `0 or "x"` is "x"); same type gives that type |
| `xor nand nor nxor ^` | any | `bool` |
| `== != === !== is is not` | any | `bool` |
| `is in`, `is not in` | right operand list, set, tuple, dict, str, range, vector, or a class with `__has__` | `bool` |
| `< > <= >=` | number/bool with number/bool, same-kind str/list/set/dict/None, tuple with tuple (**first elements** compared, so the first elements must be orderable), class with `__less__`/`__greater__` | `bool`; `1 < "a"`, `[1] < (1,)` are refused |
| any operator, class operand | `__plus__`, `__minus__`, `__times__`, `__divide__`, `__int_divide__`, `__modulo__`, `__power__`, `__bit_*__`, `__xor__`..., or `__r_x__` on the right when the left is not a class; `+=` first tries `__plus_eq__` etc. | the declared result of the dunder; no dunder: S0022 |
| `x++ x--` | number / class with `__increment__` (or `__plus__`) | the operand's type |

Not handled (documented): comparison of mixed numeric unions is allowed; `max(1, 2.5)` is refused (no single type); `round(x, d)` with an int `x` is `int | float`.

## Built-in signatures

A text table of 419 rows in `src/strict_sigs.cpp` (59 global functions, 56 module functions, the rest methods), a small notation (`list[T].append(T) -> self`, `!` = mutates the receiver, `T?` optional,
`seq[T]` = list or tuple, `iter[T]`, `num`, `function[(T) -> U]`). Rows are unified with the argument types (type variables are bound by the receiver and the arguments;
a lambda's written types bind `U`).

- **Methods**: 326 of the 363 method names in the VM's tables are covered (`ymm --dump-methods` is the list): list 101/103, string 90/91, dict 29/29, set 27/27, number 34/34, range 3/3,
  tuple 42/61. Missing: `list.scan` (argument order unclear), `list.to_tuple` and 17 tuple methods that return a tuple (`sorted`, `take`, `zip`, ... : the length of a tuple is
  part of its type, so a tuple of unknown length has no type; convert with `.to_list()`), `string.ascii`, all 9 `vector` methods, all 6 `file` methods. A method missing from the table is
  S0027 (no-signature); a method the VM does not have is S0020.
- **Built-in functions** with rows: `println print length input int float bool bigint string list set typeof isConst isLocked repr exit range max min sum abs round chr ord divmod clamp sorted reversed enumerate any all zip swap __format__`.
  Without rows (S0027): `dict() tuple() vector() pair() cppCompile`-class functions; `list()`, `dict()`, `set()`, `vector()` with no argument take their type from the context.
- **Libraries**: `Math` (all functions the tests use: Sqrt Cbrt Floor Ceil Trunc Abs Sgn Sign Exp Log Log2 Log10 Sin..Arctan Atan2 Hypot Lerp Clamp MapRange Gcd Lcm Factorial IsPrime Fib Comb Perm Mean Median Variance StdDev Product ConvertToBase RadToDeg DegToRad; constants PI E PHI G G_EARTH EPSILON_0 PLANCK_H TAU NAN INF),
  `Random` (RandFloat RandChoice Sample), `Time` (Now Clock Sleep), `Os` (Exists IsDir IsFile FileSize Cwd ListNames). Missing: `Os` (Make Remove Rename Copy ...), `Time.Format/Local`, `Random.Shuffle`, `FileStream`, `Regex`,
  `System`, `Vector`, `Events`, `Serial`, `Socket`, `Raylib` (importing them is S0027).
- Signatures were checked against the VM with `scripts/strict_sigcheck.py` (a call per row with sample arguments; static result type against `typeof`): 441 calls compared, no
  type disagreements left. It found and fixed: `Os.Exists` takes two arguments, `Math.Atan`/`Os.Platform` do not exist, the bool flag exists only on `capitalize casefold lower upper reverse sort`,
  `median` returns an element for an odd count (type `T | float`), `pairs windows sample cumsum diff` on a tuple return tuples (removed for tuples), `str.to_int(base)`.
  Known artefact: `input()` returns None at end of input in the VM (typed `str`; a typed target raises there).

## Porting real programs (`tests/strict/ported/`)

16 programs, 15 with output **equal** to the original's `.expected`, run also without the pragma and as `.ymc`:
prime_sieve, binary_search, caesar_cipher, n_queens, matrix_multiplication, base_conversion, stack_and_queue, word_frequency, sorting_algorithms, bank_account_simulation,
errors_custom_classes, game_of_life, memoized_fibonacci_bigint, rpn_calculator, magic_methods_operators; plus classes_inheritance_super with two lines changed (below). Every rewrite is
mechanical except where noted. What was hard or impossible:

| program | finding |
|---|---|
| all | every function needs its parameter and result types (the S1 counts: 358 missing result types, 287 untyped parameters in `example programs`); `let x = v` becomes `:=` |
| prime_sieve | none: `[true] * (n + 1)` needs `let is_prime: list[bool] = ...` because `:=` would be fine but the list is later written; `0...limit`, `pairs()`, `diff().max()` all typed |
| binary_search | the global `probes` counter needs `let probes: int = 0` |
| n_queens | `@queens` parameters need their type (`@queens: list[int]`); `let first: list[int] = []` |
| matrix_multiplication | **overflow**: squaring the matrix 7 times overflows `int`; the matrices are `list[list[bigint]]` (the original silently grows). Typed `list[list[int]]` would raise `TypeError` |
| base_conversion | **bigint vs int**: `to_base(n: bigint, ...)` needs `int(rest % base)` as an index; `n === 0` is false for a BigInt zero (`abs(n) < 1` instead); `from_base` had to be written twice (`int` and `bigint`) because `===` between a bigint and an int is false and a typed `int` will not grow |
| stack_and_queue | **no generics**: the original `Stack` holds ints in `main` and strings in `balanced`; the port uses `int \| str` items. A `T`-typed container cannot be written |
| word_frequency | none (the lambda needs `tuple[str, int]` parameter and `tuple[int, str]` result written) |
| sorting_algorithms | `let smaller, equal, larger: list[int] = [], [], []` (a typed multi-let); `xs[0..mid]` (slice by range) works |
| bank_account_simulation | none: errors with `super().__construct__(msg, code)`, `#protected` method, `throw e` all type |
| errors_custom_classes | none |
| game_of_life | none |
| memoized_fibonacci_bigint | results are `bigint`; `dict[int, bigint]` memo |
| rpn_calculator | **no generics / mixed numbers**: the value stack is `list[int \| float]`, `apply_op(op, a: int \| float, b: int \| float) -> int \| float`; the two pops need written union types because `:=` refuses a union (it would lock the variable to the first value's type, which differs from the static type) |
| magic_methods_operators | none: `a + b`, `2 * b`, `-a`, `c += a`, `c++`, `a(10)`, `b[0]` resolve to the dunders |
| classes_inheritance_super | `area()` returns an int for `Rect` and a float for `Circle`: the base class says `int \| float`. **Two lines of the original cannot exist**: `Square.__parents__` is a tuple whose length is not static (replaced by `__mro__`), and `report("not a shape")` (the program catches the TypeError) is now a compile error (S0017) |
| linked_list | **could not be ported** (kept outside the suite): the node chain needs `Node \| None` fields and variables that are assigned None after holding a node, which the VM refuses (see the VM bug above); and `cur.next is not None` does not narrow a field path, so locals are needed. |

A common idiom that cannot be typed: a container of any element type (generic stack/queue/map helpers), `__parents__`-style variable-length tuples, tuples used as sequences
(`t.sorted()`), code that catches a `TypeError` it provokes on purpose.

## Soundness spot-check

`scripts/strict_soundness.py` instruments a copy of each accepted program (a `println(typeof(x))` after every one-line `let`) and compares the dynamic type with the recorded static type: 255
declarations over all `ok_` and ported programs, 0 unsound. It runs inside `tests/strict/run.sh`. The checker's mode never changes normal behaviour (the instrumentation is a text copy). Not covered: loop
variables, parameters, fields, expressions other than lets (the signature check covers method and function results, the operator test covers operators).

## Places where the design document was wrong or had to change

1. R18: `Color` as a type means `int`: the VM refuses a variable declared with an enum name. Enum members are `int`/`str`; the enum name as a type is S0031.
2. R14/R2: `let x := e` cannot take a union: the VM locks `:=` to the run-time type of the first value. Unions need a written type (this is a decision the owner may want to revisit in the VM).
3. R11: `int ** int` and `int // float` do not always give `int`: the table above (`**` flex union, `//` with a float is an int).
4. R12: `bool` is a number in arithmetic and comparison (verified: `true + 1` is 2).
5. R13 (`==`/`===` restrictions) dropped by the owner; `===` between `int` and `bigint` is false at run time (not rejected).
6. R19: `__parents__` is a tuple of unknown length, `__super__` a class: only `__class_name__`, `__mro__`, the counts and the name tables have types.
7. R17: `__less__` alone is enough for all four orderings (the VM derives them); `+=` uses `__plus_eq__` when present.
8. R26: tuples cannot have the container-returning methods (the length is in the type).
9. R7: overloads on related classes are not rejected; resolution scores exact parameter types and rejects a tie (`both(1, 1)` with `(int, float)` and `(float, int)`). A call through a base-class-typed value picks the overload of the static type (the VM picks by the run-time class): only a problem if a program overloads on related classes, which the checker does not forbid. Left for S3.
10. S5 (the sharing rule) and R9 are not checked.
11. Section 8 says S2 adds checked-int opcodes and keep-type copy: dropped by decision 1.
12. R6: "a named function is a constant binding": not enforced (the VM allows rebinding); a function name cannot be assigned a value of another type anyway (it is not a variable in the checker).

## Findings for the owner

- **VM bug**: a variable or field declared `C | None` (C a class) that holds an instance cannot be set to None (`Cannot change type of locked variable: it holds object(), got None`).
  `let c: Node | None = a` then `c = None` fails; starting from None and assigning an instance works; `int | None` and `list[int] | None` work. Makes linked lists unportable.
- `input()` returns None at end of input (not EOFError, contrary to R27).
- `int` overflow inside list elements: a typed list refuses a BigInt element, so numeric programs that rely on silent growth need `bigint` lists.
- `x === 0` is false for a BigInt zero: `bigint` and `int` are never `===`.
- The checker accepts programs that the VM rejects at run time when only the run-time value decides (division by zero, index range, a `T | None` instance reset above, a failing conversion).

## Tests

`tests/strict/run.sh`: 115 checks (was 47): 13 ok programs (each also without the pragma, as `.ymc` and `.yb`), 47 bad programs (each through `ymm`, `-c`, `-c -h`, `--emit-cpp`, `-t` with identical
diagnostics), 2 type-dump tests (`types_*.ymm` / `.types`), 16 ported programs, the soundness check, 35 explain pages. `scripts/strict_sigcheck.py` (about 90 seconds, not part of the run) checks the signature table against the VM.
## Verification at the end of the stage

- `bash tests/run.sh build/release/ymm`: 218 passed, 0 failed (the strict suite is one counted item, as in S1).
- Native check (`scripts/transpile_check.py -j 4`) of `tests` and `example programs`, against a run made first with the 8cbaa90 binary and the same script (json kept in `build/base_*.json`, not committed):
  no existing program changed class (`tests`: 347 programs before, 397 after: the 50 new ones are strict tests; `example programs`: 67 and 67, 54 pass / 12 vm_skip / 1 module before and after).
  Of the new programs 45 pass natively. **5 are `runtime_diff`** (`ok_classes_typed`, `ok_operators`, `types_classes`, `ported/magic_methods_operators`, `ported/stack_and_queue`) because of a transpiler bug that is
  already in 8cbaa90 and independent of strict mode: a method declared `-> ClassName` fails natively with `Type mismatch for the return value of 'X': expected Vec, got None()` (reproduced without the pragma with
  the baseline binary; the repro is `tests/transpile_todo/class_typed_result.ymm`). The VM runs all five. S3 has to fix it (the stage rule was: the transpiler stays untouched here).
- Non-strict behaviour: `ymm -c` over the 268 files of `example programs` and `tests/*.ymm` writes byte-identical `.ymc` before and after (sha1 of each compared).
- `git ls-tree -r --name-only HEAD | grep -c '^build/'` is 0.

## Not checked yet

- `@`/`$`/`const` marks on the call site against the parameter marks (only "an `@` parameter needs a variable"); const through containers of objects (`const list[Particle]` elements); const propagation beyond names, parameters, fields.
- The sharing rule (R9) and reference lifetime (R5); `cached` function parameter hashability (R24); dict key hashability (R8); the recursion limit.
- Field types of classes imported from a strict module are known, but calls from a strict module into a class defined in another module are only checked at the signature level.
- Overload resolution by run-time class (the VM) versus static class (the checker) when overloads exist on related classes.
- f-string format specs are not checked against the type (R27); `typeof` is not folded.
- Interop with non-strict modules (S0030), the `import f from "x.ymm" as function[(int) -> str]` facade, FFI.
- Narrowing of field paths, and by assignment (`x = 5` does not narrow `x: int | None`).
- Operators on `vector` beyond `+ - *` with numbers, vector methods, `file` methods, the libraries listed above.
- Control-flow analysis is simple: a function that always throws in a helper, or ends in a `switch`/`try`, is accepted without proof that every path returns.
