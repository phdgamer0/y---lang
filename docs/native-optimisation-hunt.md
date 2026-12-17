# Native optimisation hunt (strict backend, 2026-12-17)

Research only: no compiler or runtime change was made. The goal is a complete list of what could bring the C++ emitted by the strict native backend
(`src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`) to the speed and memory of hand-written C++.
Tree: `feature-transpiler` at `fe183784`. Every number below was measured in this session unless it is marked "est.".

Contents: 1 fair measurement, 2 what the profiles say, 3 group A, 4 group B (the smarter compiler), 5 group C, 6 group D, 7 `--int-overflow`,
8 compiler flags, 9 corpus frequencies, 10 top 15, 11 projected ratios.

## 1. Fair measurement

### How it was measured

* Machine: i7-10750H (6 cores, 2 threads each, 32 KiB L1d per core, 12 MiB L3), governor `powersave` (intel_pstate), turbo on (`no_turbo` = 0), GCC 16.2.1.
* Pinning: `taskset -c 5` (core 5; its sibling is CPU 11). No core is isolated on this machine (`/sys/devices/system/cpu/isolated` is empty) and another check job
  was running, so core 5 was picked because the job's processes were on other cores when checked.
* Counters: `perf stat -r 5 -e task-clock,cycles:u,instructions:u`; the tables give task-clock (user + system, ms), user cycles and user instructions.
  Run-to-run spread was 0.1 to 0.6% in the calm part of the session (load average about 2).
* Flags: the set `ymm -t` uses (`src/yrun.cpp:855`), on both sides:
  `c++ -std=c++17 -O3 -w -fPIE -ffp-contract=off -DYLANG_NO_HEAVY_INCLUDES -I... prog.cpp -o prog -pthread -no-pie -rdynamic -Wl,-rpath,<lib> libylang_core.so -lm -ldl -lrt`.
  No `-march`, no LTO, no `-fno-plt`, shared runtime. `scripts/strict_bench.py` uses the same set without `-ffp-contract=off`; that flag changes nothing
  here because baseline x86-64 has no FMA.
* Both sides link `libylang_core.so`, so both pay its load time. An empty program takes 1.71 ms wall with the library and 1.32 ms without
  (the dynamic loader applies 4,556 relocations).
* Memory: the hand versions were checked for leaks. Only `linked_list.cpp` leaks (it never deletes its 3M nodes, y-- frees them). A scratch copy with
  a `~Stack()` that deletes the nodes is the "fair" hand version. `object_tree`, `particles`, `string_list`, `matrix_nested` and `prime_sieve` already free
  through `unique_ptr` / `vector`. No file in the repository was changed.
* Output: both sides print the same single line; y-- through `fwrite` on `stdout`, the hand code through `printf`. Section 3 (A10) measures the print path separately.

Two things disturbed the session and are marked where they matter: at 11:19 another job relinked `build/release/libylang_core.so` and `ymm` (the emitted
C++ of four programs was compared before and after: identical), and after that the load average rose to 5 to 6. Numbers marked "loaded" were taken then and
are given as a ratio to a reference binary measured in the same batch.

### Fair baseline, long set

| program | y-- ms / Mcycles / Minstr | hand (fair) ms / Mcycles / Minstr | fair ratio (time) | old ratio (strict_bench wall, repo hand file) | peak RSS y-- / hand |
|---|---|---|---|---|---|
| collatz | 659.9 / 2999 / 5609 | 407.6 / 1850 / 1921 | 1.62x | 1.63x | 8 / 8 MB |
| fib | 352.6 / 1609 / 5472 | 126.5 / 573 / 2320 | 2.79x | 2.68x | 8 / 8 MB |
| linked_list | 242.0 / 993 / 1520 | 171.8 / 709 / 1268 | **1.41x** | 1.71x | 149 / 102 MB |
| matrix_nested | 452.1 / 2050 / 5765 | 195.1 / 879 / 2012 | 2.32x | 2.22x | 14 / 14 MB |
| method_calls | 894.3 / 4069 / 16005 | 674.2 / 3067 / 11205 | 1.33x | 1.32x | 8 / 8 MB |
| object_tree | 901.3 / 4027 / 1876 | 600.1 / 2693 / 860 | 1.50x | 1.49x | 78 / 55 MB |
| particles | 218.9 / 998 / 3185 | 184.2 / 834 / 3155 | 1.19x | 1.18x | 8 / 8 MB |
| prime_sieve | 984.4 / 4478 / 9585 | 404.1 / 1834 / 3117 | 2.44x | 2.44x | 9 / 9 MB |
| state_machine | 586.6 / 2674 / 10505 | 333.9 / 1513 / 6005 | 1.76x | 1.76x | 8 / 8 MB |
| string_list | 243.1 / 910 / 2582 | 99.9 / 401 / 949 | 2.43x | 2.33x | 334 / 135 MB |

Only `linked_list` changes when the comparison is made fair (the hand version gains 27 ms of frees). The other ratios are what the bench script already showed.

Short set (10 ms programs, strict_bench wall time): every program without a row in the long set is within 0.89x to 1.08x of its hand version, except
`loop_sum` 1.23x, `nested_loops` 1.24x, `string_build` 1.31x and `float_kernel` 1.06x time with 2.25x instructions. The hand versions of the dict, union,
bigint, lambda and variadic programs use the same containers and runtime as the emitted code, so those rows show parity by construction.
`errors` has no hand version: 0.40 s native against 0.38 s in the VM (see B17).

## 2. What the profiles say

One line per program, from `perf record` / `perf annotate` and from hand-edited copies of the emitted C++ (each edit was run and its output compared).

* **collatz**: the loop is one dependency chain. `imul $3` + `jo` (3-cycle latency) where the hand code has `lea`; `steps += 1` + `jo`; GCC merges two
  steps in the hand loop and cannot with the checks. `n // 2` and `n % 2` are a 4-instruction sign fix-up each.
* **fib**: `ys::Frame` (load depth, load soft_depth, compare, store, and a frame pointer forced by `__builtin_frame_address`) and the inline overflow
  slow path each stop GCC from inlining the recursion into itself. Removing either one alone gives 208 to 216 ms; removing the frame and making the slow
  path one `noreturn` call gives 99 ms, faster than the hand version (128 ms).
* **linked_list**: memory. A node is vptr 8 + count 8 + value 8 + next 8 = 32 bytes, a 48-byte malloc chunk; the hand node is 16 bytes, a 32-byte chunk.
  31M cache misses against 18M. Time is malloc, free and the traversal's misses.
* **matrix_nested**: per inner iteration two bounds checks on rows, two on elements, `imul`+`jo`, a signed floor `% 1000`, `add`+`jo`, and one extra
  dependent load per row (`shared_ptr` to the row vector). 1.4M cache misses against 0.2M.
* **method_calls**: `self.n` is loaded and stored through the heap object every iteration (the slow path is a call that could read it), plus the
  floor-mod sign fix-up and `jo`. 5.1 cycles per iteration against 3.8.
* **object_tree**: 69% in `insert`. Per level: a counted copy of the child handle (a write into the child's cache line), a `Frame`, no tail call.
  A node is 40 bytes (48-byte chunk) against 24 (32-byte chunk): 51M cache misses against 35M.
* **particles**: the instruction counts are equal (3185M and 3155M). The whole 1.19x is L1 misses: 118M against 0.8M. 500 objects of 16 + 32 bytes in
  64-byte chunks are 32 KiB, exactly the L1d size; the hand objects (48-byte chunks) are 24 KiB.
* **prime_sieve**: `[true] * (n + 1)` runs `vector::insert` of one element 900,001 times per round (27% of the run). The count loop
  (`if sieve[k]: { c += 1 }`) mispredicts 27M branches; the hand loop is branch-free and vectorised, which the `jo` forbids.
* **state_machine**: GCC already collapses the switch loop into straight code; what is left is three `jo` and the floor-mod fix-up.
* **string_list**: an element is a `shared_ptr<std::string>`: 16 bytes in the vector plus a 64-byte chunk (control block 16 + string 32), against 32 bytes
  inline in the hand vector. 23M cache misses against 7.5M, 334 MB against 135 MB. `"w" + string(i % 1000)` goes through the boxed `ys::mod`, an
  out-of-line `fmt_i` and two temporary strings.

## 3. Group A: safe, no semantic change, no new analysis

Format: what it does; measured or estimated gain; risk and how the behaviour stays VM-identical; size (S/M/L); dependencies.

**A1. Size-class slab allocator for objects.** `ys::Obj` gets `operator new` / `operator delete` backed by per-size free lists carved from 64 KiB blocks
(no malloc header, no size-class rounding). Measured with a per-class pool pasted into the emitted class: linked_list 236.3 to 133.8 ms (-43%, 0.78x of the
fair hand version), object_tree 958.8 to 772.4 ms (-19%), particles 225.7 to 191.5 ms (-15%, 1.02x of hand). Instructions: linked_list 1520M to 488M.
Memory (measured peak RSS): linked_list 149 to 102 MB (the hand version: 102 MB), object_tree 78 to 67 MB (hand: 55 MB). Risk: none for output; freed memory stays in the pool (never returned to the OS),
and ASan cannot see inside the blocks, so the pool needs a compile-time switch back to `new` for the sanitizer runs. Size S to M. No dependency.

**A2. `noreturn` overflow path when the top operation is `+`, `-`, `*` or unary minus and the sink is a typed `int`.** An overflow of the last operation
always gives a BigInt, which a typed int (also an inferred `:=` one) always refuses with TypeError. So the slow path never returns: emit one call to a
cold `[[noreturn]] ys::ovf_add(a, b, sink, name, line, col)` that rebuilds the BigInt and raises through `raise_big` (same text). An inner operation that
overflows (`a * b % 1000`) keeps its own flag and the generic recompute, because that value can come back into 64 bits. Measured: fib with today's frame
363.1 to 245.2 ms (-32%); with a stand-in `noreturn` call on every fast-path site: method_calls 908.8 to 805.5 (-11%), state_machine 597.9 to 515.7 (-14%),
matrix_nested 465.2 to 394.5 (-15%, upper bound: its inner multiply is not `noreturn`), loop_sum 153M to 133M cycles (-13%), prime_sieve after A4 730.7 to
717.2 (-2%). collatz got slower in this experiment (673 to 837 ms) through a different loop layout; the real change must be checked there. Risk: the message
must be built by the same code as today (it is, when the cold function calls `ys::add` and `to_int`). Size S. No dependency.

**A3. Outline the remaining slow paths.** Every `__builtin_expect(_ovf, 0) ? (generic expression) : fast` keeps the generic expression inline (calls to
`ys::add`, `ys::mul`, `slow_bin`, `IT` destructors). Moving it into a cold `noinline` lambda (`[=]`) measured: fib -31%, matrix_nested -5%,
state_machine -6%, the rest within +-4% (collatz +3.6%, linked_list +7%, both layout effects). Do it together with A2, where A2 does not apply. Size S.

**A4. `[x] * n` and `str * n` without a per-element insert.** `list_mul` of a one-element list becomes `std::vector<T>(n, x)`; longer lists reserve once
and copy by doubling. Measured: prime_sieve 1004.0 to 730.7 ms (-27%). The checks of `check_rep` stay as they are. Size S.

**A5. Floor `%` and `//` by a positive power-of-two literal.** `n % 2**k` is `n & (2**k - 1)` and `n // 2**k` is `n >> k` for every sign, with no
overflow case (floor semantics are exactly these). For any positive literal divisor the zero / -1 test disappears and the fix-up is `r += (r >> 63) & c`.
Measured on collatz: instructions -20%, time unchanged alone (687 to 695 ms); it is needed for A6 and C2 to show. Size S.

**A6. Multiply by a small literal with one range compare.** `3 * n + 1` is safe exactly when `n` is in `[-K, K]` with `K = (2**63 - 2) / 3`; emit
`if ((uint64)(n + K) > 2K) slow; else n = 3 * n + 1` (`lea`, 1 cycle) instead of `imul` + `jo`. Measured: collatz 687.7 to 578.5 ms (-16%). General
form: `c * x + d` with literals. Size S.

**A7. Take `__builtin_frame_address` out of `ys::Frame`.** The stack-address test moves into the out-of-line slow function, so framed functions no
longer need a frame pointer. Measured: fib 363.1 to 342.8 ms (-5%); with A2 245.2 to 240.4; object_tree with A1 -2%. The slow function reads its own
frame address, a few bytes below the caller's, which only makes the test earlier by one frame of margin, never later. Size S.

**A8. Lazy counting for functions that are not on a call-graph cycle.** A function whose call tree below it is acyclic with height `h` only needs
`if (depth + h > max_depth) { counted = true; ++depth; }` at entry and `if (counted) --depth` at exit. When the test fails nothing below it can reach
the limit, so the unchanged `leaf_check` / `Frame` of the callees stay exact; when it passes, counting is exactly today's. No store to `depth` on the
normal path. Calls through function values, virtual methods and imports keep `Frame`. Not measured (no benchmark has a hot non-leaf, non-recursive
function; `Stack.push` is called 3M times); est. 0 to 2% on the benchmarks, more on call-heavy programs. Corpus: 973 `Frame` sites in 684 files (30%). Size M.

**A9. Self tail call as a loop with depth accounting.** A self call in tail position with no live local that has a destructor becomes a jump; the depth
is still counted per turn and given back at exit by one guard, so RecursionError comes at the same depth. Measured inside the object_tree experiment
(needs B5 first to make `l.insert(k)` a tail call): 623.8 to 593.9 ms (-5%). Applies directly to scalar functions (gcd-style). Size S to M.

**A10. Build a `println` line in one buffer.** Today each item is a `std::string` from `fmt_i` and an out-of-line `ys::out` (`fwrite`), 2n calls for n
items. Formatting ints with `std::to_chars` and strings with `memcpy` into a stack buffer, then one `fwrite_unlocked`, measured on 2M lines of three items:
143.9 to 38.5 ms (-73%; `printf` in hand C++ takes 193.9 ms). Floats keep the VM's formatter (exact text). The uncaught-error path already flushes
`stdout` before writing to `stderr`. This is the most widespread item: 108,677 `ys::out` calls in the corpus, in every program. Size S.

**A11. Inline the fast paths of the float helpers.** `divf` (a zero test and a division) is an out-of-line call into the shared library, as are `divi`,
`fmodf_` and `fmt_i(I)`. `1.0 / (i + 1)` is emitted as `mixd(DIV, add(mk(i), mk(1)), ...)` through the boxed int; it can use the native-int fast path.
Measured with B7 on float_kernel: 158M to 147M cycles (-7%). Corpus: 21 sites in 20 files. Size S.

**A12. String building without temporaries.** `s += "ab"` becomes `s.append("ab", 2)`; `w + "!"` reserves once and appends; `"w" + string(i % 1000)`
formats the native int into one buffer. Measured on string_list together with B7: 239.8 to 220.9 ms (-8%) with cells kept, 96.5 to 79.0 (-18%) on the
flat representation; string_build first loop -6% of cycles. Corpus: 167 sites in 92 files. Size S.

**A13. One-character compares without a string.** `s[i] === "a"` is a bounds check and a byte compare; today it builds a `std::string` in the library
(`str_at`) and another for the literal. Measured: string_build 18M to 7M cycles (hand: 7M). Indexing is by byte in the VM and in the runtime, so
nothing changes. Corpus: 34 `str_at` sites in 16 files. Size S.

**A14. Intrusive one-pointer cells.** `list[str]` and `list[list[T]]` elements become a pointer to `{count, value}` (8 bytes in the vector instead of 16,
one 40 to 48-byte block instead of a 64-byte chunk), allocated from A1's pool. Measured with A12 (loaded, ratio to baseline in the same batch):
string_list 0.75x of today, memory 334 to 230 MB. Replacing `std::shared_ptr` by the non-atomic `ys::sp` alone gives nothing (D1). Risk: the cell type
appears across the runtime (`dr`, `mkc`, `strvec`, `read_back`, `dfmt`, `deep`); behaviour is unchanged. Size M. Superseded by B6 where B6 applies.

**A15. `range_check` only when needed.** With literal bounds the test is done by the emitter and nothing is emitted (222 of the corpus's 282 range loops);
otherwise the test is inlined as one compare. Removes an out-of-line call from middle loops (250,000 calls in matrix_nested). Est. up to 1%. Size S.

**A16. Print arguments by reference.** `auto _t25 = ys::dr(ys::at(v_words, ...))` copies a string to print it; bind `const auto &`. Est. small. Size S.

**A17. No vptr for classes that need no dynamic dispatch.** A class with no subclass that is never held as `op<Obj>` (not an error class, not in a
union of classes) can be `final` with a non-virtual destructor and statically called `ys_str` / `ys_clone` / `ys_ideq`; `op<T>` deletes through `T`.
The header is then the 64-bit count alone. The earlier note dropped this as "8 bytes of a 48-byte node"; the new evidence is the cost of 8 bytes in the
hand versions: particles +7% (187.8 to 201.3 ms), object_tree +19% (644.9 to 765.0), linked_list 0% with malloc (24 bytes still fit a 32-byte chunk)
but 32 to 24 bytes with A1's exact sizes. Est. after A1: object_tree -5 to -10%, linked_list -5%, particles 0 to -2%. Size M. Best after A1.

**A18. Mark the raising helpers cold.** `raise*`, `slow_bin`, `raise_big`, `raise_index*` get `__attribute__((cold))` in the header, so every caller is
laid out for the normal path without relying on each `__builtin_expect`. Est. 0 to 2%. Size S.

## 4. Group B: needs analysis (the smarter compiler)

Each item names the proof it needs, the benchmark lines it hits, how often it would fire on the corpus (section 9), the gain and the size.

**B1. Value-range analysis (planned), with these refinements.**
Intervals per variable with branch refinement; a range loop variable is `[a, b)`; `x % c` with a positive literal is `[0, c-1]`; `length()` is `>= 0`.
Consumers: drop overflow checks, turn floor `%` / `//` into plain ones for non-negative operands, prove an index inside `[0, len)`.
* Accumulators need trip counts, not intervals: `count += e` widens to infinity in a plain interval analysis. Rule: a variable changed only by `+= e`
  with `e` in `[lo, hi]` inside range loops (each at most 2**53 turns, nested loops multiply) is bounded by `init + trips * hi`.
* Constant propagation of never-reassigned locals (`let n: int = 900000`; the W0044 lint already knows them) feeds everything else.
* List-length facts: `sieve = [true] * (n + 1)` has length `n + 1`; the fact dies at any resize (append, pop, delete, slice store, a call that takes the
  list by `@`), which needs the "does not resize" summary of B3.
* `i * i <= n` implies `|i| <= 3037000499`, enough for `j += i`.
* Hits: state_machine lines 16 to 18, method_calls line 13, loop_sum line 5, nested_loops line 6, prime_sieve lines 8 to 20, matrix_nested line 7 (the add),
  list_build_sum line 4, object_tree line 42 (the generator stays below 1.5e7, so the multiply fits).
* Measured upper bound (every fast-path check removed): state_machine 597.9 to 339.3 ms (hand 338.3), method_calls 908.8 to 684.9 (hand 690.4; needs B2
  as well), loop_sum and nested_loops equal to hand, prime_sieve with A4 414.4 (hand 415.4), matrix_nested 465.2 to 356.7.
* Corpus: 1,418 fast-path overflow sites in 535 files and 1,559 boxed `ys::add/sub/mul(ys::mk(...))` sites in 578 files; 413 bounds-checked accesses in
  about 220 files. Size L.

**B2. Escape analysis: objects that never leave a function.** Proof: the handle is never stored into a field, element or global, never returned, never
passed to a function that is not inlined by the analysis, and the class has no `__destruct__`. Then the object lives on the stack (or its fields become
locals), with no count and no allocation. Hits: `c` in method_calls (`self.n` stays in a register: 805 to 685 ms on top of A2), `s` in linked_list.
Corpus: 670 allocation sites in 270 files; teaching examples mostly create an object, call methods and print, so est. half qualify. Size L.

**B3. Function summaries.** Computed bottom-up over the call graph, to a fixed point for cycles: return interval; parameter intervals joined over all
call sites (functions are not visible outside the program); "never raises"; "does not resize or store into parameter list k"; "pure"; "releases nothing"
(B5); "runs no user callback". Consumers: B1 (ranges across calls: `add(k)` gets `k` in `[0, 6]`), B5, B8 (a call in a loop keeps a length fact), B10,
B14, B19. `collatz_len` gets `n0` in `[1, 3000000)` but that does not bound `3 * n + 1`; the check stays (A6 makes it cheap). Size M to L.

**B4. Recursion depth bounded by a strictly decreasing int parameter (planned).** Proof: every self call passes `n - k` with literal `k >= 1` on a path
where `n >= k'` holds, and the function calls nothing else that counts frames. Then the depth below an entry is at most `n`. The entry tests
`depth + n >= soft_depth` once: pass runs today's counted clone (exact error), fail runs a clone with no frame. Measured: fib 363.1 to 215.3 ms with the
slow path inline, 99.3 ms with A2 (hand 127.6). The same proof works for an index that walks to `length(xs)`. Tree recursion (`sum`, `height`) has no
such bound and keeps the frame. Corpus: recursion is in most function chapters, usually `fact(n - 1)` / `fib(n - 1)` shapes. Size M.

**B5. Borrowed handles through a "releases nothing" summary.** `let l: Tree | None = self.left` copies a counted handle because `insert` stores into
objects (the existing handle-pure rule refuses it). Proof: between the bind and the last use no statement can drop the last count of the object: a store
that overwrites a field known to be None releases nothing, and the callee's summary says the same (fixed point). Measured: object_tree with A1
747.4 to 623.8 ms (-17%), then 593.9 with A9 (hand 604.5); without A1 892.8 to 760.4. Corpus: 1,493 counted handle places in 270 files against 3
borrowed ones today. Size M. Depends on B3.

**B6. Flat elements when sharing cannot be observed.** `[t]` shares `t` by the owner's rule, so cells are needed only when a second holder exists and
one of them changes the value in place. Whole-program, per element type:
* `list[str]` can be `std::vector<std::string>` when no statement changes a string element in place (`l[i][j] = c`, an in-place method on `l[i]`,
  `@l[i]` given to something that writes).
* `list[list[T]]` can be `std::vector<std::vector<T>>` when no row can get a second holder: no append / insert / store of a named row, no copy, slice,
  `sorted`, `+` or `extend` of such a list followed by a row write.
Measured: string_list 239.8 to 107.4 ms (1.06x of hand), 79.0 with A12 and B7 (0.78x), memory 334 to 183 MB. matrix_nested: with every check removed the
cells cost 25% (254.6 against 201.1 ms). Corpus: 331 `list[str]` cell types in 132 files, 154 list-of-list types in 55 files. Risk: the library
boundary (`strvec`, `read_back`, `vof`) needs flat overloads; a program that fails the test keeps cells. Size M.

**B7. Pre-allocation.** `append` in a range loop with a computable count, a comprehension over a range or a list without a filter: emit
`reserve(size + count)` (count capped, so a huge bound cannot turn into an early MemoryError). A filtered comprehension reserves nothing.
Measured: string_list (flat) 107.4 to 96.5 ms (-10%), list_build_sum 14M to 11M cycles (-21%), float_kernel -7% with A11. The same for a string grown
by `+=` in a counted loop. Corpus: 327 `push_back` sites in 231 files. Size S (literal bounds) to M.

**B8. Check hoisting by loop versioning.** Before a loop, test once that no check in the body can fire for the whole induction range (index against a
loop-invariant length); if the test passes run an unchecked copy of the loop, otherwise the original loop, which raises the same error at the same
iteration after the same side effects. Proof: the body does not resize the list (B3 for calls), the index is affine in the loop variable.
Hits: float_kernel `dot` / `axpy` (`length(b) >= length(a)`: 183M to 158M cycles, instructions 434M to 204M, below the hand version's 167M cycles),
string_list line 9, list_build_sum line 8, prime_sieve lines 12 and 19, matrix_nested lines 7 and 8 (row length tested once per `k` loop; the column
access `b[k][j]` needs one O(n) pre-pass over the rows of `b` before the `i` loop, against O(n**3) work). Bounds checks alone are worth little where an
overflow check stays in the loop (prime_sieve 743 against 731 ms, D6): B8 pays together with B1. Cost: the loop body twice in the binary; limit to
innermost loops. Size M.

**B9. Element-range facts for lists.** The interval of all values ever stored into a list that has one holder. Hits: list_build_sum (`s += x` cannot
overflow: elements below 2e6, at most 1e6 of them), matrix_nested (elements are `% 10`, so `a[i][k] * b[k][j]` cannot overflow and the `%` is plain:
with B6 and B8 this is the hand kernel, 201.1 against 195.1 ms). Needs B3 (the lists reach `mul` through a call) and B6's holder knowledge. Size L.

**B10. Compile-time evaluation.**
* Whole calls: a pure call with constant arguments (`fib(40)`, `collatz_len(27)`) can be run by the VM inside the compiler and replaced by its value.
  All ten long benchmarks are closed programs (no input, time or random), so in principle each folds to one `println`; in practice folding must have a
  step budget (say 10**6 VM steps, about 10 to 50 ms of compile time per fold), and every hot loop of the long set runs 10**8 to 10**10 steps and of the
  short set 10**7 to 10**8. Share folded under such a budget: none of the benchmark time. On the corpus it is the opposite: programs are short and mostly
  call functions with literals, so most of their run time could fold; but they already run in about a millisecond, which start-up dominates.
* Limits: the output must be identical, so a call that raises is not folded (or folds to "raise this error here"); no side effect (print, input,
  Random, Time, Os, files); recursion deeper than 100 is not folded, because `YMM_MAX_DEPTH` can set the limit as low as 100 at run time; float results
  are computed by the same VM code on the compile host, which is only identical for the same libm (no folding of float library calls when cross-compiling).
* Expressions: `n + 1` with a known `n` (prime_sieve lines 6 and 19), enum values, literal arithmetic. These feed B1; GCC folds the arithmetic itself.
* Loops with known trip counts: leave to GCC, which already unrolls and evaluates them once the checks are gone (state_machine's switch loop is
  straight code today). Size M (expression level) to L (calls through the VM).

**B11. Loop hints.** `__restrict` / `ivdep` are only true when the call sites pass different lists (`axpy(@a, a)` is legal), so they need B3; GCC already
versions `axpy` with a run-time overlap test. `#pragma GCC unroll` and `[[likely]]` add nothing over `-O3` and the existing `__builtin_expect`
(the prime_sieve count loop vectorises by itself once B1 removes the `jo`: 730.7 to 474.8 ms). Float reductions (`s += a[i] * b[i]`) cannot be vectorised:
reassociation changes the printed digits, so `-ffast-math` and friends stay off. Size S, gain only through B3.

**B12. Inlining policy.** The runtime helpers (`at`, `dr`, `addo`, `op` copies) are already inlined at `-O3` (checked in the disassembly of fib,
method_calls and collatz), methods too (`m_add_0`). `always_inline` and an anonymous namespace change nothing (D3). What blocks inlining is the size of
the slow paths and the frame (A2, A3, A7, B4). Cloning per call-site constant is done by GCC's IPA-CP for the emitted `static` functions; the emitter
needs call-site constants only as analysis facts (B3).

**B13. Last-use moves (planned as "move temporaries into append").** With liveness: `n.next = self.head; self.head = n` with `n` dead afterwards moves
both handles (no count change instead of two increments and a decrement); `caps.append(w + "!")` already moves. Est. 2 to 4% of linked_list after A1.
Size M (liveness per function).

**B14. Scalar list parameters by `const &` when unwritten (planned).** Refinement: also move the argument when the caller's variable is dead after the
call. Corpus: 96 by-value scalar-list parameters in 41 files; each call copies the list, so a recursive function over a list is quadratic today. Size S to M.

**B15. ASCII flag for O(1) string length (planned): nothing to gain today.** `length(s)` is already emitted as `s.size()` and the VM counts bytes too
(`length("héllo")` prints 6 in the VM; `s[1]` is a byte). The item only matters if length ever becomes a code-point count.

**B16. Skip the teardown at exit when nothing can observe it.** Type-level proof: no class has `__destruct__`, no FileStream or other RAII value is
alive, output is flushed. Then the program can leave without freeing the heap. Est. from the profiles: linked_list 5 to 10% after A1 (destructor plus
free), object_tree about 10% (`~C_Tree` is 11% after A1). The unproven form was dropped before and stays dropped (D14). Size S to M.

**B17. Cheaper errors.** A `throw` caught one frame up costs about 2 microseconds (69% of `errors` is in libgcc's unwinder, 8% in building the
`LangError`); the native program is no faster than the VM here (0.40 against 0.38 s for 200,000 throws). A function that throws and is only called from
`try` bodies of the same program can get a second entry that returns a status instead of unwinding. Est. errors 0.40 to under 0.05 s. Corpus: 503
try/catch in 335 files, 1,208 throw sites in 711 files, all cold in practice. Size L. Low priority unless error-driven control flow matters.

**B18. Narrow element storage.** A list whose elements are proven inside int32 (B9) can be a `vector<int32_t>`: half the memory. Est. matrix_nested
10 to 20% (cache), unmeasured. Size L. Lowest priority.

**B19. `noexcept` and no unwind code where nothing can raise.** With the "never raises" summary, leaf functions with proven checks lose their landing
pads and `PendGuard`. Est. up to 1% time, 5 to 10% text. Size S after B3.

## 5. Group C: needs an owner ruling

**C1. `--int-overflow=bigint|raise|wrap` (approved; default `bigint`).** Guarantee changed when set: a plain `int` no longer promotes to bigint. Effect in section 7.

**C2. Accept "cannot overflow within years of run time" as a proof.** Guarantee: overflow of a typed int raises TypeError. A counter that starts
small and only grows by a constant of at most 16 per executed statement needs 2**59 additions to overflow, more than 4 years at 4 additions per
nanosecond (with a step of 1: 73 years). It covers `steps += 1`, `i += 1`, `count += 2` in `while` loops, where B1 has no trip count.
Measured: collatz `steps` unchecked with A5 688 to 575 ms; with A6 as well 547 ms (1.32x of hand). Without the ruling those checks stay.

**C3. An 8-byte header for polymorphic classes (32-bit count + 32-bit class index).** Guarantee: reverses the D120 ruling that `Obj::rc` is 64-bit.
Classes without dynamic dispatch do not need it (A17 keeps the 64-bit count). Est. as A17, for the classes A17 cannot cover.

**C4. Recursion limit by stack address instead of a call count.** Guarantee: RecursionError at exactly the VM's depth (20,000 nested calls).
Measured: fib without a frame 363 to 215 ms (99 with A2). B4 gets this for decreasing parameters without a ruling; tree recursion would need this one.

**C5. Unchecked indexing in `--release`.** Guarantee: IndexError. Measured: matrix_nested 465.2 to 384.0 ms (-17%), float_kernel -14% of cycles,
prime_sieve 0. Not recommended: B8 gets the same soundly.

**C6. A faster dict.** Guarantee: output identical to the VM, and a dict prints and iterates in the VM's hash order, which ties the native dict to
libstdc++'s node-based `unordered_map` with the VM's hash. In union_dict and variadic_calls 35 to 45% of the time is `_Hash_bytes`, bucket lookup and
node allocation. An open-addressing or insertion-ordered table would need the VM to change its order too. Not measured.

**C7. `-march` above baseline x86-64 by default, or a static runtime by default.** Guarantee: the binary runs on any x86-64 / links against the
installed shared library. Measured: `-march=native` at most 4% (matrix_nested, particles), `x86-64-v3` 0; static linking would save about 0.4 ms
of start-up. Not worth a default change.

## 6. Group D: investigated, not worth it

* **D1. Non-atomic `ys::sp` for cells.** 244.0 against 239.8 ms: libstdc++ already skips the atomics through `__libc_single_threaded` (the comment in `run_main` holds).
* **D2. Count-down frame (`--left < 0`).** fib 350.7 against 363.1 ms (-3%); A7 gives -5% with less change.
* **D3. Anonymous namespace / internal linkage for the emitted classes.** object_tree 1876M instructions both ways; method_calls and particles within noise.
* **D4. Flags.** See section 8: `-O2` is far worse, the others are within 4%, LTO has nothing to work on (hot helpers are already inline in the header).
* **D5. The dead boxed evaluation in front of a fast compare** (`ys::IT _t1 = ys::mod(...)` in `if n % 2 === 0`, also in nested_loops line 6): GCC
  removes it (75M instructions with and without). Worth deleting for compile time and readability only.
* **D6. Bounds checks alone on prime_sieve.** 743.3 against 730.7 ms: the time is in the overflow checks.
* **D7. Double initialisation in constructors.** The compiler merges the stores (as noted before).
* **D8. tuple_step's 0.198 s.** Same in the hand version: the values decay into subnormal floats. Flushing them to zero would change the output.
* **D9. Binary size.** 21 to 26 KB of text per program; `-ffunction-sections -Wl,--gc-sections` with hidden visibility saves 15%, `strip` 25% of the
  file. Dropping `-rdynamic` saves nothing. All of it is small beside the 8.4 MB shared runtime.
* **D10. `#pragma GCC unroll`, `ivdep`, `[[likely]]`, `always_inline`.** Nothing over `-O3` (B11, B12).
* **D11. Reserving the `**kwargs` dict.** It changes the bucket count, so the print order: not allowed.
* **D12. Slow-path outlining alone.** Mixed (fib -31%, linked_list +7%); only as part of A2 / A3.
* **D13. Skipping the exit teardown without a proof.** Dropped before for good reason; B16 is the safe form.
* **D14. PGO as a default.** object_tree -8 to -10%, prime_sieve -5% (under load), the rest within 2%, for two builds and a training run. At most an opt-in switch.

## 7. `--int-overflow=raise|wrap`: what it buys

Emulated on the emitted C++: every fast-path site either calls a `noreturn` function on overflow (`raise`) or drops the test (`wrap`). Boxed sites that
have no fast path today (for example the sum of ten `sum()` calls in linked_list, `i % 1000` in string_list) were left alone, so real numbers can be
slightly better. Same batch, calm session, ms.

| program | bigint (today) | raise | wrap | hand (fair) | wrap / hand |
|---|---|---|---|---|---|
| collatz | 673.1 | 836.5 (layout artefact, see A2) | 472.6 | 413.5 | 1.14x |
| fib | 359.2 | 228.8 | 209.2 | 128.6 | 1.63x |
| linked_list | 234.9 | 240.0 | 240.4 | 177.3 | 1.36x |
| matrix_nested | 465.2 | 394.5 | 356.7 | 194.6 | 1.83x |
| method_calls | 908.8 | 805.5 | 684.9 | 690.4 | 0.99x |
| object_tree | 958.9 | 957.5 | 932.3 | 644.3 | 1.45x |
| particles | 227.1 | 230.4 | 225.3 | 188.3 | 1.20x |
| prime_sieve | 1000.3 | 898.1 | 716.9 | 413.1 | 1.74x |
| state_machine | 597.9 | 515.7 | 339.3 | 338.3 | 1.00x |
| string_list | 243.6 | 238.7 | 240.4 | 103.3 | 2.33x |

`wrap` alone closes method_calls and state_machine and most of collatz. It does nothing for the memory-bound programs, and the frame (fib), the fill
(prime_sieve), the rows and bounds (matrix_nested) remain. `raise` is what A2 gives in the default mode for top-level operations, so the flag adds
little over A2. With A + B the default mode reaches the `wrap` numbers without the flag on every program but collatz, whose `3 * n + 1` check is real and stays.

## 8. Compiler-level items

Long set, task-clock ms, ratio to today's flag set in the same batch (the last four rows were measured under load; read them as ratios).

| program | -O2 | -march=native | -march=x86-64-v3 | -fno-plt | non-PIC (`-fno-pie`) | PGO |
|---|---|---|---|---|---|---|
| collatz | 1.01 | 1.00 | 1.00 | 1.00 | 1.01 | 0.98 |
| fib | **1.79** | 0.98 | 1.00 | 0.98 | 0.98 | 1.02 |
| linked_list | 1.05 | 1.00 | 1.04 | 1.01 | 1.01 | 1.00 |
| matrix_nested | 1.02 | 0.96 | 0.99 | 0.98 | 0.98 | 1.01 |
| method_calls | **1.48** | 1.00 | 1.00 | 1.00 | 1.00 | 1.01 |
| particles | 1.00 | 0.96 | 0.99 | 0.99 | 0.98 | 0.98 |
| object_tree (loaded) | 1.02 | 1.04 | 1.03 | 1.08 | 1.01 | 0.92 |
| prime_sieve (loaded) | 1.09 | 0.95 | 1.10 | 0.97 | 0.98 | 0.95 |
| state_machine (loaded) | 1.01 | 0.98 | 0.98 | 0.99 | 1.01 | 1.02 |

* Keep `-O3` (the recursion inlining of fib and the method inlining of method_calls need it). `-fno-math-errno -fno-trapping-math`: no change on the six programs it was tried on (the first six rows).
* `-fno-semantic-interposition` and visibility do not apply to an executable; `-fno-plt` and non-PIC code are noise.
* LTO: the hot helpers are inline in the header and the rest is the VM's library code behind a shared-object boundary; nothing to gain without a static
  runtime, and no benchmark spends time in the library except `fmt_i` (string_list, 7%), which A12 removes.
* Start-up: 1.71 ms against 1.32 ms for an empty C++ program. A static archive of the runtime would save about 0.4 ms per run and cost megabytes per
  binary. Per-binary size is 34 to 42 KB on disk.
* Compile time: 0.9 to 1.0 s per program at `-O3`, of which 0.57 s is parsing `strict_rt.hpp`; a precompiled header would halve it (not a speed item).

## 9. How often each pattern occurs in the strict corpus

`strict_examples/**`: 2,497 files, 2,259 emit through the strict native backend. Counts of patterns in the emitted C++ (sites / files).

| pattern | sites | files | consumed by |
|---|---|---|---|
| `ys::out` calls | 108,677 | 2,144 (94%) | A10 |
| fast-path overflow sites | 1,418 | 535 (23%) | A2, A3, B1 |
| boxed `ys::add/sub/mul(ys::mk(...))` sites | 1,559 | 578 (25%) | B1 |
| floor `%` / `//` | 191 / 107 | 71 / 55 | A5, B1 |
| ... by a positive literal | 33 | 26 | A5 |
| bounds-checked read / write | 349 / 64 | 204 / 45 | B1, B8 |
| `ys::Frame` / `leaf_check` | 973 / 2,597 | 684 / 2,144 | A7, A8, B4 |
| range loops / with literal bounds | 282 / 222 | 191 / 167 | A15, B1, B7 |
| object allocations / counted handle places / borrowed locals | 670 / 1,493 / 3 | 270 | A1, A17, B2, B5, B13 |
| cells created (`mkc`) / `list[str]` types / list-of-list types | 526 / 331 / 154 | 154 / 132 / 55 | A14, B6 |
| `push_back` | 327 | 231 | B7 |
| string concatenation with a literal | 167 | 92 | A12 |
| `str_at` | 34 | 16 | A13 |
| try/catch / throw sites | 503 / 1,208 | 335 / 711 | B17 |
| dict types | 279 | 117 | C6 |
| boxed library calls | 4,436 | 379 (16%) | none here (library work, later) |
| scalar list parameters by value | 96 | 41 | B14 |
| out-of-line float helpers | 21 | 20 | A11 |

The corpus is teaching programs: printing is everywhere, arithmetic and objects in a quarter and a tenth of the files, hot loops are rare. A10 and A2 are
the items that touch the most programs; the allocation and representation items (A1, B6) matter for programs shaped like the benchmarks.

## 10. Top 15 by gain for the effort

| # | item | size | measured gain |
|---|---|---|---|
| 1 | A1 slab allocator for objects | S-M | linked_list -43%, object_tree -19%, particles -15% |
| 2 | A2 `noreturn` overflow path (with A3) | S | fib -32%, matrix_nested -15%, state_machine -14%, method_calls -11% |
| 3 | A4 `[x] * n` fill | S | prime_sieve -27% |
| 4 | A10 one buffer per `println` | S | print path -73%; every program |
| 5 | A6 multiply by a literal with a range compare | S | collatz -16% |
| 6 | B4 depth bound by a decreasing parameter (planned), with A2 | M | fib 2.79x to 0.78x of hand |
| 7 | B1 value-range analysis with trip counts and length facts (planned) | L | state_machine, method_calls, prime_sieve, loop_sum, nested_loops to 1.0x |
| 8 | B6 flat elements when sharing is unobservable | M | string_list -55% (and -45% memory), matrix_nested -25% once checks are gone |
| 9 | A12 + A13 string building and one-character compares | S | string_build 2.6x to 1.0x of hand (cycles), string_list -8 to -18% |
| 10 | B5 borrowed handles ("releases nothing"), with A9 | M | object_tree -20% on top of A1 |
| 11 | B8 loop versioning for bounds | M | float_kernel -14%, needed for matrix_nested |
| 12 | B7 reserve from trip counts | S | build loops -10 to -21% |
| 13 | A14 intrusive cells (where B6 does not apply) | M | string_list -25% with A12, memory -31% |
| 14 | A7 frame slow path out of line | S | recursive functions -2 to -5% |
| 15 | B2 escape analysis for local objects | L | method_calls 1.17x to 1.0x after A2 and B1 |

Next in line: A17 (header without a vptr), B13 (last-use moves), B16 (teardown), A8 (lazy counting).

## 11. Projected ratios, long set

Ratio to the fair hand version. "A" uses A1 to A14; "A + B" adds B1, B4 to B8. Every figure is a measured hand-edited build of the emitted C++, not
an estimate, except where noted; the edits stand in for what the items would emit.

| program | today | after A | after A + B | what the A + B build contains | what is left |
|---|---|---|---|---|---|
| collatz | 1.62x | 1.40x | 1.32x | A5, A6, `steps` unchecked (needs C2, or a trip-count proof that a `while` loop does not give; without it 1.40x) | the `3 * n + 1` check |
| fib | 2.79x | 1.90x | 0.78x | B4 clone + A2 | nothing |
| linked_list | 1.41x | 0.78x | 0.78x | A1 | est. another 5 to 10% from A17, B13, B16 |
| matrix_nested | 2.32x | 2.26x | 1.43x | B6 + B8 + add proven by B1; multiply check and floor `%` kept | 1.03x with B9 (element ranges) |
| method_calls | 1.33x | 1.17x | 1.00x | all checks proven (B1) and the object in registers (B2) | nothing |
| object_tree | 1.50x | 1.24x | 0.98x | A1 + B5 + A9 | frames of `sum` / `height` |
| particles | 1.19x | 1.02x | 1.02x | A1 | nothing |
| prime_sieve | 2.44x | 1.74x | 1.00x | A4 + B1 (+ B8 for the indices) | nothing |
| state_machine | 1.76x | 1.52x | 1.00x | B1 | nothing |
| string_list | 2.43x | 1.81x | 0.78x | B6 + B7 + A12 | nothing |

After A the set is between 0.78x and 2.26x (geometric mean 1.42x, today 1.80x); after A + B between 0.78x and 1.43x (geometric mean 0.99x).
The programs that end below 1.0x do so because the pool beats malloc (linked_list), GCC inlines the unchecked recursion deeper than the plain C++
(fib), or the emitted string building avoids temporaries the hand code has (string_list). The "after A" figures for collatz, object_tree and string_list
and the matrix_nested A + B figure were taken under load and scaled by the reference binary of the same batch.

## Item counts

Group A: 18. Group B: 19. Group C: 7. Group D: 14.

## Owner answers to group C (2026-12-17)

C1 approved earlier (`--int-overflow=bigint|raise|wrap`, default bigint). C2 yes: a counter that starts small and grows by a bounded constant per statement counts as non-overflowing (no check). C3 no: keep the 64-bit count; only classes without dynamic dispatch get the smaller header (A17). C4 no: RecursionError stays at exactly the VM's depth; use the decreasing-parameter proof (B4). C6 yes: switch both the VM and native to a faster dict/set table; printed order may change (dicts and sets are unordered by design). C5 and C7 not taken (not recommended).
