# VM hunt: bugs and speed (branch `hunt/vm`, base 61355a4)

Scope: the bytecode VM and what it runs through (`src/vm.cpp`, `vm_ops.cpp`, `compiler.cpp`, `objects.cpp`,
`interpreter.cpp`, `methods*.cpp`, `stdlib/`, lexer, parser, serialization, assembler, the headers). The linter
was touched for one `ymm fix` bug. Not touched: `src/transpiler/`, `transpiler_runtime.hpp`, `src/strict_*.cpp`.

How it was done: an AddressSanitizer + UBSan build ran `tests/*.ymm`, the example programs and 1,902 of the 3,804
book examples (every second one); then about 330 attack programs written for this hunt (each case its own
program, so one report does not hide the next); a source / `.ymc` / `.yb` comparison of 802 book examples;
`ymm fix` on 500 book examples with the output compared before and after; 6,500 mutated compiled files under the
sanitizers. Speed: `perf record` profiles of 31 workloads, then one change at a time, each measured by
`perf stat -e instructions:u` (the machine ran three other agents, load average 15 to 78, so wall times are
noisy and instruction counts are the figures to trust).

Tests: `bash tests/run.sh build/release/ymm` gives 223 passed, 0 failed (218 at the start plus five new tests).

## 1. Bugs found

Severity: M = memory error or crash, W = silent wrong result, E = wrong error or diagnostic, C = cosmetic.

| # | sev | what | repro | status |
|---|---|---|---|---|
| 1 | M | a `__destruct__` that reads or changes the slot or container its object is leaving: endless destructor loop, double free | `tests/hunt_vm_dtor_reentry.ymm` | fixed cd919e6 |
| 2 | M | `__to_string__` / `__clone__` that changes the container being printed or copied: use after free | `tests/hunt_vm_print_copy_reentry.ymm` | fixed 8d4ea2d |
| 3 | M | a damaged `.ymc` puts a byte other than 0/1 into a `bool` (undefined behaviour) | 59 of 2,500 mutated files under UBSan | fixed 8f34623 |
| 4 | M | signed overflow reading the width of a format spec (`f"{1:>99999999999}"`) | last lines of `tests/hunt_vm_print_copy_reentry.ymm` | fixed d9ca32e |
| 5 | M | the depth limits need more C stack than small-stack platforms have: segmentation fault instead of the error | `tests/hunt/vm/nested_run_c_stack.ymm` | open |
| 6 | E | a type lock travels with an object: `let cur: Node \| None = n` (n a typed parameter) cannot be set to None | `tests/hunt_vm_union_lock.ymm` | fixed 3e33d7e |
| 7 | W | nested functions: source and compiled files disagree, and neither follows the book | `tests/hunt/vm/nested_function_scope.ymm` | open (owner's decision) |
| 8 | W | a call folded at compile time is observable: `typeof` of a dead reference, recursion depth | `tests/hunt/vm/folded_call_differs.ymm` | open |
| 9 | E | the call list and the function name of an error are lost when it passes through a `try` of a caller | `tests/hunt/vm/trace_lost_through_try.ymm` | open |
| 10 | E | `ymm fix` renames an unused variable that is assigned later: the fixed program fails with NameError | `tests/hunt_vm_lint_unused_stored.ymm` | fixed a6744d2 |
| 11 | E | out of memory in a built-in is "Internal C++ Error: std::bad_alloc", not a MemoryError, and no `catch` sees it | `tests/hunt/vm/bad_alloc_internal_error.ymm` | open |
| 12 | E | `const let k = 3` is reported as "Expected expression after ')'" on the line before | `tests/hunt/vm/const_keyword_message.ymm` | open |
| 13 | C | a lambda's frame is "<top level>" in the call list; no "in <lambda>" | `tests/hunt/vm/lambda_trace_label.ymm` | open |
| 14 | C | about 15 of a million floats print with 17 digits where 16 read back | `tests/hunt/vm/float_text_not_shortest.ymm` | open |
| 15 | C | BOOK 6 ("defines `__equals__`, `__identical__` and `__hash__`") and exercise 10-61 name a `__hash__` hook the VM does not have | grep `__hash__` in `src/`: nothing | open (book) |

Counts: M 5 (4 fixed), W 2 (open), E 5 (2 fixed), C 3 (open).

### 1. Destructors that touch what their object is leaving (M, fixed)

```ymm
let V = None
define class X: {
   #public:
      define function __destruct__(): { println("global holds", V) }
   #private:
   #protected:
}
define function main(): {
   V = X()
   V = 5        ~ printed "global holds 5" for ever
}
```

Cause: `Value` had the compiler's member-wise assignment. For `std::shared_ptr` that releases the old object
before it stores the new pointer, and the scalar part was already overwritten. Releasing the last reference runs
`__destruct__` (`InstanceObject::~InstanceObject`, `src/vm_ops.cpp`), which is user code. When it read the very slot
being assigned (a global in `OP_SET_VAR`, a field, a list element) it copied a `Value` whose `ref` still pointed
at the dying control block: the count went from 0 to 1 and back to 0, so the object was destroyed again, and
again. The same root gave a double free (`free(): double free detected in tcache 2`) when a destructor appended
to or cleared the list or dict that was in the middle of `clear()`, `pop()`, `resize()`, `delete xs[i]`,
`xs[i] = v` or `xs = [...]`: `std::vector::clear` destroys the elements while the vector still says it holds them.
A natural program does this: a destructor that removes its object from a registry, or looks at "the current
session" global.

Fix (commit cd919e6, `include/ylang/objects.hpp`): `Value` has its own copy and move assignment that takes the old
`ref` out first and releases it last; `ElemVec` (list storage) moves the elements that leave into a temporary and
frees them when the list is consistent (`clear`, `pop_back`, `resize`, `erase`, `assign`, `operator=`);
`set.clear()` and `dict.clear()` do the same; five stores through a reference set the const/lock flags before the
store, not after (the slot may be gone). 35 single-case programs (every mutating list/dict/field operation with a
destructor that wipes and refills the globals) are clean under ASan afterwards.

Cost: the safe order costs 0.5 to 1.7% instructions on method-call code (section 4, row "fixes").
The first version of the fix forgot `noexcept` on the copy assignment: every store in `VM::run` became a call
that may throw, the unwind table of that function grew, and raising an error took 2.8 times as many instructions.
Fixed in cd567b7. This is worth remembering: in `VM::run`, anything that is not `noexcept` makes `throw` slower.

Not fixed in this class: a destructor that creates an object whose destructor creates an object... (a chain) is
stopped by the limit of 500 nested runs; a destructor that leaves a new object in a list owned by the dying one
makes a tree of such chains and effectively never ends. That is the program's own exponential work, not a VM
fault, but nothing lets the user interrupt it with a clear message.

### 2. User code that changes the container being printed or copied (M, fixed)

`println(d)`, `string(s)`, `f"{d}"` and `$d` walked a dict or set with a live iterator, and nested lists
through a reference into the outer list's storage, while calling `__to_string__` / `__inspect__` / `__clone__`.
A method that cleared or refilled the container left the iterator or the reference dangling: heap use after free
under ASan, a segmentation fault in `printValue` in the release build (`src/objects.cpp`).

Fix (8d4ea2d): `printValue`, `valueToString` and `deepCopyImpl` copy the `Value` they work on (keeps the object
alive), walk lists by index and walk sets, dicts and object fields from a snapshot; `list.fill()` walks by index.
I tested 67 operations that call user code from a built-in (`sort`, `index`, `count`, `remove`, `is in`, `min`,
`max`, `sum`, `join`, `unique`, comparisons, `map`, `select`, `find`, `partition`, comprehensions, `for` over
list/dict/set, dict and set lookups with a mutating `__identical__`, ...): only printing and deep copy were
unsafe. The earlier rounds had hardened the rest.

### 3. Flag bytes of a damaged `.ymc` (M, fixed)

`src/serialization.cpp` read flag bytes with `rdv<bool>` and `rd(is, &p.isConst, ...)`: a byte of 4 in a `bool` is
undefined behaviour, and the value then travels (`ParamSpec` copies in `include/ylang/ast.hpp:148`). The regular
fuzz check in `tests/run.sh` only looks at the exit status, so it could not see it. Fix (8f34623): flags are read
as a byte, anything but 0 or 1 is "corrupt or truncated file". After the fix: 4,000 mutated `.ymc`/`.yb` files
(seed 4242, twelve source programs) under ASan + UBSan, 0 reports, 1 timeout (a loop made endless by the mutation).

### 4. Width of a format spec (M, fixed)

`applyFormatSpec` (`src/stdlib/builtins.cpp:45`) multiplied an `int` by 10 per digit before the size check.
Fix (d9ca32e): the digits saturate; the "width or precision is too large" message is unchanged.

### 5. The depth limits assume an 8 MB C stack (M, open)

Every limit that protects the C stack is a count, tuned on Linux with its 8 MB main-thread stack:

| limit | C stack it needs (release build) | with `ulimit -s 2048` | with `ulimit -s 1024` |
|---|---|---|---|
| 500 nested native-to-VM runs (in-place magic methods, destructors, callbacks) | about 3.5 MB (7 KB per level) | segmentation fault | segmentation fault |
| 999 nested parentheses (book `ch01/p6/nest_par999.ymm`) | between 2 and 8 MB | segmentation fault | segmentation fault |
| an expression of 3,900 operators (book `ch01/p6/ops3900.ymm`, the linter recurses) | between 1 and 8 MB | not measured | segmentation fault |

The default main-thread stack is 1 MB for an MSVC `.exe` and 2 MB for MinGW; a secondary thread on macOS has
512 KB. `CMakeLists.txt` sets no stack size, and `onBigStack` in `src/yrun.cpp` is used for the transpiler only
(and is a plain call on Windows). I could not run a Windows build here; on Linux the crashes are reproduced with
`ulimit -s`. Fix options: run the whole program on a thread with a known stack size (the helper exists), or add
`-Wl,--stack,16777216` / `/STACK:16777216` for Windows, or make the limits depend on the stack actually
available. Not done: it is a build and portability decision.

### 6. A type lock that travels with the object (E, fixed)

Reported by the strict-mode work. `define function f(n: Node): { let cur: Node | None = n  cur = None }` raised
`Cannot change type of locked variable: it holds object(), got None`; a field declared `Node | None` behaved the
same after `self.next = o` with a typed parameter `o`. Not affected: `int | None`, `list[int] | None`, and
`let n: Node | None = Node(1)` (no typed parameter involved).

Cause: a typed parameter marks its value `isLocked` (`inlineCall` in `src/vm.cpp`, `bindArguments`).
`OP_SHALLOW_COPY` clears the flags of every copied value except an instance or a class, which it pushed back
unchanged, so the lock of the parameter moved into the new variable; `OP_SET_PROPERTY` stored the value with its
flags into the field. Fix (3e33d7e): the copy of an instance or class drops `isLocked` (not `isConst`: the book
says a const object stays const through an assignment); a plain field store takes the field's own lock.
Checked neighbours (all in the test): None first then an instance, a union of two classes, a parent type holding
a subclass, parameters, return types, `list[Node | None]` elements, fields, a linked-list walk; and that an int,
another class, or None into a union without None are still rejected with the declared type in the message.
Left as it is on purpose: `let w: Node | None := Node(1)` then `w = None` is still refused, because `:=` is the
explicit "never change type" lock.

Two smaller facts from the same report, both dismissed as bugs:
- `let c: Color = Color.RED` is refused ("expected Color, got int()"): an enum is a class whose members are
  its static fields, and a member is the plain value (`Color.RED === 1` is true). There is no object of type
  `Color` to match. A language gap (members that keep their enum type), not a VM fault.
- `input()` returns None at the end of the input: BOOK.md line 55115 says so.

### 7. Nested functions (W, open: needs the owner)

BOOK 2.5.5: "A nested function stays inside the function that defined it. Another function cannot call it."
What the VM does: `define function` inside a function compiles to `OP_DEFINE_VAR`, a global definition made when
the outer function runs (`src/compiler.cpp`, `case StmtType::FUNC`). After that everyone can call it, and a second
function that defines the same name fails with "already defined with the same parameters".
The book's example prints NameError only by accident: `outer()` has constant arguments, so from source the call
is folded at compile time (`tryExtractConstant`), the definition happens in the throw-away VM and is lost.
`-c` does not fold calls. So:

| | after `outer()` (folded) | after `outerArg(z[0])` (run time) | second definer |
|---|---|---|---|
| source | NameError | visible everywhere | no clash (its call was folded) |
| `.ymc` / `.yb` | visible everywhere | visible everywhere | "already defined" |

This is the known item "nested functions have dynamic scope". I tried the small change (stop folding a call that
reaches `OP_DEFINE_VAR`): source then matches the compiled files, but the two book examples
`ch02/nested_scope.ymm` and `ch08/nested_scope.ymm` change their output, so I took it out again. The owner has
to choose: (a) nested functions are global once defined (then: abort folding at `OP_DEFINE_VAR`, one line, and
correct the book), or (b) they are local as the book says (then the compiler must bind them as locals, and
recursion inside a nested function and `tests/bugfix4_front_nested_func.ymm` need a decision).

### 8. Folded calls are observable (W, open, low)

Same mechanism, two more symptoms found by the source/compiled comparison:
- `ch05/ex/d5`: `leak()` returns a list holding a reference to its dead local; `typeof(r[0])` is `NoType` from
  source (the folded result is a constant) and `Reference` from `.ymc`.
- `ch14/depth3`: a recursion probe reaches 19,997 frames from source and 19,996 compiled. The folded call runs in
  a VM that has one frame fewer (no `main`). This is the known item about 19,996 and 19,997.
Compile-time folding also runs whole computations before the program starts (the depth probe above, up to
50 million loop steps for a `for` with known bounds, twice if the limit is hit). I found no other effect it can
have: reads and writes of non-constant globals, built-ins, `print`, `input`, imports, time and random all end
the attempt (the sandbox has no globals but the known functions and constants, and `OP_IMPORT` refuses).

### 9. The call list is lost through a `try` (E, open)

```ymm
define function deep(n): {
   if n === 0: { throw ValueError, "bottom" }
   return deep(n - 1)
}
define function main(): {
   try: { deep(3) } finally do: { println("fin") }
}
```

prints `error[E0023 ValueError]: bottom --> file:2:18  in main()` with no "called from". Without the `try` it says
`in deep()` and lists `deep() (x3)`, `main()`. The same happens with a `catch` of another type.
Cause: `src/vm.cpp`, the `catch (LangError &e)` at the end of `VM::run`. The call list is only recorded when no
frame of this run has a handler. When one has, the frames above it are dropped (`frames.resize(handlerFrame + 1)`),
the error becomes an instance (`errorInstance`), and `OP_END_FINALLY` / `OP_RETHROW` build a new `LangError` from
that instance, which has the position but not the list. Fix: record the dropped frames before the `resize`, keep
them beside the pending error (the VM already has `pendingErrors` for the GC) keyed by the error object, and put
them back in `throwErrorValue(..., passThrough = true)`. About 30 lines; not done because it needs a place to
store the list for the non-matching `catch` path (the error value sits on the stack there).

### 10. `ymm fix` and a variable that is assigned later (E, fixed)

`let r = f(@l)  r = 5`: the unused-variable lint is right (r is never read), but its fix renamed the declaration
to `_r` and left `r = 5`. Three working book examples (`ch05/p4/g17`, `ch05/p5/a32`, `ch05/r04`) were broken
by `ymm fix`. Fix (a6744d2, `src/linter.cpp`): no rename suggestion when the variable is stored after its
declaration. The other behaviour changes `ymm fix` makes are the documented ones (`==` to `===`, `&&` to `&`).

### 11 to 15

- 11: `([("x" * 100000)] * 100000).join("")` asks for 10 GB. With a memory limit the run ends with
  `Internal C++ Error: std::bad_alloc`, status 1, and an enclosing `try` is skipped. Repetition, `resize`,
  `reserve`, `center`, ranges and `**` all have size checks that raise a catchable error; `join` (and any other
  place that only meets the problem inside `std::string`) does not. A `catch (std::bad_alloc &)` next to the
  `catch (LangError &)` of `VM::run` that raises MemoryError would cover all of them.
- 12: the parser reads `const` at the start of a statement as the continuation of the line above.
- 13, 14, 15: see the table.

### Things that looked wrong and are not

- `delete x` leaves `NoType` (BOOK 4.7), a dead reference reads `NoType` (BOOK 2.6.4), `==` is truthiness.
- A destructor error is a Warning (BOOK 2.6.3). My first test "lost" them only because my filter hid warnings.
- `import` of the running file from inside itself, repeated imports, imports in loops and functions, a module that
  fails to parse or throws while loading (twice in a row), a cycle: all handled.
- Invalid UTF-8, NUL bytes, CRLF, CR-only, a BOM, UTF-16 source, unterminated strings/f-strings/comments, 3 MB string
  literals, 200,000-digit integer literals, 70,000 constants, 300 locals, 400 nested blocks: clean errors or
  correct output ("strings are bytes" is documented).
- The REPL with random bytes, 5,000 open parentheses, unclosed lists: no crash.
- 22 reference cases (`@xs[i]` then append/clear/sort/insert/reverse/slice-assign, references in containers,
  to fields of a dropped object, to loop variables, through parameters): no sanitizer report.
- 52 size and number edge cases (INT64_MIN with `/ // % * - abs`, shifts, `**`, huge repeats and ranges, NaN keys):
  no sanitizer report.

## 2. Known open items

| item | verdict | evidence |
|---|---|---|
| `s = s + "ab"` in a loop is quadratic, `s += "ab"` is not | confirmed | `tests/hunt/vm/concat_quadratic.ymm`: 20k/40k/80k/160k steps take 0.05/0.25/0.97/3.8 s against 0.002/0.004/0.005/0.009 s. `OP_ADD` builds a new string from both operands each time; the fused `x = x op e` store only covers numbers. |
| `isLocked(x)` is false for `let x: int = 1` | confirmed, by construction | a declared type is enforced by `OP_CHECK_TYPE` at each store (message "Type mismatch for 'x': expected int(), got string()"); `isLocked` reports the `:=` flag (message "Cannot change type of locked variable"). Two mechanisms, one question for the user. Either make `isLocked` true for both or name the second one in the book. |
| recursion depth 19,996 or 19,997 | explained | the same probe gives 19,997 from source and 19,996 from `.ymc`: from source the outer call is folded at compile time and runs with one frame fewer (bug 8). Within one mode, a plain call, a call in a `let`, in a list, in an expression, a method and a call in a `for` all reach 19,998 calls of the function; through a lambda 19,997 (the lambda is a frame). |
| `+` on objects allows 20,000 levels, `+=`, `__has__`, `__put__`, `__to_bool__` stop at 500 | confirmed | `__plus__` recursing: 19,998 levels; `__plus_eq__` and `__has__`: 499, with the "500 nested native-to-VM calls" message. `+` is called in the same `VM::run` (a new frame); the in-place and membership hooks go through `tryCastDunder`, a nested `VM::run` on the C stack. |
| `int == float` above 2^53 is inexact while `<` is exact | not reproduced | `9007199254740993 > 9007199254740992.0` is true and `<` is false (exact). I found no operator that compares an int with a float for equality: `===` needs the same type, `==` is truthiness, `is in`, `index`, `count`, dict keys and sets treat `1` and `1.0` as different. If the item meant `float(big) === f`: that converts first, by design. |
| nested functions have dynamic scope | confirmed, and worse | bug 7: they are global definitions, and source and compiled files disagree. |
| quickening is compiled out on MSVC | confirmed by reading | `USE_COMPUTED_GOTOS` is defined only for GCC/Clang (`include/ylang/compiler.hpp:70`); `quickenChunk` is called under that macro (`src/vm.cpp:309`), and the `switch` build has no `OP_Q_*` cases. An MSVC build runs the unfused instructions: by the numbers of `docs/vm-super.md` about 1.3 to 2 times slower on loops and calls. Not measured (no MSVC here). |
| a `-DYLANG_OPSTATS` build flag was left in | confirmed | `include/ylang/compiler.hpp:98` and `src/vm.cpp` (`opStatDump`, `opStatHit`). It costs nothing unless defined. Keep it: it is the only tool that gives real opcode-pair counts. |

## 3. Profiles

`perf record -e cycles:u`, release build of the base commit, percent of samples. "run" is `VM::run` itself (the
handlers), "push" is `std::vector<Value>::push_back/emplace_back` called from it, "refcount" is
`_Sp_counted_base::_M_release` plus `Value` copies. Mi = millions of user-mode instructions.

| workload | Mi | where the time goes |
|---|---|---|
| general_fib (fib 32) | 4053 | run 62, call set-up (`inlineCall`, not inlined) 16, `quickBin` (not inlined) 10, stack `resize` 4, push 5, `~CallFrame` 3 |
| call_loop | 3926 | run 63, call set-up 18, push 10, `resize` 4, `~CallFrame` 2 |
| w_recur (3 args, 3 locals) | 1721 | run 54, `quickBin` 20, call set-up 16 |
| loop_typed / loop_while | 8006 / 4627 | run 66 / 76, `quickBin` 26 / 24, push 7 / 0 |
| w_float | 2957 | run 80, `quickBin` 11, push 9 |
| w_typed against w_untyped | 3624 / 3504 | the same profile; types cost 3% (`OP_CHECK_TYPE` fast path works) |
| w_compr | 1282 | run 50, `quickBin` 12, vector growth 7, push 9, `strictEquals` 5, list construction 4 |
| prime_sieve | 4862 | run 47, `shared_ptr` assignment in `xs[i] = v` 19, push 16, line-table reads (`LazyPos`) 5 |
| n_queens | 3716 | run 41, malloc/free 8, push 8, `quickBin` 4, `LazyPos` 3, native call wrapper 4 |
| list_sum (2M `append`) | 7052 | run 21, `dynamic_cast` 8, refcount 11, `Resolve_methods` + `extDispatch` 10, malloc/free 9, string compares 3: the built-in method bridge |
| builtin_methods | 23090 | the same bridge: string compares 7, `extDispatch` 6, `Resolve_methods` 6, `dynamic_cast` 7, refcount 11, malloc/free 6, run 12. 7,700 instructions per iteration |
| w_strmeth | 2056 | run 15, bridge (`extDispatch`, `dynamic_cast`) 9, refcount 9, malloc/free 8 |
| method_call | 5761 | run 34, `callValue` 14, name lookups in `unordered_map<string,...>` 9, push 9, refcount 11, argument shift (`vector::insert`) 3 |
| field_write | 1737 | run 61, push 15, refcount 10, name hash lookup 3 |
| dunder_add | 6630 | run 25, `callValue` 7, map lookups and rehash 12, push 11, refcount 8 |
| w_objchurn (create + drop) | 4655 | run 26, `callValue` 8, field map insert/lookup 9, push 9, malloc/free 4, hash 3 |
| w_objlist | 934 | run 33, field hash lookup 11, push 11, refcount 15, `callValue` 8 |
| b_recobj | 3576 | run 21, push 13, field hash lookup + hashing 12, refcount 7, `callValue` 4 |
| b_strings | 3781 | run 14, dict hashtable 10, string compare + hash 8, bridge 6, refcount 8, `LazyPos` 3 |
| w_dict | 2147 | run 24, dict hashtable 25, `strictEquals` 5, GC mark 5, `LazyPos` 5, push 9 |
| dict_insert_lookup | 1413 | dict hashtable 24, cycle collector 45 (`gc_collect` 15, `markObject` 11, `markValue` 10, `gcMarkRoots` 9), run 4. 50 million cache misses |
| b_listops | 2104 | malloc/free 13, run 11, merge sort 6, `lessValue` 5, per-callback temporary chunk and VM (`vector<int>` growth 4, `quickenChunk` 3, `~VM` 3) |
| w_sort (1M ints) | 3482 | introsort 31, `lessValue` 20, `isCallable` 11, `std::function` wrappers 11, run 9: a generic comparator for plain ints |
| w_except / b_trycatch | 4578 / 9504 | C++ unwinder about 60 (`__gxx_personality_v0` 12 to 15, LSDA parsing in libstdc++, `_Unwind_Find_FDE` 3), run 6 to 8. 3.3 microseconds per throw |
| w_bigint | 1384 | `BigIntObject::absAdd` 52, `bigIntToString` 11, Karatsuba 4, VM 5 |
| w_print (300k `println`) | 2624 | flat: run 5, `fwrite` 4, `ostream` insert 4, `printValue` 3, `nativePrint` 3, `formatNumber` 3, `snprintf` 1. 8,700 instructions per line |
| w_floatprint | 12820 | `formatNumber`: up to 16 rounds of `snprintf` + `strtod` per float (64,000 instructions each) |
| str_concat | 233 | 86% in libc `memcpy` (the quadratic copy; 1,600 M cycles for 233 M instructions) |
| w_empty (start-up) | 6.0 | dynamic loader 80, `lintProgram` 11. 2.3 ms wall; `ymm --version` alone is 5.05 Mi and 1.8 ms |

Branch misses are low everywhere (fib 0.65%, loops under 0.01%): dispatch is not the problem. Cache misses
matter in dict_insert_lookup (the collector walks the heap) and prime_sieve (2 million 32-byte values).

What the profiles say about the questions in the brief:
- **`Value` and frames.** `Value` is 32 bytes (4 type + 3 flags + 8 payload + 16 `shared_ptr`). `CallFrame` is 104 bytes
  with two vectors and a `Value`; its constructor, destructor and the call set-up are 20% of fib.
- **`shared_ptr`.** Reference counting is 7 to 15% of object and string code (atomic operations, because the
  library links pthreads). The intrusive count was tried and dropped (D32); the cheaper half of it is to copy less.
- **Strings in name lookups.** Globals and attributes are cached per site; what is left is the per-instance
  field map (`unordered_map<string, Value>`): hashing the name on every access (2 to 4%) plus the lookup (4 to 11%).
- **`std::function`.** On every native call (`NativeFunc`), every built-in method (`methodResolver`), and in the
  sort comparator. `dynamic_cast` is on the built-in method path only (`Resolve_methods` asks what kind of
  expression the receiver is, for a mock node the VM just built).
- **Exceptions for control flow.** A y-- `throw` is a C++ `throw`: 3.3 microseconds. `CTLEAbort` too, at compile time only.
- **The dispatch loop.** Computed goto, `ip` in a register, operands are single bytes read with `*ip++`.
  `instrStart = ip` is one store per instruction. Two helpers on the hot path were not inlined by LTO
  (`quickBin`, `inlineCall`): section 4.
- **Allocator.** malloc/free is 8 to 13% where lists or strings are made per iteration; no pooling. The VM stack is
  reserved once (524,288 values, 16 MB of address space; a nested VM reserves 65,536 = 2 MB each time).
- **The collector.** A full mark every 50,000 allocations whatever the heap size: section 4.
- **Start-up.** 2.3 ms, of which 1.8 ms is the dynamic loader (3,500 relocations of `libylang_core.so`,
  libstdc++). Registering built-ins, lexing, parsing, linting and compiling an empty program is 0.9 Mi (0.3 ms).
- **Output.** `std::cout` synchronised with stdio; `println` builds a `std::function` inspector and an
  `unordered_set` per argument.

I did not build with `-DYLANG_OPSTATS` (a third build tree on a loaded machine); the pair counts in
`docs/vm-super.md` are the latest.

## 4. Speed changes made

Each change was built and measured on top of the one before it (release build with LTO, as shipped).
The figure is user-mode instructions in millions (`perf stat -e instructions:u`, one run: it repeats to within
0.1%). Rows show every workload that moved by 1% or more at that step.

| commit | change | workload: before -> after (Mi) |
|---|---|---|
| b04aad8 | `quickBin` and the inline call set-up are forced inline (LTO had left both as calls) | loop_typed 8006 -> 7466 (-6.7%), loop_sum 12006 -> 11196 (-6.7%), w_recur 1721 -> 1605 (-6.7%), general_loop 11376 -> 10686 (-6.1%), loop_untyped 7586 -> 7126 (-6.1%), w_typed 3624 -> 3414 (-5.8%), w_untyped 3504 -> 3303 (-5.7%), w_float 2957 -> 2797 (-5.4%), general_fib 4053 -> 3856 (-4.9%), fib_typed 17207 -> 16400 (-4.7%), loop_while 4627 -> 4427 (-4.3%), call_loop 3926 -> 3761 (-4.2%), w_compr 1282 -> 1246 (-2.8%) |
| 399a0cf | the dunder helpers take the source position lazily (no line-table read unless an object or an error is involved) | string_build 729 -> 695 (-4.7%), w_compr 1246 -> 1205 (-3.3%), str_concat 237 -> 232 (-2.1%), w_dict 2145 -> 2116 (-1.4%), b_strings 3754 -> 3718 (-1.0%) |
| 397e473 | the cycle collector waits for max(50000, live objects) allocations | w_gcheap 3227 -> 2556 (-20.8%; wall 1.11 -> 0.40 s), dict_insert_lookup 1405 -> 1313 (-6.5%; wall 0.55 -> 0.31 s) |
| 94ff5f2 | `xs.append(v)` on a plain list is done in `OP_INVOKE` | list_sum 7064 -> 2164 (-69.4%), list_build_sum 3923 -> 1473 (-62.5%), w_gcheap 2556 -> 1556 (-39.1%), builtin_methods 23159 -> 15785 (-31.8%), n_queens 3697 -> 3580 (-3.2%), b_strings 3721 -> 3674 (-1.3%) |
| f45eee6 | `xs[i] = v` on a plain list is stored at the top of `OP_SET_INDEX` | prime_sieve 4907 -> 4089 (-16.7%) |
| 27862e1 | float to text starts its digit search at the count `std::to_chars` gives | w_floatprint 12821 -> 2393 (-81.3%; wall 1.87 -> 0.31 s), w_print 2648 -> 2485 (-6.2%) |

Notes on single steps:
- The collector change was first written as "compare the counter with a variable". That added a load to every
  loop back-edge: loops got 0.5 to 1.3% slower (loop_while +1.3%). The committed form keeps the comparison with
  the constant 50000 and starts the counter below zero after a collection; the loss is gone (table below).
  The marking work is now in proportion to the allocation work. A program with a small heap collects exactly when
  it did before, so the book's examples of when a cycle is destroyed are unchanged. A program with a large heap
  keeps at most as much garbage in cycles as it has live objects.
- `append`: semantics checked against the base binary by `tests/hunt_vm_fast_paths.ymm` (const and typed
  lists, strings, references, wrong argument counts, a class with its own `append`): identical output.
- Float text: the output is identical in every case by construction. `to_chars` returns the shortest text that
  reads back, so no shorter precision can pass the old test; the search starts there and continues upward as
  before when `printf`'s rounding at that length does not read back (bug 14 stays as it is).

### Final state against the base commit

Instructions (Mi) and wall time (best of 5, seconds; the machine was loaded, so differences below about 10%
in wall time mean nothing). All 51 workloads:

| workload | base Mi | now Mi | change | base s | now s |
|---|---|---|---|---|---|
| w_bigint | 1384 | 1371 | -0.9% | 0.12 | 0.10 |
| w_compr | 1282 | 1202 | -6.2% | 0.22 | 0.18 |
| w_dict | 2147 | 2121 | -1.2% | 0.43 | 0.32 |
| w_empty | 6 | 6 | +0.0% | 0.00 | 0.00 |
| w_except | 4578 | 6043 | +32.0% | 0.51 | 0.49 |
| w_floatprint | 12820 | 2391 | -81.3% | 2.15 | 0.35 |
| w_float | 2957 | 2786 | -5.8% | 0.41 | 0.20 |
| w_gcheap | 3191 | 1556 | -51.2% | 1.67 | 0.37 |
| w_objchurn | 4655 | 4698 | +0.9% | 0.68 | 0.48 |
| w_objlist | 934 | 948 | +1.5% | 0.12 | 0.10 |
| w_print | 2624 | 2482 | -5.4% | 0.43 | 0.30 |
| w_recur | 1721 | 1598 | -7.1% | 0.21 | 0.16 |
| w_sort | 3482 | 3475 | -0.2% | 0.44 | 0.38 |
| w_strmeth | 2055 | 2040 | -0.7% | 0.24 | 0.23 |
| w_typed | 3624 | 3423 | -5.5% | 0.31 | 0.31 |
| w_untyped | 3504 | 3288 | -6.2% | 0.30 | 0.30 |
| builtin_methods | 23090 | 15761 | -31.7% | 2.50 | 1.67 |
| call_loop | 3926 | 3741 | -4.7% | 0.32 | 0.30 |
| dunder_add | 6634 | 6635 | +0.0% | 0.68 | 0.71 |
| field_read | 1807 | 1777 | -1.7% | 0.14 | 0.13 |
| field_write | 1737 | 1752 | +0.9% | 0.13 | 0.14 |
| general_fib | 4053 | 3842 | -5.2% | 0.35 | 0.34 |
| general_loop | 11376 | 10656 | -6.3% | 0.93 | 0.86 |
| list_sum | 7052 | 2148 | -69.5% | 0.73 | 0.23 |
| loop_nested | 4782 | 4694 | -1.8% | 0.38 | 0.37 |
| loop_typed | 8006 | 7446 | -7.0% | 0.66 | 0.71 |
| loop_untyped | 7586 | 7106 | -6.3% | 0.60 | 0.58 |
| loop_while | 4627 | 4407 | -4.8% | 0.34 | 0.30 |
| method_call | 5761 | 5854 | +1.6% | 0.55 | 0.55 |
| method_inherit | 5761 | 5854 | +1.6% | 0.52 | 0.54 |
| module_call | 4684 | 4678 | -0.1% | 0.45 | 0.46 |
| private_fields | 7186 | 7327 | +2.0% | 0.66 | 0.74 |
| str_concat | 233 | 231 | -0.9% | 0.48 | 0.51 |
| b_listops | 2104 | 2090 | -0.7% | 0.23 | 0.30 |
| b_recobj | 3576 | 3580 | +0.1% | 0.50 | 0.77 |
| b_strings | 3749 | 3675 | -2.0% | 0.45 | 0.79 |
| b_trycatch | 9503 | 12422 | +30.7% | 0.80 | 1.37 |
| comprehension | 683 | 670 | -1.9% | 0.08 | 0.09 |
| dict_insert_lookup | 1413 | 1313 | -7.1% | 0.64 | 0.61 |
| fib_typed | 17206 | 16460 | -4.3% | 1.47 | 1.72 |
| fib_untyped | 4053 | 3842 | -5.2% | 0.35 | 0.37 |
| float_loop | 2956 | 2836 | -4.1% | 0.23 | 0.21 |
| list_build_sum | 3916 | 1461 | -62.7% | 0.38 | 0.14 |
| loop_sum_untyped | 3796 | 3556 | -6.3% | 0.32 | 0.32 |
| loop_sum | 12006 | 11166 | -7.0% | 1.03 | 0.92 |
| method_calls | 2558 | 2591 | +1.3% | 0.41 | 0.24 |
| nested_loops | 4766 | 4723 | -0.9% | 0.62 | 0.48 |
| n_queens | 3715 | 3568 | -4.0% | 0.53 | 0.38 |
| prime_sieve | 4862 | 4056 | -16.6% | 0.58 | 0.60 |
| string_build | 728 | 694 | -4.7% | 0.06 | 0.07 |
| while_loop | 12267 | 12107 | -1.3% | 1.05 | 1.09 |

What got slower, and why:
- **method_call, method_inherit, private_fields, method_calls, w_objlist: +1.3 to +2.0% instructions.** This is the
  destructor fix (bug 1), not a speed change: the safe order in `Value` assignment costs a few instructions per
  store. Measured alone: +1.4 to +1.7% (commit cd567b7).
- **w_except and b_trycatch: +32% and +31% instructions.** Not caused by any one change: the cost of a C++ `throw`
  out of `VM::run` depends on where the throwing statement lands in that function's unwind table, which the
  personality routine searches linearly. Across the builds of this work, with no change to any exception code,
  w_except measured 2,489 / 4,058 / 4,578 (base) / 6,043 / 6,885 / 7,467 / 9,110 / 13,056 Mi and b_trycatch
  5,312 to 26,459 Mi. Any edit to `VM::run` re-rolls this. The prototype below removes the unwinder from `throw`
  statements: 793 Mi and 1,923 Mi, and no more lottery for them.

## 5. Speed opportunities not done

Ranked by gain for the effort. Gains are estimates from the profile shares in section 3 unless marked measured.
S = a day or less, M = several days, L = a redesign.

| # | idea | expected gain | size | risk |
|---|---|---|---|---|
| 1 | **`throw` without the C++ unwinder** (prototype, measured) | w_except -87% instructions (6043 -> 793 Mi; wall 0.43 -> 0.08 s), b_trycatch -85% (12424 -> 1923; 0.95 -> 0.19 s); also ends the layout lottery for these | M (40 lines for `throw` statements, done on `hunt/vm-proto`; L for every error the VM raises itself) | medium: the prototype fails one test of 223 |
| 2 | **Built-in methods called directly**, not through a mock AST node and `Resolve_methods` | after the `append` path, builtin_methods is still 15,761 Mi for 3 million `s.upper()` + `length()`: about 5,000 instructions per method call, against about 60 for the new `append`. A table (type, name) -> function over a view of the stack: -60 to -80% on string- and list-method code (w_strmeth, b_strings, builtin_methods) | L in one go; M per batch of methods (the 15 most used: pop, sort, add, count, upper, split, get, sum, min, max, insert, index, find, keys, join) | medium: each method's messages and edge cases must match; the walker and the VM share the code today |
| 3 | **Callbacks from built-ins through one helper that reuses a VM and a chunk** (`map`, `select`, `sort` with a lambda, `__to_string__`, in-place magic methods, destructors: eleven hand-written copies today) | each callback builds a `Chunk` (4 vector growths), a `VM` (reserves a 2 MB stack), copies two `std::function`s and a `shared_ptr<Env>`, and quickens the chunk. In b_listops that is about 15% of the samples for 200,000 callbacks; for `dunder_add`-like in-place operators it is most of the time. Estimate -50% of callback-heavy code | M | low to medium (the nested VM limit and GC rooting rules stay) |
| 4 | **Sort fast path** when every element is an int, a float or a string | w_sort: `lessValue` 20% + `isCallable` 11% + `std::function` wrappers 11% + part of the sort loop: about -50% | S | low (same order: the comparison is the same for scalars) |
| 5 | **`s = s + x` appends in place when `s` is the only owner** | removes the quadratic copy: 160,000 steps 3.8 s -> about 0.01 s | S to M | medium: must be exactly "the left operand is the variable being assigned and nothing else holds the string" |
| 6 | **Dict fast paths** in `OP_GET_INDEX` / `OP_SET_INDEX` / `is in` for int and string keys | w_dict: `LazyPos` 5% + pops and copies; b_strings similar: -10 to -15% | S to M | low (module dicts and typed dicts take the general path) |
| 7 | **Slim `CallFrame`** (104 -> about 56 bytes: the cached-call key behind a pointer) and write the stack through a pointer instead of `push_back` | fib: `~CallFrame` 3% + `resize` 4% + `emplace_back` 4% + part of the 16% set-up; push is 5 to 15% of object code: -5 to -10% on calls, -3 to -5% elsewhere | M | medium (`stack.resize` order matters for destructors, D-note in `docs/vm-super.md`) |
| 8 | **Object fields in slots**: a per-class field index, a per-site cache of the slot, the map only for fields added later | hashing + lookup of the field name is 9 to 15% of object code, more with the copies around it: -15 to -25% on method_call, field_read/write, b_recobj, w_objlist | L | medium to high (dynamic fields, reflection, `__fields__`, the transpiler shares `InstanceObject`) |
| 9 | **Natives take a view of the stack** instead of a fresh `std::vector<Value>` | one allocation and N value copies per native call: -5 to -10% on native-call-heavy code (n_queens, builtin_methods) | M (about 400 signatures, mechanical) | low |
| 10 | **Output**: unsynchronised `cout` with a flush at each newline when stdout is a terminal; no `std::function` and `unordered_set` per `println` argument | w_print: about -20 to -30% | S | medium: order of stdout against stderr and against child processes (`Os.Console`) must be kept by explicit flushes |
| 11 | Quickening on MSVC (the `switch` build) | brings MSVC to the GCC/Clang instruction counts: 1.3 to 2 times on loops and calls there | S to M | low; nobody builds with MSVC in CI |
| 12 | Start-up: link the core statically into `ymm` (or `-Bsymbolic` + hidden visibility) | about 1 ms of the 2.3 ms | S (build files) | low; `transpiled_bin` links the shared library today |
| 13 | A non-atomic reference count | 7 to 15% of object and string code is count traffic | L | tried and dropped (D32) |

Not worth doing, measured here: a transparent hash for name lookups (no gain for names that fit the small-string
buffer), `std::flat_map` for fields (slower than `unordered_map`), tail-call dispatch (no gain on a toy VM).
See section 8.

### The prototype: `throw` without a C++ exception (`hunt/vm-proto`, commit 7c945d0)

What it does: the body of `catch (LangError &)` at the end of `VM::run` becomes a local function
`handleLangError(e, inCatch)`. The `catch` calls it; `OP_THROW` for `throw Type, "message"` builds the error and
calls it directly, then continues at the handler (`goto dispatch_scoped`). If no frame of this run has a handler,
it throws as before, so errors that leave `run()` (nested VMs, uncaught errors) are unchanged.
Not covered: `throw expr` (an error object), errors the VM raises itself (`TypeError` from an operator, about 400
`throw` statements inside `VM::run`), errors from natives. Covering the VM's own errors is the same call behind
a macro, but each site needs a look (some are inside lambdas that cannot jump).

Measured (instructions Mi, wall s), final `hunt/vm` -> prototype:

| workload | hunt/vm | prototype | base 61355a4 |
|---|---|---|---|
| w_except (200k iterations, 100k throws) | 6043 Mi, 0.43 s | 793 Mi, 0.08 s | 4578 Mi |
| b_trycatch (300k iterations, 200k throws, `finally`) | 12424 Mi, 0.95 s | 1923 Mi, 0.19 s | 9504 Mi |
| general_fib (control: no exceptions) | 3842 Mi | 3842 Mi | 4053 Mi |
| nested_loops (the largest change among the other 49) | 4723 Mi | 4786 Mi (+1.3%) | 4766 Mi |

`tests/run.sh` on the prototype build: 222 passed, 1 failed (`bugfix_transpiler_files`: its output differs from the expected file; not investigated). So the prototype is not correct yet. It stays on its own branch: one test fails and it is the first step of a larger change.

## 6. Code-quality risks

1. **User code runs inside C++ container operations.** Destructors run from any `shared_ptr` release;
   `__identical__`/`__equals__` run inside `unordered_map::find` and `insert`; `__less__` inside `std::sort`. Bugs
   1 and 2 are this pattern. What is fixed is what the tests reached. A comparator that mutates a dict during its
   own lookup passed ASan in my runs, but nothing in the design forbids the failure. The durable fix is a
   "being walked" counter on each container that mutators check (error: "changed while it was being used"), or
   running destructors at a safe point after the instruction instead of inside the release.
2. **Eleven copies of "build a temporary chunk, make a `VM`, run it"** (`tryCastDunder`, `runInstanceMethod`, three in
   `methods.cpp`, two in `vm.cpp`, two in `vm_ops.cpp`, two in the compiler). Each sets up `globals`,
   `methodResolver`, `importResolver` by hand; a new field of `VM` has to be copied in eleven places. One helper
   (`callFunctionValue(fn, args)`) would also be the place to make callbacks cheap (section 5).
3. **Two interpreters.** Built-in methods are implemented against the AST walker (`Interpreter::Resolve_methods`,
   2,300 lines of `if (m->method == "...")`), and the VM calls them through a mock `MethodCallExpr`. Every method
   call allocates nodes, copies arguments and walks string comparisons. It is the largest single cost in ordinary
   programs and the place where VM and walker semantics can drift.
4. **The `Value` flags travel with the value.** `isConst` and `isLocked` are properties of a variable stored in the
   value. Every copy has to decide whether to keep them (bug 6 was one that kept the wrong one). Each new opcode
   that moves a value is a chance to repeat it.
5. **Compile-time folding runs user code.** It is guarded by what the sandbox lacks, not by a list of what is
   allowed (bugs 7 and 8). A new opcode with an effect that needs no global (as `OP_DEFINE_VAR`) is folded silently.
   A whitelist of pure opcodes, checked once per function, would be safer than `isCTLE` tests in handlers.
6. **Limits are counts, not measurements** (bug 5): 20,000 frames, 500 nested runs, 1,000 container levels, 999
   parentheses. Each is right for one build on one platform.
7. **`VM::run` is one 4,800-line function** with lambdas capturing everything by reference. Anything not `noexcept`
   that gets inlined into it adds unwind entries and slows every `throw` (measured: a factor 2.8 from one
   operator). The compiler's inlining decisions in it are fragile (two hot helpers were left out of line).
8. **`-w` in `CMakeLists.txt` hides all warnings.** The `bool` loads of bug 3 and the signed overflow of bug 4 are
   the kind of thing `-Wall -Wextra` and a sanitizer job in CI report for free. A CI job that runs
   `scripts/fuzz_compiled.py` and `tests/run.sh` on an ASan+UBSan build would have caught bugs 2, 3 and 4.
9. **`tests/run.sh --update` rewrites every `.expected`.** It is the only way to add a test, and it will bake
   a regression into the expected files if nobody reads `git status` afterwards.

## 7. What I did not check

- Windows, macOS and MSVC builds (bug 5 and the MSVC item are from reading and from `ulimit`).
- The other half of the book examples under the sanitizers; programs that read stdin; external libraries
  (`ffi`, `Events`, `Serial`, `Regex` beyond what the tests use).
- LeakSanitizer (leak detection was off: cycles are freed by the collector at its own time, and the reports
  would need triage).
- Threads: the VM has thread-local and global state mixed (`gc_head`, `g_classEpoch` are plain globals);
  I ran nothing multi-threaded.
- The assembler's text format beyond the fuzzing (`.yb` mutations: 0 reports).
- The dynamic opcode-pair counts (`-DYLANG_OPSTATS`).
- Whether the cost of the destructor fix (section 4) shows in wall time: on this machine the noise is larger
  than 1.7%.
- The transpiler with the changed `Value` (assignment operators): `tests/run.sh` runs the transpile check and it
  passes, but I did not measure native speed.

## 8. Newer C++ standards

Question: is it logical to use C++20 or C++23 in the VM?

Where the project stands: `CMakeLists.txt` asks for C++17 without extensions. The compilers the build files and
CI name: GCC on Ubuntu (x86 and ARM) and Fedora, Apple Clang on `macos-latest`, MinGW-w64 GCC (MSYS2 UCRT64) on
Windows for both CI and the release binaries. `CMakeLists.txt` has an `if(MSVC)` branch, but no CI job builds with
MSVC, and the VM's fast paths are GCC/Clang only (computed goto, quickening, `__builtin_*_overflow`,
`[[gnu::always_inline]]`). The machine here has GCC 16.2 and Clang 23.

Minimum compiler versions used below are as I know them from the compilers' support tables; none was tested here:
C++20 language: GCC 10, Clang 10, MSVC 19.29 (VS 2019 16.10), Apple Clang 13. C++20 library pieces vary (noted per
feature). C++23: GCC 13 to 15, Clang 17 to 19, MSVC 19.36+, Apple Clang 15 to 16 depending on the feature.

The experiments are in this report only (the programs were scratch files): a 20-million-lookup micro-benchmark,
a toy stack VM written twice, and a float-formatting comparison over 3 million values. Times are from a loaded
machine: read the ratios, not the nanoseconds.

| feature | where in the VM | what it buys | cost / support | verdict |
|---|---|---|---|---|
| `[[likely]]` / `[[unlikely]]` (C++20) | error branches of handlers, the fast-path tests of `OP_ADD`, `OP_GET_INDEX`, `inlineCall` | layout only. Branch misses are already under 0.7% in every profile; `__builtin_expect` gives the same today | GCC 9, Clang 12, MSVC 19.26. Free | harmless, no measurable gain expected. Not a reason to move |
| `[[assume(x)]]` (C++23) | "the stack has at least 2 values" in handlers, after the verifier | removes checks the optimiser cannot prove. A wrong assumption is undefined behaviour | GCC 13, Clang 19, MSVC: no (`__assume`). | no: the VM runs loaded bytecode; the gain is a few instructions, the risk is a memory error |
| `std::unreachable()` (C++23) | `default:` of the opcode switch, impossible `ValueType` cases | lets the compiler drop a bounds check in the non-computed-goto build | GCC 12, Clang 15, MSVC 19.32. `__builtin_unreachable()` exists today | no gain on the computed-goto build (there is no switch) |
| `[[no_unique_address]]` (C++20) | nowhere useful: `Value` has no empty members, the containers use the default allocator | nothing | MSVC ignores it (needs `[[msvc::no_unique_address]]`) and the layout then differs between compilers | no |
| tail-call dispatch, `[[clang::musttail]]` / `[[gnu::musttail]]` | replace the computed-goto loop of `VM::run` by one function per opcode | measured on a toy VM (11 instructions per loop step, 32-byte tagged values, 100 M steps): GCC 16 computed goto 2.47 to 2.55 s, musttail 2.54 to 2.80 s; Clang 23: 2.82 to 2.88 s against 2.82 to 2.85 s. No gain | not standard; Clang 13, GCC 15; no MSVC. `VM::run` shares about 40 locals and 30 lambdas between handlers: they would all become parameters or members | no. The real argument for it (each handler is a small function the compiler optimises well, and `throw` gets a small unwind table) is real for this VM, see risk 7, but it is a rewrite of `VM::run`, not a language-standard question |
| `std::span` (C++20) | `NativeFunc` takes `const std::vector<Value> &`: the VM copies the arguments from its stack into a vector for every native call | a native call could take a view of the stack: no allocation, no copies of the argument values | GCC 10, Clang 7, MSVC 19.26, Apple Clang 11. Every native function's signature changes (about 400 lambdas, mechanical) | **yes, worth it**: the one C++20 library type that removes work on a hot path. A pointer + count does the same in C++17 |
| heterogeneous lookup in `unordered_map` (C++20 `is_transparent` on hash and equality) | `methods.find("__plus__")`, `fields.find(name)` | measured: lookup from a literal with a temporary `std::string` 11 to 21 ns, transparent `string_view` 13 to 20 ns, an existing `const std::string &` 4 to 8 ns. Names up to 15 characters fit the small-string buffer, so the temporary costs no allocation; only long names (`__int_divide_eq__`) gain | GCC 11, Clang 12, MSVC 19.23 | no gain where the VM is hot: it already passes `const string &` from the constant pool. What costs is hashing the name on every access; the cure is slots or pre-hashed names, not a transparent hash |
| `std::bit_cast` (C++20) | `ValueHash` for floats, number formatting, the union in `Value` | replaces `memcpy` type punning; `constexpr` | GCC 11, Clang 14, MSVC 19.27. Same machine code as `memcpy` | cosmetic |
| `<bit>`: `popcount`, `countl_zero`, `bit_width` (C++20) | BigInt (`bigIntToString`, shifts, sizes), `Chunk` hash tables | portable spelling of `__builtin_clzll`; BigInt add is 52% of w_bigint but it is a carry loop, not a bit count | GCC 9, Clang 9, MSVC 19.28 | fine to use, no speed in it |
| `std::format` / `std::print` (C++20 / C++23) | `nativePrint`, `formatNumber`, `applyFormatSpec`, diagnostics | `std::print` writes to the C stream directly and would replace `std::cout <<` chains; it does not print floats the way y-- does (shortest digits with y--'s own rules for exponents), so `formatNumber` stays | `std::format`: GCC 13, Clang 17, MSVC 19.29, Apple Clang 15 with a macOS 13.3 deployment target. `<format>` adds 1 to 2 s of compile time per file that includes it. `std::print`: GCC 14, Clang 18 | no for the VM. The output cost is `cout` synchronised with stdio and per-argument setup (section 5), not the formatting library |
| `std::to_chars` / `from_chars` for floats (C++17) | `formatNumber` (float to text), the lexer's number literals | measured on 300,000 values: the current digit search (`snprintf` + `strtod`, up to 16 rounds) 4,770 ns for short decimals and 21,218 ns for random doubles; `to_chars` 95 ns and 214 ns. The texts differ for 46 of 3,005,287 values (bug 14: the search gives 17 digits where 16 are enough) | GCC 11, MSVC 19.24, Clang/libc++ 14; Apple Clang 14 and a macOS 13.3 deployment target. Already C++17 | **done in section 4** in the form that keeps every output identical (`to_chars` gives the digit count, one `snprintf` gives the text), behind a feature test so older standard libraries keep the old loop |
| `std::expected` (C++23) instead of exceptions for internal error paths | the error exits of handlers and natives | the C++ `throw` is 3.3 microseconds and 60% of exception-heavy programs. But `expected` only helps if every native function and every helper returns it: the same 400 signatures as `span`, plus a check after each call on the hot path | GCC 12, Clang 16, MSVC 19.33 | no. The prototype in section 5 removes the unwinder from `throw` statements with 40 lines and no new type |
| `std::flat_map` / `flat_set` (C++23) | object fields (`InstanceObject::fields`), class method tables | measured, string keys: find 14 to 19 ns for 2 to 16 fields, against `unordered_map` 6 to 18 ns and a plain vector scanned in order 5 to 19 ns. Build and free one object's table (4 fields): `unordered_map` 146 ns, `flat_map` 171 ns, vector 64 ns | GCC 15, Clang 20 (libc++), MSVC 19.4x; not in Apple Clang yet | no: slower than what is there for lookups (binary search over strings). A vector of (name, value) pairs is as fast to search and 2.3 times cheaper to create for up to 8 fields; slots resolved per class are faster still. Neither needs C++23 |
| `std::move_only_function` (C++23) | `NativeFunc`, `methodResolver`, `importResolver` | no copy of the captured state when a `VM` is set up; smaller than `std::function` | GCC 12, MSVC 19.32; libc++: not yet in Clang 19 (so no macOS) | no (macOS). The resolvers are copied per temporary VM: pass them by reference instead |
| `std::mdspan` (C++23) | the `Vector` type is one-dimensional | nothing | GCC 15, Clang 17 | no |
| concepts, `constexpr` / `consteval` tables (C++20) | `OpCodeToString`, the dispatch table order, built-in method name tables (`methodNames`), error-code tables | the dispatch table and the `OpCode` enum must stay in the same order by hand today: a `consteval` check (or generating both from one list) turns a silent mismatch into a compile error. Method tables built at compile time remove static-initialisation work at start-up (which is 0.3 ms in total, so no speed) | C++20 language: GCC 10, Clang 10, MSVC 19.29 | **yes for safety**: one `X-macro` or `consteval` table for opcodes. Possible in C++17 too (`static_assert` on a `constexpr` array) |
| deducing `this` (C++23) | the recursive lambdas in `VM::run` and `tryExtractConstant` use `std::function` to call themselves | removes the `std::function` from compile-time recursion (not a hot path) | GCC 14, Clang 18, MSVC 19.32 | no need |
| modules (C++20) | every `.cpp` includes `objects.hpp` (1,800 lines plus the standard library) | compile time. A change to `objects.hpp` rebuilds everything: 4 to 12 minutes here with 3 jobs | CMake 3.28 + Ninja 1.11 + GCC 14 / Clang 16 / MSVC 19.34; no Apple Clang support with CMake. The transpiler includes these headers in generated code | no. A precompiled header gives most of the compile-time gain today |
| coroutines (C++20) | `OP_FOR_ITER` over objects with `__advance__`, a possible `yield` | a generator feature for the language would need them or a frame copy; today nothing in the VM suspends | GCC 10, Clang 14, MSVC 19.28. Each coroutine frame is a heap allocation | not until the language has generators. A bytecode VM implements generators by keeping the y-- frame, without C++ coroutines |
| `std::stacktrace` (C++23) | "Internal C++ Error" reports | a C++ backtrace when an internal error escapes | GCC 12 with `-lstdc++exp` (13: `-lstdc++_libbacktrace`), MSVC 19.34, no libc++ | no (macOS). Useful only in a debug build |
| `std::jthread` (C++20) | `onBigStack` in `yrun.cpp` uses pthreads to choose the stack size; `jthread` cannot set one | nothing | GCC 10, MSVC 19.28, libc++ 18 | no |
| ranges (C++20) | `std::find(v.begin(), v.end(), x)` in MRO scans and method-name lists | shorter code. `<ranges>` and `<algorithm>` with ranges are among the slowest headers to compile | GCC 10, Clang 15/16, MSVC 19.30 | no in headers; harmless in a `.cpp` |
| `std::atomic<std::shared_ptr>`, `make_shared_for_overwrite` (C++20) | the VM is single-threaded; `shared_ptr` counts are atomic only because pthreads is linked | nothing: the cost in the profiles (7 to 15%) is the atomic count itself. The cure is fewer copies or an intrusive non-atomic count (tried, D32) | GCC 12, MSVC 19.27 | no |

### Recommendation

**Stay on C++17 for now; make the move to C++20 a housekeeping step, not a performance project.**

- Nothing in C++20 or C++23 makes this VM faster by itself. The three things measured: transparent lookup (no
  gain), `flat_map` for fields (slower), `to_chars` (100 times faster, but it is C++17 and is now used). Tail-call
  dispatch is not a standard feature and showed no gain on a toy VM.
- The speed that is left (section 5) is in design: the built-in method bridge, field slots, the cost of `throw`,
  callbacks. All of it can be written in C++17.
- C++23 is too early for a project that ships a macOS build with Apple Clang and Windows binaries with MinGW:
  `flat_map`, `move_only_function`, `std::print`, `stacktrace` are missing or recent in at least one of them.
- C++20 is safe on every compiler the CI uses today (GCC 13+ on `ubuntu-latest`, Apple Clang 15+, MinGW GCC 14+).
  Raising `CMAKE_CXX_STANDARD` to 20 implies at least GCC 10, Clang 10, Apple Clang 13, MSVC 19.29; with `std::span`
  GCC 10 / Apple Clang 11; with float `to_chars` GCC 11 and a macOS 13.3 deployment target. One known source
  incompatibility to expect when switching: C++20 rewrites `==` (reversed candidates), which can make a
  hand-written `operator==` between `Value`-like types ambiguous, and `u8""` literals change type.
- If the standard is raised to C++20, adopt in this order: (1) `std::span<const Value>` for native-function
  arguments, with the change that lets a native see the VM stack directly (the only item with a speed effect,
  about 5 to 10% of native-call-heavy code by the profile of builtin_methods and n_queens); (2) one `consteval`
  opcode table that generates the enum names and checks the dispatch table (safety); (3) `std::bit_cast` and
  `<bit>` in place of `memcpy` punning and `__builtin_clz` (portability to MSVC); (4) `[[likely]]`/`[[unlikely]]`
  where `__builtin_expect` is used. Leave modules, coroutines, ranges in headers and `std::format` alone.
