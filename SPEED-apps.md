# Speed of the strict native backend on the apps

The goal is 1.2x of handwritten C++ for every app in `apps/`. Each app has a hand version (`apps/<name>/hand/`) that prints the same output.

Cycles of the heavy case, native / hand, best of three runs on a quiet machine. "Same flags": both sides built with the flags of `ymm -t`. "Plain -O3": the hand version built with `-O3` only. That column is from the first run of the day, tarn excepted. The instructions of chess, twenty48 and logmill were counted again in the afternoon (e711f2ee, after the range analysis); the other counts moved by 0.07 or less, and the wall times (load about 5) gave the same order: twenty48 4.6x, snake 3.8x, glimmer 1.9x, logmill 1.9x. The hand version of cavern varies by 10 % from run to run.

| app | instructions, 29 Dec | instructions, 30 Dec | cycles, 30 Dec | cycles against plain `-O3` | what is left |
|---|---|---|---|---|---|
| bourse | 2.74x | 2.20x | 0.46x | 0.45x | nothing (the hand version uses a slower ordered map) |
| sudoku | 1.51x | 1.41x | 0.84x | 0.85x | nothing |
| calc | 0.83x | 0.80x | 1.03x | 1.03x | nothing |
| cavern | 1.89x | 1.55x | 1.25x | 1.42x | the text of the screen |
| topview | not measured | 1.07x | 1.41x | 1.46x | 15 % is opening, reading and closing 15,000 files through the VM library; the rest is flat |
| chess | 2.35x | 1.55x | 1.51x | 1.44x | `attacked` (30 %): the squares are not known to be inside the board |
| wordle | 3.66x | 1.63x | 1.51x | 1.48x | bounds checks on strings in counted loops |
| sweeper | 3.20x | 1.43x | 1.63x | 1.87x | the text of the board (40 %) |
| ydb | 2.87x | 1.59x | 1.60x | 1.30x | `round`, `typeof` and file writes through the VM |
| ledger | 4.70x | 1.82x | 1.66x | 1.63x | flat profile, no single cause |
| glimmer | 3.18x | 1.59x | 1.77x | 1.73x | `Tree::hit` (47 %): reference counts of the nodes on the way down |
| logmill | 4.95x | 2.16x | 1.92x | 1.79x | PCRE2 itself, and the pieces of a line that are copied |
| tarn | 3.78x | 1.61x | 1.43x | 1.13x | every value on the stack has a counted cell of its own |
| snake | 5.42x | 2.49x | 4.04x | 3.59x | searching a set of points (the hand version keeps a byte per square) |
| twenty48 | 8.44x | 3.72x | 5.20x | 5.26x | five blocks of memory per 4 x 4 board (the hand version keeps the board in one) |

## What moved the numbers on 30 December

* **Compiler flags.** GCC stops inlining when a program has grown by 40 % (`inline-unit-growth`); that limit was hit 959 times in glimmer. `ymm -t` now passes `--param=early-inlining-insns=60 --param=inline-unit-growth=100`: about 9 % fewer cycles over the 15 apps, up to 23 % (tarn). With `-flto=auto` GCC compiles the parts of a program side by side, so big programs also build faster (ydb 18.2 s to 13.3 s). The binaries grow (ydb 1.05 MB to 1.8 MB).
* **Memory.** An allocator for blocks up to 512 bytes (`ys::slab`) sits behind `operator new` of a native program on Linux.
* **Texts.** f-strings and `a + b + c` are built in one pass; `split` builds the list itself; `s.split(sep)[k]` makes only that piece; a loop over texts or tuples holds the element instead of copying it.
* **Values in lists.** A text, tuple or union in a list sits in a counted cell that never changes. `ys.append(xs[i])` now shares that cell instead of copying the value into a new one, `let v = xs[i]` and `let v = xs.pop()` name the value inside the cell when nothing changes `v`, and a value made by a call is built inside its cell (tarn 2.50x to 1.43x).
* **Loops.** Every `enumerate(xs)` walks the list by index; lists filled by loops make room once; a loop names its row as long as the body does not change it; loops over a grid may call functions that store nothing and still lose their bounds checks.
* **Numbers.** Big integers up to 128 bits are plain numbers and no VM values (ledger 2.5x to 1.8x). Constant tables are fixed arrays. Value ranges know shifts, masks, `min`, `max`, `abs` and the results of small functions.
* **Calls.** The number of open calls is counted down from the limit, and both tests at the start of a function (count, free stack) end in a function that never returns: a slow path that can return makes the compiler save registers in every call. The stack protector is off (`-fno-stack-protector`, in the hand versions too). glimmer -11 % cycles, the other apps between -4 % and +2 %.
* **Dicts.** `d[k] = d.get(k, 0) + 1` looks the key up once; a deleted key leaves no marker behind, so the snake's body no longer makes look-ups longer (9.3x to 3.7x).

## Did not work

* Storing the unions of tarn directly in the list: no gain, the hand version also uses `std::variant`. The copies were the cost.
* Cheap call frames without a depth count in the leaf functions: at most 15 % on glimmer, 4 % on ydb, nothing elsewhere; not worth a second counting rule.
* `-O2`, `-fno-plt`, `max-inline-insns-auto=30`, growth limits of 200 and 400: no gain or a loss.
* A faster hit path of the call memo, and hand-inlined arithmetic in the twenty48 heuristic: under 4 %.
* A view instead of the copy of `partners` in ydb: it changes which elements carry the const mark.

## What is in the way

* **twenty48**: a grid is `list[list[int]]`, so every board is five blocks of memory; the hand version uses one fixed array. Needs grids stored as one block, where it can be proved that no row is shared and changed (approved, not started).
* **snake**: 92 % of the time is the search for a free cell in a set of points. The hand version marks cells in a byte grid: another data structure, not another compiler.
* **logmill**: PCRE2 does the matching; the hand version has a scanner written for this one format. Its wall time is 3.1x (0.88 s against 0.28 s): the hand version runs on several cores, while the tasks of the native program talk through channels and stay on one.
* **glimmer**: `Hit | None` is returned through memory, divisions keep their zero check. **chess**: `attacked`, a third of the time. **sweeper**: 40 % is the text of the board.

## Traps found on the way

* The limit for inlining depends on the whole program: a change in one function can slow down another. Compare all apps, not only the one worked on.
* `-fno-lto` next to `-flto=auto` breaks the link; GCC's parallel link writes a makefile and fails for a program name with a line break (`ymm -t` leaves it out then).
* `std::string(1, c)` and `std::string("x", 1)` are calls into the library; building a one-letter text in place is several times faster.
* Two different variables in the `return` statements of a function lose the return slot: the list is copied.
