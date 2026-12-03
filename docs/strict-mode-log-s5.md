# Strict mode, stage S5: log (classes, optional class types, enums, switch; stage PARTLY done)

Branch `strict/s5`, base `499fbd4`. Files: `src/transpiler/strict_emit.cpp` (class table, struct emission, method calls, magic methods, enums, switch), `include/ylang/strict_rt.hpp`
(`ys::Obj`, `ys::Memo`, `oeq`, `feq`, `dp`, `fmt_o`), `src/strict_rt.cpp` (one new TypeError text), `scripts/strict_fuzz.py --classes`, tests in `tests/strict/native/`
(`obj_*`, `inherit_*`, `magic_ops`, `linked_list`, `doubly_linked`, `binary_tree`, `enum_values`, `switch_loops`, `optional_links`, `class_counter`, `method_errors`),
benchmarks in `tests/transpile/bench/strict/` (`method_calls`, `object_tree`, `linked_list`, `particles`, `state_machine`, each with a hand-written `.cpp`).

## State of items 1 to 8

| item | state |
|---|---|
| 1 classes, core | done: typed fields, constructors (positional, default, named), methods, `self`, class-typed locals / parameters / returns, printing, `typeof`, errors in methods, recursion limit |
| 2 objects in collections and fields, `Node \| None` | done for class types: `list[C]`, `list[C \| None]`, object fields, optional fields / variables / parameters / returns, `is None`, linked list, doubly linked list, tree |
| 3 inheritance | done: single inheritance, overriding (virtual only where a signature is declared twice in one hierarchy), `super().m()` and `super().__construct__`, parent-typed variables and lists, `is Class` |
| 4 magic methods | done for: `__display__` / `__to_string__`, binary operators and their `__r_*__` forms, `< > <= >=` (direct methods only), unary `-` and `!!`, `__at__` (read), `__has__` (`is in`, `is not in`), `__call__`, in-place `+= -= *= /= //= %= **=` and `++ --`; NOT done (the file falls back): `__equals__ __differs__ __identical__ __distinct__ __to_bool__ __lacks__ __copy__ __clone__ __put__`, derived comparisons |
| 5 enums and `switch` | done: enum classes are int / str constants; `switch` is a loop as in the VM; `Color.name()` / `names()` / `values()` / `has()` NOT done (fall back) |
| 6 `T \| None` for other types | NOT done (`int \| None`, `str \| None`... fall back) |
| 7 destructors | measured on the VM; every class with `__destruct__` falls back (reasons below) |
| 8 S2 corrections, error-path leaks | NOT done |

## The VM's object semantics (probed; programs `obj_aliasing`, `obj_param_rebind`, `obj_list_sharing`, `obj_nested_deep`, `obj_equality`)

An object is a *handle*: it is shared everywhere, there is no copy except `$`.

| form | result on the VM |
|---|---|
| `let b := a`, `let c: C = a` | same object (`a === b`, a change through b shows in a) |
| `$a` | a deep copy; `a === $a` is `true` while the fields are equal |
| plain parameter `p: C`, `@p: C` | both share the object; `p = C(7)` inside a plain parameter does not rebind the caller's name, inside `@p` it does |
| return value | the very object (`let r := f(a)` shares with `a`; `f()` of a fresh object is fresh) |
| object stored in a field, `[a]`, `append(a)`, `l[i] = a` | shared |
| `let x := l[i]`, `let g: C = l[i]`, `for it in l`, `[q for q in l]` | the element itself (shared) |
| `l.copy()`, slice `l[a..b]` | new list, same elements |
| `let m := l` (list of objects) | container copied, elements shared |
| `$l` | deep copy that keeps the sharing inside the copy: `l = [a, b, a]` gives `dd[0]` and `dd[2]` the same object (a memo table; it handles cycles the same way) |
| reassigning one name while another holds the object | the other keeps the old object |
| `self` returned or stored | same object |
| `a.l` (list field) in `let ll := a.l` | container copied; `a.l.append(5)` works in place on the field; `[a.l]` shares the field |
| `a.s` (string field) | `a.s += "x"` rebinds; `a.s.upper()` and friends do NOT consistently change the field (probed: no change without a flag, a change with `true`, and a different result on a second probe) → the emitter falls back for any string method on a field |
| `===` on two objects | **deep structural equality**: same dynamic class and equal fields (recursively); `P(1) === P(1)` is `true`, `r === p` (child against parent) is `false`, `x === y` for two lists of equal objects is `true`. `!==` its negation |
| `==`, `!=`, `if obj`, `!obj`, `bool(obj)` | truthiness of both operands: an object is true, `None` is false, so `P(1) == P(2)` is `true` and `p == None` is `false`. `__equals__`, `__differs__`, `__identical__`, `__distinct__`, `__to_bool__` change these |
| printing | `println(p)` is `<P instance>` unless `__display__` (first) or `__to_string__` exists; the same in `string(p)`, f-strings and inside a list (`[<P instance>, None]`); `typeof(p)` is `instance` |
| `x = None` for a `C \| None` variable or field holding an instance | allowed (the S2 log's "VM bug" no longer reproduces) |
| typed int field overflow | `TypeError: Cannot change type of locked field 'x': it holds int(), got bigint()` (for `=`, `+=`, `++`, any store of a BigInt) |
| `a.f = 3` for a float field | stored as `3.0` |

Constructors and field initialisers (program `inherit_basic`, `inherit_no_ctor`): every constructor starts by running the field initialisers of its own class (so `__construct__`
with defaults sees them), then its body; `super().__construct__(...)` runs the parent's initialisers and body at that point. A class without a constructor inherits the nearest
ancestor's and runs its own initialisers before it. A child constructor that does not call `super().__construct__` leaves the parent's fields *missing* (`AttributeError` on first read).
When **no** ancestor has a constructor, the VM runs the initialisers of all ancestors, root first, then the class's own, then the constructor body. The emitter models the two clean shapes
(a constructor in every ancestor, each derived constructor calling super as a statement; or no constructor in any ancestor) and falls back on a mixture.

## Representation

| y-- | C++ |
|---|---|
| class `C` | `struct C_C : C_Parent` (or `ys::Obj`), fields `f_name`, methods as member functions (`virtual` only when the same signature is declared in two classes of one hierarchy), `ys_init_C()` (own field initialisers), `ys_str()`, `ys_ideq()`, `ys_clone(Memo&)`, a free factory `new_C_k(params)` per constructor |
| a value of type `C` or `C \| None` | `std::shared_ptr<C_C>` (None is the null pointer; `Node \| None` and `Node` have the same representation: the checker already narrows) |
| `list[C]`, `list[C \| None]` | `std::vector<std::shared_ptr<C_C>>` (a value; copying the vector shares the elements, exactly the VM's rule) |
| `self` | `this` for field access and method calls; `std::static_pointer_cast<C_C>(shared_from_this())` when it is used as a value |
| enum member | the constant int or string (the enum's own and inherited members are numbered as the VM numbers them: unassigned members continue after the previous value, a derived enum continues after the parent's last) |
| `switch` | `for (;;) { T t = subject; if (t === c1) {...} else if ... else {default} }` with `break` as C++ `break`; `continue` inside a switch is `goto cont_N` to a label at the end of the enclosing loop's body |

Excerpt (program `class_counter`, `Counter.bump`):

```cpp
long long C_Counter::m_bump_0(long long v_by) {          // Counter.bump, a leaf method
    ys::leaf_check();
    this->f_n = ys::to_int(ys::add(ys::mk(this->f_n), ys::mk(v_by)), ys::S_FIELD, "n", 9, 17);
    (void)((this->f_hist.push_back(this->f_n), 0));
    return this->f_n;
}
std::shared_ptr<C_Counter> v_b = v_a;                      // let b := a  (the same object)
(void)((v_b)->m_bump_0(1LL));                              // b.bump()
```

Two details that cost a bug each: a method whose body runs user code or stores into an object place starts with `auto _keep = shared_from_this();` (the VM keeps `self` alive for the call;
`obj_self_outlives` frees the receiver from inside its own method), and `$x` goes through `ys::Memo` (one object reached twice is copied once, as in the VM; found by `obj_list_sharing`).

## Destructors (item 7): measured, not supported

Probe (`__destruct__` printing `free N`; scope end, temporary, reassignment, list pop, field replace, unwinding, exit):

* locals are destroyed at scope end **in declaration order** (`a`, then `b`); a C++ scope destroys in reverse order. At program end the locals of `main` go in declaration order too;
* a temporary (`D(3)` as a statement) is destroyed at the end of the statement; `r = D(6)` constructs the new object first, then destroys the old one; `l.pop()` destroys the element at once;
  `h.d = D(91)` destroys the old field value at the assignment; an error unwinding destroys the locals before the `catch` body runs.

Native handles would have to reproduce the declaration order (explicit release of each local in order at every scope exit, including `return`, `break` and exceptions), so every class with
`__destruct__` makes the file fall back (`strict-native: no: magic method __destruct__`). Cycles: natively a cycle of objects (`Parent.kids` and `Child.parent`, test `obj_mutual`) is never freed
(no collector; ASan with leak detection reports 256 bytes for that test, the only leak besides the old `int_locked_vars`). The VM collects cycles, but without destructors nothing a program can
print depends on it, so the leak lasts until the process exits.

## Results

* Tests: `tests/strict/native/` 136 programs (68 before): 68 new (hand-written: aliasing rows, constructors, inheritance, linked / doubly linked / tree, magic methods, enums, switch, errors, recursion to the limit
  and past it, deep copy; plus 30 `fuzzcls_N` programs kept from the fuzzer). The runner asserts each reports `strict-native: yes`. `tests/run.sh` 228 passed, 0 failed; `tests/strict/run.sh` 123 passed, 0 failed.
* Fuzz: `scripts/strict_fuzz.py --classes` (classes with fields of every supported type, a node class with an optional link, inheritance with overriding and `super()`, objects in lists, aliasing, `$`,
  `===`, enum + switch loop). 1,500 programs (seeds 11 to 15, batches of 300, one at a time) through `scripts/transpile_check.py`: 0 differences. The generator found nothing; every bug of this stage was found by
  hand-written probes (`===` is structural, `$` keeps sharing, no-constructor initialiser order, `list_pop` on an empty object list, a `self` that dies in its own method).
* Sanitizers (`scripts/strict_sanitize.py`, `YS_LEAKS=1`): the 136 native tests: 134 clean, 2 reports (`int_locked_vars`: the old 32-byte BigInt leak; `obj_mutual`: the cycle above). 300 fuzzed class programs
  (seeds 21, 41): clean, no leak, no double free.
* `-O0` against `-O3` (`scripts/transpile_opt_check.sh`) on the 136 native tests: 136 same, 0 different.
* No regression: `ymm --emit-cpp` of the 201 non-strict programs of `example programs` and `tests/transpile` is byte-identical before and after (made under `build/` after the first build); `transpile_check.py` over
  `tests`: 567 pass, 3 `runtime_diff` (`tests/hunt/vm/nested_function_scope`, `tests/transpile_todo/enum_local_type`, `tests/transpile_todo/gc_cycle_destructor_timing`: non-strict, old backend, not touched), 3 `vm_skip`;
  `tests/strict`: 216 pass. No baseline binary of `499fbd4` was built (no second source tree): "no program changed class" rests on the byte-identical emit and on the old backend being reached only by
  files that do not pass the emitter.
* Coverage of the 29 strict programs (16 ported + 13 `ok_`/`types`): native now **5** (`ok_header`, `caesar_cipher`, `n_queens`, `sorting_algorithms`, `magic_methods_operators`); target 14 NOT reached. The rest and
  the first construct in the way: `ok_basic` (`int | None` result), `ok_enum_types` (`Color | None` parameter), `ok_classes` (`list[str]` field), `ok_classes_typed`, `bank_account_simulation`, `errors_custom_classes`
  (a class inheriting `Error`: custom error classes are not modelled), `classes_inheritance_super` (method result `int | float`), `stack_and_queue` (`__traverse__`), `ok_operators` (bigint, tuples), `ok_collections`,
  `word_frequency` (dict), `prime_sieve` (tuples), `ok_functions` (variadic), `ok_lambda`, `binary_search`, `game_of_life` (function values, list expressions), `base_conversion`, `matrix_multiplication`,
  `memoized_fibonacci_bigint` (bigint), `rpn_calculator` (`int | float`), `ok_imports*`, `ok_modules` (modules). Optional scalars (item 6) would unlock 2, custom errors 3.

### Speed (`scripts/strict_bench.py`, best of 3, instructions user-mode, machine shared with another agent)

| program | VM | old backend | new backend | hand C++ | new / hand |
|---|---|---|---|---|---|
| method_calls (3M calls on a counter) | 0.700s 8824Mi | 3.347s 27565Mi | 0.052s 118Mi | 0.013s 46Mi | 4.0x time, 2.55x ins |
| object_tree (100k keys BST, insert + sum + height) | 1.272s 9797Mi | 3.467s 24497Mi | 0.089s 218Mi | 0.031s 58Mi | 2.85x time, **3.75x ins** |
| linked_list (1M nodes, 3 traversals) | 2.263s 21659Mi | 4.475s 35862Mi | 0.184s 723Mi | 0.038s 205Mi | 4.8x time, **3.53x ins** |
| particles (500 x 2000 float updates in `list[Particle]`) | 0.702s 7681Mi | 1.585s 15318Mi | 0.022s 52Mi | 0.011s 26Mi | 2.1x time, 2.03x ins |
| state_machine (enum switch loop, 1M) | 0.564s 5830Mi | 2.669s 24985Mi | 0.011s 26Mi | 0.010s 16Mi | 1.1x time, 1.61x ins |

Within 3x of hand-written C++ in instructions on three of five; `object_tree` and `linked_list` miss (3.75x, 3.53x). Why (not profiled with `perf record`, an explanation from the generated code): every handle copy is a
`shared_ptr` copy with lock-prefixed refcount updates (the generated program links `pthread`, so libstdc++ uses atomic counts): `cur = cur.next` in a traversal and the `_keep` guard of every recursive `insert` pay it per
step, where the hand version uses raw pointers / `unique_ptr`. `method_calls` loses on the `to_int(add(..))` overflow check of `self.n += k`, the same price as every typed int store. Before the `_keep` guard was added
`object_tree` measured 160Mi (2.75x): the guard is the price of the VM's "self stays alive during the call". A non-atomic handle type (or a refcount-free scheme for handles that never escape) would remove most of the gap and was not tried. The old backend is 5x to 400x slower than the new one on these programs. Compile time of the generated C++: 0.4 to 0.6 s at -O0, 0.4 to 0.9 s at -O3, against 4 to 5 s and 7 to 9 s for the old backend.

## What the design document and the S2 log have wrong, or leave out

1. `===` on objects is not identity: it is deep structural equality with the same dynamic class (design R-rules assumed identity). `==` is truthiness for objects, as for everything else.
2. `$x` keeps sharing inside the copy (a memo table), it is not a tree copy.
3. Field initialisers: which class's initialisers run, and when, depends on whether the ancestors have constructors (the three shapes above); a child constructor that does not call `super().__construct__` leaves the parent's fields undefined.
4. Method calls through `self` inside a method do not need the object kept alive in a native build unless the body can drop the last reference (see `_keep`); the VM always keeps it.
5. A string method on a field (`a.s.upper()`) behaves inconsistently on the VM (no change without the flag, a change with it, not reproducible across two probes): not modelled; the emitter falls back.
6. `switch` is a loop (the subject is re-evaluated after a body that does not leave); `continue` inside a switch continues the enclosing loop; `default` is mandatory; a case written `case x do:` is the last one. The design document describes it as a plain multi-way branch.
7. The S2 log's "VM bug" (a `C | None` variable holding an instance cannot be set to None) does not reproduce on this VM build.
8. The comparison operators derived from `__less__` (`>` when only `__less__` exists) are resolved by the checker to `__less__`; the VM's way of deriving them (swapped operands or negation) was not probed, so the emitter falls back when the resolved method is not the operator's own.

## Not verified / known limits

* `T | None` for int, float, bool, str, list and enums (item 6) and S2 corrections (a) to (d) plus the error-path leaks (item 8): not started.
* Custom error classes (`inherits Error`), classes that inherit anything but a user class or `Enum`, static fields (`obj.count`), `__destruct__`, `__to_bool__`, `__lacks__`, `__copy__`, `__clone__`, `__put__`,
  `__traverse__`/`__advance__`, derived comparisons, `list[str]` and list-of-list fields, enum lookups (`Color.name(...)`), globals of object type with initialisers that call (all fall back).
* Field access on `None` (a possibly-null handle after the checker's narrowing is trusted): not guarded, a null dereference would crash instead of raising. The checker only narrows plain variables, so a field read on an
  optional goes through a narrowed local; no program that does otherwise compiled in tests or fuzz.
* `x == y` / `x === y` with operands of two different classes where only one class defines the dunder, and dunders defined only in a subclass of the static type: the emitter falls back; not exercised beyond the 3 hand tests.
* The `===` of objects with float fields holding NaN or `-0.0`: compared with C++ `==`; the VM's `strictEquals` was not probed for those values.
* `__display__` that raises or prints: called from `println` at the point the VM would call it only for the direct forms probed (`println`, f-string, `string()`, list printing).
* Object code compiled with the 1,500-program fuzzer: the generator never makes a program that mixes parent-typed lists with a child's added fields in `===`, nor cycles; cycles are covered by `obj_mutual` only.
* Behaviour of programs whose recursion goes through destructors, `try/finally` with jumps (still falls back), reflection (`__class_name__`...).
