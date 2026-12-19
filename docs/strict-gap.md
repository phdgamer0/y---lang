# Strict gap: the `failed` rows of `strict_examples/MANIFEST.tsv` (strict long tail 1)

Start: 178 rows had the status `failed` (the checker refuses the converted copy of a book or example program, and the row was not marked dynamic-by-purpose). 2 of them (`ch07/p7/f04`, `f07`) already converted with the current converter; the other 176 were classified one by one (this file) and worked on in branch `strict/slt1`. The last column is the state at the end of the branch.

Buckets (of 176): g 22, b 34, d 92, o 27, skip 1. After the work: 22 of the g rows and 34 of the b rows are `strict`, every d row is `dynamic-by-purpose` (`OVERRIDES.tsv`), `ch05/u01` is `skip`, 27 rows are open (`failed`: exactly the o rows).

## E0033 `Too many typed declarations in one function`

Rows: `ch15/big/early`, `ch15/p4/early`, `ch15/tour/t_many` (305 times `total += N`) and `ch01/p6/many_args` (300 parameters). The limit is **256 type specs per function chunk** (`ByteCodeCompiler::emitTypeCheck`, `src/compiler.cpp`): `OP_CHECK_TYPE` has a one-byte spec index, and every typed declaration or typed `+=` pushed a new spec even when an identical one already existed. Raising the operand to two bytes would change the bytecode format (`.ymc` / `.yb`), so it was not done. Instead identical specs (same canonical text, same warn flag, no default expressions) are shared: 305 `total += N` on an `int` variable need one spec. The limit now counts different types (256 per function or top level), which no program in the book comes near. Safe: specs are read-only after the compile; the `.ymc` / `.yb` writer and the assembler store the (shorter) list as before. `many_args` is a different limit: the original does not compile (names and constants per function are limited to 256 too, 300 parameter names), so that row is dynamic-by-purpose.

Test: `tests/strict/ok_many_typed_decls`.

## (g) checker gap: fine for strict mode, the checker should accept it

| row | reason | now |
|---|---|---|
| `book/ch03/arith15.ymm` | FIXED | strict + native |
| `book/ch03/arith8.ymm` | FIXED | strict + native |
| `book/ch06/a03_convert.ymm` | FIXED | strict |
| `book/ch06/a04_list_quirk.ymm` | FIXED | strict + native |
| `book/ch06/b12_reverse.ymm` | FIXED | strict + native |
| `book/ch06/d01_set_basics.ymm` | FIXED | strict |
| `book/ch06/d05c_set_bulk.ymm` | FIXED | strict |
| `book/ch06/f03_vector_arith.ymm` | `vector * vector` (element-wise / dot) has no operator typing | strict |
| `book/ch06/h16_string_functional.ymm` | FIXED | strict + native |
| `book/ch06/i04_slice_assign.ymm` | slice assignment from a tuple (`l[-2:] = (5,)`) | strict |
| `book/ch06/j03_functional_types.ymm` | FIXED | strict |
| `book/ch06/j04_functional_dict.ymm` | FIXED | strict |
| `book/ch06/p16.ymm` | FIXED | strict |
| `book/ch09/ex131.ymm` | `super().__construct__()` in a class whose parent has no constructor (VM accepts it): check the VM first | strict |
| `book/ch10/conv3.ymm` | FIXED | strict |
| `book/ch10/iter5.ymm` | FIXED (checker crash: `__traverse__` returning self recursed for ever; test ok_iter_self) | strict + native |
| `book/ch10/un6.ymm` | FIXED | strict |
| `book/ch10/vec1.ymm` | FIXED | strict |
| `book/ch10/vec2.ymm` | FIXED | strict |
| `book/ch15/big/early.ymm` | E0033, 305 typed += each emitted a type spec; identical specs are now shared (FIXED) | strict + native |
| `book/ch15/p4/early.ymm` | E0033 (same, FIXED) | strict + native |
| `book/ch15/tour/t_many.ymm` | E0033 (same, FIXED) | strict + native |

## (b) broken strict copy: the converter's copy is wrong or incomplete, fixed by hand or in the converter

| row | reason | now |
|---|---|---|
| `book/ch01/p5/t6.ymm` | converter wrote bare `args: list`; strict copy needs `list[str]` | strict + native |
| `book/ch03/post3b.ymm` | converter leaves `fns`, `table` bare `function`; hand copy with `function[(int) -> int]` | strict + native |
| `book/ch03/post8.ymm` | converter cannot type a function returning `inc` or a lambda; hand copy | strict + native |
| `book/ch04/conv_list.ymm` | FIXED (empty `list()` as a print argument) | strict + native |
| `book/ch04/decl_branch.ymm` | `let label` has no type; hand copy `let label: str` | strict |
| `book/ch04/p5.ymm` | `let l: list()` bare collection types; hand copy with element types | strict |
| `book/ch04/typed_names.ymm` | `let f: list() = [1]` etc: hand copy with element types | strict |
| `book/ch05/ex/vector_param.ymm` | bare `vector` parameter; hand copy `vector[int]` | strict |
| `book/ch05/p4/a23.ymm` | `let o = None; let r = @o; r = 3`: hand copy `let o: int \| None = None` | strict |
| `book/ch05/p5/a29.ymm` | `let x = None; let r = @x; r = 3`: hand copy `let x: int \| None = None` | strict |
| `book/ch05/p6/a51.ymm` | `let x=None; let y=$x`: hand copy `let x: None = None` | strict |
| `book/ch06/e09_nested.ymm` | FIXED (converter wrote `list[?]`: hand copy `list[int]`) | strict |
| `book/ch06/f05_vector_index.ymm` | FIXED (converter wrote `let copy := v`: `:=` shares a vector (ruling 11) while `=` copies; hand copy `let copy: vector[int] = v`) | strict |
| `book/ch07/p7/a05.ymm` | `let d: dict` bare in the original; hand copy `dict[str, int]` | strict + native |
| `book/ch07/p7/f03.ymm` | `let y = 1 if n else 1/n` is int \| float: hand copy writes the annotation | strict + native |
| `book/ch08/callable.ymm` | converter has no function types (`make_doubler` returns a lambda, `ops` list of functions): hand copy with `function[(int) -> int]` | strict + native |
| `book/ch08/dispatch.ymm` | `{"+": add, ...}` dict of functions: hand copy with `function[(int, int) -> int]` | strict + native |
| `book/ch08/passparam.ymm` | untyped function parameter `f`: hand copy `function[(int, int) -> int]` | strict + native |
| `book/ch08/returnconst.ymm` | `-> const list()` bare in the original: hand copy `const list[int]` | strict |
| `book/ch08/returnfn.ymm` | function returning a lambda: hand copy `-> function[(int) -> int]` | strict + native |
| `book/ch09/ex94.ymm` | converter typed `create() -> Circle` from the one traced call; the method returns `obj()` (the receiver's class): hand copy `-> Shape` | strict |
| `book/ch10/at1.ymm` | `let self.cells = {}` filled with tuple and str keys: hand copy declares `dict[tuple[int, int] \| str, int \| str]` | strict |
| `book/ch10/comp1.ymm` | converter never reached `__plus__`: hand copy `__plus__(k: int) -> Acc` and typed `op=` hooks | strict |
| `book/ch10/fraction.ymm` | `typeof(o) === "integer"` does not narrow `o: Fraction \| int`: hand copy uses `o is int` | strict |
| `book/ch11p3/ex046.ymm` | converter saw only `return n`: hand copy `-> int \| None` | strict |
| `book/ch11p3/ex072.ymm` | `let r = safeDivide(10, 0)` is float \| None: hand copy writes the annotation (converter should) | strict + native |
| `book/ch11x/finally_return_loop.ymm` | converter saw only `return n`: hand copy `-> int \| None` | strict |
| `book/ch11x/result_style.ymm` | `let r = safeDivide(10, 0)` is float \| None: hand copy writes the annotation | strict + native |
| `book/ch13/f2.ymm` | `let f = FileStream.safe_open(..)` is `file \| None`: hand copy writes the annotation | strict |
| `book/ch13/fs_safeopen.ymm` | `let f = FileStream.safe_open(..)` is `file \| None`: hand copy writes the annotation | strict |
| `book/ch13/lib/bank.ymm` | converter typed `helper -> int` from one traced call; `10 / x` is float: hand copy | strict + native |
| `book/ch13/logtools.ymm` | converter typed `counts: dict[int, int]` but the keys are strings: hand copy | strict |
| `example programs/list_functional_methods.ymm` | `ops` list of lambdas: hand copy with `function[(int) -> int]` | strict |
| `example programs/wordle.ymm` | FIXED by hand copy (needed `string()` signature, typed multi-declaration) | strict |

## (d) dynamic by purpose: relies on behaviour strict mode refuses on purpose

| row | reason | now |
|---|---|---|
| `book/ch01/p4/a9.ymm` | main's parameter receives the args list; `a: int=1` conflicts (TypeError at run time is the point) | dynamic-by-purpose |
| `book/ch01/p5/t4.ymm` | main(args: int = 5): the VM passes a list; strict refuses a non-list type for main's parameter | dynamic-by-purpose |
| `book/ch01/p6/e4.ymm` | `x = x ^ i`: `^` is the logical xor and gives a bool, so the int variable `x` becomes a bool | dynamic-by-purpose |
| `book/ch02/deep2.ymm` | recursion-depth test whose arguments nest lists one level deeper per call (a, b untypeable) | dynamic-by-purpose |
| `book/ch03/assign1.ymm` | `a /= 4` makes the int variable a float, then `a &&= 10`: the variable changes type on purpose | dynamic-by-purpose |
| `book/ch03/assign5.ymm` | `a &= 5` / `name \|= "x"`: op= results change the variable's type | dynamic-by-purpose |
| `book/ch03/fstr14.ymm` | `d["k"] > 3` on a dict with int and str values (int \| str > int refused) | dynamic-by-purpose |
| `book/ch04/int_bigback.ymm` | `small = n - 2**70 + 5`: bigint expression that is an int at run time; strict types it bigint | dynamic-by-purpose |
| `book/ch04/lock_none.ymm` | `let slot := None; slot = 1` deliberate TypeError (locked to None) | dynamic-by-purpose |
| `book/ch04/lock_numbers.ymm` | `n /= 4` on an int variable is a deliberate TypeError | dynamic-by-purpose |
| `book/ch04/none_basic.ymm` | `typeof(unset)` of an untyped `let unset` prints NoType: a strict copy prints None | dynamic-by-purpose |
| `book/ch04/typed_forms.ymm` | `let w: NoType = "anything"`, `dictionary`, `lambda`: untyped spellings on purpose | dynamic-by-purpose |
| `book/ch05/ex/deep_param.ymm` | appends an int to a list of lists (shows the shallow copy); strict refuses | dynamic-by-purpose |
| `book/ch05/ex/nested_alias_dict.ymm` | dict with list and str values (`backup["paths"].append`) | dynamic-by-purpose |
| `book/ch05/ex/param_modes.ymm` | appends an int to a list of lists | dynamic-by-purpose |
| `book/ch05/ex/param_shallow.ymm` | appends an int to a list of lists | dynamic-by-purpose |
| `book/ch05/ex/ref_dict_entry.ymm` | dict with int and list values, entry reference | dynamic-by-purpose |
| `book/ch05/p4/f08.ymm` | `c.l.append(2)` on a `let const c`: the original ends with ConstError on purpose (the checker reports it) | dynamic-by-purpose |
| `book/ch05/p6/a09.ymm` | list that contains itself (`a.append(a)`): no finite type | dynamic-by-purpose |
| `book/ch05/y01.ymm` | `c.next.v = 99` through a `Node \| None` field without a check | dynamic-by-purpose |
| `book/ch06/b04_extend_errors.ymm` | `l.extend(5)` deliberate TypeError | dynamic-by-purpose |
| `book/ch06/b08_concat.ymm` | `[3, [4]]` mixed list then `c[3].append(5)` | dynamic-by-purpose |
| `book/ch06/b13_aggregate.ymm` | `["a", 1].sum()` deliberate TypeError (also `[1, 2.0].sum()` on list[int \| float]) | dynamic-by-purpose |
| `book/ch06/b15_utilities.ymm` | nested mixed lists (`[1, [2, [3, [4]]]].flatten()`) | dynamic-by-purpose |
| `book/ch06/b15b_in_place.ymm` | nested mixed lists flattened in place | dynamic-by-purpose |
| `book/ch06/d04_set_algebra.ymm` | `a.union([1, 2])` deliberate TypeError | dynamic-by-purpose |
| `book/ch06/g07_range_functional.ymm` | `r.map(f)` on a range is a deliberate TypeError | dynamic-by-purpose |
| `book/ch06/i02_slice_types.ymm` | `{1, 2}[0:1]` deliberate TypeError (a set cannot be sliced) | dynamic-by-purpose |
| `book/ch06/j07_functional_errors.ymm` | `nums.map(5)` and `nums.map()` deliberate errors | dynamic-by-purpose |
| `book/ch06/l05_typed_signature.ymm` | deliberate TypeErrors through typed parameter and return | dynamic-by-purpose |
| `book/ch06/n03_matrix.ymm` | `multiply(a, [[1.5]])` deliberate TypeError | dynamic-by-purpose |
| `book/ch06/p10.ymm` | dict literal with int, float, tuple, bool and str keys, list key `{[1]: 2}`, dict.select | dynamic-by-purpose |
| `book/ch06/p15.ymm` | `" ".join == 0` (method as a value compared), str.resize, upper(false) | dynamic-by-purpose |
| `book/ch06/p3.ymm` | `a.extend(5)` and `a.extend((1, 2))` deliberate TypeErrors | dynamic-by-purpose |
| `book/ch06/p4.ymm` | mixed nested lists (`flatten`), `join` of mixed elements, heap and sample methods | dynamic-by-purpose |
| `book/ch06/p8.ymm` | mixed set literal `{1, 2.0, "a", (1, 2)}` (a tuple next to scalars has no element type); set + set | dynamic-by-purpose |
| `book/ch07/foreach_unpack_pairs.ymm` | `[(1, 2), [3, 4]]` tuple and list mixed on purpose; `for a, b in [(1, 2, 3)]` | dynamic-by-purpose |
| `book/ch07/p7/c05.ymm` | `2**70 - 2**70` is bigint statically, int at run time (typeof prints int) | dynamic-by-purpose |
| `book/ch07/p7/d07.ymm` | `__traverse__` only throws (its result is None): looping over the object is a deliberate error | dynamic-by-purpose |
| `book/ch07/p7/d08.ymm` | typed function whose only `return` is inside a `for`: the end is reachable (E: missing return) | dynamic-by-purpose |
| `book/ch07/p7/e03.ymm` | typed function whose only `return` is inside a `for` / `try`: the end is reachable | dynamic-by-purpose |
| `book/ch07/p7/h01.ymm` | list of int, float and bigint summed into an int accumulator | dynamic-by-purpose |
| `book/ch07/p7/h02.ymm` | list of int, str, None, list, tuple, set (typeof of each) | dynamic-by-purpose |
| `book/ch07/search_nested.ymm` | records with `str` and `list[str]` values in one dict | dynamic-by-purpose |
| `book/ch08/arity.ymm` | `combine("x", 1)` deliberate TypeError (no overload) | dynamic-by-purpose |
| `book/ch08/lambdarec2.ymm` | `fact2(self_fn, n)` takes itself as an argument: its function type is recursive and cannot be written (the self-reference of the global `fact` is accepted now, test ok_lambda_self_ref) | dynamic-by-purpose |
| `book/ch08/methodvalue.ymm` | `show(5)` deliberate TypeError; also bound method value `p.get` / `P.get` (o: method values) | dynamic-by-purpose |
| `book/ch08/namedarg.ymm` | `apply(f, x)` is called with an int function and a str function (needs generics: `f` takes `int` in one call and `str` in the next) | dynamic-by-purpose |
| `book/ch08/overloadbool.ymm` | `f(true)` picks the int overload: a bool is an int to the VM, strict keeps bool and int apart (g(true) for `x: int` is an error too) | dynamic-by-purpose |
| `book/ch08/overloadlist.ymm` | `kind([1.5])` deliberate TypeError (no overload) | dynamic-by-purpose |
| `book/ch09/ex122.ymm` | `kind()` / `k()` on class values then `.speak()`: the class of the result is not known statically (`object()`) | dynamic-by-purpose |
| `book/ch09/ex124.ymm` | `bad() -> Point` returns an `Other`: deliberate TypeError | dynamic-by-purpose |
| `book/ch09/ex37.ymm` | `a.fetch()` deliberate AttributeError (method of the subclass only) | dynamic-by-purpose |
| `book/ch09/ex95.ymm` | `A.__super__` on a class without parent: deliberate AttributeError | dynamic-by-purpose |
| `book/ch09/ex98.ymm` | `f.show(None)` deliberate TypeError (no overload) | dynamic-by-purpose |
| `book/ch10/assign1.ymm` | `g.b = 6` adds an undeclared field at run time (the `__assign__` hook is not called for fields); strict refuses undeclared fields on purpose | dynamic-by-purpose |
| `book/ch10/comp7.ymm` | `__minus_eq__` returns a str that replaces the `Acc` variable (variable changes type) | dynamic-by-purpose |
| `book/ch10/conv4.ymm` | `__to_int__` returns a str on purpose (TypeError); `vector(w)` with `__to_vector__` returning a list | dynamic-by-purpose |
| `book/ch10/enum6.ymm` | Enum with bool / None / list values: `Dup.name(true)`, `Dup.has(None)` | dynamic-by-purpose |
| `book/ch10/iter8.ymm` | `list(OnlyAdvance())` deliberate error (class with `__advance__` and no `__traverse__`) | dynamic-by-purpose |
| `book/ch10/ref3.ymm` | `reset(@o): o = 0` replaces a class instance by an int through a reference | dynamic-by-purpose |
| `book/ch10/refl12.ymm` | `v.__class_name__` on the elements of a mixed list (int, float, str, None, list, tuple, set, dict, bool): dynamic reflection over a union (the list literal also drops `bool` from its union) | dynamic-by-purpose |
| `book/ch10/reflect_tools.ymm` | reflection through untyped `obj` parameters (`obj.__mro__`, `__function_names__`, `__variable_pairs__`) | dynamic-by-purpose |
| `book/ch10/table1.ymm` | the `op=` hooks return a str that replaces the variable (`c1 += 2` makes c1 the text "plus_eq"); the mirrored comparison `1 < t` is accepted now (FIXED, test ok_cmp_mirror) | dynamic-by-purpose |
| `book/ch11p3/ex060.ymm` | `e.x` through `catch ValueError as e` where the thrown value is the subclass (dynamic field) | dynamic-by-purpose |
| `book/ch11x/no_super.ymm` | `e.x` through `catch ValueError as e` where the thrown value is the subclass; `s.line` deliberate AttributeError | dynamic-by-purpose |
| `book/ch12/errmod.ymm` | module that uses an undefined name on purpose (`missing_thing`): NameError at run time | dynamic-by-purpose |
| `book/ch12/y10b.ymm` | typed function that falls off its end on purpose (`println("reachable")` then no return) | dynamic-by-purpose |
| `book/ch13/b7.ymm` | `Math.Sqrt(true)`: bool to a numeric library function; also `Math.Arcsin(2.0)` domain errors | dynamic-by-purpose |
| `book/ch13/builtins_errors.ymm` | `sorted(5)`, `abs("x")`, `clamp(5, 10, 0)`: deliberate errors from built-ins | dynamic-by-purpose |
| `book/ch13/constfn.ymm` | `Sqrt = 5` assigns to an imported function (const): deliberate ConstError; imported function used as a value | dynamic-by-purpose |
| `book/ch13/import_class_typed.ymm` | `area_of(7)` deliberate TypeError against a typed parameter | dynamic-by-purpose |
| `book/ch13/leaky.ymm` | module that uses a name from another scope on purpose (`prefix`): NameError | dynamic-by-purpose |
| `book/ch13/range_limits.ymm` | `range()`, `range("a")`, `range(1, 4, 0)` deliberate errors | dynamic-by-purpose |
| `book/ch13/scope_starcopy.ymm` | `count += 5` on a variable imported with `import *` (a copy; ConstError at run time) | dynamic-by-purpose |
| `book/ch14/b2/spread.ymm` | `add3(1, *xs)` / `add3(**{...})`: spread arguments whose count is not static | dynamic-by-purpose |
| `book/ch14/proj/p5.ymm` | listing fragment of the tally project: calls `evaluate`, `Session`, ... defined in other parts (like proj/p2, p3, p4) | dynamic-by-purpose |
| `book/ch14/proj/stage3.ymm` | `evaluate` returns `[None, value]` or `[name, value]`: a list that holds None or a str next to a Fraction (same as the dynamic-by-purpose proj/stage4) | dynamic-by-purpose |
| `book/ch14/proj_old/p4.ymm` | listing fragment of the tally project (`evaluate`, `TallyError` defined elsewhere) | dynamic-by-purpose |
| `book/ch14/proj_old/p5.ymm` | listing fragment of the tally project (`evaluate`, `Session`, `ParseFailure` defined in other parts) | dynamic-by-purpose |
| `book/ch14/proj_old/stage3.ymm` | same as proj/stage3 (list holding None or a str next to a Fraction) | dynamic-by-purpose |
| `book/ch14/proj_old/stage4.ymm` | `None` put into a `list[Fraction \| str]` (like proj/stage4, dynamic-by-purpose) | dynamic-by-purpose |
| `book/ch15/p4/d/d12.ymm` | `k() -> int` returns 1.5 on purpose | dynamic-by-purpose |
| `book/ch15/p4/d/e04.ymm` | `q()` on an int: deliberate NotCallableError | dynamic-by-purpose |
| `book/ch15/p5/rich.ymm` | `d = {"a": 1, "b": [1, 2]}` then `d["b"][0]`: dict with int and list values | dynamic-by-purpose |
| `book/ch15/p7/d/c09.ymm` | `w(1.5)` deliberate TypeError against `int \| str` | dynamic-by-purpose |
| `book/ch15/p7/d/c47.ymm` | nested mixed dict `{"x": {"y": [1, {"z": 2}]}}` | dynamic-by-purpose |
| `example programs/huffman_tree.ymm` | the tree is built from `Node \| None` links that are walked without a check (`start.data`), `other:object()` is compared, nodes hold tuples or None | dynamic-by-purpose |
| `example programs/lists_and_slices.ymm` | `[1, [2, [3, 4]], 5].flatten()` mixed nested list and `xs.get(10, "none")` (int or str) | dynamic-by-purpose |
| `example programs/matrix_multiplication.ymm` | matrix power grows into bigint values stored into an int matrix | dynamic-by-purpose |
| `example programs/text_table_formatter.ymm` | table rows mix str, int and float cells (`[header] + rows`) | dynamic-by-purpose |
| `book/ch01/p6/many_args.ymm` | the original does not compile (E0033: 300 parameter names exceed the 256 names / constants per function): a limit demo | dynamic-by-purpose |

## (o) owner decision needed

| row | reason | now |
|---|---|---|
| `book/ch01/p5/x2.ymm` | built-in `exit` used as a value (`let f := exit`) | (ruling 1: one signature is a function value; hand copy where needed) | strict |
| `book/ch02/q11.ymm` | `println`, `print` used as values (`println(typeof(println), println, print)`) | (ruling 1: print / println / Math.Abs have several signatures: refused, wrap in a lambda; the row tests the value itself) | dynamic-by-purpose |
| `book/ch03/fnval1.ymm` | built-in `length` used as a value (`{length}`, `typeof(length)`) | (ruling 1: one signature is a function value; hand copy where needed) | strict |
| `book/ch06/a05_pair.ymm` | built-in `pair(keys, values)` / `dict(pair(...))` / `dict("a": 1)`: there is no `pair` type to give them (OWNER: add an opaque `pair[K, V]` type, or refuse `pair` in strict files?) | (ruling 3: pair[K, V], dict(pair, ...), dict(k: v) typed like a literal) | strict |
| `book/ch06/p22.ymm` | built-in `pair(keys, values)` / `dict(pair(...))` / `dict("a": 1)`: there is no `pair` type to give them (OWNER: add an opaque `pair[K, V]` type, or refuse `pair` in strict files?) | (ruling 3: deliberate TypeError, pair(str, list)) | dynamic-by-purpose |
| `book/ch06/p23.ymm` | built-in `pair(keys, values)` / `dict(pair(...))` / `dict("a": 1)`: there is no `pair` type to give them (OWNER: add an opaque `pair[K, V]` type, or refuse `pair` in strict files?) (the rest of the row, empty collections and list(7), is accepted now) | (ruling 3: pair[K, V], dict(pair, ...), dict(k: v) typed like a literal) | strict |
| `book/ch08/asvalue.ymm` | built-in `print` used as a value (`typeof(print)`) | (ruling 1: print / println / Math.Abs have several signatures: refused, wrap in a lambda; the row tests the value itself) | dynamic-by-purpose |
| `book/ch08/fncompare.ymm` | built-in `print` used as a value (`p === print`, `p === max`) | (ruling 1: print / println / Math.Abs have several signatures: refused, wrap in a lambda; the row tests the value itself) | dynamic-by-purpose |
| `book/ch08/overloadvalue.ymm` | overloaded function used as a value (`let g = f`) | (ruling 2: an overloaded function is no value, and an unbound method needs its instance; the row tests that) | dynamic-by-purpose |
| `book/ch09/ex128.ymm` | bound method value `t.twice`, `t.get`, `T.get` (method as a value) | (ruling 2: bound / unbound method values; hand copy) | strict |
| `book/ch09/ex97.ymm` | bound method values (`t.get`, `[t.get, u.get]`, `T.get`); the converter wrote the type `bound` | (ruling 2: an overloaded function is no value, and an unbound method needs its instance; the row tests that) | dynamic-by-purpose |
| `book/ch10/bound1.ymm` | `a.__plus__` / `Num.__plus__` bound method values | (ruling 2: bound / unbound method values; hand copy) | strict |
| `book/ch10/info1.ymm` | `__var_pairs__`, `__var_values__`: reflection values without a static type (policy: type them `list[tuple[str, object]]` or refuse) | (ruling 4: value reflection is json (narrow it), Math.__function_names__ is dict[str, list[str]] like a class's (the VM gives a dict, not a list)) | strict |
| `book/ch10/mixed1.ymm` | `o.v` on `Meters \| Feet` (both classes have `v`): union member access needs narrowing under the 2026-12-16 ruling; allow a member present in every class of the union? | (ruling 5: a field every class of the union has with one type reads without narrowing) | strict |
| `book/ch10/mro1.ymm` | `__var_values__` / `__var_pairs__` / `__var_reverse_pairs__` reflection values without a static type | (ruling 4: value reflection is json (narrow it), Math.__function_names__ is dict[str, list[str]] like a class's (the VM gives a dict, not a list)) | strict |
| `book/ch10/sl2.ymm` | `__at__(k)` receiving a slice: no `slice` type exists (converter wrote `slice`); add a type or refuse? | (ruling 6: built-in slice type (colon slices; x[a..b] passes a range)) | strict |
| `book/ch13/collection_builders.ymm` | `dict("a": 1, "b": 2)` keyword form of dict: same question as pair (OWNER: type `dict(k: v, ...)` as dict[str, V]?) | (ruling 3: pair[K, V], dict(pair, ...), dict(k: v) typed like a literal) | strict |
| `book/ch13/memberasvalue.ymm` | library function `Abs` used as a value and passed as a parameter (`f(v)`) | (ruling 1: one signature is a function value; hand copy where needed) | strict |
| `book/ch13/n7.ymm` | library function `Abs` as a value (`println(typeof(Abs), Abs)`), then `Abs = 3` | (ruling 1: print / println / Math.Abs have several signatures: refused, wrap in a lambda; the row tests the value itself) | dynamic-by-purpose |
| `book/ch13/p4.ymm` | built-in `pair(keys, values)` / `dict(pair(...))` / `dict("a": 1)`: there is no `pair` type to give them (OWNER: add an opaque `pair[K, V]` type, or refuse `pair` in strict files?); `println(pair(...))` also prints an object address | (ruling 3: prints the address of a pair: output differs on every run) | skip |
| `book/ch13/pair_builder.ymm` | built-in `pair(keys, values)` / `dict(pair(...))` / `dict("a": 1)`: there is no `pair` type to give them (OWNER: add an opaque `pair[K, V]` type, or refuse `pair` in strict files?) | (ruling 3: pair[K, V], dict(pair, ...), dict(k: v) typed like a literal) | strict |
| `book/ch13/s4.ymm` | `Math.__function_names__`: reflection of a library, no static type | (ruling 4: value reflection is json (narrow it), Math.__function_names__ is dict[str, list[str]] like a class's (the VM gives a dict, not a list)) | strict |
| `book/ch13/s6.ymm` | library function `Math.Sqrt` used as a value | (ruling 1: one signature is a function value; hand copy where needed) | strict |
| `book/ch15/p7/d/c10.ymm` | built-in `abs` inside a list of functions `[abs, lambda]`; the converter wrote the type `native` | (ruling 1: one signature is a function value; hand copy where needed) | strict |
| `example programs/base_conversion.ymm` | `rest % base` / `from_base` are bigint at the type level but ints at run time (typeof prints int): OWNER: should the checker accept a bigint-typed value where an int index / `===` against an int is used when the value is small, or must the VM return int for bigint results that fit? (also ch04/int_bigback, ch07/p7/c05) | (ruling 7: bigint is never an int by itself; the error says to write int(x); hand copy; `===` of a typed bigint and an int is false at run time even when equal, the copy compares with `<` / `>`) | strict |
| `example programs/errors_try_catch_finally.ymm` | `lookup(items, key)` is called with a list and with a dict: needs generics or overloads on the container type (OWNER: add parameter overloads on type, as in `ch08/arity`, to strict, or keep this dynamic?) | (found while writing the generics design: two overloads on the container type (lookup(items: list[int], key: int) and lookup(items: dict[str, int], key: str)) are enough, no generics needed) | strict |
| `example programs/stack_and_queue.ymm` | one Stack class holds both int and str values (`list[int \| str]` needs push/pop result types int \| str): needs generic classes `Stack[T]` (OWNER: planned?) | failed |

## skip: cannot be verified

| row | reason | now |
|---|---|---|
| `book/ch05/u01.ymm` | the program prints wall-clock times (`Time.Clock()`): its output differs on every run, so no strict copy can be compared | skip |

## What changed (checker, converter, tests)

Checker / signatures (each has an `ok_*` test in `tests/strict`):

* `compiler.cpp`: shared type specs (`ok_many_typed_decls`).
* `1 < t` with a class on the right uses the mirrored hook `__greater__` (the VM does) (`ok_cmp_mirror`).
* `-c` of a class without `__negative__` falls back to `__r_minus__` (`0 - c`) (`ok_neg_rminus`).
* `str + None` and `None + str` join the text (`ok_str_plus_none`).
* An empty `[]`, `{}`, `{,}`, `list()`, `set()`, `dict()` handed to `print` / `println` / `string` / `repr` / `typeof` has the element type None; `tuple()` is the empty tuple; `list(7)`, `list(a, b, ...)`, `set(a, b, ...)`, `tuple(a, b, ...)`, `string()` have signatures (`ok_empty_print_args`).
* `__traverse__` returning `self` made the checker recurse for ever (SIGSEGV on `ch10/iter5`): depth guard (`ok_iter_self`).
* `range(obj)` / `vector(obj)` use `__to_range__` / `__to_vector__` (`ok_conv_hooks`).
* Functional methods: `select` / `reject` / `map` / `partition` / `find` / `All_Of` ... on sets and dicts (the predicate gets the key), `str.map` to a non-str, `str.find(f)`, `str.partition(f)`, `list.reverse(false, f)` (`ok_functional_more`).
* Slice assignment from a tuple (`l[-2:] = (5,)`) (`ok_slice_assign_tuple`).
* `super().__construct__()` with no parent constructor is a no-op (`ok_super_no_ctor`).
* `vector * vector` is the dot product (a number), unary minus on a vector (`ok_vector_dot_neg`).
* A global `let f: function[...] = lambda ...` may call `f` in its own body (`ok_lambda_self_ref`).

Converter (`scripts/to_strict.py`): a `let r = f(...)` whose value the checker names as a union (`int | None`, `file | None`) gets that annotation; an empty `list()` stored with `:=` is typed like `[]`. Known converter trap found on the way: `let copy := v` of a vector shares it (ruling 11) while `=` copies, so the converter must not turn `let copy = v` into `:=` for a vector (`ch06/f05_vector_index` was a hand copy `let copy: vector[int] = v`).

## Questions for the owner (the o rows)

1. **Built-ins and library functions as values** (`ch01/p5/x2` `exit`, `ch02/q11` / `ch08/asvalue` / `ch08/fncompare` `print` / `println`, `ch03/fnval1` `length`, `ch15/p7/d/c10` `abs` in a list, `ch13/memberasvalue` / `n7` `Abs`, `ch13/s6` `Math.Sqrt`). The checker refuses them (S0031 "cannot be used as a value: call it"). Should a built-in or library function with ONE signature row be a first-class value in a strict file, typed `function[(...) -> R]` from its row (`let f = abs` is `function[(int) -> int]` or refused because `abs` has several rows)? And `typeof(print)` / `print === print` need the value to exist at all. Supporting it needs the native backend to wrap the built-in; refusing keeps the 9 rows dynamic.
2. **Method values** (`ch09/ex128`, `ex97`, `ch10/bound1`, `ch08/overloadvalue`): `let g = t.twice`, `T.get`, `a.__plus__`, and an overloaded function used as a value (`let g = f` with two overloads). Support bound methods as `function[...]` values (`T.get` takes the receiver as first argument), or refuse them? An overloaded name as a value has no single type: refuse (as now) unless you want an `overloaded[...]` type.
3. **`pair` and `dict(...)`** (`ch06/a05_pair`, `p22`, `p23`, `ch13/p4`, `pair_builder`, `collection_builders`): `pair(keys, values)` returns an opaque `pair` object (printing it shows an address), `dict(pair(k, v))` and `dict("a": 1, "b": 2)` build dicts. Add an opaque generic `pair[K, V]` type and `dict(pair[K, V]) -> dict[K, V]`, `dict(k: v, ...) -> dict[str, V]`, or refuse `pair` in strict files?
4. **Reflection values without a static type** (`ch10/info1`, `mro1`, `ch13/s4`): `__var_pairs__`, `__var_values__`, `__var_reverse_pairs__`, `Math.__function_names__`. Type them (`list[tuple[str, object]]`, `list[object]`, `list[str]`) or keep refusing? `__var_names__` and the counts already have types.
5. **Union member access** (`ch10/mixed1`): `o.v` on `Meters | Feet` where every class of the union declares `v` with the same type. The 2026-12-16 ruling asks for narrowing; may a member that all classes of the union declare with the same type be read without narrowing?
6. **A `slice` type** (`ch10/sl2`): `__at__(k)` gets an int, a str or a slice. The checker has no `slice` type. Add one (valid only as `__at__` / `__put__` key parameter alternatives), or refuse hooks that take slices?
7. **Bigint results that fit an int** (`example programs/base_conversion`, and the d rows `ch04/int_bigback`, `ch07/p7/c05`): `2**70 - 2**70` is a bigint to the checker and an `int` at run time (`typeof` prints int), so `DIGITS[rest % base]` and `from_base(...) === 1000` are refused. Should the checker accept a bigint where an int is wanted when it fits (runtime narrowing, like the VM's own normalisation), or must the program say `int(...)`?
8. **Generics** (`example programs/errors_try_catch_finally` `lookup(items, key)` with a list and a dict, `stack_and_queue` one `Stack` holding int and str, `ch08/namedarg` `apply(f, x)` called with `int -> int` and `str -> str`, `ch08/lambdarec2` a function that takes itself): all need either generic functions / classes or parameter overloads by container type. Planned, or dynamic for good?
