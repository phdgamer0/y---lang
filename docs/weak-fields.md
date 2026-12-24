# Weak fields, and no garbage collector in native programs (D208)

Owner ruling 2026-12-23: "never GC in native, use the best alternative that takes no runtime or least runtime checks as well as no pauses and its fast".
The answer is a `weak` field, plus a compile-time warning for classes that can form a circle. The VM keeps its collector.

## The syntax

```ymm
#mode=strict
define class Node: {
   #public:
      define function __construct__(name: str) -> object: {
         let self.name: str = name
         let weak self.parent: Node | None = None      ~ does not keep the parent alive; reads None once the parent is gone
         let self.kids: list[Node] = []                ~ strong
         let acyclic self.next: Node | None = None     ~ a promise: no circle is ever built through this field
      }
   #protected:
   #private:
}
```

* `weak` and `acyclic` are **contextual**: they are modifiers only in `let weak self.x` / `let acyclic self.x` (also `obj.x` for a class-level field is refused by the checker: S0073). `weak` stays a normal name everywhere else (`let weak = 3`).
* A weak field needs a declared type that is **one class and None** (`Node | None`), otherwise SyntaxError (no class or no None in the type: from the parser, in every file) or S0073 (strict files, from the checker: more than that one class and None). The subclasses of the class fit.
* Only fields can be weak. A weak list or dict element is not offered; it would be cheap on the VM (a `WeakCell` per element) and not on native (a control block for the target, 16 bytes per element), and nobody asked for it.
* `acyclic` has no effect at run time. It only tells the circle check (below) to skip the field.

## What a weak field does (VM and native, same output)

| situation | result |
|---|---|
| store an object | the field points at it, the object's strong count does not change |
| the last strong handle of the object goes | the field reads `None` from that moment, **before** the object's `__destruct__` runs; a read can never bring a dying object back |
| `x.f is None`, `x.f === y`, narrowing `if x.f is Node as n:`, `typeof(x.f)` | on the value the field reads now: the object or None |
| printing `x.f` | the object (its `__display__`) or `None` |
| `$x` (deep copy) | a weak field whose target is part of the copied graph points at the **copy** of the target (a copied tree has weak parents that are the copied parents); a target outside the copied graph stays the original target |
| task transfer (`spawn`, channels, `ys::xfer`) | same rule, but a target outside the transferred graph becomes None (a worker must never hold a handle on an object of another worker) |
| `__copy__` / `__clone__` | unchanged; the hook sees the weak field as it reads |
| `__destruct__` | through a weak field to an object that is dying (its own parent, or itself) the destructor reads None. A parent's destructor reads `kid.parent` as None, a kid destroyed later by the parent's fields reads its parent as None |
| `===` of two objects | the structural comparison does not look through weak fields (a tree and its weak parent would never end); the VM compares the empty slot |
| `const` | a weak field is stored and read like any field: a store through a const object is a ConstError |
| inheritance | a subclass inherits the weak field; a weak field may point at a subclass |
| generics | `let weak self.mate: Box[T] | None` works per instance in the native backend |
| reflection, `__var_pairs__`, `__ordered_var_pairs__` | list the field with its current value (object or None); a reference to a weak field (`@obj.parent`) reads the slot as None on the VM (not supported: do not take references to weak fields) |

## How it is built

### VM

A weak field holds a `WeakCell` (a heap object with a `std::weak_ptr<InstanceObject>`) as the `ref` of a value of type NONE. A reader that does not know about weak slots sees None, never a dangling object. The readers that matter resolve the slot (`weakResolve`): `OP_GET_PROPERTY`, `orderedFields` (reflection, `__var_pairs__`) and `deepCopy`. `std::weak_ptr` expires when the strong count reaches zero, which is exactly "before the destructor". Cost for a program without `weak`: one test `type === NONE && ref` on a property read of a None value, nothing else. A program with weak fields keeps the control block of a dead object (the memory of its `make_shared` block) until its last WeakCell is gone: for a parent with a million short-lived weak children that is the 168-byte instance, not the fields.

The VM keeps its mark-and-sweep collector (`gc_collect`): objects that point at each other through strong fields are still collected there.

### Native

Choice: **a side control block made on the first weak store, found through an 8-byte anchor that only the classes a weak field can point at carry.**

| option | bytes per object | bytes per weak field | cost on every strong inc / dec | when it is paid |
|---|---|---|---|---|
| a weak count in `Obj` | +8 in every object of every program | 8 | 0 | always |
| a side table `object -> list of weak fields` with a flag bit in `rc` | 0 | 24+ (hash node) | a flag test in `op_dec` | every program that is linked with it |
| **a control block, an anchor in the target classes only** | **+8 in the topmost class a weak field can point at (and its subclasses); 0 in every other class; +16 per object that is pointed at weakly** | **16 (`WCB *`, `T *`)** | **0** | **only programs with `weak`** |

`ys::WCB { count, alive }` is allocated at the first weak store to an object. Its count is the number of weak handles plus one for the object's anchor. When the last strong handle goes, `op_dec` calls `ys_predtor()` (the existing virtual, before the destructor), which in the classes of the weak family first clears `alive` and lets go of the anchor's count; the block is freed when the last weak handle goes. A read is `b && b->alive ? op<T>(p) : nullptr`: two loads and one count increment, and it cannot return a dying object because `alive` is cleared before anything of the object runs.

**Several workers.** An object, its anchor and its weak handles are only ever touched by one worker at a time: a task transfer copies the graph, and the copy of a weak handle is made by `wdp` (it never copies the control block pointer). So the counts of `WCB` are plain, like `Obj::rc` (docs/concurrency-workers.md, section 6). `tests/concurrency/native/weak_tasks.ymm` runs weak parents across tasks and while other workers drop their strong handles; it runs under TSan in `tests/concurrency/run.sh`.

The native `wp<T>` behaves like `op<T>` in the emitted code (implicit conversion to `op<T>`, `->`, `== nullptr`), so only the field's declaration, the copy (`ys_deepen_` / `ys_xdeepen_`), the destructor ordering and the comparison need their own lines in the emitter.

## The circle check (W0050, `reference-cycle`)

A native program has no collector (D208). Objects that hold each other are freed when the program ends, where the destructors of the objects that are still alive run (newest first, the registry that existed before). The checker finds the classes that can reach themselves from the class table (not from text), while it builds a native program (`ymm -t`, `--emit-cpp`):

* edges: every instance field of a class and of its ancestors, to the class in its type and every subclass of it, inside `list`, `set`, `dict`, `tuple`, `vector`, unions and optionals; a field of type `object` or a function can hold anything and has an edge to every class;
* not edges: a `weak` field, a field marked `acyclic`, static fields, scalars;
* one warning per circle: it names the fields in order (`Node.parent -> Node.kids -> Node`), suggests `weak` for the field called `parent` / `owner` / `prev` / `back` / `up` / `outer` / `container` / `host`, else the field that closes the circle, and shows `let acyclic self.next: ...` for the case "this is a list or a tree";
* a warning normally, **an error with `--release`** (the rule "warnings are errors with `--release`" already covers every W-code; no extra code);
* only strict files and only in a native build. A VM run never shows it (the VM has a collector). A native build of a non-strict file refuses `weak` with a message (the old backend has no weak references; before December 24, 2026 it ignored the word and the field kept its object). A non-strict (dynamic) file has no class table, so nothing is checked: its native build (`ymm -t`, the old backend) frees circles when the program ends, like a strict one.

## Removed: the native cycle collector (D119)

`ys::CReg`, `gc_tick`, `gc_poll`, `gc_collect`, the holder registration and the allocation counter are gone from the strict runtime and emitter, on one worker too, and `__y_gc_poll` / `__y_gc_cycles` from the old backend. What stays: the destructor registry (`DReg`) and the exit sweep. At the end of a program every object with a `__destruct__` that is still alive gets its destructor, newest first, an object held in a field of another survivor right after its holder: the same as the VM's exit, so a circle's destructors do run at exit, they only do not run earlier.

The programs that relied on the collector print the destructor lines at the end instead of in the middle: see "Intended differences" in `report.md` D208 and the `NOGC` entries of `BY_NATURE` in `scripts/transpile_check.py`.

## Measured (native, `perf stat -e instructions`, base d22dd5c4 against D208, `-O3`, no LTO)

| program | before | after | note |
|---|---:|---:|---|
| `dtor_churn` (3M scopes, class with `__destruct__` that holds its own class; the old backend polled the collector) | 9.81 G instr, 1.50 s | 8.08 G instr, 1.17 s | -18% instructions, -22% time |
| `strong_read` (500k children, `k.parent` strong, read 10M times) | 543.7 M | 543.8 M | same (no weak, no destructor) |
| `weak_read` (same, `k.parent` weak) | n/a | 668.8 M (+23% against strong) | a weak read = load control block, test `alive`, load pointer, count++ |
| `tests/transpile/bench/strict` `linked_list`, `method_calls`, `object_tree`, `particles`, `state_machine`, `narrow_class_union` | | | all within +0.01% (no program there has a holder class with a destructor) |

So the removal pays only where a class with a destructor can reach itself (poll + registration per allocation); a program without `weak` and without such a class pays and gains nothing.
