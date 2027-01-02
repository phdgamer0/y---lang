# Speed of the strict native backend on the apps

The goal is 1.2x of handwritten C++ for every app in `apps/`. Each app has a hand version (`apps/<name>/hand/`) that prints the same output.

Native / hand for the heavy case, both sides built with the flags of `ymm -t`, best of three runs. Cycles decide; instructions depend less on what else the machine does. "Morning" is e711f2ee, "evening" the state with everything below. The geometric mean went from 1.57x to 1.43x in cycles during the day. On 31 December it is 1.30x in cycles and 1.40x in instructions. The hand version of cavern varies by 10 % from run to run.

| app | instructions, 29 Dec | 30 Dec morning | 30 Dec evening | 31 Dec | cycles, 30 Dec morning | 30 Dec evening | 31 Dec | what is left |
|---|---|---|---|---|---|---|---|---|
| bourse | 2.74x | 2.20x | 2.23x | 2.23x | 0.46x | 0.46x | 0.46x | nothing (the hand version uses a slower ordered map) |
| sudoku | 1.51x | 1.41x | 1.47x | 1.48x | 0.84x | 0.93x | 0.94x | nothing |
| calc | 0.83x | 0.80x | 0.81x | 0.81x | 1.03x | 1.04x | 1.04x | nothing |
| topview | not measured | 1.07x | 0.87x | 0.87x | 1.41x | 1.14x | 1.12x | nothing |
| chess | 2.35x | 1.55x | 1.29x | 1.29x | 1.51x | 1.30x | 1.33x | one object per move (the board is a fixed array since 1 Jan, see the last section) |
| tarn | 3.78x | 1.61x | 1.59x | 1.58x | 1.43x | 1.40x | 1.37x | every value on the stack has a counted cell of its own |
| wordle | 3.66x | 1.63x | 1.49x | 1.29x | 1.51x | 1.44x | 1.35x | the counts per letter live in a dict |
| cavern | 1.89x | 1.55x | 1.63x | 1.33x | 1.25x | 1.45x | 1.12x | nothing |
| glimmer | 3.18x | 1.59x | 1.47x | 1.37x | 1.77x | 1.57x | 1.41x | `Tree::hit`: objects of three floats in lists |
| ydb | 2.87x | 1.59x | 1.58x | 1.60x | 1.60x | 1.65x | 1.68x | flat profile |
| sweeper | 3.20x | 1.43x | 1.40x | 0.97x | 1.63x | 1.68x | 1.17x | nothing |
| ledger | 4.70x | 1.82x | 1.78x | 1.30x | 1.66x | 1.68x | 1.19x | nothing |
| logmill | 4.95x | 2.16x | 2.19x | 1.67x | 1.92x | 2.11x | 1.67x | PCRE2 itself, and one object per line |
| snake | 5.42x | 2.49x | 1.78x | 1.46x | 4.04x | 2.26x | 2.02x | the list of free cells: 16 bytes for a point, 4 bytes in the hand version |
| twenty48 | 8.44x | 3.72x | 2.88x | 2.88x | 5.20x | 3.16x | 3.13x | nothing since 1 Jan (the board is a fixed array: an app change, see the last section) |

## 2 January: all 15 apps and the new programs

Same method, machine otherwise idle, compiler ffa3ea4c. Millions of instructions and cycles. Geometric mean of the 15 apps: 1.02x in cycles, 1.10x in instructions.

| app | instructions: y-- / C++ | ratio | cycles: y-- / C++ | ratio |
|---|---|---|---|---|
| sudoku | 3103 / 2302 | 1.35x | 1292 / 1200 | 1.08x |
| wordle | 390 / 385 | 1.01x | 232 / 202 | 1.15x |
| sweeper | 1137 / 1236 | 0.92x | 376 / 376 | 1.00x |
| chess | 4384 / 4278 | 1.02x | 1569 / 1500 | 1.05x |
| glimmer | 6838 / 5513 | 1.24x | 4380 / 3406 | 1.29x |
| bourse | 1678 / 790 | 2.12x | 806 / 1750 | 0.46x |
| tarn | 2529 / 1923 | 1.32x | 828 / 672 | 1.23x |
| calc | 2091 / 2633 | 0.79x | 1040 / 1007 | 1.03x |
| snake | 87 / 77 | 1.13x | 26 / 23 | 1.16x |
| twenty48 | 1217 / 1296 | 0.94x | 462 / 435 | 1.06x |
| topview | 613 / 719 | 0.85x | 326 / 313 | 1.04x |
| logmill | 3638 / 3538 | 1.03x | 2032 / 2029 | 1.00x |
| cavern | 3288 / 2507 | 1.31x | 1581 / 1618 | 0.98x |
| ledger | 2233 / 2479 | 0.90x | 1291 / 1401 | 0.92x |
| ydb | 2330 / 2123 | 1.10x | 1174 / 1031 | 1.14x |

Thirteen of the fifteen are within 1.2x in cycles. glimmer (1.29x) and tarn (1.23x) are not; neither has one large cause left.

Programs written on 2 January against C++ with the same algorithm (cycles, compiler b3c6c732; the outputs are the same):

| program | ratio | program | ratio |
|---|---|---|---|
| yarc bench | 1.14x | pgr fixed text | 1.09x |
| yarc pack | 0.98x | pgr regex | 1.24x |
| yarc unpack | 1.19x | pgr regex, 4 jobs | 1.19x |
| walkv fill | 1.38x | synth bench | 1.09x |
| walkv recover | 0.80x | synth wav | 1.18x |
| walkv gets | 1.16x | route dijkstra | 0.95x |
| walkv compact | 0.79x | route astar | 1.02x |
| ydiff diff | 1.14x | csvq group-by | 1.32x |
| ydiff patch | 1.15x | csvq sort | 1.67x |
| cloc, 1 job | 0.90x | csvq filter | 1.28x |
| cloc, 4 jobs | 0.91x | | |

csvq runs as many instructions as the C++ and loses its time in the memory: every text is a shared cell of its own.

Programs that use the new libraries (compiler b3c6c732, cycles): tally summary 1.10x, hist 1.20x, fit 1.19x, report 2.05x; buildr plan 1.76x; difftool 1.30x; kb 2.24x; mdsite 1.56x; jobq 1.83x. The C++ of tally report has no template engine, so that row does not compare the same work. Their profiles are flat.

What the compiler learned since 1 January: loops over bytes and loops that build a text are checked once in front; `let row = rows[i]` and `f(@rows[i])` work on the inner list itself; a program that imports a library starts with a third of the instructions; files are read inside tasks without going through the VM; a text parameter that only some calls store is not copied by the others; `count()` of one character adds up blocks of characters (tally hist 1.63x to 1.20x).

Tried and dropped: larger free lists of the allocator for csvq (no gain), the shapes of glimmer inside each tree node or in place in the list (slower), values in place in the lists of tarn and ydb (slower).

## 1 January, later: the apps rewritten

Ten apps were rewritten for speed and the faster version of each was kept. Where the rewrite changed the algorithm (sudoku, snake, glimmer) the handwritten C++ got the same algorithm, so the ratio says something about the language and not about the algorithm. Best of 5 to 11 runs, the three programs alternate, quiet machine. Millions; "before" is the app and the compiler of the night before.

| app | instructions: before / now / C++ | cycles: before / now / C++ | before / C++ | now / C++ | what changed |
|---|---|---|---|---|---|
| sudoku | 4009 / 3106 / 2302 | 2006 / 1293 / 1197 | 1.68x | 1.08x | table of set bits; the C++ got it too |
| wordle | 397 / 397 / 385 | 233 / 236 / 202 | 1.15x | 1.16x | unchanged |
| sweeper | 1193 / 1072 / 1236 | 416 / 360 / 373 | 1.11x | 0.96x | a cell is one number |
| chess | 4791 / 4750 / 4278 | 1711 / 1677 / 1502 | 1.14x | 1.12x | move ordering by numbers |
| glimmer | 9476 / 8138 / 5513 | 5597 / 5222 / 3590 | 1.56x | 1.45x | flat tree, distances instead of hit objects, shadow rays stop at the first hit; the C++ got the same |
| bourse | 1763 / 1763 / 790 | 820 / 820 / 1756 | 0.47x | 0.47x | unchanged |
| tarn | 2880 / 2591 / 1923 | 894 / 837 / 672 | 1.33x | 1.25x | one packed number per instruction, shared cells for None and the bools |
| calc | 2064 / 2064 / 2633 | 1049 / 1046 / 1006 | 1.04x | 1.04x | unchanged |
| snake | 3105 / 173 / 77 | 1042 / 52 / 23 | 46.30x | 2.31x | free cells counted per row; the C++ got the same |
| twenty48 | 1298 / 1298 / 1296 | 485 / 485 / 435 | 1.11x | 1.12x | unchanged |
| topview | 622 / 623 / 719 | 341 / 321 / 312 | 1.10x | 1.03x | a file is opened once |
| logmill | 4591 / 3580 / 3538 | 2568 / 2016 / 2013 | 1.28x | 1.00x | no object per line, text chunks, one look-up per line; hosts are only collected, not counted (the C++ counts them) |
| cavern | 3312 / 3312 / 2510 | 1718 / 1704 / 1703 | 1.01x | 1.00x | unchanged |
| ledger | 3082 / 2300 / 2479 | 1623 / 1280 / 1415 | 1.15x | 0.90x | balances as two short lists, scaling only when needed, posting lines split by hand |
| ydb | 2892 / 2320 / 2123 | 1441 / 1215 / 1029 | 1.40x | 1.18x | number codes for operators and keywords, int keys for indexes, rows are not copied |

Twelve of the fifteen are within 1.2x. The others:

* glimmer (1.45x): no single cause. Measured one at a time by leaving it out of the emitted C++: counting the call depth 9 %, the task tick of every loop turn 3.5 %, the range checks of short loops 3 %, index checks 3 %. A cheaper depth count (skipped while more levels are free than the function can use) gave 5 to 9 % here and 0 to 2 % in chess and ydb: not built.
* tarn (1.25x): every value on the stack has a counted cell of its own. Values stored in place in the lists were measured by hand: 35 % more instructions, because a mixed value is dearer to copy than a count.
* snake (2.31x): the whole run takes about 15 ms now (before: about 0.3 s), a third of it draws the board twice.

What the compiler learned on the way: operands that are texts or collections are read in place again (the evaluation order fixes of 31 December had made them copies), locals that name a text field or an object that a list keeps are references (`ys::Lent`), `ord()` is inline, an `@` parameter no longer takes the in-place storage of the classes of the other arguments.

Refuted: the row layout is not what makes ydb slow. It was the parser (texts compared for every token) and the copied rows of a SELECT.

## 1 January, quiet machine: all 15 apps

Best of 5 to 9 runs, runs of the three programs alternate, nothing else running, flags of `ymm -t`. "31 Dec" is the program built by the compiler of that day, measured in the same run. Millions of instructions and cycles.

| app | instructions: native / hand | cycles: 31 Dec | 1 Jan | hand | native / hand, 31 Dec | 1 Jan |
|---|---|---|---|---|---|---|
| bourse | 1763 / 790 = 2.23x | 819 | 804 | 1748 | 0.47x | 0.46x |
| sudoku | 4009 / 2708 = 1.48x | 1898 | 2009 | 2014 | 0.94x | 1.00x |
| calc | 2064 / 2633 = 0.78x | 1041 | 1047 | 1011 | 1.03x | 1.04x |
| topview | 622 / 719 = 0.87x | 342 | 340 | 312 | 1.10x | 1.09x |
| twenty48 (app changed) | 1298 / 1296 = 1.00x | 1362 | 485 | 435 | 3.14x | 1.12x |
| cavern | 3312 / 2510 = 1.32x | 1945 | 1955 | 1717 | 1.13x | 1.14x |
| chess (app changed) | 4791 / 4278 = 1.12x | 1996 | 1717 | 1504 | 1.33x | 1.14x |
| ledger | 3082 / 2479 = 1.24x | 1679 | 1629 | 1413 | 1.19x | 1.15x |
| wordle | 397 / 385 = 1.03x | 273 | 234 | 201 | 1.36x | 1.17x |
| logmill | 4591 / 3538 = 1.30x | 3331 | 2517 | 2040 | 1.63x | 1.23x |
| sweeper | 1193 / 1236 = 0.96x | 564 | 567 | 457 | 1.23x | 1.24x (1.15x without the idle class) |
| tarn | 2880 / 1923 = 1.50x | 936 | 894 | 676 | 1.38x | 1.32x |
| glimmer | 9476 / 6909 = 1.37x | 5773 | 5803 | 4107 | 1.41x | 1.41x |
| ydb | 2891 / 2123 = 1.36x | 1671 | 1447 | 1023 | 1.63x | 1.41x |
| snake (app changed) | 5444 / 3718 = 1.46x | 1729 | 1736 | 889 | 1.95x | 1.17x (1.95x with the board as texts) |
| geometric mean | | | | | 1.29x | 1.11x (1.15x before the change of snake) |

topview needs its recording (`python3 hand/gen_rec.py /tmp/topview_heavy 15000`): it lies in /tmp and is gone after a reboot. Without it both programs only print an error, and the ratio is that of two start-ups.

**ydb** (3141 M to 2891 M instructions): a loop variable gets a cell of its own only when its own loop body shares it with a list; a variable in a cell goes to a call that writes no value of its type without a copy; `x is in ["a", "b"]` compares with the texts directly.

**snake is a question of the layout.** The hand version marks taken cells in a byte grid and keeps free cells as 4-byte numbers; the app keeps a set of pairs and a list of points. With the app's own layout the hand version takes 1.87x of its time, so like for like y-- was at 1.08x. Branch `apps/snake-grid` gives the app the hand version's layout (10 lines). That variant showed a fault of the loop planner: `for y: for x: if not self.occupied[y * self.opt.w + x]: { free.append(...) }` was not planned at all, for three reasons:

* `not x` has no left side in the tree and the planner took the missing side for an unknown expression, so **no loop with a `not` in it ever lost its checks**;
* an `append` ended the plan, also one to a local list that the loop names nowhere else;
* `self.opt.w` (a field of an object in a field) was not taken as constant, and C++ read such fields again in every turn, because for it a store into a list of ints could be that field. Scalar fields the loop only reads are now read once in front of it.

The scan went from 8025 M to 3105 M instructions (hand 3718 M). Loops that call `float()`, `int()`, `length(text)` or a function of Math are planned too: a grid of floats filled with `float(x) * 0.5` and `Math.Sqrt(...)` went from 2673 M to 1149 M instructions. None of the other 14 apps has such a loop in a hot place.

## What moved the numbers on 30 December

* **Compiler flags.** GCC stops inlining when a program has grown by 40 % (`inline-unit-growth`); that limit was hit 959 times in glimmer. `ymm -t` now passes `--param=early-inlining-insns=60 --param=inline-unit-growth=100`: about 9 % fewer cycles over the 15 apps, up to 23 % (tarn). With `-flto=auto` GCC compiles the parts of a program side by side, so big programs also build faster (ydb 18.2 s to 13.3 s). The binaries grow (ydb 1.05 MB to 1.8 MB).
* **Memory.** An allocator for blocks up to 512 bytes (`ys::slab`) sits behind `operator new` of a native program on Linux.
* **Texts.** f-strings and `a + b + c` are built in one pass; `split` builds the list itself; `s.split(sep)[k]` makes only that piece; a loop over texts or tuples holds the element instead of copying it.
* **Values in lists.** A text, tuple or union in a list sits in a counted cell that never changes. `ys.append(xs[i])` now shares that cell instead of copying the value into a new one, `let v = xs[i]` and `let v = xs.pop()` name the value inside the cell when nothing changes `v`, and a value made by a call is built inside its cell (tarn 2.50x to 1.43x).
* **Loops.** Every `enumerate(xs)` walks the list by index; lists filled by loops make room once; a loop names its row as long as the body does not change it; loops over a grid may call functions that store nothing and still lose their bounds checks.
* **Numbers.** Big integers up to 128 bits are plain numbers and no VM values (ledger 2.5x to 1.8x). Constant tables are fixed arrays. Value ranges know shifts, masks, `min`, `max`, `abs` and the results of small functions.
* **Calls.** The number of open calls is counted down from the limit, and both tests at the start of a function (count, free stack) end in a function that never returns: a slow path that can return makes the compiler save registers in every call. The stack protector is off (`-fno-stack-protector`, in the hand versions too). glimmer -11 % cycles, the other apps between -4 % and +2 %.
* **Tests in front instead of inside.** `s[i]` in a counted loop is checked once before the loop when the text cannot change in it. A function that tests a mask before it indexes (`(s && 136) === 0`) checks its parameters and the length of its lists at the start and then runs without checks (chess -14 %). `if abs(w) < c: { leave }` makes a later division by `w` free of its zero test.
* **Objects.** A dead object of a class whose constructor sets every field is kept, one per class and thread, and filled again for the next object: its lists keep their memory (twenty48 -28 %).
* **Library calls.** A call into a module is resolved once per place in the program, and `read`, `write`, `close` of a file no longer go through the VM's method call (topview -18 %).
* **Sets.** A loop that leaves a set alone reads it through a view held in local variables, and a tuple of ints hashes with one multiplication and one addition per element (snake -40 %).
* **Dicts.** `d[k] = d.get(k, 0) + 1` looks the key up once; a deleted key leaves no marker behind, so the snake's body no longer makes look-ups longer (9.3x to 3.7x).

## Text round (31 December, branch speed/x-text)

* A throw of an error object is made in the frame of the thrower (`ys::throw_obj_inl`); sweeper -24 % cycles. A `catch` in the caller needs one frame less to search. bourse gets 2 % more instructions from it (GCC inlines `simulate` differently), measured, not understood.
* `input()` / `input(prompt)` call `ys::input_line` while no task runs (cavern -4 %).
* `for i, t in enumerate(objects)` walks the list itself when every change of it is followed by a return or throw (the VM's list of pairs is a snapshot); the variable names the slot when it is not read in or after the change (cavern -15 % instructions).
* The join of a comprehension is built in `ys::Wr` (pointer, length, room in registers); a function that returns a text gets a twin `<name>__to(ys::Wr &, ...)`; small ints in a made text are written inline. sweeper 1.50x to 1.20-1.27x. Only a join uses the twin; `out += f(x)` does not (the argument can be the text itself).
* What is left in sweeper: the cells are objects (a pointer chase per cell, 11 % of the cycles on one load), the hand version has a flat array.

## Did not work

* Storing the unions of tarn directly in the list: no gain, the hand version also uses `std::variant`. The copies were the cost.
* Cheap call frames without a depth count in the leaf functions: at most 15 % on glimmer, 4 % on ydb, nothing elsewhere; not worth a second counting rule.
* `-O2`, `-fno-plt`, `max-inline-insns-auto=30`, growth limits of 200 and 400: no gain or a loss.
* A faster hit path of the call memo, and hand-inlined arithmetic in the twenty48 heuristic: under 4 %.
* A view instead of the copy of `partners` in ydb: it changes which elements carry the const mark.

* Frame-free twins of call clusters (functions below a hot function without recursion, one test at the entry: free levels and stack room; the callees of a twin are twins; hooks, destructors, lambdas, spawn and function values keep a function out). Built and sound, but glimmer gains 0.7 % cycles (5783 M to 5729 M, instructions 9477 M to 9422 M), ledger and ydb nothing, bourse and chess have no cluster. The hot small functions of glimmer were already cheap; what costs is the frame of the recursive `Tree::hit` and `Scene::color_`: no frame at all anywhere is 5100 M (-12.8 %). The cost sits in the destructor of `ys::Frame` (a cleanup on every exception edge keeps the count in memory), which a cluster cannot take away from a recursive function.

* The call frame without a destructor (a function gives its level back only on its normal ways out, the one that catches puts the count back), measured on the emitted C++ of glimmer: a wrapper form (`FrameND` plus `++frames_left` before the return) is 0 % to +2 % in cycles and +0.7 % in instructions; the upper bound (the count and the stack test kept, the destructor empty, depth limit 5,000,000 so the drift cannot trip) is -1.9 % cycles, -2.8 % instructions. Under the 3 % line, not built. Where the 10 % of the frames sit (glimmer, same machine): the count alone -5.6 %, the stack test alone -6.9 %, both gone -8.3 %; every Frame of the non-recursive hot functions (Vec, Ray, Box, Sphere, Plane, Triangle, color_at) as a bare `leaf_check` -6.2 %.

## What is in the way

* **twenty48**: solved on 1 Jan by writing the app with `stack_array` (see the last section); a `list[list[int]]` board still costs five blocks of memory per board, and the compiler does not retype such code by itself.
* **snake**: 88 % of the time is the search for free cells. The hand version marks cells in a byte grid and keeps a free cell as one number of 4 bytes; the program asks for a list of points of 16 bytes, 16 MB per meal. The hand version with whole points in its list takes 1.87x of its own time, so 1.2x is not reachable by the compiler. Measured, not built: a byte filter in front of the look-up (6 to 16 % fewer cycles), and stores that go past the caches for lists above 12 MB (another 20 %).
* **logmill**: PCRE2 does the matching; the hand version has a scanner written for this one format. Its wall time is 3.1x (0.88 s against 0.28 s): the hand version runs on several cores, while the tasks of the native program talk through channels and stay on one.
* **glimmer**: `Hit | None` is returned through memory, divisions keep their zero check. **sweeper**: 42 % is the text of the board.

## Traps found on the way

* The limit for inlining depends on the whole program: a change in one function can slow down another. Compare all apps, not only the one worked on.
* `-fno-lto` next to `-flto=auto` breaks the link; GCC's parallel link writes a makefile and fails for a program name with a line break (`ymm -t` leaves it out then).
* `std::string(1, c)` and `std::string("x", 1)` are calls into the library; building a one-letter text in place is several times faster.
* Two different variables in the `return` statements of a function lose the return slot: the list is copied.

## 31 December: numbers (ledger, tarn, wordle, glimmer)

Instructions and cycles against the hand version, same machine, base dc3ad0d0 against this branch: ledger 1.79x/1.54x to 1.52x/1.35x (small bigint as a tagged `I`, captured values read in place),
tarn 1.59x to 1.56x (`int_v`), wordle 1.46x to 1.26x (enum / global constant / short-loop ranges), glimmer 1.47x to 1.37x (`int_v`, `OptBox`). Not done: the pair guard for `ops[at * 2]` and
`ops[at * 2 + 1]` (tarn), the inline `whole(a op b)` (tarn), the small-int dict (wordle).

* **Did not pay:** skipping the variant destructor when a cell is freed (`cell_kill`): GCC already switches on the index there; instructions equal.
* **Index facts (tarn):** after `let op := ops[at * 2]` the field `at` is below 2^39 in size, so `ops[at * 2 + 1]` and `at++` in the next plain statements need no overflow test (`ixFacts`; only `let`s of scalars that run no code keep them, the first read keeps its test). tarn 3032 M to 2887 M instructions, cycles -1 % to -3 % (noisy); no other app's C++ changes. Not done: `ys::wo(f, "at")` of that `at++` (needs a proof that `f` is not const), the pair guard `(uint64)at < size / 2` (-3 % alone), `steps++` (no proof), the inline `whole(a op b)` (about 2 % of the instructions, shape too narrow).
* **Trap:** an inline tag test at every `big_free` site moved sudoku by 9 % in cycles with identical C++ (+0.4 % instructions). Only `IT`, `IOwn` and `drop` test inline now.

## 31 December: grids (twenty48, branch speed/z-flatgrid)

* **Integer accumulator** (`Emitter::intAccumulators`): a float local that starts at `0.0` and is changed only by `x += n` / `x -= n` with an int `n` is an `int64_t`; every read is `(double)x`. Proof: each such statement sits only under `for` loops over literal ranges (a `while`, a C-style `for` or a loop over a list spoils it), the range analysis gives the largest `|n|` (`Facts::term`), and the sum of `|n|` times the turns of the loops around it is below 2**52. Then every partial sum is an integer a double holds exactly, so the double sum equals the int sum; a sum of 0 is `+0.0` both ways. The conversion is at the read, so a handler of the same function sees the partial sum. Not applied when the name is also assigned, passed as `@x`, captured or read in any other way than as an operand, a built-in argument, a `let` or `return` value. twenty48 instructions 3656 M to 3539 M (-3.2 %), cycles about -5 %. Test: `int_accumulator`.
* **Did not pay alone:** the inline of the `depth == 0` leaf of a recursive call (1.6 % fewer instructions, cycles inside the noise); no unroll pragma on the outer loop (alone +6 % instructions, as measured before). Both were measured by editing the emitted C++ of the current state.
* **Not done: rows of a `list[list[T]]` in one block.** Needs a program-wide proof that no row is ever seen under a second name (`[row, row]`, `append(y[0])`, `let r = g[i]` then a change, a row given to a non-const parameter), that grids that are copied by `let g := self.cells` are not written while the copy lives (effects of the callees), and rows of different length (the constructor of Grid takes any list). Every grid use then needs a flat form in the emitter (index, length, loops over rows, comprehension, `append`, `===`, display, `deep`, `fwalk`, `bulk`, Spare), which is a new kind next to `K::G` with about 200 places that look at `K::G`. Not started in this round.

## 31 December: records (ydb, logmill; branch speed/n2-records)

Where logmill's gap sits (callgrind, `report FILE alone`, 30,000 lines, 4,200 instructions per line in `count`): PCRE2 itself is 55 % of that (the JIT code about 1,030 per line, `pcre2_jit_match` wrapper 230 per call, two calls per line: the search and the `clean` replace), `int(m[k])` 290, the split of the file 750. Hand version: a scanner, about 400 per line. `make` is not part of the gap (native 1.02 G instructions / 463 M cycles, hand 1.33 G / 486 M).

* **Done (run time, no emitter change, so no app's C++ changes):** `split` with a one-byte separator finds it with `memchr` (the byte loop was 750 instructions per 85-byte line): race 5936 M to 5761 M instructions (-2.9 %), `report FILE alone` -8 %. A text cell (`Cp<std::string>`) met by a deep copy that crosses a task is copied without the memo (a text cell never changes and holds no other cell, so a second copy cannot be told from a shared one; the memo was a hash insert per line in `Task.map` / `spawn` of a `list[str]`): race 5761 M to 5597 M (-2.8 %), `piped` -5 %. Tests: `split_memchr_edges`, `task_text_cells_copied`.
* **Did not pay:** the plain-`$`-free path of `replaceCode` without the span vector (-0.6 % instructions: the cost was the second PCRE call, not the vector); `Entry`'s constructor taking its texts by value and moving them (instructions +7 %, GCC inlined `parse` differently; cycles inside the noise); a char instead of a one-letter string for `ydb`'s `is_alnum` / `is_digit` in the tokenizer (-0.7 % instructions).
* **Not done:** a regex compiled at transpile time into a scanner (the one change that closes logmill: PCRE is about 27 % of the cycles of the whole race, the rest of the gap is spread over the string copies of the `Entry` and the dict look-ups); views for tokens in ydb (needs the proof that the text lives on, `tokenize` takes `sql` by value for a `const` parameter, the reason was not found); the one core of the native tasks was not reproduced (user time 0.36 s over wall 0.21 s in `mapped`).

## 1 January: Regex patterns known at compile time become scanners (branch speed/regex-scan)

First measured by hand: logmill's two patterns as a hand-written scanner in the emitted C++, whole race (`race 300000 7`): 5635 M to 4416 M instructions (-22 %), cycles 3200 M to 2605 M (-19 %); the hand version 3541 M / 2069 M. Then built: `src/transpiler/strict_emit_rxscan.cpp` reads a pattern that is a literal or a global `let const` text and writes a C++ struct (`first`, `at`, `groups`, `bol`); `ylt::rxFind` and friends (`include/ylang/lib_typed.hpp`) run it for `Regex.match / search / find_all / find_iter / replace` and the in-place `let const m := Regex.search(...)`. A pattern outside the class keeps PCRE2, silently (`YMM_NO_RXSCAN=1` turns the scanners off, for tests). Accepted: `[^] items [$]`, an item is one byte (literal, escape, `.`, `\d \D \s \S \w \W`, `[...]`) with greedy `* + ? {n} {n,} {n,m}`, or a group `( )` / `(?: )` of alternatives with no quantifier or `?`; the pattern cannot match the empty text; every loop must have a class disjoint from what can follow it, an optional group must start with a byte nothing after it starts with (and something must follow it), alternatives must start with different bytes. No flags, lookaround, backreference, lazy / possessive, named group, more than 15 groups, byte over 0x7e. Then the first path PCRE2 takes is the only one that can succeed, so the scan never goes back. `replace` with a `$` in the replacement text calls the library (it expands `$1`, `$&`).

| app (heavy case) | before: instructions / cycles | after | hand | native / hand after (instr / cycles) |
|---|---|---|---|---|
| logmill `race 300000 7` | 5631 M / 3068 M (1.59x / 1.51x) | 4591 M / 2529 M | 3540 M / 2033 M | 1.30x / 1.24x |
| ledger `bench 60000 7` | 3131 M / 1591 M | 3082 M / 1594 M | 2479 M / 1394 M | 1.24x / 1.14x |

Best of 8 runs, same machine, `perf stat -e instructions:u,cycles:u`. Output equal to the hand version for both. Only 3 of ledger's 15 patterns are in the class (`\d{4}`, `^(\d{4})[-/](\d{1,2})$`, `([\w-]+):([^,]*)`): the others have a loop whose class overlaps what follows (`^(\S+) *= *(.+)$`: `\S` contains `=`), lazy loops or optional groups before a nullable tail, and need a backtracking engine. Proof: `scripts/rxscan_diff.py` makes random patterns and texts (matches, matches with junk, one-byte changes, truncations, NUL, `\n` at the end, bytes over 0x7f, long runs), builds them natively with the scanners, natively with PCRE2 only, and on the VM, and compares the three outputs: 3500 candidates, 1113 accepted, 1212 patterns in 13 programs, 41,208 (pattern, text) pairs, every pair through 7 calls: 0 differences (seed 7); a second run (seed 21, 40 texts): 1121 accepted, 1221 patterns, 53,724 pairs, 0 differences. Found on the way (before it ran clean): a `"` in the comment above a scanner made `lowerStmtExprs` read the rest of the file as a literal (the comment shows quotes as `~` now); a literal byte below 0x20 (from `\n`) in a scanner's string literal (it is written in octal now). What is left of logmill's gap is not regex: `parse` 26 % of the cycles (the scanner is in it), `Stats::count`, the `tx_fill` / `ys::text` of the report, `bi_int_grp`, the string copies of `Entry`. Not done: counted loops over `.`-like classes with a lookahead of two bytes (the class of a loop and the byte after it may overlap when the byte after is fixed and the loop gives one back: `(.+)\.log`), `Regex.span / count / split / named / replace_with` (still PCRE2), case-insensitive classes, patterns built at run time.

## 31 December: flat grid, measured by hand-edited C++ (branch speed/n1-flatgrid, no compiler change)

Base 50cde52d, twenty48 `auto 3 1`, emitted C++ edited by hand, compiled with the flags of `ymm -t`, outputs equal (md5). The machine was shared, so cycles are good only as ratios inside one quiet minute.

| variant | instructions | cycles | vs base |
|---|---|---|---|
| base (emitted today) | 3539 M | 1348 M | 1.00 |
| hand version | 1296 M | 441 M | 0.37 |
| A: field `cells` is `std::array<int64_t,16>`; moved/transpose/slide still build lists, boards converted at the edges | 2653 M | 1020 M | -25 % / -24 % |
| C: field is one block that holds any shape (header with row ends, checked `at(r, c)`), same edges | 2906 M | 1156 M | -18 % / -14 % |
| B: A, and `moved` on `std::array` too (no `slide` list) | 1940 M | 661 M | -45 % / -51 % |

Where the base spends time (perf): `heuristic` 39 %, `refill` (board copy, already in place) 18 %, `moved` 17 %, `expect` 15 %, `new` / `~Grid` / `new_Grid` 7 %.

* The gain is there only when the locals are flat too (B). The field alone is -25 % with a fixed 4 x 4 shape and -14 % to -18 % when the block must keep any shape (ragged rows are legal in the VM; `Grid()` takes any list): under the 20 % line. Even B is about 1.5x of the hand version, so 1.2x is out of reach by storage alone (left: `ys::Frame`, the `free_cells` list of tuples in cells, `deep`/`Spare`).
* The fixed-shape form needs a shape proof the program does not give. `stackFields` (analysis.cpp) already retypes a fixed-length list field to `stack_array`, and the matrix `stack_array[stack_array[T, M], N]` exists, but the grid of twenty48 reaches the constructor as `out`: rows made by `slide` (`while length(out) < 4: append(0)`), appended in a loop, then `transpose(out)`. Its shape is 4 x 4 only through list lengths after loops with appends and a padding loop. The emitter has no list-length analysis (`fieldLenStable` says only "not resized").
* A ragged-capable block (C) is sound without a shape proof but does not pay alone, and it needs the row-alias proof (`[row, row]`, `append(y[0])`, `let r = g[i]` then a change, `for @row`, a row to a non-const parameter) and a new storage kind next to `K::G` in about 200 places.
* Not built. What would pay: a list-length analysis (length interval of a local list through `append` in counted loops, padding loops, comprehensions over constant ranges, `reversed`, results of small functions), then a retype of every grid of one flow (field, constructor parameter, results, locals) to the existing matrix `stack_array`. That is variant B and should be a task of its own.

### Variant B written in y-- (stack_array matrix), measured with today's emitter

`apps/twenty48/experiments/main_stack_array.ymm` is twenty48 with `stack_array[stack_array[int, 4], 4]` for the field, the constructor parameter, `moved` (arrays `g`, `out`, `row`, `line`; `slide` fills `line` and returns the points) and no `transpose`/`list`. Same output as `src/main.ymm` on the VM and native (`auto 2 5 150`, `auto 1 9 300`, `auto 3 1` native, `keys.txt`). Native, same flags: **1032 M cycles / 1644 M instructions against 2166 M / 3539 M for `src/main.ymm`** (-52 % / -54 %), hand version 442 M..718 M / 1296 M (the machine was busy): about 1.27x of the hand version in instructions. So the existing emitter already makes B once the types are fixed arrays; what is missing is only the automatic retype of `list[list[int]]` code into that form.
What the retype has to rewrite (each is an idiom of this program, not of the emitter): `out.append(...)` in a loop over 4 rows and `while length(out) < 4: append(0)` become stores at an index; `tuple[list[int], int]` results (a stack_array is not a tuple element, S0069) become an out parameter; `row.reversed()`, `[... for r in 0..4]` comprehensions and `for const row in g` give arrays; the field must be copied with `$` (a const `self` makes `let g = self.cells` const in the VM but not natively: a difference between VM and native for stack_array found on the way, 50cde52d).
Not built here: it needs (1) the interval of the length of every list in the flow (appends in loops over a known number of turns, padding loops, results of calls, parameters with the same shape at every call site) and (2) the rewrite above. The alternative that costs nothing in the compiler is to write the app with `stack_array` (the language has it for this).
What separates B (1940 M instr / 661 M cycles) from the hand version (1296 M / 441 M), not measured separately, the profile is one inlined `expect`: the call frame (`ys::Frame`: count and stack test) in `expect`, `moved`, `heuristic`; overflow-checked `+` and `*` (`addk`, `mulk`) where the hand version uses plain ints; `free_cells` builds a list of tuples (one counted cell per free cell) and the hand version an int array; `dir` is compared as a text on every `moved`; each child board is a counted object from `ys::Spare`. None of these was tried alone.

## 1 January: glimmer, tarn, wordle (branch speed/three-apps, base bc32152b, no compiler change)

Same method as above (emitted C++ compiled with the flags of `ymm -t`, best of 3-5, `perf stat` on user cycles / instructions). Native / hand:

| app | instructions | cycles |
|---|---|---|
| wordle | 397 M / 391 M = 1.01x | 236 M / 211 M = 1.12x (0.050 s runs: the 1.35x of the table was noise or an older state) |
| tarn | 2887 M / 1926 M = 1.50x | 1022-1087 M / 736-759 M = 1.38-1.45x |
| glimmer | 9477 M / 6909 M = 1.37x | 5830 M / 4113 M = 1.42x |

wordle is inside 1.2x. Where tarn and glimmer stand (perf, instructions:u):
* **glimmer**: `Tree::hit` (met test plus the loops) is 5.4 G of ours against 5.15 G for the hand `Tree::hit` that has the shape tests inlined; the loop code is the same divisions and min/max. The rest of the gap is calls the hand version does not make: `Sphere::hit` 0.9 G (about 42 M calls, 21 instructions each, of which about 8 are `ys::Frame` and the prologue), `Plane::hit` 0.43 G, `Triangle::hit` 0.30 G, `Scene::first_hit` 0.32 G, `Scene::row` 0.27 G, and the start-up of `import Raylib` / `Hash` (156 M instructions, 1.6 %, 1.9 % of the cycles; the hand version has none of it). `Vec`, `Hit`, `Box` are already held by value (storage A), so no allocation is left in the hit tests.
* **tarn**: `Machine::loop` is 1.70 G instructions against 1.13 G; half of its instructions are the head of the loop (about 50 per step: `steps` with overflow test, `f->code->ops/lines` size tests, the const bit of `f`, jump table). The hand version has no checks there.

Measured on edited emitted C++, **did not pay** (do not try again):
* tarn, one test for `ops[at*2]`, `ops[at*2+1]`, `lines[at]` (`(uint64)at < ops.size()/2 && at < lines.size()`, slow path keeps the original code): 2886.5 M to 2884.9 M instructions, cycles inside the noise. GCC already merges the three tests after `ixFacts`.
* glimmer, devirtualise `s->hit(...)` in `Tree::hit` and `Scene::first_hit` by a chain of `typeid(*p) == typeid(Sphere)` ... with qualified non-virtual calls: 9477 M to 10092 M instructions (+6.5 %), cycles +9 %. The type tests cost more than the indirect call saves and GCC did not inline the targets.
* Not built, estimated from the earlier measurements above: `steps++` of a field with the counter rule (one `jo` of about 85 instructions per step, about 1 %); a frame that tests `frames_left > K` for a cluster of known depth K and does not count (about 2 %, glimmer, the leaf calls are virtual so twins cannot take them).

Nothing reaches the 4 % line with a proof the compiler can make, so the emitter and the run time are unchanged in this branch.
* **glimmer, `Sphere::hit` inlined by force** (the call target compared with `&Sphere::hit`, then an `always_inline` twin in the loop of `Tree::hit`; a second variant also in `Scene::first_hit`, a third without the frame guard in the twin): instructions 9476 M to 9706 M / 9726 M / 9692 M, cycles 5880 M to 5926-6005 M. Did not pay in any form. By function the cycles above the hand version are: `Tree::hit` itself 360 M, `Sphere::hit` 470 M, `first_hit` + `row` + `Plane::hit` + `Triangle::hit` 530 M, start-up of the library modules about 300 M; `color` is equal. No single cause is left.

## 1 January: twenty48 and chess use the language's fixed arrays (an app change, not a compiler gain)

The owner allowed the two apps to be written with `stack_array`, as the hand versions use fixed arrays. **The numbers below come from the changed apps, not from a better compiler**: do not compare them with the rows above as if the emitter had improved. Same flags as above (the emitted C++ compiled as `ymm -t` does), heavy cases, best of 12 to 20 runs on a machine at load 10; same output as the hand version for every case file, on the VM and natively.

| app | instructions native / hand, before | after | cycles native / hand, before | after |
|---|---|---|---|---|
| twenty48 (`auto 3 1`) | 3538 M / 1296 M = 2.73x | 1297 M / 1296 M = 1.00x | 1278 M / 442 M = 2.9x | 486 M / 442 M = 1.10x |
| chess (`heavy.txt`) | 4923 M / 4278 M = 1.15x | 4790 M / 4278 M = 1.12x | 2075 M / 1518 M = 1.37x | 1730 M / 1518 M = 1.14x |

* **twenty48** (172 to 192 lines): the board is `stack_array[stack_array[int, 4], 4]` (field, constructor, `moved` with arrays `g`, `out`, `row`, `line`, no `transpose`), a move is an int (index into `KEYS`) and not a text compared on every move, the free cells are `list[int]` (`row * 4 + column`) instead of tuples, and `expect` keeps **one** child board per chance node (a tile is put on it and taken off) instead of one object per cell and tile; the leaves count the empty cells in a loop and do not build a list. The first step alone (board only) gave 3538 M to 1766 M instructions, the child board 1524 M, the loop over the cells 1298 M. `log2i` stays the shift loop: the emitter turns it into a count of leading zeros; `v.bit_length() - 1` was 90 times slower before this change (a method call by name; now plain C++ but without a known range, so the sums stay big-int safe and the heuristic is slower: 2022 M).
* **chess**: `cells` (128), `kings`, `bishops`, `killers`, the step tables, the piece values and the castle masks are `stack_array[int, N]` (line count unchanged). The gain is small because the list version already had its index checks proven; what is left is one object per move (`Undo`) and the lists of moves (the hand version also uses `std::vector<int>` for them).
* **Compiler changes made on the way (each with a test in `tests/strict/native`)**: a constant `stack_array[int, N]` at the top level (`let const KNIGHT_STEPS: stack_array[int, 8] = [...]`) was a runtime-initialised global with no known range, so every `sq + d` over it was a big-int sum and each index a call into the library (chess 8169 M instructions, +66 %); it is now a `constexpr` table like a constant list (`sa_global_table`). `int.bit_length()` is plain C++ (`int_bit_length`).
* Other apps (hand version has a fixed array, the y-- version a list or dict of constant size; not changed): **wordle** (`marks: list[Mark]` of 5 against `std::array<Mark, 5>`, the letter counts `dict[str, int]` against `std::array<int, 256>`, the feedback buckets `dict[int, int]` against `std::array<int, 243>`: the likely gain is the largest here, the dicts being the cost); **snake** (`STEP_X` / `STEP_Y` are `list[int]` of 4 against `int[4]`: already constant tables, about nothing); **logmill** (`hours: list[int]` of 24 against `int64_t[24]`, one add per line: small); **sweeper** (`numbers` of 4, read once: nothing). sudoku, glimmer (`vec.ymm`) already use `stack_array`; the hash tables of the hand versions of ledger and glimmer have no counterpart in the y-- source.
