# Night hunt B (branch night/huntb), 2026-12-25

Every item was reproduced with a program. "VM" is `ymm file.ymm`, "native" is `ymm -t file.ymm`.

## Fixed

### 1. Native tasks: a wake that is followed by a cancel was lost, the other waiters slept for ever
* Program: two tasks wait for a Mutex (or for a value of a Channel); the holder unlocks (or sends) and cancels the first waiter in the same turn. VM: the first waiter still gets the lock, the second one gets it after. Native: `DeadlockError`.
* Cause: `park()` (src/task_rt.cpp) threw `Cancelled` whenever the flag was set, also when the task had been woken with what it waited for. Now only a wait that the cancel itself ended throws; the cancel takes effect at the next wait, as in the VM. The cancel flag is also looked at under the scheduler lock, so a cancel between the look and the park cannot be missed.
* A second `cancel()` during a cleanup cut the cleanup's `sleep` short; a cancelled task that had not started still ran; `cancelled()` was true for a task that had ended before the cancel.

### 2. Native channels of capacity 0
* A send that timed out, was cancelled, or met `close()` left its value in the channel, and a timed send reported success.
* Two selects, one that sends and one that receives, never met on such a channel (also a waiting select send and a later plain `recv`).
* `len()` counted the value of a waiting sender (VM: 0).

### 3. Native channels, atomics and times: other error or none
* `try_send` / `try_recv` on a closed channel: VM `ClosedError`, native `false` / `EmptyContainerError`.
* Negative `sleep` and `timeout`: VM `ValueError`, native returned at once or `TimeoutError`. Text of the negative capacity and of the Atomic overflow.
* `sleep(1e10)` or `timeout: 1e10` overflowed 64-bit nanoseconds and returned at once.
* VM: `select` with a negative `after` waited for ever; a NaN time broke the order of the timers.

### 4. Native: two tasks that wait for the same descriptor, one never woke
* Two tasks in `accept` on one listener, or a reader and a writer of one socket. epoll keeps one entry per descriptor, and the second wait replaced the first. The second waiter now watches a duplicate.

Tests: tests/concurrency/native/wake_and_cancel.ymm, select_rendezvous.ymm, `fd_shared` in tests/native_rt. Run: tests/native_rt (plain, portable, tsan, asan) and the concurrency lanes.

### 5. The items of the findings list (programs in apps/findings of night/apps)
| item | commit | tests |
|---|---|---|
| A const object that a variable holds (`let b := a`) was changed through an `@` parameter without a word. The checker now marks uses that may be const, the emitter gives those handles the const bit: variables, multiple assignment, branches of a conditional, dict values, methods that return self. `b.n += 1` did not check the bit at all, only a plain store did. | e994b134 | strict/native/const_through_ref_param, const_reaches_ref_param |
| `$g` of a variable that holds a const object still raised ConstError in the VM (OP_DEEP_COPY kept the `frozen` flag), although the checker advises exactly this copy | 757e84dc | deep_copy_of_held_const |
| Functions that return a tuple with a list, dict, set or object | 85b312e7 | strict/native/tuple_list_result |
| Deque, CappedList, FixedArray, DefaultDict, OrderedMap of a class; `repr()` of every kind of value | e7dcfdc3 | strict/native/collections_of_objects, collections_of_objects_keyed, repr_values |
| A descriptor closed by another task wakes the tasks that wait for it | 9f457fd9 | native_rt `fd_closed` |
| `try_recv` and `select ... else` take the value of a parked select send (capacity 0) | 20a9f20a | concurrency/native/try_recv_select |
| The overflow text of `Atomic[int64]` | f1adac92 | same program |
| `list[list[int32]]` and every other fixed-width kind, any depth, as a parameter, variable, field or result | a6977160 | strict/native/matrix_fixed_width, matrix_float32 (all nine kinds were compared with the VM) |

### 6. Native: a list that is read while a call stores a new one (a2840f46)
* Smallest program: `let g := [1, 2, 3]`, `define function q(const v: int) -> int: { g = [7, 8] return v }`, `println(g[q(1)], g)`. VM: `2 [7, 8]`, native: `8 [7, 8]`.
* The same for `g.append(q(1))`, `g[0] = q(1)`, `g.count(q(1))`, `println(g, q(1), g)`, `for x in g: q(1)`, a comprehension over g, slices, dicts, fields (`self.items[self.next()]`), captured variables and `@` parameters. With rows, `println(xs[0], q(0), xs[0])` read freed memory (it printed `[115597449]`); several of them in one program ended in a double free or a segmentation fault.
* Cause: the C++ names the variable, the VM holds the object. `laterWrites` covered operators and strings only.
* Now the place is held while it is read: `ys::Pin` (strict_rt.hpp) takes over the old value when a whole-list store (`ys::rebind`) meets it, a row is held by a copy of its cell. Which calls can store what is worked out from the program (`rebinds`, `effNode` in strict_emit_analysis.cpp); of the 990 test programs that no fuzzer wrote only 7 are emitted differently. Checked with g++, and with clang and the address sanitizer (other order of evaluation).
* Tests: strict/native/rebound_while_read, _int, _str, _rows, rebound_wildcard_capture.

### 7. Other fixes, one commit each
* ade86ba8 a program name that is a macro of the system headers (`PATH_MAX`, `DBL_MAX`, a field `sched_priority`): the C++ did not compile. The list is src/transpiler/strict_emit_macros.inc
* 7927bbb5 and a6977160 `xs === xs`, `d === d` with a nan inside: the VM looks at the identity first
* a48a8704 `[[int(i * n + j) for j in ..] for i in ..]` was refused
* 10d3e797 VM: hooks and callbacks run in a kept nested VM (a third of the instructions); list.sort stays inside the list for any comparator
* 46babe2a native list.sort is stable and stays inside the list for any comparator, nan and equal zeros
* 2f8de6ff the second copy of a `finally` block has labels of its own (`continue` in a switch, a nested try with return: C++ did not compile)
* e5afa010 `rows.flatten()` inside a nested block; 9fede596 `find_last` gives the element or None
* 604cc434 `010` was octal in native code; de123965 bigint with float; cc889eab slice bounds; 8f954be6 `++` / `--` on fields and elements
* b1fb2334 Regex gave "no match" when the engine gave up; b8471b8b Os.Exists, Os.Glob, Os.Exec, times before 1970; 14373d32 cached y-- modules
* 5195169b a full disk was not reported; d45f857a and d2c52451 lint never-changed, typed const

### 8. Native: freed memory was read
* A list, dict, set or string field of a temporary object. `println(1, mk(2).xs, mk(3).xs.index(3))`: the emitted `auto &&t = mk_(2)->xs;` refers into an object that is gone at the semicolon (garbage numbers, or a crash). `Emitter::TempObj` (strict_emit_internal.hpp) binds the object to a name first; print arguments, method receivers and arguments, `sorted` / `zip`, `x in`, loops, comprehensions and stores use it. The field is not copied, so a change by a method of an object that lives on still shows. Programs with `__destruct__` keep the older rule: the value is taken and the object destroyed at once, any other position is refused.
  Tests: strict/native/field_of_temporary, _kinds, _destruct; clean under the address and undefined-behaviour sanitizers.
* ca463257 a local passed as `@name` to a call of the same statement that replaces it; loops over several collections, over pairs and over a field returned by `__traverse__`; the object of `o.f = call()`.
  Tests: strict/native/replaced_by_reference_argument, loop_list_held, store_through_replaced_object.

* c130341f `[v + string(f()) for v in g]` where f takes elements out of g: v named freed memory. The round now holds its element when a call can run in it.
  Test: strict/native/comprehension_element_removed; clean under both sanitizers.

### 9. Native: an operand that a later operand of the same expression changes
* The VM holds the object an operand names. A later call that changes it in place shows, one that gives the variable a new value does not. Smallest: `println(g, add(), g)` with a string g and `add` running `g.append("!")`; `g[f()]` where f gives g a new string. A matrix of place (global, field, `@` parameter, captured variable) x change x context found the wrong ones: for strings 56 of 256 accepted programs differed, now 0. Where one operand both changes the string in place and replaces it, the program is refused with the reason.
* A loop over a string read a copy: `for c in g` with a body whose call appends to g ended too early.
  Tests: strict/native/operand_changed_by_later_operand, string_changed_by_later_operand, string_loop_reads_the_string.

### 10. Native: smaller ones
* `a, b = x, y` stores the last target first, as the VM does (multi_assign_order). An object that may be None put into a union type did not compile (nullable_object_into_union). `x is str as n` gives n a string of its own, aa9f0fe2 (as_name_is_a_copy). A string that a tuple, dict or field shares while a string of that kind is changed in place is refused, 39897c28.

* 6f44c1cf `x | {f()}` and `x & {f()}` on sets, where f gives x a new set, used the new one. 4be3efff the names of new runtime helpers (rebind, leq, nv) are reserved, so a program can use them.

### 11. Older backend: which of two errors comes first
* c4611d19 `(1.5 / z) / xs[5]` with z = 0.0: the VM reports "Division by zero", the native program reported "List index out of range", because the C++ compiler chooses the order of the operands of a helper call. The rule for the order (`seqNeeded` in helpers.cpp) only looked for calls. It now also asks whether two operands can raise (`canRaise`), and it covers every place that uses the rule: binary operators, conditions, indexes, slices, ranges and arguments. 13 of the 17 lines of the new test were wrong before. 45 forms x 9 pairs of operands, and 45 x 5 with typed parameters and error positions, now equal the VM.
  Cost: 2.3 % more instructions in a loop that does nothing but add and compare elements of untyped lists; expressions in which at most one operand can raise are emitted as before.
  Test: transpile/operand_error_order.

## Handed over
Three errors in the loop analysis (strict_emit_nest.cpp, strict_range.hpp), given to the coordinator as a patch with the tests `nest_other_side_overflow` and `range_shadow_break`; in night/mat as 426ccbbe. R1 of an earlier version of this file (a local in an inner block hides a global of the same name) is 4b5fa7c3.

## Open
* Old backend: a const object through an `@` parameter is still changed silently. A variable there overwrites the const flag of the value it holds (`Env::set` in objects.cpp), so the flag would have to live in the variable and in the value; a redesign, not done. Strict files are not affected.
* A tuple that shares a list with a field, a global or an `@` parameter (`return (self.xs, self.n)`) is refused by the native backend, with the position. The VM shares the list.
* The poll(2) variant of the task runtime (macOS): a descriptor that another worker closes during the sleep itself is not noticed.
* Checker: after `rebind(@g)` it still believes that g holds the const object (S0026 for a later `g.n = 5`).

* `[[i * n + j for j in 0..n] for i in 0..n]` with a parameter n is refused by the native backend when it cannot prove that the products fit ("comprehension with an int expression that can overflow"); `int(..)` around the expression helps. A flat comprehension that is returned or bound by `let` works. To do: the slow path for a list of rows, with the VM's text (`got list()[list()[int()], list()[bigint()]]`).

* Native RecursionError names line 0, column 0 (`raise_recursion` in strict_rt.cpp has no position).
* Refused natively: `cur.append(ch) ... d[k] = cur` (`cur += ch` works); `let a, b = two()` where the result is a list of lists; a string method result of a field together with a later operand that runs a function value (it could change the field).

* Compiled as C++23 the emitted code fails: `lv(std::string &&s) { return s; }` in strict_rt_methods.hpp binds a reference to an rvalue there. The build uses C++17, where it is right. `return static_cast<std::string &>(s);` would serve both; not changed tonight because each change of a runtime header makes a new 200 MB header set.

## Questions for the owner
0. A string that is a dict key, changed in place through the variable it came from, changes the key inside the dict: the entry can no longer be found. Recommendation: copy the key.
1. `return` out of `try ... finally` runs the finally block before the destructors of the try block's locals. Recommendation: destructors first, as at every other scope exit.
2. f-string format codes and `Json.stringify` refuse fixed-width numbers. Recommendation: treat them as int / float.
3. `Time.Parse` accepts trailing text and 31 February. Recommendation: ValueError.
4. `Os.Make` truncates a file that exists. Recommendation: raise, or leave the file as it is.
5. Importing a function of a built-in y-- module puts that module's helper names into the file (std_ymm.cpp, rewriteStdImports). Recommendation: a hidden prefix.
6. `list[T].reverse(mutate=true, fn)` with a function that gives another type changes the element type of a typed list. Recommendation: TypeError.

## Proposals for speed, not done (VM)
* `g_classEpoch++` on every construction of an object with a typed collection field (vm.cpp, about line 1669) empties the caches each time.
* A typed list or dict parameter is checked element by element on every call.
* A string comparison copies its operands; a call of a built-in method builds a small syntax tree.

## Files read
src: yrun, vm_ops, vm, types, task_rt, strict_task_rt, conc (to about 2600), strict_conc, std_ymm, stdymm/*.ymm (not nativebitset), strict_rt_methods (145-268); stdlib: json, regex, regex_pcre, time, serial, math, events, lib_typed, io, stdlib2 (900-1107), builtins (30-1200), filestream (430-end); strict_sigs (rows without a module)
include/ylang: strict_task.hpp, task_rt.hpp, vm.hpp, strict_rt_methods.hpp, strict_rt.hpp (900-1200)
src/transpiler: strict_share_scan, strict_range.hpp, strict_emit_nest, _conc, _types, _shape, _polish, _methods, _containers, _alias, _names, _lex, _format, _program, _stmt, _let, most of _analysis, _calls (1-690 and parts), parts of _expr; statements (150-340), helpers (160-390), expressions (385-550, 820-1100, 1270-1390), analysis (160-380)
src/strict_rt.cpp

Not read: src/transpiler: the rest of strict_emit_calls, _expr, _analysis and _internal.hpp; of the old backend statements (the rest), prepass, internal, imports, finalize, classes, and the rest of helpers, expressions and analysis; the rest of strict_rt.hpp; transpiler_runtime.hpp. Lexer, parser, checker, linter and the rest of the standard library belong to the other hunter.

## Not a bug
A loop or comprehension over a list that its own body lengthens each round never ends (`[v + string(f(@x)) for v in x]` where f appends to x). The list is read as the loop goes, as chapter 7 of the book says. Two of my probes of this form ran on without a parent (417384, 3944662); both are stopped, and the script now gives each program a time limit.

## Checks on the last state (c4611d19)
* tests/strict/run.sh without its native lane: 441 passed, 0 failed. tests/transpile/run.sh: 234 pass, 3 differ by nature (as before).
* About 4,000 strict programs: no program that was accepted is refused now. The 127 whose emitted code differs from 39897c28 all pass natively.
* Matrix place x change x context under the address sanitizer: strings, lists of int, lists of strings, dicts, sets, lists of lists, objects and lists of objects. Left are only loops over a list that grows for ever, cut off at different points.
* Not repeated after the last two commits: the VM lane (397 passed) and the concurrency lanes (59, 82 and 82 programs), last run on 78e7f3ab; the complete tests/strict/native, last run on 39897c28. No build with MSVC or on macOS; clang checked the syntax of the changed files only.
