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
long long C_Counter::m_bump_2(long long v_by) {
    ys::Frame _frame;
    this->f_n = ys::to_int(ys::add(ys::mk(this->f_n), ys::mk(v_by)), ys::S_FIELD, "n", 7, 10);
    ...
```

## Not verified / known limits

(see the end of this file, filled in at the last step)
