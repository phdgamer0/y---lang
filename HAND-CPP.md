# Applications against hand-written C++

Goal of the owner: every application within 1.2x of hand-written C++. Nothing was changed in the compiler or the runtime; this file has the baselines, the measurements and the causes.

## What was made

* `apps/<name>/hand/main.cpp` for sudoku, wordle, sweeper, chess, glimmer, bourse, tarn: one file each, C++17, same algorithm and data structures in spirit as the y-- program, same output as the VM on every line of `apps/<name>/cases` (stdout and exit status byte for byte; checked by hand against VM output for the cases; the heavy cases and the light VM cases are checked again by `scripts/app_bench.py`). The VM was the reference.
* `scripts/app_bench.py`: builds both, runs the heavy case, compares output, prints best of N CPU time (wall time for glimmer, which starts a thread per core), instructions (`perf stat -e instructions:u`), peak memory, ratio native / hand. `--vm` adds one VM run of a lighter case. Native builds are cached by source hash (`build/app_bench`), a first build is 90 to 140 s per app (the relink of the core library by `ymm -t`).
* Heavy cases that were added (the old cases end in under 0.1 s): `apps/sudoku/hard.txt`, `apps/sweeper/big.txt`, `apps/chess/heavy.txt`, `apps/tarn/t/heavy.tn`; wordle uses `bench` (the whole list); bourse `simulate 100000 7`; glimmer `balls.txt 640 384 4`. They are not in `cases`: the VM needs minutes for them (`apps/run.sh` runs every case on the VM).
* Flags of the hand versions: the ones of the `transpiled_bin` target that `ymm -t` uses in a development tree (read from `build.ninja`): `-std=c++17 -O3 -DNDEBUG -w -fPIE -ffp-contract=off -fno-lto`, linked `-no-pie`, `-pthread`. (The installed layout, src/yrun.cpp:1314, uses the same without `-DNDEBUG` and `-fno-lto`.) The native program is compiled with a precompiled header and links `libylang_core.so`; the hand version does not.

Where a hand version differs from the program (all documented at the top of each file):

* sudoku: none in the algorithm. Both keep a table with the number of set bits of every 9-bit mask (since 1 Jan 2027; before that both counted bit by bit). `-DHAND_POPCOUNT` uses the instruction.
* snake (1 Jan 2027): both keep the number of free cells of every row and find the cell for the food with it; before that both collected all free cells at every food drop.
* glimmer (1 Jan 2027): both walk the tree of boxes laid flat, ask a shape for the distance only and build the hit at the end, and a shadow ray stops at the first hit.
* wordle: the letter counts of `score` are an array indexed by the byte (the program has a `dict[str, int]`); the entropy buckets are 243 counters plus the order of first sight (the y-- dict iterates in insertion order and the float sum must be taken in that order). The program's own algorithm is the same.
* chess: moves are sorted by `(-rank, move)`: `list.sort` of tuples compares the whole tuple (a sort on the rank alone gave different node counts than the VM). Note: memory file "tuples compare by first element only" does not hold for `sort`; either the book or the sort is wrong, not decided here.
* glimmer: no Raylib: the optional `FILE.png` argument is ignored and the line `written: ...` is missing when it is given (case 2 of `cases`). It computes the same picture: the SHA-256 in the last line is the same as the VM's, bit for bit, on every size tried. Threads: a pool of `hardware_concurrency` threads taking rows from an atomic counter (the program spawns a task per row).
* bourse: open orders are a `std::map` by id (ids only grow, so this is the dict's insertion order, which the simulation's `cancel` relies on).
* tarn: values are `std::variant`, strings are bytes (the test programs are ASCII), floats print like Python's repr, errors are C++ exceptions. Stdout, stderr and exit status equal the VM's on all 19 cases (stderr too).
* All: uncaught-error messages on stderr are short imitations of the y-- diagnostics (not the full `error[E0023 ...]` text) except in tarn and in the apps that print their own messages.

## Measurements

Machine shared with another agent (load average 5 to 9 on 12 cores during all runs), so times are noisy: the CPU times below varied by up to 30 % between runs; instruction counts did not. Best of 7. `ymm` of this worktree at 4151252e.

| app | strict backend | VM (light case, wall, noisy) | native (heavy) | hand C++ (heavy) | time native/hand | instructions native/hand | memory native / hand |
|---|---|---|---|---|---|---|---|
| sudoku | yes | 1.4 s | 1.26 s, 8712 Mi | 0.60 s, 2713 Mi | 2.1x (2.7x in another run) | 3.21x | 14.1 / 4.1 MB |
| wordle | yes | 5.2 s | 0.66 s, 8567 Mi | 0.04 s, 396 Mi | 16.5x | 21.6x | 14.4 / 4.5 MB |
| sweeper | yes | 0.7 s | 0.46 s, 5875 Mi | 0.07 s, 1050 Mi | 6.6x | 5.6x | 14.5 / 4.4 MB |
| chess | no (1) | 6 to 16 s | not measured | 0.34 s, 4309 Mi | - | - | - |
| glimmer | no (2) | 20 to 26 s | not measured | 0.34 s wall (1.0 s CPU on 12 threads), 7218 Mi | - | - | - |
| bourse | no (3) | 2.7 to 3.3 s | not measured | 0.37 s, 801 Mi | - | - | - |
| tarn | no (4) | 8 to 15 s | not measured | 0.20 s, 2275 Mi | - | - | - |

The VM column is one run of a lighter case (sudoku `solve p.txt`, wordle `bench 60`, sweeper 1500 moves, chess `perft.txt`, glimmer 160x96x2, bourse 30000 orders, tarn `bench.tn`); the heavy cases would take minutes. Its output equals the hand version's on that case for all seven.

Refusals of the strict backend (`ymm --emit-cpp --strict-report`), so these apps are not measured as native:
1. chess: a string element or field in an f-string whose later part changes a string in place, at 135:17 (the other agent's work).
2. glimmer: an operand that a later operand of the same expression both changes in place and replaces, at 102:39.
3. bourse: dict method `get_or_insert`, at 22:77.
4. tarn: `is` against a class related to a member of the union, at 81:15.

For chess and glimmer the only native figures are the 26 December ones of `NIGHT-apps.md` (all cases together: chess 0.05 s, glimmer 0.25 s native). The hand versions run the same cases in about 0.03 s (chess, four case files, CPU) and 0.04 s (glimmer, 80x48x1 and 160x96x2). Those are timer-resolution figures from different days and runs: a rough 1.7x and 6x, nothing more. Memory: about 10 MB of the native program's 14 MB is the load of `libylang_core.so`, a fixed cost in every app; the hand versions are 4 MB.

## Causes, with measurements

How the numbers were made: the C++ that `ymm -t` writes (`/tmp/<app>.cpp`, same as `ymm --emit-cpp`) was edited by hand at one place, compiled with the flags above and the same includes (`-I include/ylang -I include -I src`, link `libylang_core.so`), output compared with the unedited program, then timed and counted. That is a measurement of what the emitter could save, not a fix.

### sudoku (native 8.71 G instructions, hand 2.71 G)

`perf record` (cycles:u): `box_of` 63.6 %, `Sudoku::search` 19.8 %, `candidates` 10.1 %, `put` 2.2 %, `~op<Obj>` 2.0 %, `clear_cell` 1.7 %.

1. **`define cached function box_of` is a hash table lookup per call** (63.6 % of the time). Emitted (every call of `box_of`, four per cell test):
   `static ys::CallMemo<int64_t,int64_t,int64_t> _memo; auto _key = std::make_tuple(r, c); if (const int64_t *_hit = _memo.find(_key)) return *_hit; ... _memo.put(_key, _r);`
   Emitter: `Emitter::memoWrap`, src/transpiler/strict_emit_analysis.cpp:1435 (checked by `checkCached` just above). The body is `r // 3 * 3 + c // 3`, five instructions; the lookup costs more than the work. Measured: memo removed, nothing else changed: 1.31 s -> 0.43 s, instructions 8.71 G -> 4.19 G (3.0x, 2.1x). Code that is as fast and still obeys `cached`: skip the table when the function is pure integer arithmetic with no calls and no loops (the result cannot differ, no side effects to skip), or when the body is cheaper than a lookup by a count of nodes. `cached` stays for functions that loop or call.
2. **Bit operators on `int` go through the `ys::IT` (int or bigint) type.** Emitted: `ys::IT _t = ys::bit_or(ys::mk(a), ys::mk(b)); ... ys::to_int(ys::bit_and(ys::mk(x), ys::sub(ys::mk(x), ys::mk(1))), ys::S_LOCKED, "x", 18, 26)` in `bit_count`, `candidates`, `put`, `clear_cell`, `search`. `|`, `&`, `^`, `~` of two int64 cannot leave int64, and `x - 1` has an overflow flag already. Emitter: strict_emit_expr.cpp:2417 (`BITWISE_*`, `ys::bit_and`...) and :1693 (`ys::bit_not`). Measured (on top of 1): `bit_count` as `x & (x - 1)` and `candidates` as `ALL & ~(rows[r] | cols[c] | boxes[box_of(r, c)])` with the same checked `ys::at`: 0.43 s -> 0.36 s, instructions 4.19 G -> 3.65 G (1.2x). Only `<<` can overflow (and `>>` with a negative count): `shl` needs the check, the other four do not. Code: plain `a | b` when both operands are int64 and the result type is int.
3. What is left (3.65 G against the hand version's 2.71 G with the same loop; time equal or better: 0.36 s against 0.45 to 0.60 s): `ys::Frame _frame; ys::op<ys::Obj> _keep(this);` in every method (`candidates`, `put`, `clear_cell`, `search`; strict_emit_let.cpp:202-204, strict_emit_calls.cpp:1160), the checked `ys::at`. Not isolated.

After 1 and 2 the program would be at about 0.36 s against 0.45 s for the hand version, which meets 1.2x (the hand version with `popcount` is 0.28 s: 1.3x).

### wordle (native 8.57 G instructions, hand 0.40 G)

`perf record`: `score` 27.3 %, `std::string::_M_construct` 12.8 %, `OrdTable<pair<string,...>>::find/insert` 11.2 %, `std::_Hash_bytes` 10.9 %, `ys::str_at` 6.4 %, `free` 4.6 %, `string(const string&)` 3.8 %, `Solver::entropy` 3.3 %, `malloc` 2.7 %, `list_mul` 1.3 %.

1. **A `dict[str, int]` as a counter of five letters** (`let left: dict[str, int] = {}`; `left[answer[i]] = left.get(answer[i], 0) + 1`): `ys::Dict<std::string,int64_t>` = ordered table (insertion order) with a string hash, a `std::string` key built for each access (`ys::str_at` returns a `std::string`), and an allocation for the table. Emitted lines: `ys::Dict<std::string, int64_t> left`, `ys::dget(left, ys::str_at(answer, ys::mk(i), ...), 0)`, `left[std::move(_t38)] = ...`, 4 to 5 per call of `score`, 490k calls for the first guess and 100k for every word. Emitters: strict_emit_containers.cpp (dict literal and `[]` access), strict_emit_expr.cpp:1578 (`str_at`). Measured with a 256-entry `int64_t` array in place of the dict (everything else of `score` as in 2): 6.12 G -> 1.04 G instructions, 0.56 s -> 0.19 s (2.9x). The array is only right for one-byte keys; for other dicts the saving is a cheaper table (open addressing, small-string keys in place) and the avoided `std::string` temporaries, which is a part of the same gain.
2. **`[Mark.GREY] * WORD` is a heap vector per call, and `guess[i] === answer[i]` builds two strings.** Emitted: `std::vector<int64_t> marks = ys::list_mul(std::vector<int64_t>{0}, ys::mk(WORD))` and `ys::str_at(guess, ys::mk(i)) == ys::str_at(answer, ys::mk(i))`. Emitters: strict_emit_expr.cpp:2354 (`list_mul`; the size is a constant: a local `int64_t[5]` or `std::array` does not escape), :1578 (`str_at`; for `===` of two indexings, compare the characters). Measured: stack array and byte compare, dict unchanged: 8.57 G -> 6.12 G instructions, 0.80 s -> 0.56 s (1.4x).
3. `buckets: dict[int, int]` and its snapshot in `entropy` (`ys::dsnap`): with the counters as 243 ints plus the order of first sight: 1.04 G -> 0.90 G (the program sums in insertion order; this keeps it). 1.2x.
4. Left over (0.90 G against 0.40 G; 0.10 s against 0.04 s): `std::string w_ = ys::dr(this->open[i])`, a string copy per element in `for const w in self.open` (strict_emit_stmt.cpp:1794, :1995; `const` loop variable over a `list[str]` could be a reference), `ys::Frame`.

All four together: 8.57 G -> 0.90 G, 0.80 s -> 0.10 s.

### sweeper (native 5.88 G instructions, hand 1.05 G)

`perf record`: `Board::__display__` 23.3 %, `std::string::_M_append` 12.1 %, `ys::sm::s_join` 8.3 %, `_M_construct` 6.4 %, `std::to_string` 6.2 %, `vector<Cp<string>>::push_back` 4.6 and 3.7 %, `malloc`/`free` 5.4 %. About 70 % is in the board's picture (20000 moves, 2400 cells each: 48 million cell strings).

1. **`[c.glyph(reveal_all) for c in row].join(" ")` builds a list of strings, then joins** (and the same for the header and per row `f"{y:>3} " + ...`, then `lines.join("\n")`). Emitted: `std::vector<ys::Cp<std::string>> _t25; ... _t25.push_back(ys::mkc<std::string>(c->glyph(reveal_all)))` ... `ys::sm::s_join(_t25, " ")`, per row `ys::Lst<ys::op<Cell>> row = ys::dr(_t23[pos])` (a copy of the row: 60 reference-count increments and decrements), `lines.push_back(mkc<string>(...))`, `return ys::sm::s_join(lines, "\n")`. Emitters: strict_emit_methods.cpp:229 (`s_join` of a comprehension), strict_emit_stmt.cpp (the `enumerate` loop: `dr` of the element). Measured: `__display__` rewritten to append into one `std::string` (separator when not first, same `glyph`, same `bi_fmt_i`), no list of strings, the row by reference: 5.88 G -> 2.94 G instructions, 0.51 s -> 0.28 s (1.8x). A join of a comprehension, or of a `list[str]` that is used only by the join, can be emitted as a loop that appends to the result.
2. Left over (2.94 G against 1.05 G; 0.28 s against 0.08 s): `glyph` returns `std::string` (SSO, no allocation but 15 stores), `std::to_string(x % 10)`, `ys::Frame` and `op<Obj> _keep` in each method, `neighbours` returns a `list[tuple[int,int]]` per call (not looked at). Not isolated.

### chess, glimmer, bourse, tarn

Not on the strict backend, nothing to profile natively. The hand versions are the baselines for when they are: chess `heavy.txt` 0.34 s, glimmer 640x384x4 0.34 s wall, bourse 100000 orders 0.37 s, tarn `heavy.tn` 0.20 s. Things that the emitted C++ will probably show, from the programs (not measured): tarn is a `std::variant` interpreter on `int | float | str | bool | None | Obj` with `is X as` chains (one refusal is already about that); bourse has a dict of orders by id, a `Deque`, an `OrderedMap` (a tree) and closures as listeners; chess has `list[int]` per `pseudo_moves` and a `dict[int, Entry]` transposition table with an object per entry (the hand version: one vector per node and an `unordered_map` of structs); glimmer has a class per `Vec` and a `Hit` object per intersection (the hand version: structs by value).

## Ranking of the causes over all apps, by expected gain

(Measured gain = the experiment above; share = of the instructions or time of the app.)

| # | cause | app | gain measured | emitter |
|---|---|---|---|---|
| 1 | `cached` on a trivial pure function: a hash lookup per call | sudoku | 3.0x time, 2.1x instructions | strict_emit_analysis.cpp:1435 `memoWrap` |
| 2 | `dict[str, int]` as a counter, with a `std::string` per key access | wordle | 2.9x time, 5.9x instructions (with 3: below) | strict_emit_containers.cpp, strict_emit_expr.cpp:1578 |
| 3 | join of a comprehension of strings builds a list of strings and a copy of the row | sweeper | 1.8x time, 2.0x instructions | strict_emit_methods.cpp:229, strict_emit_stmt.cpp |
| 4 | `[x] * CONST` heap vector and `str_at` temporaries for a compare | wordle | 1.4x time, 1.4x instructions | strict_emit_expr.cpp:2354, :1578 |
| 5 | bit operators through `ys::IT` | sudoku | 1.2x time, 1.15x instructions | strict_emit_expr.cpp:2417, :1693 |
| 6 | `dict[int, int]` with a snapshot for the loop | wordle | 1.2x instructions after 2 and 4 | strict_emit_containers.cpp |
| 7 | `ys::Frame` and `op<Obj> _keep` in every method, `dr` copy of string loop variables | all | not isolated; wordle residual 2.2x, sweeper residual 2.8x instructions, sudoku 1.35x | strict_emit_let.cpp:202-204, strict_emit_calls.cpp:1160, strict_emit_stmt.cpp:1794/:1995 |

With 1 and 5 sudoku is within 1.2x of the hand version (0.36 s against 0.45 s with the same loop, 1.3x against the `popcount` version). With 2, 4 and 6 wordle is 2.5x off (0.10 s against 0.04 s), with 3 sweeper is 3.5x off (0.28 s against 0.08 s): after these, the item 7 residuals decide the 1.2x goal and they have not been taken apart.

## What was not checked

* chess, glimmer, bourse, tarn on the native backend (refused); no profile, no emitted C++ read for them.
* The C++ memory of the native programs beyond the peak RSS (about 10 MB of it is the core library).
* The residual after the experiments above (item 7): `ys::Frame`, `_keep`, `ys::at` bounds checks, `leaf_check` were never removed one by one, so their share is a remainder, not a measurement. The hand versions do bounds-check nothing, apart from what C++ containers give; the 1.2x goal as stated compares with unchecked C++.
* Whether the proposed code for 1, 2, 3 obeys every language rule in all cases (`cached` and an error in the body; overflow of `<<`; a dict with other keys); each is a sketch of what was measured, not a verified change.
* Other thread counts for glimmer, other machines, MSVC/clang builds of the hand files (only g++ was used).
* The VM times of the table are single runs on a loaded machine and vary by 2x (chess 6 to 16 s).
* Non-ASCII input in the hand versions (strings are bytes); `int()` of values outside int64 and `random(0)` in tarn.

## Round 2: the ranked causes implemented (branch speed/apps)

Numbers below are the emitted C++ compiled with the flags of the hand version and without the precompiled header (`scripts/app_bench.py` now does this by default;
`--pch` gives the old dev-tree `ymm -t` build). Finding on the way: the dev-tree `ymm -t` compiles with a precompiled header, and for sudoku that build executed
7.39 G instructions where the same C++ without the header executes 4.74 G. The installed `ymm -t` has no precompiled header, so the no-header numbers are the ones a user sees.

| app | instructions before | after | hand | ratio before | ratio after |
|---|---|---|---|---|---|
| sudoku | 7537 Mi | 4113 Mi | 2713 Mi | 2.78x | 1.52x |
| wordle | 8346 Mi | 5238 Mi | 396 Mi | 21.1x | 13.2x |
| sweeper | 5954 Mi | 4289 Mi | 1050 Mi | 5.67x | 4.08x |

CPU time after (best of 5): sudoku 0.40 s (hand 0.46 s), wordle 0.45 s (hand 0.04 s), sweeper 0.36 s (hand 0.07 s). Before (one run): 1.40 s, 0.83 s, 0.55 s.

Items, one commit each:

1. `cached` on a pure function (only `return` / `let` / `if`, int and bool parameters, no call, loop, output, global or field): called directly. On the VM an error in a
   cached body is not stored (it is raised again on every call), and a float key would merge `0.0` and `-0.0`, so floats stay memoised. Test `sp1_cached_pure`. sudoku `box_of`: 7537 -> 4736 Mi together with item 2.
2. `&&`, `||`, `^^`, `!!` of two native ints, and `>>` by a literal 0..62, are plain 64-bit operators. `<<` and shifts by a variable keep the checked operators (a result
   that overflows is a TypeError). Test `sp2_int_bit_ops`. In sudoku the hot `1 << (v - 1)` is a variable shift, so the gain there is small.
3. `[s for ...].join("literal")`: the comprehension appends into one string (4840 vs 5874 Mi on sweeper before the later items). The separator is a literal only, so no
   evaluation order changes; an error in the middle drops the string as it dropped the list. Test `sp3_join_comprehension`.
4. `a[i] === b[j]` on strings: two byte reads and a compare, no strings made, left index error first. `s[i]` builds its one-byte string inline (push_back: the library's
   fill constructor is not inlined, 9.5 % of wordle). `[x] * n` of a one-element literal list: one allocation instead of two. Tests `sp4_str_at_compare`, `sp7_list_rep_one`.
   Not done: the stack array for `[x] * CONST` (needs every use of the variable to accept `std::array`; the saving is one malloc and free per call, about 5 % of wordle).
5. `dict[str, int]`: strings up to 16 bytes are hashed inline (the library hash was 11 % of wordle). Not done: a lookup by `string_view`. `OrdTable::locate` is a template, but
   the table's equality is `std::equal_to<std::string>`, and the alias `ys::Dict` is matched by many `OrdMap<K, V, H>` templates, so a different equality type breaks them;
   the clean change is a transparent `find` in `include/ylang/ordtable.hpp`, which this task did not cover. Test `sp5_dict_str_hash`.
6. Residuals of item 7, measured on sudoku by deleting the line from the emitted C++: `op<Obj> _keep` 13 % of instructions, `ys::Frame` 7 %. The keep analysis
   (`computeKeepOpt`) switched itself off for every program that imports a module (here `Random`); it now reads the modules too, and a method that nothing can interrupt
   no longer holds `this` (14 -> 1 `_keep` in sudoku). `Frame` is not removed: it carries the error trace and the recursion limit. Not measured: the `dr` copies of loop variables.
   Test `sp6_keep_with_import`.

What keeps wordle at 13x: `score` allocates a `dict[str, int]` (index and node vectors, two mallocs) and a `list[int]` per call, hashes and compares strings for what the hand version
keeps in a 256-int array, and `Dict::put` is 17 % by itself. The hand version needs no allocation. Closing this needs either a dict that does not allocate for a few entries
(`ordtable.hpp`) or the owner's ruling on replacing a never-escaping `dict[str, int]` of one-character keys by an array (order and key errors must stay exact, so it is a proof, not a switch).
What keeps sweeper at 4x: `__display__` builds each cell glyph as a `std::string` (the out-of-line construct from a literal, 15 %) and appends it; a glyph function returning `char` is not expressible
without changing the program.

Checks: `scripts/rule_table.py -j 4`: 2837 cells, 0 new failures. `scripts/strict_bench.py`: no kernel executes more instructions than before (cached_sq 0.70, dict_str_count 0.80, dict_lists 0.87,
union_dict 0.87, variadic_calls 0.92, the rest 1.00); timings on the loaded machine are noise. `strict_sanitize.py` on the seven new tests: clean. `apps/run.sh sudoku wordle sweeper`: all equal.
Not run: the whole `tests/strict/native` folder and `strict_native_all` (only the new tests and the rule table), the concurrency lane, MSVC and macOS builds.

## Round 3 (chess, glimmer, wordle, sweeper)

Measured with `scripts/app_bench.py --runs 5` (emitted C++ compiled without PCH). Times are noisy because other workers share the machine; instruction counts (Mi) are stable.

| app | before (time, Mi) | after (time, Mi) | hand (time, Mi) | ratio time / instructions |
|---|---|---|---|---|
| chess | 3.03 s, 19061 | 0.96 s, 11789 | 0.40 s, 4309 | 2.40x / 2.74x |
| glimmer (wall, threaded) | 3.83 s, 66101 | 0.89 s, 28310 | 0.12 s, 7218 | 7.42x / 3.92x |
| wordle | 0.39 s, 5238 | 0.68 s (loaded machine; 0.39 s in the quiet run), 4632 | 0.07 s, 410 | 9.7x / 11.3x |
| sweeper | 0.41 s, 4289 | 0.38 s, 4326 | 0.16 s, 1050 | 2.4x / 4.1x |
| sudoku | 0.87x of hand | 0.58 s, 4104 | 0.59 s, 2713 | 0.98x / 1.51x |

Items, one commit each:

1. A list literal of plain scalars that is indexed at once (`[a, b, c][axis]`) is a stack `std::array` and not a heap vector; `ys::at` has `std::array` overloads, and its bigint-index
   path is out of line only for a real BigInt (`at_ix`). glimmer's `Box::met` built four vectors per axis (malloc+free were 35 % of glimmer). Test `sp8_literal_index`
   (negative index, out of range, evaluation order of the elements and the index, nested lists).
2. `sort()` of a `list[tuple[int, ...]]` is native (std::tuple order, stable; the owner's rule that tuples compare by the first element only is kept by the checker: a tuple type
   with a non-int member still goes the old way). It was a VM bridge call (`mcall` + `fromValue`, 8 % of chess). Test `sp9_sort_int_tuples`.
3. `ordtable.hpp`: a table of up to 8 entries keeps no index (the entries vector is reserved for 8, lookups scan the entries comparing the stored hash first); the ninth entry
   builds the index exactly as before, so iteration order, compaction and every message are unchanged. `find_hashed(hash, pred)` looks an entry up without building a key.
   VM check (the VM uses the same table): a dict-heavy VM program 2917.5 -> 2950.5 M instructions (+1.1 %, the small-table branch in `locate`), a small-dict VM program 2850 M with no
   baseline difference to speak of; a C++ micro-benchmark of the table alone: 7 entries 153.5 -> 157.5 M instructions but 14.8 -> 13.6 ms, 20 entries 574.8 -> 564.1 M. The VM is not slower
   by anything measurable in time. Test `sp10_small_dict` (growth past 8, deletes and re-inserts inside a small table, order, KeyError text).
4. `d.get(s[i], dflt)` on a `dict[str, V]` where the key is `s[i]`: `ys::dget_ch` hashes and compares the one byte (`find_hashed`), no string is made; the index error comes first as before
   (also in `sp10_small_dict`: a byte of a multi-byte character, a missing key, an index out of range).
5. `ys::Frame`: the stack-address test of a task's call (soft_depth 0) is inline; `frame_slow` was 6.9 % of glimmer. Test `sp11_task_recursion` (skipped on Windows like the other task tests).
   Found on the way, not changed: a recursion that is too deep inside a task raises `Value stack exhausted: ...` on the VM and `Maximum recursion depth exceeded` native.
6. `[x] * n` checks the repetition limit inline (`check_rep` was 2.6 % of wordle).

Not done: the stack array for `[x] * CONST` (the list may escape through any use: needs a use analysis over the whole function; the saving is one malloc+free per call); the one-char-key
dict as an array (item 3 of the request: the checker cannot yet prove order, KeyError and printing are exact for a dict that is built by `d[k] = ...` in a loop and printed, so it is left);
appending literal glyphs in sweeper's `__display__` without a temporary (tried replacing `std::string("#", 1)` by `std::string("#")` in the emitted C++: 4325 -> 4271 Mi, 1 %, not worth a rule);
the `dr` copies of string loop variables (not seen in any profile above 1 %).

What still separates each app from 1.2x:
- chess: `Position::attacked` 32 % (each `sq + d` and `& 136` is a checked `ys::IOwn`/`ys::add` bigint-capable operation because `s` is a `let` that is assigned in a loop; `ys::at` with a
  cloned IOwn index), `make` 12.6 %, `pseudo_moves` 10 %; vectors passed by value (`step_moves(long, std::vector<long>, ...)` copies the step table) and returned by value; malloc+free 9 %.
  Needs range inference (`s` is bounded by `sq + d` with sq in 0..127 and d a table of small constants) to keep `s` a native int.
- glimmer: `Tree::hit`/`Box::met` 33 % (`op<Ray>` refcount traffic and `Vec` objects allocated per operation: `new_Vec` + `~op<Vec>` 8 %); hand version uses value structs. Needs scalar replacement of
  small never-escaping objects.
- wordle: a `dict[str, int]` and a list allocated per `score` call (OrdTable::put 23 %, `score` 37 %), the hand version uses a 256-int array: needs the proven dict-as-array rewrite.
- sweeper: `__display__` builds the board with many small string appends and `to_string` (26 % + 17 % `_M_append`); the hand version writes to a preallocated buffer.
- sudoku: 1.51x in instructions, equal in time.

Checks: `tests/strict/native/run.sh` whole folder: all programs pass. `scripts/rule_table.py -j 3`: 2837 cells, 0 new failures. `strict_sanitize.py` on sp8..sp11: clean. `apps/run.sh` for
sudoku wordle sweeper chess glimmer cavern twenty48 snake topview: all equal (78 cases). clang `-fsyntax-only` on the emitter files and on the emitted C++ of sp8..sp11: clean; `ordtable.hpp` clean
with clang in C++17 and C++20. Not run: `scripts/strict_bench.py` instruction comparison (the sanity numbers above stand in for it; the machine was shared), the concurrency lane, MSVC and macOS builds.

## Round 4 (chess, wordle, sweeper; branch speed/apps, fix/ref-types merged)

Final table, `scripts/app_bench.py --runs 5`, load average 1.3 at the start (low). "Before" is the end of round 3 (fa2ed503); "after" is the branch after merging fix/ref-types (which holds speed/objects).

| app | before: time, instructions | after: time, instructions | hand C++ | time after/hand | instructions after/hand |
|---|---|---|---|---|---|
| chess | 0.96 s, 11789 Mi | 0.74 s, 10112 Mi | 0.33 s, 4309 Mi | 2.24x | 2.35x |
| wordle | 4632 Mi (time not comparable, load) | 0.32 s, 3768 Mi | 0.04 s, 410 Mi | 8.00x | 9.19x |
| sweeper | 4326 Mi | 0.27 s, 3367 Mi | 0.07 s, 1050 Mi | 3.86x | 3.21x |
| glimmer | 28310 Mi | 0.70 s, 23216 Mi (the gain is speed/objects) | 0.10 s, 7218 Mi | 7.00x | 3.22x |
| sudoku | 4104 Mi | 0.37 s, 4100 Mi | 0.43 s, 2713 Mi | 0.86x | 1.51x |

No app is within 1.2x yet. What was done, one commit and one test each (tests `spa12`..`spa16`):

1. chess, integer ranges (`spa13_deopt_reader`): the range analysis cannot prove `s = sq + d` small (parameters start as the full int64 range, no interprocedural facts), so instead of a proof
   a function that only reads (`Emitter::deoptPure`: no writes except to its own locals, calls only to builtins of a short list and to other such functions) gets a second copy in which an inferred
   `let` that would hold a BigInt is a plain int64 and an overflow throws `ys::Deopt`; the ordinary copy then runs the call from the start, so the result and the BigInt are exactly the VM's. Only
   `Position::attacked` qualifies in chess. 11140 -> 10122 Mi (-9 %). A function that writes (`make`) keeps the `IOwn`. Not applied when the function writes a global/field/list, takes `@`, or has a prologue.
2. chess, lists by value (`spa12_iterated_param`): a list parameter that is only iterated by `for const d in steps` is `const &` (the body was marked "mutated" by the loop). A literal list of numbers walked
   once is a `std::array` (not for `@` loops: `s23_ref_loops` found that and the test now covers it). 11789 -> 11140 Mi. Lists returned by value were already NRVO; nothing to gain there.
3. wordle (`spa14_const_global_dict_char`): `let const N: int = <literal>` at top level is `static constexpr` (-4.8 % alone) and `d[s[i]] = v` finds or makes the one-byte key in one pass
   (`OrdMap::slot_hashed`, no temporary string). 4632 -> 3768 Mi (-19 %). NOT done: the stack array for a non-escaping `[x] * CONST` (measured -8 % more by hand on the emitted C++, but every use of the list
   (for-each snapshots, helper templates taking `std::vector`) must be proven to compile and not to escape; too risky for the gain) and the small inline storage of a non-escaping dict (the table already has no
   index up to 8 entries; the remaining cost is one malloc/free per call). `score` is still 33 % and `OrdTable::put` 28 %.
4. sweeper (`spa15_loop_cell_ref`, `spa16_string_pieces`): the loop variable over a list of lists/strings names the element (no copy of the row) when `cellsStay` proves the body cannot change the list or its
   element (no writes through an index of that type, no `@`, no lambda, user calls only if read-only): -9 % by hand, 4325 -> 3934 Mi. Literals of up to 8 bytes appended to a string or returned as a string
   (`return std::string("#", 1)`) are pushed byte by byte (`ys::sapp`, `ys::slit`): 3934 -> 3367 Mi. First version also did it for non-literal strings and for error texts: chess went 10120 -> 10606 Mi
   (the changed size of `pseudo_moves` changed what was inlined), so the non-literal case is the old `+=` and the text of a `throw` keeps the plain form; chess is back at 10112 Mi.
   Not done: `to_chars` into the target and a precompiled `{y:>3}` spec: `to_string` and `bi_fmt_i` are 10 % together, not tried.

Checks (all with `YMM_CHECK_SCRATCH` on the big partition): `tests/strict/native/run.sh` after merging fix/ref-types: all programs pass, and the 15 applications of `apps/native.txt` take the strict backend; `apps/run.sh` on those
15: all equal; `scripts/rule_table.py -j 3` (before the merge): 2837 cells, 0 new failures; `strict_sanitize.py` on the five new tests: clean; `tests/concurrency/run.sh` (VM): 61 passed. `scripts/strict_bench.py`,
instructions, before (b0b3012c) and after, 43 kernels: 5 kernels run fewer (dict_lists 39 -> 30, dict_str_count 73 -> 64, string_build 21 -> 15, union_dict 1058 -> 1017, variadic_calls 2141 -> 1829),
one runs MORE: `errors` 5256 -> 5269 Mi (+0.25 %); its emitted C++ contains none of the new constructs (no Deopt, slit, sapp, array, constexpr), so it is not from the emitter; I did not find the cause
(a guess: the exception unwinder's FDE lookup, 200k throws, over a larger runtime library). The rest are equal.

Not checked: `tests/concurrency/run.sh --native` (killed by its own 1700 s timeout under load, no result), the rule table after the merge of fix/ref-types, clang/MSVC/macOS builds of the whole tree (clang `-fsyntax-only`
on the emitter files was clean before the last two commits, not repeated), `strict_sanitize.py` after the merge.

What still separates each from 1.2x:
- chess (2.35x ins): `attacked` 29 %, `make` 13 %, `pseudo_moves` 13 %, `evaluate` 8 %: `ys::Frame`/`FileScope`/`_keep` per call, bounds-checked `ys::at` on globals and fields, `new_Undo` allocation per move,
  `op<>` refcounts, and `make` still holds BigInt-capable `IOwn` squares. Needs interprocedural range facts (parameters of the ranges of their call sites) or the same Deopt scheme for a function that writes.
- wordle (9.2x ins): a `dict[str, int]` and a list per `score` call; the hand version is a 256-entry array. Needs the proven dict-as-array rewrite and the stack array.
- sweeper (3.2x ins): `__display__` itself 21 %, `_M_append` 18 %, `_M_construct` 9 %, `to_string` 10 %; the hand version writes into one reserved buffer. Needs the reserve-once string builder (`to_chars` into the target).
- glimmer (3.2x ins), sudoku (1.5x ins): unchanged by this round.

## Round 5: hand versions of the other eight applications (calc, cavern, ledger, logmill, snake, topview, twenty48, ydb)

What was made. `apps/<name>/hand/main.cpp` for the eight applications that had none (now fifteen of fifteen), each one file, C++17, the same algorithms and features as the y-- program, with a comment at the top that says where it differs. No compiler, runtime or program source was changed. `scripts/app_bench.py` has a `CASES` entry for each (heavy case, light case), a `HAND_LIBS` table for the libraries a hand version needs (`-lz` for logmill, `-lpcre2-8` for ledger), a `PREPARE` hook (topview makes its recordings) and wall time instead of CPU time for logmill (it starts threads). The hand versions were compiled with the flags of the other hand versions; no native-against-hand ratio was measured in this round.

Checks. Every line of `apps/<name>/cases` was run on the VM (`build/ref/ymm`) and on the hand version; stdout and exit status are equal on all of them (calc 7/7, cavern 8/8, ledger 42/42, logmill 12/12, snake 11/11, topview 10/10, twenty48 7/7, ydb 5/5). The stderr text equals the program's own messages; where the program dies of an uncaught error the hand version prints a short imitation (`error[TypeError]: ...`) and exits 1, as the VM does, so stderr differs there. Beyond `cases`:
* calc: about 10000 random expressions and edge files (bigint powers, division, nesting depth 3998/3999 and 19991 chains for the 20000-call limit) equal.
* cavern: 160 random worlds and scripts (also damaged worlds) equal.
* ledger: `bench` with five other count/seed pairs equal; the other commands only on the 42 cases and `data/*`.
* logmill: 36 reports on odd logs (long lines, huge sizes, hour 99, bad lines, gz) x three ways to read x text/json equal; 6164 mutated lines (3340 bad) equal; `make` and `race` equal.
* topview: 26 runs on crafted recordings (odd command names, duplicate pids, bad stat lines, a regular file as root) equal.
* ydb: 260 generated scripts (random statements over two tables: joins, groups, indexes, transactions, errors, several statements per chunk) equal, 103 single edge statements (bigint overflow, inf and nan, SUBSTR/ROUND/LIMIT with huge values, DEFAULT, INSERT SELECT, DDL inside transactions) equal including the 20 that die of an uncaught error, seven damaged save files for `.open` equal.
* snake and twenty48: the heavy output was compared with the VM's once (below).

Heavy and light cases (the heavy ones are not in `cases`; the hand time is best of a few runs, one machine, load from other agents):

| app | heavy case | hand | VM on the heavy case | light case (VM in seconds) |
|---|---|---|---|---|
| calc | `heavy.txt` on stdin (71 lines of big factorials, powers, divisions) | 0.32 s | 0.39 s, output equal | first 16 lines, VM 0.09 s |
| cavern | `heavy_world.txt` with `heavy.txt` on stdin (45000 commands) | 0.45 s | output equal (ran to the end) | `light.txt` (2500 lines), VM 1.8 s |
| ledger | `bench 60000 7` | 0.30 s | output equal | `bench 10000 7`, VM 2.8 s |
| logmill | `race 300000 7` | 0.29 s wall, 0.53 s CPU | equal on `race 50000`, `race 30000` | `race 50000 7`, VM about 3 s |
| snake | `--wrap --quiet --size 1000x1000 heavy.txt` (120000 ticks) | 0.37 s | about 10 minutes, output equal | `--size 300x300 light.txt`, VM a few seconds |
| topview | `between /tmp/topview_heavy/rec1 /tmp/topview_heavy/rec2 2 tree`, 15000 processes | 0.23 s | 35 s, output equal | same with `cpu` order, VM 1.4 s |
| twenty48 | `auto 3 1` (1818 moves, plays to the end) | 0.20 s | output equal | `auto 2 5 150`, VM 2.9 s |
| ydb | `--bench 50000` | 0.30 s | about 30 s, output equal | `--bench 5000`, VM 2.8 s |

Limits of the heavy cases. calc: the work is in the bigint library; the VM's own bigint is native C++ code, so the hand version (with its own base 2^32 bigint and Knuth division) is only 1.2x faster than the VM; the case measures big-number arithmetic and is as heavy as the calculator can sensibly be made without changing the program. snake: the heavy script (`hand/gen_script.cpp`, an autopilot that plays on a 1000x1000 board) is a data file of 121 KB; longer games need larger scripts. topview: the recordings are 118 MB and are made by `hand/gen_rec.py DIR 15000` into `/tmp/topview_heavy` (not committed; `app_bench.py` makes them when missing); the curses mode `live` has no heavy case. logmill: the `race` command makes its own log lines, so no input file is needed.

Where each differs from its program (all also at the top of the files):
* calc: own bigint (the VM's is part of the runtime), the same call-depth counting for the VM's 20000-call limit, correctly rounded int/int division and bigint to float.
* cavern: no class objects; a kind tag instead of `is` tests on classes (the dynamic casts were a third of the first profile).
* ledger: PCRE2 for the regexes (the same engine the runtime's `Regex` uses), own bigint for Decimal units with an int64 fast path, own sha256, own civil-date calendar and Csv/Json writers.
* logmill: a hand scanner instead of the regular expression, zlib `crc32`, `.gz` files read through `gzip -dc` (Linux, needs the program `gzip`), a thread pool for the mapped files and a feeder with four workers for the piped input.
* snake: `int()` accepts what fits an int64 (the VM's `int()` of a longer digit string makes a bigint, which the program's typed fields then refuse with a TypeError); the board is a byte grid, not a set of tuples.
* topview: `once` and `between` only; the curses `live.ymm` is not ported.
* twenty48: only the `int()` limit as in snake; dict display and `repr` of keys copied for the `stats` output.
* ydb: values are a tagged struct; keys of indexes, groups and DISTINCT are a small struct; the save files use an own small JSON writer and parser; the VM's recursion limit (an expression nested about 2400 parentheses deep) is not imitated.

### Findings (the program or the VM contradicts the book or looks wrong; nothing was fixed or silently copied without this note)

1. cavern, `drop`: the program does `let const t := self.player.drop(noun)` and then `here.things.append(t)`. Constness follows the object (BOOK.md, around line 17260), so the dropped object stays const wherever it is stored, and picking it up again and then `use` (or burning a lit lamp) raises `ConstError: Cannot change property 'worn' of a const object` and the program dies (exit 1). The VM follows the book; the hand version imitates it (`frozen`). It looks like a bug of the program, not of the VM. Smallest program: a strict file with `define class Box: { #public: define function __construct__() -> object: { let self.n: int = 0 } define function bump() -> None: { self.n++ } #protected: #private: }`, then `let items: list[Box] = [Box()]`, `let const t: Box = items.pop(0)`, `items.append(t)`, `items[0].bump()`: ConstError. **Fixed in the program on 29 Dec 2026** (`let t`), and in the hand version.
2. cavern, `take all` is recursive in the program; with a few thousand items in one room the VM would stop at 20000 nested calls (RecursionError). The hand version loops, so it differs only there; the heavy world has far fewer items per room.
3. topview, `tree` order: on 15000 processes the VM needs 35 s for `between ... tree` and 1.4 s for `between ... cpu` on the same recordings (hand: 0.23 s and about 0.2 s). Only speed; the output is equal.
4. VM `int()` of a long digit string is a bigint, and a typed `int` field or parameter then refuses it (TypeError): snake and twenty48 seeds, logmill sizes. The hand versions stop at int64. Same value as the VM for every input below 2^63; above, the VM dies and the hand versions say "not a number" or wrap as documented in their headers.
5. ydb, bigint into a union: `SELECT 9223372036854775807 + 1` prints `9.223372036854776e+18`, `SELECT 99999999999999999999` prints `1e+20`, `CAST(1e30 AS INT)` is the float 1e+30: a bigint that goes into the union `int | float | str | bool | None` becomes the nearest float silently, while a bigint that goes into a typed `int` (SUM overflow, `LIMIT 99999999999999999999`, `SUBSTR('hello', 1e30)`) is a TypeError. Both are consistent with the fixed-width-types ruling (union promotion), but a SQL user sees an INT that turns into a REAL; mentioned so the owner knows the program relies on it. The hand version imitates both.
6. ydb, `.schema` prints the index names with `"` around them and no escapes (`["i\ x"]` for the name `i\ x`), unlike the dict display of twenty48 (`\"`, `\\`, `\t`, `\n` escaped). Only an observation of how f-string display of a list of strings differs from the dict display.
7. ydb, `.save` into a missing directory dies of `FileNotFoundError` (uncaught), also in `cases` line 1 when the folder `work/` does not exist; the case line `shop.sql` therefore needs `work/` to be present to run to its end. Both ways give equal output on the VM and the hand version (checked with and without `work/`).

What was not checked: native against hand ratios (the coordinator measures them); the heavy snake, topview `tree` and cavern runs on the VM were done once each (long); logmill's `.gz` path depends on `gzip` being installed; ledger's non-`bench` commands only on the 42 cases (no random journals); ydb's recursion-limit and calc/ledger on big-endian or non-Linux systems; no clang or MSVC build of the new files (g++ only).
