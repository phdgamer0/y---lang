# Strict gap: the 176 `failed` rows (strict long tail 1)

Status of the manifest rows that were `failed` after the converter was re-run (176 of the 178: `ch07/p7/f04` and `f07` already converted). One line per row: bucket and reason. The fixes and the final state are in `docs/longtail.md` ("Strict long tail 1").

Counts: g 32, d 81, b 43, o 20.

## E0033 `Too many typed declarations in one function`

Rows: `ch15/big/early`, `ch15/p4/early`, `ch15/tour/t_many` (and `ch01/p6/many_args`, 300 typed parameters). The limit is 256 type specs per function chunk (`ByteCodeCompiler::emitTypeCheck`, `src/compiler.cpp`): `OP_CHECK_TYPE` has a one-byte spec index, and every typed declaration or typed `+=` pushes a new spec even when an identical one exists (305 times `total += N` on an `int` variable make 305 specs). The limit of names / constants per function is the same 256 and is a separate error. Raising the operand to two bytes would change the bytecode format (`.ymc` / `.yb`); de-duplicating identical specs keeps the format and the limit, and is safe (specs are read-only, compared by their content). The limit itself stays 256 distinct specs.

## (g) checker gap: fine for strict mode, the checker should accept it

| row | reason |
|---|---|
| `book/ch01/p6/e4.ymm` | `x ^ i` on ints typed bool by the checker; VM gives int (check operator `^`) |
| `book/ch03/arith15.ymm` | `str + None` (VM concatenates the text of any value; `str + true` is accepted already) |
| `book/ch03/arith8.ymm` | `str + None` |
| `book/ch06/a04_list_quirk.ymm` | `list(7)` / `list(1, 2, 3)` have no signature |
| `book/ch06/a05_pair.ymm` | built-in `dict(pair(keys, values))` has no strict signature |
| `book/ch06/b12_reverse.ymm` | `list.reverse(false)` / `reverse(false, f)` optional arguments have no signature |
| `book/ch06/d01_set_basics.ymm` | variadic `set(3, 1, 2, ...)` has no signature; mixed set literal `{1, "a", (1, 2), 2.5}` |
| `book/ch06/d05c_set_bulk.ymm` | `set.partition(f)` has no signature |
| `book/ch06/e09_nested.ymm` | `{"even": [], "odd": []}`: empty lists in a dict literal, element types come from the later `append` |
| `book/ch06/f03_vector_arith.ymm` | `vector * vector` (element-wise / dot) has no operator typing |
| `book/ch06/h16_string_functional.ymm` | str.map / select / find / All_Of / partition signatures (map with a non-str result) |
| `book/ch06/i04_slice_assign.ymm` | slice assignment from a tuple (`l[-2:] = (5,)`) |
| `book/ch06/j03_functional_types.ymm` | select / map / reject / partition on tuple, set, vector, str have no signature |
| `book/ch06/j04_functional_dict.ymm` | dict.select / reject / partition / map / All_Of / find have no signature |
| `book/ch06/p16.ymm` | `println((,), {,}, {}, [])`: empty literals as print arguments (no use to infer from) |
| `book/ch06/p22.ymm` | built-in `dict(pair(...))` has no strict signature |
| `book/ch06/p23.ymm` | empty `list()` / `set()` / `dict()` as print arguments; `list(7)`; `dict(pair(...))` |
| `book/ch06/p8.ymm` | mixed set literal `{1, 2.0, "a", (1, 2)}`, set select / map / partition / join, set + set |
| `book/ch07/p7/d07.ymm` | `for x in C()` over a class with `__traverse__`: the iteration hook is not accepted |
| `book/ch08/overloadbool.ymm` | `f(true)` with int / float / bigint overloads: bool is accepted by the int overload at run time |
| `book/ch09/ex131.ymm` | `super().__construct__()` in a class whose parent has no constructor (VM accepts it): check the VM first |
| `book/ch10/assign1.ymm` | class with `__assign__`: assigning an undeclared field `g.b = 6` goes to the hook, the checker refuses it |
| `book/ch10/conv3.ymm` | conversion hooks: `range(s)` uses `__to_range__`, `list(s)` uses `__to_list__` |
| `book/ch10/iter5.ymm` | CHECKER CRASH (rc -11, SIGSEGV) on `__traverse__` returning `self` with `__advance__` |
| `book/ch10/un6.ymm` | unary `-C()` falls back to `__r_minus__` when `__negative__` is missing (the checker refuses) |
| `book/ch13/collection_builders.ymm` | `println(list(), set(), tuple(), dict())` and `dict("a": 1, "b": 2)` |
| `book/ch13/p4.ymm` | `dict("a": 1, "b": 2)`, empty `list()` / `set()` / `dict()` as print arguments, `pair`, `range(0.0, 1.0, 0.25)` |
| `book/ch13/pair_builder.ymm` | built-in `pair(keys, values)` and `dict(pair)` have no strict signature |
| `book/ch15/big/early.ymm` | E0033: 305 `total += N` each emit a typed check, limit 256 per function: dedupe identical type specs |
| `book/ch15/p4/early.ymm` | E0033 (same as big/early) |
| `book/ch15/tour/t_many.ymm` | E0033 (same as big/early) |
| `example programs/wordle.ymm` | `let all_guesses := list()`: element type comes from the later `append` |

## (b) broken strict copy: the converter's copy is wrong or incomplete, fix by hand

| row | reason |
|---|---|
| `book/ch01/p5/t6.ymm` | converter wrote bare `args: list`; strict copy needs `list[str]` |
| `book/ch03/post3b.ymm` | converter leaves `fns`, `table` bare `function`; hand copy with `function[(int) -> int]` |
| `book/ch03/post8.ymm` | converter cannot type a function returning `inc` or a lambda; hand copy |
| `book/ch04/conv_list.ymm` | `println(list(), list(5))`: empty list() has no context; hand copy with a typed empty list |
| `book/ch04/decl_branch.ymm` | `let label` has no type; hand copy `let label: str` |
| `book/ch04/none_basic.ymm` | `let r = find(...)` has type int \| None: strict copy needs the annotation (converter should write it) |
| `book/ch04/p5.ymm` | `let l: list()` bare collection types; hand copy with element types |
| `book/ch04/typed_names.ymm` | `let f: list() = [1]` etc: hand copy with element types |
| `book/ch05/ex/vector_param.ymm` | bare `vector` parameter; hand copy `vector[int]` |
| `book/ch05/p4/a23.ymm` | `let o = None; let r = @o; r = 3`: hand copy `let o: int \| None = None` |
| `book/ch05/p4/f08.ymm` | `-> list` in the original; hand copy `-> list[int]` |
| `book/ch05/p5/a29.ymm` | `let x = None; let r = @x; r = 3`: hand copy `let x: int \| None = None` |
| `book/ch05/p6/a51.ymm` | `let x=None; let y=$x`: hand copy `let x: None = None` |
| `book/ch05/u01.ymm` | converter never reached `sum_copy`: hand copy types it (output is timing text: see skip) |
| `book/ch06/a03_convert.ymm` | `println(list(), tuple(), set(), dict())`: empty constructors with no context |
| `book/ch07/p7/a05.ymm` | `let d: dict` bare in the original; hand copy `dict[str, int]` |
| `book/ch07/p7/f03.ymm` | `let y = 1 if n else 1/n` is int \| float: hand copy writes the annotation |
| `book/ch08/callable.ymm` | converter has no function types (`make_doubler` returns a lambda, `ops` list of functions): hand copy with `function[(int) -> int]` |
| `book/ch08/dispatch.ymm` | `{"+": add, ...}` dict of functions: hand copy with `function[(int, int) -> int]` |
| `book/ch08/lambdarec2.ymm` | converter never reaches the recursive lambda `fact`: hand copy with typed lambdas |
| `book/ch08/namedarg.ymm` | untyped function parameter `f`: hand copy `function[(int) -> int]` (the lambda passes str: overload / union needed, see note) |
| `book/ch08/passparam.ymm` | untyped function parameter `f`: hand copy `function[(int, int) -> int]` |
| `book/ch08/returnconst.ymm` | `-> const list()` bare in the original: hand copy `const list[int]` |
| `book/ch08/returnfn.ymm` | function returning a lambda: hand copy `-> function[(int) -> int]` |
| `book/ch09/ex94.ymm` | converter typed `create() -> Circle` from the one traced call; the method returns `obj()` (the receiver's class): hand copy `-> Shape` |
| `book/ch10/at1.ymm` | `let self.cells = {}` filled with tuple and str keys: hand copy declares `dict[tuple[int, int] \| str, int \| str]` |
| `book/ch10/comp1.ymm` | converter never reached `__plus__`: hand copy `__plus__(k: int) -> Acc` and typed `op=` hooks |
| `book/ch10/fraction.ymm` | `typeof(o) === "integer"` does not narrow `o: Fraction \| int`: hand copy uses `o is int` |
| `book/ch10/table1.ymm` | 101 lines of operator hooks, converter never reached `__nand__` and others: hand copy types every hook |
| `book/ch10/vec1.ymm` | converter wrote `-> vector`: hand copy `-> vector[int]` |
| `book/ch10/vec2.ymm` | converter wrote `-> vector`: hand copy `-> vector[int]` |
| `book/ch11p3/ex046.ymm` | converter saw only `return n`: hand copy `-> int \| None` |
| `book/ch11p3/ex072.ymm` | `let r = safeDivide(10, 0)` is float \| None: hand copy writes the annotation (converter should) |
| `book/ch11x/finally_return_loop.ymm` | converter saw only `return n`: hand copy `-> int \| None` |
| `book/ch11x/result_style.ymm` | `let r = safeDivide(10, 0)` is float \| None: hand copy writes the annotation |
| `book/ch13/f2.ymm` | `let f = FileStream.safe_open(..)` is `file \| None`: hand copy writes the annotation |
| `book/ch13/fs_safeopen.ymm` | `let f = FileStream.safe_open(..)` is `file \| None`: hand copy writes the annotation |
| `book/ch13/lib/bank.ymm` | converter typed `helper -> int` from one traced call; `10 / x` is float: hand copy |
| `book/ch13/logtools.ymm` | converter typed `counts: dict[int, int]` but the keys are strings: hand copy |
| `book/ch14/proj/stage3.ymm` | converter typed field `vars` as `dict[int, int]` (keys are names): hand copy; fall back to d like proj/stage4 if the example needs spread or untyped `other` |
| `book/ch14/proj_old/stage3.ymm` | converter typed field `vars` as `dict[int, int]`: hand copy (same as proj/stage3) |
| `example programs/huffman_tree.ymm` | `data = None` default typed `tuple[int, str]`: hand copy `tuple[int, str] \| None` (compare needs narrowing; d if it cannot be written) |
| `example programs/list_functional_methods.ymm` | `ops` list of lambdas: hand copy with `function[(int) -> int]` |

## (d) dynamic by purpose: relies on behaviour strict mode refuses on purpose

| row | reason |
|---|---|
| `book/ch01/p4/a9.ymm` | main's parameter receives the args list; `a: int=1` conflicts (TypeError at run time is the point) |
| `book/ch01/p5/t4.ymm` | main(args: int = 5): the VM passes a list; strict refuses a non-list type for main's parameter |
| `book/ch02/deep2.ymm` | recursion-depth test whose arguments nest lists one level deeper per call (a, b untypeable) |
| `book/ch03/assign1.ymm` | `a /= 4` makes the int variable a float, then `a &&= 10`: the variable changes type on purpose |
| `book/ch03/assign5.ymm` | `a &= 5` / `name \|= "x"`: op= results change the variable's type |
| `book/ch03/fstr14.ymm` | `d["k"] > 3` on a dict with int and str values (int \| str > int refused) |
| `book/ch04/int_bigback.ymm` | `small = n - 2**70 + 5`: bigint expression that is an int at run time; strict types it bigint |
| `book/ch04/lock_none.ymm` | `let slot := None; slot = 1` deliberate TypeError (locked to None) |
| `book/ch04/lock_numbers.ymm` | `n /= 4` on an int variable is a deliberate TypeError |
| `book/ch04/typed_forms.ymm` | `let w: NoType = "anything"`, `dictionary`, `lambda`: untyped spellings on purpose |
| `book/ch05/ex/deep_param.ymm` | appends an int to a list of lists (shows the shallow copy); strict refuses |
| `book/ch05/ex/nested_alias_dict.ymm` | dict with list and str values (`backup["paths"].append`) |
| `book/ch05/ex/param_modes.ymm` | appends an int to a list of lists |
| `book/ch05/ex/param_shallow.ymm` | appends an int to a list of lists |
| `book/ch05/ex/ref_dict_entry.ymm` | dict with int and list values, entry reference |
| `book/ch05/p6/a09.ymm` | list that contains itself (`a.append(a)`): no finite type |
| `book/ch05/y01.ymm` | `c.next.v = 99` through a `Node \| None` field without a check |
| `book/ch06/b04_extend_errors.ymm` | `l.extend(5)` deliberate TypeError |
| `book/ch06/b08_concat.ymm` | `[3, [4]]` mixed list then `c[3].append(5)` |
| `book/ch06/b13_aggregate.ymm` | `["a", 1].sum()` deliberate TypeError (also `[1, 2.0].sum()` on list[int \| float]) |
| `book/ch06/b15_utilities.ymm` | nested mixed lists (`[1, [2, [3, [4]]]].flatten()`) |
| `book/ch06/b15b_in_place.ymm` | nested mixed lists flattened in place |
| `book/ch06/d04_set_algebra.ymm` | `a.union([1, 2])` deliberate TypeError |
| `book/ch06/g07_range_functional.ymm` | `r.map(f)` on a range is a deliberate TypeError |
| `book/ch06/i02_slice_types.ymm` | `{1, 2}[0:1]` deliberate TypeError (a set cannot be sliced) |
| `book/ch06/j07_functional_errors.ymm` | `nums.map(5)` and `nums.map()` deliberate errors |
| `book/ch06/l05_typed_signature.ymm` | deliberate TypeErrors through typed parameter and return |
| `book/ch06/n03_matrix.ymm` | `multiply(a, [[1.5]])` deliberate TypeError |
| `book/ch06/p10.ymm` | dict literal with int, float, tuple, bool and str keys, list key `{[1]: 2}`, dict.select |
| `book/ch06/p15.ymm` | `" ".join == 0` (method as a value compared), str.resize, upper(false) |
| `book/ch06/p3.ymm` | `a.extend(5)` and `a.extend((1, 2))` deliberate TypeErrors |
| `book/ch06/p4.ymm` | mixed nested lists (`flatten`), `join` of mixed elements, heap and sample methods |
| `book/ch07/foreach_unpack_pairs.ymm` | `[(1, 2), [3, 4]]` tuple and list mixed on purpose; `for a, b in [(1, 2, 3)]` |
| `book/ch07/p7/c05.ymm` | `2**70 - 2**70` is bigint statically, int at run time (typeof prints int) |
| `book/ch07/p7/d08.ymm` | typed function whose only `return` is inside a `for`: the end is reachable (E: missing return) |
| `book/ch07/p7/e03.ymm` | typed function whose only `return` is inside a `for` / `try`: the end is reachable |
| `book/ch07/p7/h01.ymm` | list of int, float and bigint summed into an int accumulator |
| `book/ch07/p7/h02.ymm` | list of int, str, None, list, tuple, set (typeof of each) |
| `book/ch07/search_nested.ymm` | records with `str` and `list[str]` values in one dict |
| `book/ch08/arity.ymm` | `combine("x", 1)` deliberate TypeError (no overload) |
| `book/ch08/methodvalue.ymm` | `show(5)` deliberate TypeError; also bound method value `p.get` / `P.get` (o: method values) |
| `book/ch08/overloadlist.ymm` | `kind([1.5])` deliberate TypeError (no overload) |
| `book/ch09/ex122.ymm` | `kind()` / `k()` on class values then `.speak()`: the class of the result is not known statically (`object()`) |
| `book/ch09/ex124.ymm` | `bad() -> Point` returns an `Other`: deliberate TypeError |
| `book/ch09/ex37.ymm` | `a.fetch()` deliberate AttributeError (method of the subclass only) |
| `book/ch09/ex95.ymm` | `A.__super__` on a class without parent: deliberate AttributeError |
| `book/ch09/ex98.ymm` | `f.show(None)` deliberate TypeError (no overload) |
| `book/ch10/comp7.ymm` | `__minus_eq__` returns a str that replaces the `Acc` variable (variable changes type) |
| `book/ch10/conv4.ymm` | `__to_int__` returns a str on purpose (TypeError); `vector(w)` with `__to_vector__` returning a list |
| `book/ch10/enum6.ymm` | Enum with bool / None / list values: `Dup.name(true)`, `Dup.has(None)` |
| `book/ch10/iter8.ymm` | `list(OnlyAdvance())` deliberate error (class with `__advance__` and no `__traverse__`) |
| `book/ch10/ref3.ymm` | `reset(@o): o = 0` replaces a class instance by an int through a reference |
| `book/ch10/refl12.ymm` | `v.__class_name__` on the elements of a mixed list (int, float, str, None, list, tuple, set, dict, bool): dynamic reflection over a union (the list literal also drops `bool` from its union) |
| `book/ch10/reflect_tools.ymm` | reflection through untyped `obj` parameters (`obj.__mro__`, `__function_names__`, `__variable_pairs__`) |
| `book/ch11p3/ex060.ymm` | `e.x` through `catch ValueError as e` where the thrown value is the subclass (dynamic field) |
| `book/ch11x/no_super.ymm` | `e.x` through `catch ValueError as e` where the thrown value is the subclass; `s.line` deliberate AttributeError |
| `book/ch12/errmod.ymm` | module that uses an undefined name on purpose (`missing_thing`): NameError at run time |
| `book/ch12/y10b.ymm` | typed function that falls off its end on purpose (`println("reachable")` then no return) |
| `book/ch13/b7.ymm` | `Math.Sqrt(true)`: bool to a numeric library function; also `Math.Arcsin(2.0)` domain errors |
| `book/ch13/builtins_errors.ymm` | `sorted(5)`, `abs("x")`, `clamp(5, 10, 0)`: deliberate errors from built-ins |
| `book/ch13/constfn.ymm` | `Sqrt = 5` assigns to an imported function (const): deliberate ConstError; imported function used as a value |
| `book/ch13/import_class_typed.ymm` | `area_of(7)` deliberate TypeError against a typed parameter |
| `book/ch13/leaky.ymm` | module that uses a name from another scope on purpose (`prefix`): NameError |
| `book/ch13/range_limits.ymm` | `range()`, `range("a")`, `range(1, 4, 0)` deliberate errors |
| `book/ch13/scope_starcopy.ymm` | `count += 5` on a variable imported with `import *` (a copy; ConstError at run time) |
| `book/ch14/b2/spread.ymm` | `add3(1, *xs)` / `add3(**{...})`: spread arguments whose count is not static |
| `book/ch14/proj/p5.ymm` | listing fragment of the tally project: calls `evaluate`, `Session`, ... defined in other parts (like proj/p2, p3, p4) |
| `book/ch14/proj_old/p4.ymm` | listing fragment of the tally project (`evaluate`, `TallyError` defined elsewhere) |
| `book/ch14/proj_old/p5.ymm` | listing fragment of the tally project (`evaluate`, `Session`, `ParseFailure` defined in other parts) |
| `book/ch14/proj_old/stage4.ymm` | `None` put into a `list[Fraction \| str]` (like proj/stage4, dynamic-by-purpose) |
| `book/ch15/p4/d/d12.ymm` | `k() -> int` returns 1.5 on purpose |
| `book/ch15/p4/d/e04.ymm` | `q()` on an int: deliberate NotCallableError |
| `book/ch15/p5/rich.ymm` | `d = {"a": 1, "b": [1, 2]}` then `d["b"][0]`: dict with int and list values |
| `book/ch15/p7/d/c09.ymm` | `w(1.5)` deliberate TypeError against `int \| str` |
| `book/ch15/p7/d/c47.ymm` | nested mixed dict `{"x": {"y": [1, {"z": 2}]}}` |
| `example programs/base_conversion.ymm` | bigint arithmetic whose result is an int at run time (`rest % base` index, `from_base` returns a bigint that is `===` an int) |
| `example programs/errors_try_catch_finally.ymm` | `lookup(items, key)` takes a list and a dict (and `safe_div` returns float \| None): no single parameter type |
| `example programs/lists_and_slices.ymm` | `[1, [2, [3, 4]], 5].flatten()` mixed nested list and `xs.get(10, "none")` (int or str) |
| `example programs/matrix_multiplication.ymm` | matrix power grows into bigint values stored into an int matrix |
| `example programs/stack_and_queue.ymm` | one Stack class holds int and str values |
| `example programs/text_table_formatter.ymm` | table rows mix str, int and float cells (`[header] + rows`) |

## (o) owner decision needed

| row | reason |
|---|---|
| `book/ch01/p5/x2.ymm` | built-in `exit` used as a value (`let f := exit`) |
| `book/ch01/p6/many_args.ymm` | 300 typed parameters exceed the 256 typed-declaration limit of one function (E0033 family) |
| `book/ch02/q11.ymm` | `println`, `print` used as values (`println(typeof(println), println, print)`) |
| `book/ch03/fnval1.ymm` | built-in `length` used as a value (`{length}`, `typeof(length)`) |
| `book/ch06/f05_vector_index.ymm` | typed `let copy: vector[int] = v` shares the vector in the strict copy, the untyped original copies it: output differs (VM question) |
| `book/ch08/asvalue.ymm` | built-in `print` used as a value (`typeof(print)`) |
| `book/ch08/fncompare.ymm` | built-in `print` used as a value (`p === print`, `p === max`) |
| `book/ch08/overloadvalue.ymm` | overloaded function used as a value (`let g = f`) |
| `book/ch09/ex128.ymm` | bound method value `t.twice`, `t.get`, `T.get` (method as a value) |
| `book/ch09/ex97.ymm` | bound method values (`t.get`, `[t.get, u.get]`, `T.get`); the converter wrote the type `bound` |
| `book/ch10/bound1.ymm` | `a.__plus__` / `Num.__plus__` bound method values |
| `book/ch10/info1.ymm` | `__var_pairs__`, `__var_values__`: reflection values without a static type (policy: type them `list[tuple[str, object]]` or refuse) |
| `book/ch10/mixed1.ymm` | `o.v` on `Meters \| Feet` (both classes have `v`): union member access needs narrowing under the 2026-12-16 ruling; allow a member present in every class of the union? |
| `book/ch10/mro1.ymm` | `__var_values__` / `__var_pairs__` / `__var_reverse_pairs__` reflection values without a static type |
| `book/ch10/sl2.ymm` | `__at__(k)` receiving a slice: no `slice` type exists (converter wrote `slice`); add a type or refuse? |
| `book/ch13/memberasvalue.ymm` | library function `Abs` used as a value and passed as a parameter (`f(v)`) |
| `book/ch13/n7.ymm` | library function `Abs` as a value (`println(typeof(Abs), Abs)`), then `Abs = 3` |
| `book/ch13/s4.ymm` | `Math.__function_names__`: reflection of a library, no static type |
| `book/ch13/s6.ymm` | library function `Math.Sqrt` used as a value |
| `book/ch15/p7/d/c10.ymm` | built-in `abs` inside a list of functions `[abs, lambda]`; the converter wrote the type `native` |
