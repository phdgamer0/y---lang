# Speed of small objects in the strict native backend (branch speed/objects)

Goal: small objects that never escape should not cost reference counting. The measuring case is apps/glimmer (ray tracer with Vec, Ray, Box, Tree) against apps/glimmer/hand/main.cpp. Target of the owner: 1.2x of the hand version.

## Result

Glimmer `data/balls.txt 640 384 4`, emitted C++ built with the flags of the hand version, instructions from `perf stat` (stable). Times on this machine were noisy (load 10 to 21 while other workers ran), so the instruction count is the number to trust.

| state | instructions | vs hand (7,218 Mi) |
|---|---|---|
| start (b0b3012c) | 28,330 Mi | 3.93x |
| step 2: object parameters as `const op<T>&` | 24,547 Mi | 3.40x |
| step 2b: loop variable as `const op<T>&` | 23,699 Mi | 3.28x |
| Frame constructor always inline | 23,208 Mi | 3.22x |

Total: -18.1% instructions. Wall time did not follow: `scripts/app_bench.py --runs 5 glimmer` at the end (load 4.5): native 0.860 s (23,215 Mi), hand 0.130 s (7,218 Mi), 6.62x in time and 3.22x in instructions; at the start native was 0.870 s against a hand time of 0.240 s measured under a higher load. The two hand times differ by almost 2x, so the machine load, not the change, decides the time ratio; native time did not improve measurably. The removed work was count changes, which are cheap when the line is in cache; what stays is the call chain and the allocation. The picture hash is the same in every state (`3c30fe7139269608`). Time ratio in app_bench at the start: 0.870 s against 0.240 s = 3.62x.

## What was done

1. Profile (start). Box::met 20%, Tree::hit 17%, Vec::dot 5.5%, new_Vec 5.4%, Vec::__minus__ 4.7%, Frame::Frame 4.3% (an out of line call), ~op<Vec> 3.2%. The slab allocator is on, so malloc is not the cost; the cost is the count changes and the calls around them.
2. Read-only object parameters (commit "an object parameter that the callee does not rebind ..."). New file `src/transpiler/strict_emit_borrow.cpp`. A parameter of a class type that the callee never assigns, deletes, inc/decs, captures or uses as a loop variable is declared `const op<T> &` and a call passes the caller's handle as is, when the existing call-site rule (`cref`, D227 `mayOverwrite`) allows it. For methods every same-named method in every class must agree, because an override with another parameter type would hide the base method instead of overriding it. Not applied to a class that has a `__copy__` hook (the hook runs at every binding; found by r14_hooks_bindings, fixed in a later commit). `YS_NO_BORROW=1` turns it off.
3. Loop variable of `for const s in <list of objects>` is the slot of the list (commit "a const loop variable over a list of objects ..."). The body must contain no store, in-place method, call or lambda that can change a list of that element type; the write sets of the callees are used. In a program with `spawn` the list must also be reachable only by this task (a local, or a field of an object whose class no global can reach).
4. `ys::Frame` constructor is `always_inline` (about 2%).

Tests: sp12, sp12b (destructors), sp13, sp14 in tests/strict/native. sp12 and sp13 use tasks, so they are on `winskip`.

## Steps 3 and 4 (objects created and dropped in one function, fresh returns): not done

A prototype showed the gain is small. The hottest site (`let to := ... - ...` in Sphere::hit) built as a stack object by hand took 2.1% of the instructions. The whole of step 3 and 4 would need:

- a stack object type (`ys::Stk<C>`, count pinned high) and a holder that looks like `op<C>` to the existing emitter code;
- a "fresh twin" of every function whose returns are all constructor calls, so the caller can construct in its own storage (an emit mode like `refMode`, a declaration in the struct, a return hook);
- an escape analysis over the call graph (does `self` leak from a method, does a parameter escape from a function) as a greatest fixpoint, with virtual families resolved by name;
- class eligibility: no field assignment anywhere (immutable), no destructor in the program, no hooks, no subclasses, not a weak target;
- use-site marking so `bindCall` can pick the twin; const view (D190) and ConstError handling; temporaries that live across a statement.

Estimate 500 lines, high risk, 5 to 7% on glimmer. Stopped as the brief says for a step that does not pay. The existing `stackObjects` / `stackLet` machinery (strict_emit_analysis.cpp, strict_emit_let.cpp) never fires for glimmer: it takes only plain non-const `let x := C(...)` of a class with no dunder method, uses limited to field reads and self-safe methods, no module, and no use as an argument. Vec has operators, locals are const, and values are passed to calls.

## Step 5 (fields and list elements): description only

A Vec held in a field (`Sphere.center`, `Ray.origin`) or in a list is exact today: it is a counted handle. To store it inline (as the hand version does) the compiler must prove: the class is immutable or no handle to the field's object is ever taken outside (no `is` on it, no alias through a call that stores it); no destructor; the object is created by the owner (a constructor call or a copy) and never shared with another owner. That is an ownership proof per field store and per list element, plus a change of the field's C++ type and of every read. Not started.

## What still separates glimmer from 1.2x

Box::met and Tree::hit are about 35% of the instructions and are already tight; their remaining cost is fixed per call: the `Frame`, `FileScope` and `leaf_check` depth compare, the `& ~1` const-bit mask on every handle read, `ys::tk::tick()` per loop turn. Then Vec: every `a - b`, `a * k`, `a.dot(b)` is a virtual-free but out-of-line call that allocates a slab object and counts it (new_Vec 5.4%, ~op<Vec> 3.3%, ~Vec 1.1%, op_dec 1.4%); `_keep(this)` in every operator method (operator names are always excluded from the keep optimisation because a builtin can call a dunder implicitly) costs about 2%; the by-value `Vec` of the hand version has none of this. The gap is about 3.2x in instructions and about 3x in time; steps 3 to 5 are what is left, and by the prototype step 3 alone gives about 5% more.

## Not checked

See the list in the final report of the session (MSVC and macOS builds, the concurrency lane).
