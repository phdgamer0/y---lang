# Speed of the strict native backend on the apps (branch speed/apps-2)

Instruction ratios native / hand, `scripts/app_bench.py --runs 2` (base b7a89d1d, 29 Dec).

| app | before | after | round that moved it |
|---|---:|---:|---|
| wordle | 8.84x | 3.66x | 1 |
| ydb | 8.56x | 2.87x | 3 |
| cavern | 2.71x | 1.89x | 2 |
| bourse | 3.42x | 2.74x | 4 |
| twenty48 | 8.44x | 8.44x | none |
| snake | 5.42x | 5.42x | none |
| logmill | 4.95x | 4.95x | none |
| ledger | 4.70x | 4.70x | none |
| tarn | 3.77x | 3.78x | none |
| sweeper | 3.20x | 3.20x | none |
| glimmer | 3.18x | 3.18x | none |
| chess | 2.35x | 2.35x | none |
| sudoku | 1.51x | 1.51x | none |
| calc | 0.83x | 0.83x | none |

## Done

1. A local `dict[str, scalar]` that only `d[s[i]] = v` and `d.get(s[i], dflt)` touch is a table of bytes (`ys::ChDict`). The analysis (`chDictLocals`) and the emitter must agree: any other use of such a dict is `unsup`.
2. A non-const loop variable over a list of objects is the slot of the list when the body never rebinds it and the existing stability proof holds (`loopElemStable`).
3. `let x := y` (list, y const) followed by an `if` that assigns x on some path: y is copied only on the other paths (`sinkInits`, a tree rewrite before the analyses).
4. `sum([int comprehension])` that built a plain vector uses the methods layer, not the VM bridge.

## Did not work

- A faster CallMemo hit path (`find_slow`, noinline): under 1% on twenty48.
- Hand-inlining the IT arithmetic in the twenty48 heuristic: 3.7% fewer instructions, not worth the emitter work.
- A view alias for ydb `partners` instead of the lazy copy: const tagging of the elements changes meaning; dropped.
- sum of a float comprehension through the methods layer: the VM's sum of an empty comprehension is the int 0, a plain double sum gives 0.0. Left on the bridge.

## What is in the way (measured)

- twenty48: `list[list[int]]` copies are 9 allocations per Grid, memoised `log2i` is 21%, malloc/free 15%. Needs flat 2D arrays or value types.
- snake: `__drop_food` builds up to 1M `Point` objects (55%, vector dtor 28%). Needs unboxed value objects (SPEED-objects step 5).
- wordle: `score` 48%; a stack array for the `[x]*N` local list gave 15% in a hand experiment. Rest is the `$self.words` copy and malloc.
- tarn: `ys::Cp<variant>` list elements.
- logmill, ledger: flat profiles (malloc, bigint through the VM bridge, regex, strings).
- glimmer: Vec allocation and refcounts. chess: `attacked` copies with IT adds. sudoku: Frame, checked `ys::at`.

## After the review

* The table of bytes takes a key of any shape that is one character (`d[w[j]]` with `w` a list element, a call's result, a dict's value): the first version refused such programs natively.
* The delayed copy (`let x := y`, then an `if`) is only made for a list of numbers, or when x is only assigned, measured and looped over with `for const`: for a const list of lists or objects
  the rewrite hid the `let` that marks the elements const, and a write through the result reached the caller's list (the VM raises ConstError).
