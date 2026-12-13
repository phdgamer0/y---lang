# VM rulings of 2026-12-14: what was done

Branch `vm/rulings2` (from `9657c7a`). One section per ruling: verdict, what each backend does, tests, decisions. The programs whose
output changes, the checks and the book changes are at the end.

Backends: VM = the bytecode VM (`ymm file.ymm`); `.ymc` / `.yb` = compiled files; old native = `ymm -t` on a dynamic file
(`include/ylang/transpiler_runtime.hpp`, `src/transpiler/`); strict native = `ymm -t` on a `#mode=strict` file
(`src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`). A later stage makes strict native follow
the new rules; this stage only keeps outputs equal or refuses the shape.

Test helpers: `tests/rulings2_shell.sh` (run by `tests/run.sh`) covers what needs a command line or separate streams
(`System.Args`, `input` with a prompt, warnings on stderr).

## Ruling 1: `input(prompt)` (DONE)

`input(prompt)` writes the prompt without a newline and flushes it, returns `str` (or the converted value when a second argument
names a type), and raises `EOFError` at the end of the input (it returned `None`). The error type already existed (`IOError`
subclass, E0047). `example programs/wordle.ymm` caught the old `None`; it now catches `EOFError`.
Tests: `tests/input_eof.ymm`, `tests/rulings2_shell.sh` (prompt order with real input).
Old native: `input` is the VM's built-in, so it behaves the same. Strict native refuses `input` (unchanged).

## Ruling 2: `__destruct__` order and ownership (DONE for the VM; native backends: see below)

What the VM does now:

- Locals die in reverse declaration order when a function returns (`OP_RETURN` pops the frame's slots one by one instead of
  `stack.resize`, which destroyed them oldest first). Block and loop-body locals already died in reverse order.
- An object moves with its owners (the refcount is the ownership): a list, a field, another variable or the caller's variable
  each keep it alive; `__destruct__` runs when the last owner goes. A returned object is destroyed in the caller's scope.
- `x = other` destroys the old object at the assignment when `x` was its last owner (it already did; now documented and tested).
- Fields: the objects held in the fields of a destroyed object go newest first (by creation order, `InstanceObject::dseq`);
  lists and other containers destroy their elements front to back (the C++ vector order).
- Program end: the survivors go newest first by creation; an object held in a field of another survivor goes right after its
  holder (the holder's destructor first), newest field first.

Decisions:
1. Creation order stands for declaration order where C++ would use the variable order: top-level variables are not released
   one by one (a destructor may read a global declared after the object), so the survivors at the end of the program are ordered
   by object creation, not by variable. Objects held by one global list die newest first there, not front to back.
2. A temporary (`println(D("t").n)`) is destroyed as soon as nothing holds it, which can be before the end of the statement
   (C++ keeps it to the end of the full expression). Not changed.
3. Function parameters die like locals, newest first (`f(D(1), D(2))` destroys 2 then 1).

Tests: `tests/destruct_order.ymm` (locals, blocks, loops, reassignment, arguments, lists, fields, unwinding by an error,
early return, shared owners, globals); `tests/bugfix_runtime_destructors*.expected` and two example programs changed order.
Old native: C++ destroys locals in reverse order too, and the destructor of an object is the shared library's code; checked
by `tests/transpile` (see the checks table). Strict native: refuses `__destruct__` shapes as before.

## Ruling 3: binding hooks (DONE for the VM; both native backends keep refusing or follow by the VM's runtime)

- A plain binding of an object that something else already holds runs `__copy__` and binds its result: `let`, `=`, `:=`, a
  by-value argument (also keyword and default arguments), a field store, an element store (`l[i] = x`, `d[k] = x`), `append`,
  `insert`, set `add`, `extend` (each element), and the loop variable of `for x in list` (a single loop variable over a list).
- `@` runs `__ref__`: `let r = @x`, `f(@x)`, `@l[i]`, `@d[k]`, `@o.f`, `for @x in list`. A hook that returns the object itself
  means a plain reference. `$` runs `__clone__` (already the case; a call `f($a)` into a `$p` parameter clones twice, as before).
- An object that nothing else holds yet (the result of a call or a constructor) is moved in: no hook. Value category decides,
  detected by "nothing else holds this object" at the binding; that is the VM's old test for `let` and now the rule for every site.
- No hook: list/tuple/dict/set literals (`[a]` shares `a`, as the owner's rule on collection literals says), `*args` items, the
  receiver `self` of a method, a loop variable bound by several loop variables or over a tuple/dict, return values.

Decisions: the double copy `bx.take(a)` with `self.f = o` (one copy for the parameter, one for the field) follows C++ semantics.
The loop-variable hook runs for every element, also when the list is the only owner (`for x in [A(1), A(2)]` copies).
Tests: `tests/binding_hooks.ymm`. Strict native still refuses `__copy__`, `__ref__` and `__clone__` shapes (reason: the hooks need
the VM's runtime at every binding site; the strict backend binds without calling the VM). Old native: `__y_bind` and the entry
code of the generated functions bind arguments without the new hook; a program whose class defines `__copy__` or `__ref__` is
not compared natively (see "Not equal natively" below).

## Ruling 4: dead references (DONE)

`Value::get_ptr_safe()` raises `ReferenceError` for a dead reference (`get_ptr_probe()` keeps the old non-raising read for the
garbage collector). Reading, writing, arithmetic, `typeof`, printing (the text is built first, so nothing half-printed is left)
all raise. References to a list element, a dict entry or a vector element no longer own the container (weak pointers): when the
list is replaced, cleared, shrunk or freed, the reference is dead. References to an object field and to variables keep their
old mechanism (they die on `delete` and when their local goes). A reference that was kept alive by its list used to keep the
list's objects alive (`gc_dict_ref_alive`); now the objects are destroyed with the list.
Tests: `tests/dead_reference_error.ymm`; 14 existing tests rewritten (`ref_*`, `refs2_*`, `closures_capture`, ...), list in
"Programs whose output changes". `ymm explain ReferenceError` describes it.
Old native: `deadRefTarget` reads go through the same `get_ptr_safe` and raise too; checked by `tests/transpile`.
Strict native: refuses the shapes where a dead reference could be read (as before: "C++ could read freed memory where the VM reads NoType"
is now "where the VM raises").

## Ruling 5: `System.Args` (DONE for the VM)

`System.Args()` is `[script path, user arguments...]`; the interpreter's own path and flags are not in it (`g_scriptArgs`, set by
`ymm`). A native program has no script: the old native backend still returns the raw command line (executable first); making
native programs give the same list is for the stage that follows (strict native refuses `System.Args`).
Tests: `tests/rulings2_shell.sh`.

## Ruling 6: a static field written through an instance (DONE)

`a.shared = 50` (and `a.shared += 1`, `self.shared = ...`) writes the field of the class that declares it (found along the MRO),
unless the instance already has an attribute of that name (`let self.shared` in a constructor). Const static fields and enum
members still raise `ConstError`. A name that is not a static field creates an instance attribute as before.
Note for class bodies: `let x = 0` at class level is a static field; `let self.x` in the constructor declares an instance field.
Tests: `tests/static_field_via_instance.ymm`, `tests/static_string_inherit.ymm`.

## Ruling 7: `$` copy of const collections (DONE)

Inferred type (`let a := $b`, `let c = $b`): the copy is fully mutable, nested lists, strings and objects too (the VM already did
this; now a test). Explicit type: `let a: list[const str] = $b` is new syntax (the parser refused `const` in an element type):
the list is mutable and the elements are const (list elements, dict values: `dict[str, const list[int]]`). `list[str]` gives plain
elements. Only the elements present at the binding are marked; a later `append` adds a plain element (decision). The checker
treats `const` in an element type as no type difference. `.ymc` keeps the element const through the type text.
Tests: `tests/copy_const_collections.ymm`, `tests/strict/ok_const_element_type.ymm`.

## Ruling 8: `skip` (DONE)

A bare `skip` is `skip 1`; the count must be on the same line (the parser took the next line before). `skip n` ends the round like
`continue` and skips the next n-1 elements; `skip 0` and negative counts move the counter back, so the round restarts at an
earlier element (guard it as `tests/bugfix_skip_negative.ymm` does). The count is checked as before (an int; a bigint is a ValueError).
Implementation: `OP_SKIP_ITER` moves the counter by n-1, then the compiler emits the `continue` jumps. Old native: `__y_skip` plus
a `continue`; strict native: `ys::skip_idx` / `ys::skip_rng` and the loop's own step, with the same subtraction; literal counts
>= 2 add n-1 to the step and jump. The 10 strict native tests that use `skip` now print the new text natively.
Tests: `tests/skip_ends_round.ymm`, `tests/bugfix_skip_negative.ymm`, example `switch_and_skip`, strict native `loops_skip`, `s25_skip_computed`,
`lt1_multi_range`, `list_loops_live`, `h12_switch_and_skip`, `lt3_vector_more`.

## Ruling 9: `x is int()`, `is in` (DONE)

The parser turns `x is T()` (a type name with an empty call) into `x is T`, so the VM, the checker and both native backends see
one tree; `x is int(3)` stays a value comparison. `is in` compares with `===` for lists, tuples, vectors, sets, dict keys: `1 is in [1.0]`
is false, and so is `2.0 is in vector(1, 2)` (the exact int/float compare that ruling 1 of 2026-12-03 gave vectors is gone: vector
elements are floats or ints, never mixed now).
Tests: `tests/is_type_call.ymm`, `tests/num_exact_vector.ymm`, `tests/s18_is_type.ymm`.

## Ruling 10: float ranges and negative slice bounds (DONE)

`rangeNth(r, k) = start + step * k` is used by `list()`, `tuple()`, `set()`, `sum`, `min`/`max`, `extend`, `for` and indexing: the
values of `range(1, 2, 0.1)` are the same everywhere (`1.7000000000000002`, not a running sum). A range used as an index
(`a[lo..hi]`, `a[lo...hi]`) is a slice: a negative bound counts from the back at both ends (`a[0..-1]` is `a[0:-1]`, `a[1...-1]`
reaches the last element), for reads and slice assignment (`a[0..-1] = [9]`). A range that runs backwards selects nothing and
inserts at its start when assigned. The old interpreter file `src/interpreter.cpp` still has its own running sums (dead code path).
Tests: `tests/float_range_slices.ymm`.

## Ruling 11: vectors (DONE)

`let v2 := v1` shares the vector (`OP_BIND_ALIAS`, a new opcode after `OP_JUMP_IF_NOT_OBJECT`; plain `=` and typed lets still copy);
`vector[int] / n` is `vector[float]` (VM value and checker type; an int vector times a float is a float vector, int plus float vector too);
`<1, 2.5>` holds `1.0` (one float makes all elements floats, in every vector the VM builds: `Value::Vector` normalises);
2D `cross` returns a float, 3D a vector, so the checker types `cross` as `float | vector[...]` and `let c := ...cross(...)` needs a written type
(`tests/strict/bad_vector_cross_infer.ymm`); an int element that does not fit 64 bits raises `OverflowError` (elementwise `+ - *`, negation,
`cross`, element assignment, a literal such as `<2 ** 70, 1>`); the dot product of int vectors is a scalar and may still be a bigint.
Tests: `tests/vector_rulings.ymm`, `tests/strict/ok_vector_types.ymm`, strict native `lt3_vector_int_div`, `lt3_vector_float_scale`
(two programs that were refused now build natively and print the same).

## Ruling 12: constant folding and `finally` (DONE)

The fold of a call runs the callee in a throw-away VM; a `finally` that only returns swallowed the abort that the fold raised on
the first `println`, so the call was folded without its output. Entering a `try` in a folding VM now aborts the fold
(`OP_TRY_ENTER` throws `CTLEAbort`): a call whose body has a `try` is never folded; loops with a `try` in the body are not folded either.
Tests: `tests/fold_finally_return.ymm`. Strict native still refuses that shape (not needed any more, left as is).

## Ruling 13: run-time warnings (DONE)

`printWarning` renders through `renderDiagnostic` on stderr (`warning[E0063 DeprecationWarning]: ...` with the source line);
`resize`, `reserve`, the mixed fixed-width warning and the new fixed-width warnings all use it. A warning raised below the VM loop gets the
position of the operation that raised it (`g_warnLine`). Strict native's `warn_plain` renders the same way. The LT1 rule of
`scripts/transpile_check.py` that dropped plain `DeprecationWarning:` / `RuntimeWarning:` lines is removed (the warning blocks are
dropped by the generic `warning[` rule). Old native uses the shared `printWarning`.
Tests: expected files of `bugfix2_values_refs`, `bugfix3_methods`, `bugfix_values_collections`, `fixed_width_*` and strict native `lt1_resize`.

## Ruling 14: fixed-width mixing (DONE)

uint64 mixed with a signed kind has no common 64-bit kind: the result is computed exactly and must fit the kind of the LEFT operand
(OverflowError otherwise; `uint64(10) + int64(-5)` is 5, `int64(7) + uint64(18446744073709551615)` raises). The mix warning stays
(it says "computed as <left kind>"); `ymm -c` still refuses unsigned plus signed. `let x: uint8 = n` with `n` a plain int variable
warns at run time (`warnPlain` flag on the type spec, set by the compiler when the value is not a literal or a folded constant); it is not
stored in `.ymc`/`.yb`, so compiled files do not warn (decision: a compiled file has no source line to point at anyway). Strict mode already
refuses it (`tests/strict/bad_fixed_plain_let.ymm`).
Tests: `tests/fixed_width_rulings.ymm`.

## Ruling 15: `Regex.*(pattern, file)` (DONE)

The file argument is read from the handle's current position to the end (like `read()`), the position ends at the end of the file; a write-only
handle raises `PermissionError`, a closed one `FileClosedError` as before. `tests/regex_file_position.ymm`; `tests/strict/ok_s19_libs.ymm` rewinds before it.
