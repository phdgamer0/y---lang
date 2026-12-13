# Strict mode, long-tail batch 3 (LT3)

Branch `strict/lt3` from `f1cc995` (`feature-transpiler`). Task: take more of the refused strict examples to the native backend, each one only where the native output equals the VM's.
Every shape was probed on the VM first (probe programs are not kept); the tests under `tests/strict/native/lt3_*` compare native with the VM, `tests/strict/refused/lt3_*` pin what stays refused.

Native count: 1,971 -> 2,016 of 2,299 strict examples (+45). `strict_examples_check.py --all` row: `ALL 3870 2299 2016 1039 41 20 471`, 0 verification failures.

## What is native now (programs gained per reason)

| reason at the base | gained | what was done |
|---|---:|---|
| vectors: `variable type vector[int]` (14), `import of Vector` (4), vector literals / `expression kind` (about 7) | 23 | a vector is the VM's own `VectorObject` held in a `ys::Vec` (`include/ylang/strict_rt.hpp`); every operator and method runs in the VM (`valBin`, `call_method`), so errors, texts and printing are the VM's. See "Vectors" below |
| tuples that hold lists (11, `in5` is counted under vectors) | 10 | a tuple of scalars and lists of ints / floats / bools is the VM's tuple in a `ys::V`; the const rule of the VM is replayed by the VM itself. See "Tuples that hold lists" below |
| `$` copy of a dict of lists | 2 | `ys::ddeep`: the lists are copied too, one copy per list (a list held under two keys stays one list), the copy fills in the order of the original as `ys::dcopy` does |
| loop over the lists of a dict | 3 | `for k, v in d` (v is a copy of the list) and `for k, @v in d` (v is the list the dict holds: the snapshot of the pairs keeps the cell) over `dict[K, list[...]]`; the reference form has the old rules (a local dict the body never mentions) |
| `++` / `--` as a value on objects | 4 | `ys::dp` copy before the call for the postfix value, the place after it for the prefix value, the result of `__increment__` stored into the place. Also the statement form: see "Bug found" |
| `$` parameter holding objects | 3 | the call site hands over `ys::dp(arg)` (the `__clone__` hook runs once per object at the call); one such parameter per call and no effects in the other arguments |
| `__clone__` that does not return its own class | 2 | a hook that returns `None`: the hook runs, then the VM's `TypeError: __clone__ must return the new object (it returned nothing)` at the position of the `$` |
| top-level `let g` twice | 2 | the second `let g : T = v` of the file (same scalar type, both typed or both inferred) is the same name bound again; the functions read the latest value, so it is emitted as an assignment at that point of the top level |

Total 45 (counted from the manifest by the reason it had at the base). Three refused tests of earlier batches (`s17_clone_noreturn`, `s17_deep_param`, `s19_library_import`) became native and moved to `tests/strict/native`.

## Vectors

Probed on the VM (the book names its vector examples `vector_shared`, but the VM copies):

* `let v2 := v1`, a typed `let`, an assignment and a by-value parameter make a **new** vector (`shallowCopy`); `$v` too. So the C++ copy of a `ys::Vec` is a new `VectorObject` (`vec_dup`), and a temporary is moved: the same trick as `std::vector` for lists.
* elements keep their own kind (`<1, 2.5>` prints `<1, 2.5>`); a typed `vector[float]` coerces ints at the bind and on an element write (`<1.0, 2.0>`).
* `+ - *` (vector with vector, `*` with a number either side), `/` (number on the right), `===` / `!==` / `==` (within 1e-9), `<` ... `>=` (by length, `orderLess`), `is in` (by number value: `4.0 is in <3, 4>` is true), `sum` / `max` / `min`, `length`, `typeof`, index and index assignment (`Vector index out of range`, `Vector assignment index out of range`), `for e in v` (live: the VM reads the vector at every round), `for @e in v`, and the methods `dimension magnitude unitVec dot cross projectOnto vector_reversal expand shrink`.
* the library constructor `vector(...)` (no argument: three float zeros; mixed arguments keep their kinds).

What the native backend does (all through the VM): `vec_new`, `vec_geti` / `vec_getf` (a typed read), `vec_set`, `vec_vcall` (operator), `vec_ord` (ordering as `OP_LT` does), `vec_has`, and `call_method`.

The checker's vector types are not always true, so the emitter does not trust them where they lie:

* **mixed literals** (`<1, 2.5>`, `vector(1.5, 2)`, `<>`) and the vector of `1 is in <>` (no type at all) are "unchecked": a variable that holds one can only be printed, measured (`length`, `.dimension()`, `typeof`) and searched; any other use is refused (`vmixed`).
* `vector[int] / 2`, `vector[int] * 2.5`, `vector[int] + vector[float]`: the checker says `vector[int]`, the VM makes floats. Refused when the result type the checker states differs from what the VM makes (int for int op int, float otherwise; `/` is always float).
* `.cross` of two vectors gives a scalar for two dimensions, the checker says vector: only a direct `println` argument takes it (the printed form of the VM's result).
* `expand` appends the int `0` even to a float vector (the checker allows it for int vectors only), so no float vector sees it.
* a `vector` parameter, result, field, global, `const` vector and a vector in a collection stay refused (the const-view of a bound value and sharing were not probed).

Known gap: an int element that outgrows 64 bits (`<9223372036854775807> + <1>`) raises an internal `TypeError` natively instead of becoming a BigInt (elements are read as `long long`); not seen in any example.

## Tuples that hold lists

Probed: every tuple that was not made by `$` has const elements (`t[0].append(5)` raises `ConstError: Cannot call mutating method 'append' on const object`), a `$` copy has mutable ones, a copy of a copy (`let u := t`) is const again; `t[0] = x` raises `MutationError`; `@t[1]` raises `OwnershipError: Cannot take reference of this type (tuple() elements cannot be referenced)`; a list put in a tuple is the list of the variable it came from (shared).
Rule: a tuple of `int | float | bool | str` and `list[int | float | bool]` with at least one list is a `ys::V` that holds the VM's tuple; the list elements are the VM's lists. `$` is the VM's own deep copy (`CloneDunderScope`, as `OP_DEEP_COPY`), `let u := t` a `shallowCopy`, `t[0].append(x)` runs the VM's method on the element (so the ConstError comes from the VM). The lists put into a tuple literal are fresh (a literal, `$a`) or a variable the function never changes (so the sharing cannot be seen); `(x, x)` makes one list used twice, so `$` keeps it shared.
Stays refused: a list variable that the function changes (`deep_tuple`, `p11`: `a.append(2)` must show in the tuple), a dict element (`b43`), a tuple passed to or returned from a function, assigned again, a `const` tuple, a tuple in a collection.

## Bug found in an earlier stage (fixed)

The statement `d++` on an object whose `__increment__` returns a **new** object (`-> D: return D(self.n + 10)`) dropped the result: the native `d` stayed `D(1)`, the VM's became `D(11)`. The statement form now stores the result into the place (a `None` result keeps the object), the same code as the value form. Test `lt3_inc_object`.

## Still refused, and why

* **vector in a function boundary / const / collection**: see above.
* **tuples with aliasing** (`deep_tuple`, `p11`), **tuple with a dict** (`b43`), `tuple[Box, int]` (`ex114`), `set[list[int]]`, `set[Box]`, `dict[tuple, str]`: need shared cells inside tuples / sets of objects.
* **const list / dict of lists copied (3)** (`const_listcopy`, `const_copy_inner`, `b17`): the VM marks the inner lists of a copy of a const list const, per element; a copy that is then appended to has const and mutable elements side by side. Needs a per-element const flag: not matched.
* **`for k, @v` over a dict of dicts** (`dict_update_nested`): `dict[str, dict[str, int]]` has no native kind.
* **`__ref__` (3), `__inspect__` (3), `__delete__`**: probed. `__ref__` is called at every `@x` (once more for each `f(@a)`), a result that is the object itself is a plain reference, another object is a value; the reference machinery for objects (`let r = @t`, `@` arguments) would have to branch at run time. `__inspect__` only changes the text of an object inside a list / tuple / dict / set: the three programs also print dicts and sets of objects (`dict[str, Card]`, `{c}`) or a `__display__` that returns an int. `__delete__` is one program. Not done.
* **`__traverse__` that is not `return self.field`** (`iter2`, `iter6`, with a string method on a field): the hook is called once and its list iterated; the loop and the comprehension code only know the field form.
* **function value with a reference / variadic parameter (2)**, **`===` of function values (`eq9`)**, **indexing and comprehension over a range variable (`b84`)**, **list sort on lists / strings with a comparator (`b11`)**, **`operator on a dict`**: not started.
* Out of scope and untouched: `input`, library-call typing, fixed-width types, `__copy__`, `__destruct__`, reference-lifetime cases, `System.Args`, `ch09/ex10`.

## Decisions (agent)

* Vectors and list-holding tuples are VM values in native code on purpose: the number of rules (operators, ordering by length, within-1e-9 equality, const marks of tuple elements) is large and the VM is the oracle.
* Where the checker's static type can disagree with the VM, the emitter refuses rather than guessing (mixed kinds, `/`, `* float`, 2D `cross`).
* A `for @e in v` over a vector is a local copy of the element written back to the vector at every assignment of `e` (the body must not mention the vector, call user code, use `++` or `@e`); the write-back uses the element index of the round's start, because `skip` moves the counter while the body goes on.
* `ys::Vec` index writes evaluate the index, then the value, then check the index (probed: `a[1 // z] = 2 // z` reports the index first).
* The second top-level `let g` is turned into an assignment only for int / float / bool / str of one type; anything else keeps the old refusal.

## VM quirks met (not fixed)

* `let v2 := v1` copies a vector, but the book's example names say "shared" (`vector_shared.ymm`); the output is the copy.
* `vector[int] / 2`, `vector[int] * 2.5` give float elements while the checker types the result `vector[int]`; `<1, 2.5>` is typed `vector[float]` but keeps its int element; `vector[float].expand(n)` (not allowed by the checker) would push an int; `<1, 2>.cross(<3, 4>)` is a scalar typed vector; `<>` has no type in `1 is in <>`.
* `skip 1` in a loop does not end the round: the body goes on with the rest and the next element is skipped (`for @k in a do: { if k === 6: { skip 1 } k = k + 100 }` gives `<105, 106, 7>`); same in lists.
* the order of evaluation of an index assignment: index, value, bounds check.

## Tests

native (new): `lt3_vector_basic`, `lt3_vector_lib`, `lt3_vector_errors`, `lt3_vector_more`, `lt3_tuple_lists`, `lt3_dict_deep`, `lt3_dict_list_loop`, `lt3_inc_object`, `lt3_clone_param`, `lt3_global_twice`.
refused (new): `lt3_vector_mixed_read`, `lt3_vector_int_div`, `lt3_vector_float_scale`, `lt3_vector_cross_stored`, `lt3_vector_param`, `lt3_tuple_list_alias`, `lt3_tuple_dict_elem`.
fuzz: new mode `--vectors` in `scripts/strict_fuzz.py`.

## Checks

Release build of the final tree, `-j 4`, one heavy check at a time. `scripts/checks_for_change.sh f1cc995` chose the strict suites, native-all and the quick fuzz (no VM, checker or old-transpiler file changed).

| check | result |
|---|---|
| `tests/strict/run.sh` | 197 passed, 0 failed (first run: 3 refused tests that are native now, moved; one refused reason text changed) |
| `tests/strict/native/run.sh` | all programs pass |
| `strict_manifest_native.py -j 4` | 0 problems; native 1,971 -> 2,016 |
| `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 2016 1039 41 20 471`, 3870 rows checked, 0 verification failures |
| `strict_native_all.py -j 4` | every native program equals the VM except 2 whose VM output is not deterministic (`ch01/p7/b78` and one more, as in LT2) |
| fuzz, seed 4242, 60 each: plain / classes / errors / dicts / tuples (in checks_for_change), `--s24`, `--s25` | 0 differences |
| fuzz `--vectors` (new), seeds 4242 and 4243, 130 each | 260 programs, all native, 0 differences |
| ASan + UBSan (`scripts/strict_sanitize.py`, leaks off) on `tests/strict/native` | clean 666 |
| C++ of `tests/transpile/bench/strict/*.ymm` (39), base build `f1cc995` against this build | 0 files differ: `strict_bench.py` not needed |
| `tests/run.sh`, `tests/transpile/run.sh`, corpus | not run: nothing in the VM, compiler or old transpiler changed |

## Not verified

* Vector elements that outgrow 64 bits (internal TypeError natively, see above).
* A vector or list-holding tuple inside a `try` with `finally` and a `return` of it (functions cannot return them: refused).
* `__clone__ -> None` reached through a `$` inside a list of objects (the position given to the TypeError is the one of the last `$` / call that set it).

