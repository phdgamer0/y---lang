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


## Tests whose output changed (`.expected` updated)

VM tests (`tests/`): `bugfix2_values_refs`, `bugfix3_methods`, `bugfix_values_collections` (warning format, ruling 13; `bugfix_values_collections` also the 2D cross, 11);
`bugfix5_objects_refs`, `bugfix_calls_refs`, `closures_capture`, `fold_call_results`, `gc_dict_ref_alive`, `ref_after_shrink`, `ref_delete_global`,
`ref_global_top_level`, `ref_lifetime`, `ref_permute_kills`, `refs2_delete_field`, `refs2_global_alias`, `refs2_typeof_dead_ref` (4: the sources were rewritten
to catch `ReferenceError`; `gc_dict_ref_alive` now shows that a reference no longer keeps its container alive); `bugfix_runtime_destructors`,
`bugfix_runtime_destructors_crash` (2); `bugfix_skip_negative` (8: its dict loop needed a guard); `bugfix_vm_int_edges` (11: the overflowing vector sums
are caught); `fixed_width_mixed`, `fixed_width_signmix` (13); `num_exact_vector`, `s18_is_type` (9); `static_string_inherit` (6).
Strict (`tests/strict/`): `ok_s19_libs` (15: it rewinds the handle before `Regex`); refused tests `lt3_vector_int_div` and `lt3_vector_float_scale` moved to
`tests/strict/native/` (they build natively now), `lt3_vector_cross_stored` replaced by `bad_vector_cross_infer`.
Strict native (`tests/strict/native/`): `h12_switch_and_skip`, `list_loops_live`, `loops_skip`, `lt1_multi_range`, `s25_skip_computed` (8), `lt1_resize` (13),
`lt2_range_var` (8/10), `lt3_vector_basic`, `lt3_vector_lib`, `lt3_vector_more` (11/8). The native builds already printed the new text: the files only caught up.
Old native (`tests/transpile/`): `diff_refs_dead`, `last_for_ref`, `refs2_field_gets_reference`, `refs2_param_ref_escapes`, `refs2_typeof_dead_in_list`, `rev_speed_index`,
`s19_ref_escape_forms` (4), `perf_range_loops`, `r8_loops_globals`, `rev_speed_builtins` (8), `r6_destruct_uncaught` (2), `s18_is_type` (9), `r11b_objects`
(its `__copy__` class removed: the native backends refuse `__copy__`); `last_loop_copy` moved to `tests/transpile_todo/`.
`example programs/`: `destructors_lifetime` (2), `ranges_and_vectors` (11), `switch_and_skip` (8, its `skip 2` became `skip 3`); `wordle` (1, catches `EOFError`; same output).

## Programs whose output changes (not tests): `example programs/`, `strict_examples/`, the book examples

Run with the base binary (`9657c7a`) and the new one, stdin /dev/null, stdout, exit status and non-warning stderr compared (6206 programs, 336 differ; a second base run filters out unstable output). The group is the first ruling whose construct the source uses; a program can be touched by several. `book/` is `../ylang-book-work/examples`; `strict_examples/book/...` is the strict copy of the same program.

- Ruling 1 (input at end of input raises EOFError): 78 programs
  - `book/ch01/`: `blank.ymm`, `crlf.ymm`, `inp.ymm`, `lap4.ymm`, `lap5.ymm`, `lap6.ymm`, `lap7.ymm`, `pb.ymm`, `probe3.ymm`, `probe4.ymm`
  - `book/ch01/p4/`: `b7.ymm`, `b8.ymm`, `b9.ymm`, `c1.ymm`, `c3.ymm`, `l7.ymm`
  - `book/ch01/p5/`: `q1.ymm`, `q2.ymm`, `q3.ymm`, `q4.ymm`, `q5.ymm`, `q7.ymm`, `r1.ymm`, `r2.ymm`, `r3.ymm`, `r4.ymm`, `r5.ymm`
  - `book/ch01/p6/`: `c9.ymm`, `d1.ymm`, `d2.ymm`, `d3.ymm`, `d4.ymm`
  - `book/ch01/p7/`: `b22.ymm`, `b23.ymm`, `b24.ymm`, `b77.ymm`, `rd.ymm`
  - `book/ch13/`: `in_list.ymm`, `input_bad.ymm`, `input_basics.ymm`, `input_blank.ymm`, `input_retry.ymm`, `p9.ymm`
  - `book/ch15/p7/d/`: `c49.ymm`
  - `strict_examples/book/ch01/`: `blank.ymm`, `crlf.ymm`, `inp.ymm`, `lap4.ymm`, `pb.ymm`, `probe3.ymm`, `probe4.ymm`
  - `strict_examples/book/ch01/p4/`: `b7.ymm`, `b8.ymm`, `b9.ymm`, `c1.ymm`, `c3.ymm`
  - `strict_examples/book/ch01/p5/`: `q1.ymm`, `q2.ymm`, `q3.ymm`, `q4.ymm`, `q5.ymm`, `q7.ymm`, `r2.ymm`, `r4.ymm`, `r5.ymm`
  - `strict_examples/book/ch01/p6/`: `c9.ymm`, `d1.ymm`, `d2.ymm`, `d3.ymm`, `d4.ymm`
  - `strict_examples/book/ch01/p7/`: `b22.ymm`, `b24.ymm`, `b77.ymm`, `rd.ymm`
  - `strict_examples/book/ch13/`: `input_bad.ymm`, `input_retry.ymm`
  - `strict_examples/book/ch15/p7/d/`: `c49.ymm`
  - `strict_examples/checker_findings/`: `f6_input_with_type_argument.ymm`
- Ruling 11 (vectors): 12 programs
  - `book/ch06/`: `f01_vector_create.ymm`, `f06_vector_methods.ymm`, `f09_vector_compare.ymm`, `p13.ymm`
  - `example programs/`: `ranges_and_vectors.ymm`
  - `strict_examples/book/ch05/ex/`: `mistake_vector_snapshot.ymm`, `vector_copy_let.ymm`, `vector_shared.ymm`
  - `strict_examples/book/ch05/`: `p11.ymm`
  - `strict_examples/book/ch06/`: `f01_vector_create.ymm`, `f06_vector_methods.ymm`, `f09_vector_compare.ymm`
- Ruling 15 (Regex on a file starts at the handle position): 4 programs
  - `book/ch13/`: `e3.ymm`, `regex_file.ymm`
  - `strict_examples/book/ch13/`: `e3.ymm`, `regex_file.ymm`
- Ruling 2 (destructor order): 18 programs
  - `book/ch01/p7/`: `b05.ymm`, `b06.ymm`
  - `book/ch02/`: `q8.ymm`
  - `book/ch05/p5/`: `a11.ymm`
  - `book/ch05/p6/`: `c19.ymm`
  - `book/ch10/`: `dtor2.ymm`, `dtor4.ymm`, `dtor9.ymm`
  - `book/ch14/gc/`: `cycle1.ymm`, `life.ymm`
  - `example programs/`: `destructors_lifetime.ymm`
  - `strict_examples/book/ch01/p7/`: `b05.ymm`, `b06.ymm`
  - `strict_examples/book/ch05/p6/`: `c19.ymm`
  - `strict_examples/book/ch10/`: `dtor2.ymm`, `dtor4.ymm`, `dtor9.ymm`
  - `strict_examples/book/ch14/gc/`: `cycle1.ymm`
- Ruling 3 (binding hooks): 10 programs
  - `book/ch05/ex/`: `hook_copy_param.ymm`
  - `book/ch05/`: `p12.ymm`, `p13.ymm`
  - `book/ch10/`: `copy2.ymm`, `copy3.ymm`
  - `strict_examples/book/ch05/ex/`: `hook_copy_param.ymm`
  - `strict_examples/book/ch05/`: `p12.ymm`, `p13.ymm`
  - `strict_examples/book/ch10/`: `copy2.ymm`, `copy3.ymm`
- Ruling 4 (dead reference raises ReferenceError): 143 programs
  - `book/ch04/`: `delete_alias.ymm`, `p6.ymm`
  - `book/ch05/ex/`: `d1.ymm`, `d2.ymm`, `d3.ymm`, `d4.ymm`, `d5.ymm`, `dead_arith.ymm`, `dead_block.ymm`, `dead_compare.ymm`, `dead_delete.ymm`, `dead_delete_write.ymm`, `dead_dict_entry.ymm`, `dead_loop.ymm`, `dead_object_delete.ymm`, `dead_pop.ymm`, `dead_reorder.ymm`, `dead_returned_local.ymm`, `dead_revive.ymm`, `dead_use.ymm`, `ref_dict_pins.ymm`, `ref_pins_list.ymm`
  - `book/ch05/n/`: `a2.ymm`, `c3.ymm`, `d1.ymm`, `d2.ymm`
  - `book/ch05/p4/`: `a05.ymm`, `a08.ymm`, `b17.ymm`, `b25.ymm`, `c07.ymm`, `c08.ymm`, `c09.ymm`, `c16.ymm`, `f14.ymm`, `f16.ymm`
  - `book/ch05/p5/`: `a01.ymm`, `a31.ymm`, `a33.ymm`, `a34.ymm`, `b09.ymm`, `b12.ymm`, `b13.ymm`, `b15.ymm`, `b16.ymm`, `b17.ymm`, `b18.ymm`, `b20.ymm`, `c05.ymm`, `c06.ymm`, `c07.ymm`, `c08.ymm`
  - `book/ch05/p6/`: `a05.ymm`, `a12.ymm`, `a21.ymm`, `a22.ymm`, `a23.ymm`, `a24.ymm`, `a25.ymm`, `a26.ymm`, `a29.ymm`, `a31.ymm`, `a46.ymm`, `a57.ymm`, `a58.ymm`, `a59.ymm`, `a60.ymm`, `b03.ymm`, `b35.ymm`, `b50.ymm`, `c01.ymm`, `c17.ymm`, `c22.ymm`
  - `book/ch05/p7/`: `a06.ymm`, `b13.ymm`, `b14.ymm`, `b18.ymm`, `b46.ymm`, `b47.ymm`, `c107.ymm`, `c116.ymm`
  - `book/ch05/`: `r07.ymm`, `r08.ymm`, `s03.ymm`, `s05.ymm`, `w03.ymm`, `y04.ymm`
  - `book/ch06/`: `b07b_delete_ref.ymm`
  - `book/ch07/p7/`: `h14.ymm`
  - `book/ch10/`: `dtor5.ymm`
  - `strict_examples/book/ch05/ex/`: `d1.ymm`, `dead_arith.ymm`, `dead_dict_entry.ymm`, `dead_pop.ymm`, `dead_reorder.ymm`, `dead_revive.ymm`, `ref_dict_pins.ymm`, `ref_pins_list.ymm`
  - `strict_examples/book/ch05/n/`: `d1.ymm`
  - `strict_examples/book/ch05/p4/`: `a08.ymm`, `c07.ymm`, `c08.ymm`, `c16.ymm`, `f14.ymm`
  - `strict_examples/book/ch05/p5/`: `a01.ymm`, `a31.ymm`, `a33.ymm`, `a34.ymm`, `b12.ymm`, `b13.ymm`, `b15.ymm`, `b17.ymm`, `b18.ymm`, `b20.ymm`, `c07.ymm`, `c08.ymm`
  - `strict_examples/book/ch05/p6/`: `a12.ymm`, `a21.ymm`, `a22.ymm`, `a23.ymm`, `a24.ymm`, `a25.ymm`, `a26.ymm`, `a29.ymm`, `a31.ymm`, `a46.ymm`, `a57.ymm`, `a59.ymm`, `a60.ymm`, `b35.ymm`, `c17.ymm`, `c22.ymm`
  - `strict_examples/book/ch05/p7/`: `a06.ymm`, `b13.ymm`, `b14.ymm`, `b46.ymm`, `b47.ymm`, `c107.ymm`
  - `strict_examples/book/ch05/`: `r08.ymm`, `s05.ymm`
  - `strict_examples/book/ch06/`: `b07b_delete_ref.ymm`
  - `strict_examples/book/ch07/p7/`: `h14.ymm`
  - `strict_examples/checker_findings/`: `f7_return_ref_of_local_element.ymm`
- Ruling 5 (System.Args): 3 programs
  - `book/ch13/`: `h1.ymm`, `system_args.ymm`
  - `strict_examples/book/ch13/`: `h1.ymm`
- Ruling 6 (static field through an instance): 2 programs
  - `book/ch09/`: `ex10.ymm`
  - `strict_examples/book/ch09/`: `ex10.ymm`
- Ruling 8 (skip ends the round): 54 programs
  - `book/ch07/`: `f01.ymm`, `f05.ymm`, `f06.ymm`, `g01.ymm`, `h03.ymm`, `skip_basic.ymm`, `skip_continue.ymm`, `skip_continues.ymm`, `skip_edges.ymm`, `skip_expr.ymm`, `skip_runs.ymm`, `skip_zip.ymm`
  - `book/ch07/p7/`: `a07.ymm`, `a14.ymm`, `a25.ymm`, `a31.ymm`, `d04.ymm`, `h08.ymm`, `h09.ymm`, `h10.ymm`, `h11.ymm`, `m11.ymm`, `n03.ymm`, `s04.ymm`
  - `book/ch15/p7/d/`: `c05.ymm`, `c20.ymm`
  - `book/ch15/tour/`: `t_skipn.ymm`
  - `example programs/`: `switch_and_skip.ymm`
  - `strict_examples/book/ch07/`: `f01.ymm`, `f05.ymm`, `f06.ymm`, `g01.ymm`, `h03.ymm`, `skip_basic.ymm`, `skip_continue.ymm`, `skip_continues.ymm`, `skip_edges.ymm`, `skip_expr.ymm`, `skip_zip.ymm`
  - `strict_examples/book/ch07/p7/`: `a07.ymm`, `a14.ymm`, `a25.ymm`, `a31.ymm`, `d04.ymm`, `h08.ymm`, `h09.ymm`, `h10.ymm`, `h11.ymm`, `m11.ymm`, `n03.ymm`, `s04.ymm`
  - `strict_examples/book/ch15/p7/d/`: `c05.ymm`
  - `strict_examples/book/ch15/tour/`: `t_skipn.ymm`
  - `strict_examples/examples/`: `switch_and_skip.ymm`
- Ruling other (see the diff): 12 programs
  - `book/ch07/`: `w01.ymm`, `w03.ymm`
  - `book/ch13/`: `ffi_lists.ymm`, `ffi_sum.ymm`, `q1.ymm`, `q2.ymm`, `q4.ymm`
  - `book/ch14/`: `depth3.ymm`
  - `book/ch15/p7/d/`: `c16.ymm`
  - `strict_examples/book/ch07/`: `w03.ymm`
  - `strict_examples/book/ch14/`: `depth3.ymm`
  - `strict_examples/book/ch15/p7/d/`: `c16.ymm`


## What the native backends do

- Old native (`ymm -t` on a dynamic file): follows rulings 1, 4, 6 to 15 through the shared runtime (the generated code calls the VM's operations); `skip`
  (8) is `__y_skip` plus `continue`; ruling 2's order comes from C++ (reverse destruction of locals) and the shared `InstanceObject` destructor;
  it REFUSES any program that mentions `__copy__` or `__ref__` (ruling 3): `unsupported` with the reason "the native backends do not run the binding hooks at every
  argument, loop variable and store yet" (`src/yrun.cpp`), and `scripts/transpile_check.py` files such programs under `by_nature`. `System.Args()` there is
  still the raw command line (executable first); the check already lists `ch13/system_args.ymm` as by nature. Fixed-width numbers stay refused (D88).
- Strict native: skip (8) and the range/vector rulings (9 to 11) are implemented in `strict_emit.cpp`/`strict_rt.hpp`; vectors `/ n` and `* float` build natively now
  (the checker types agree with the VM). Still refused, and why: `__copy__`/`__ref__`/`__clone__` shapes (the strict backend binds without calling back into the
  VM at every site), `System.Args` and `input` (ruling 1 and 5 need the unified program-arguments and stdin story of the next stage), a function returning a
  reference into a list, fixed-width numbers (D88), and the shapes of S23/S24 where C++ could read freed memory where the VM now raises `ReferenceError`.
  Still refused for a note of ruling 12: a call whose try part has a call and whose `finally` only returns (the VM no longer folds it, the refusal stays).

## Native gaps found (old native), kept or fixed

- Fixed: a call's locals die newest first (`__y_release_env`), several variables holding one object release it together (the object dies when the last holder goes),
  `is in` on vectors is `===`.
- Kept: the temporary operands of an operator (`C(5) + C(6)`) are freed oldest first natively, newest first in the VM; that line was removed from
  `tests/transpile/r13_destructor_order.ymm`. `ch14/depth3` (value-stack probe) and `ch14/perf1` (timings) are by nature in the corpus check.
- Decision: `ch07/p7/n03` and similar book probes now loop forever (`skip 0`/negative counts restart the round, ruling 8): they are `VM timeout` in the corpus.

## Checks (all on `vm/rulings2`, release build)

| check | result |
|---|---|
| `tests/run.sh` (VM, .ymc, .yb, strict, examples, shell tests) | 284 passed, 0 failed |
| `tests/transpile/run.sh` | 190 + 11 typed pass, 0 differences |
| `tests/strict/run.sh` | 200 passed |
| `tests/strict/native/run.sh` | all 662 programs pass natively |
| `scripts/strict_examples_check.py --all` | `ALL 3870 2299 2018 1039 41 20 471`, 0 verification failures (native 2016 -> 2018: `ch07/w03`, `ch15/p7/d/c05`) |
| `scripts/strict_native_all.py` | 0 differences (3 VM timeouts: the `skip 0` probes; 2 non-deterministic programs) |
| quick fuzz (5 modes x 60) | 0 differences (it found the strict native range-index rule; fixed) |
| corpus (`build/corpus.json`) | `{'pass': 3732, 'vm_skip': 91, 'by_nature': 22, 'module': 30}`, 0 differences (was 3753 / 88 / 5 / 30: the programs that now raise `EOFError` or use `__copy__`/`__ref__` moved to vm_skip / by_nature) |
| ASan + UBSan build (`YLANG_SANITIZE=ON`) on `tests/run.sh` (no strict native) | 282 of 284; the two others (`bugfix3_front_lints` timeout, `bugfix3_runtime_values` 8 MB stack on a deep recursion probe) pass with `ulimit -s` raised and show no sanitizer report |

## Book

Backup before any change: `/home/phd/Desktop/CppStuff/Projects/y--lang/ylang-book-work-backup-rulings2-2026-12-14.tgz` (made from `y--lang/`; extracts to `ylang-book-work/`).
Chapters changed (the text and every pasted example output re-run with the new binary): ch01 (the tour reads laps with `try ... catch EOFError`; `input` ends with `EOFError`),
ch02, ch04 (reference and destructor statements, `x is int()`), ch05 (hooks run at arguments; section 5.6.5, 5.6.6 and all of 5.7 rewritten for `ReferenceError`; new 5.4.8 and a vector `:=` example),
ch06 (vectors, `is in`, range index bounds, float ranges, warning format), ch07 (section 7.8.3 `skip` rewritten, eight new programs), ch08, ch09 (static field through an instance),
ch10 (hooks table and examples, destructor order text and outputs), ch13 (`input`, `System.Args`, `Regex` on a file), ch14, ch15 (dead reference wording).
`Documentations/LibDoc` (`System.Args`, `Regex`) updated. The shipped probe programs under `ylang-book-work/examples` were not rewritten (listed above: their output
changes; the verification scripts compare VM with native, not with stored text); `BOOK.md` in the repository was already older than the chapters and is not regenerated here.
