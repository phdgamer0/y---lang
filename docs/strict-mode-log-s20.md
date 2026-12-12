# Strict mode, stage S20

Branch `strict/s20` from `bced017`. Items 3, 4 and 5 are not done; item 1 and 2 are partly done.

## Verdicts

| item | verdict | native count after |
|---|---|---|
| 1. references that can die, natively | PARTLY: references `@l[i]` into a local list of int / float / bool and `@d[k]` into a local dict with int / float / bool values (shrink, reorder, rebind, delete, dict key removal). Not: dead reads in arithmetic, `@s[i]` of strings and tuples, `@l` of a whole list that dies, `return @local`, `delete x`, references to fields | 1,505 -> 1,563 |
| 2. reference loops | PARTLY: `for k, @v in d` (local dict, scalar values, body does not mention d) and `for @a, @b in xs, ys` (local scalar lists, body does not mention them). Not: loops over strings, sets, tuples, lists the body mentions, lists of lists, objects | 1,563 -> 1,574 |
| 3. destructors, `range` values, `__copy__` | NOT DONE (no time; each needs a new emitter kind and VM probing) | 1,574 |
| 4. unions of related classes, union dict keys / set elements | NOT DONE (same reason) | 1,574 |
| 5. D81 `list[bigint]` comprehension | NOT DONE (reason below) | 1,574 |
| 6a. old backend: nested overload, nested chain | DONE (with one limit, below) | |
| 6b. `-0.0` fold | DONE | |
| 6c. `transpile_check.py` default `-j 4` | DONE | |

## 1. References that can die

Where the old rule held (a local list of scalars that the function never changes) the reference stays a C++ reference (`T &q = l[i]`), as before: no cost.
New (`listBumps`, `elemERef` in `src/transpiler/strict_emit.cpp`, `ys::LCore / LG / LDetach / ERef / DRef` in `include/ylang/strict_rt.hpp`):

* A local list or dict (declared by a `let` whose value is fresh: a literal, call, method call or comprehension) that has `@l[i]` references and is also appended to,
  shrunk, reordered, rebound or copied gets a core `ys::LG<V> v_l_g` (`shared_ptr<LCore<V>>`: pointer to the container, generation `g`, an owner for a detached old list).
* A reference is `ys::ERef<V>{core, index, core->g}` (list) or `ys::DRef<V>{core, key, core->g}` (dict). `ok()` is "generation unchanged and the slot exists", the same
  test as `ListRefObject::get_ptr` / `DictRefObject::get_ptr`; a dead one reads `NoType` and a write is dropped. Cost: a `shared_ptr` copy at creation, one compare per read.
* The generation is bumped (`++v_l_g->g` after the statement) by every in-place list method except `append`, `extend`, `fill` (probed in the VM, `unique` and `sort` bump even
  when nothing changes), by `delete l[i]`, a slice store; for a dict by `delete d[k]`, `pop`, `clear` (not `update`, `merge`, `get_or_insert`, `d[k] = v`).
* `l = x` and `l += x` make a NEW list in the VM (the reference keeps the old one, alive for good: probed). Native: `{ ys::LDetach d_(l); l = x; d_.commit(core, l); }` copies the old
  container into the core's owner and gives the variable a fresh core, after the right-hand side ran (an error leaves everything as it was). Same for dicts (`d = {...}`).
* The checker's hole this closes: `delete l[i]` of a scalar list had no native form at all (now `ys::ldel`, the VM's text `Cannot delete index N: the list has M elements`).
* A reference that can die may only be mentioned as an argument of `println` / `print` / `typeof`, or as the target of `q = v` (a plain store). Any other mention (`q + 1`, `let c = q`)
  makes the whole reference refused, because a dead one raises an error whose text depends on the operation (`Unsupported operand types for +: NoType and int()`).
  This is the main thing left of item 1: 2 programs of the 52 (`dead_arith`, `d1`) and a few of the others.
* The list may be mentioned only as an index base, a `println` / `print` / `length` argument, a receiver of a built-in method, `l = x`, `l += x`, the operand of `+` / `*`,
  or the value of a copying `let t = l` / `let t = $l`. Any other mention (passed to a function, stored in a list, a lambda or nested function anywhere in the function)
  means the old refusal.
* Statements that bump the generation must be simple statements (expression, let, assign, delete); a bump inside an `if` condition, a loop header or a `return` refuses.
  A bumping statement that also mentions the reference refuses (the VM's order inside one statement is not matched).

Result: of the 52 programs refused as "reference into a list that the function changes, passes on or reassigns" 43 are native now; of 126 rows with any reference reason (many are deliberate error tests) 13 more are native.
`typeof` of a dead scalar reference says `NoType`, a live one `integer` / `float` / `boolean`.

Cost: none when nothing dies (the old C++ reference is kept). A reference of the new kind is an `ERef` (24 bytes with a `shared_ptr` refcount bump at creation). Benchmarks below.

## 2. Reference loops

* `for k, @v in d` over a local dict (not global, not boxed, never reassigned, not mentioned by the body) with int / float / bool values: `T &v = ys::dat(d, key)` inside the
  loop over the snapshot of the pairs. A store that grows an int into a BigInt raises the dict's text (`S_DVALS` / `S_DVALI`), probed.
* `for @a, @b in xs, ys` / `for @a, b in xs, ys`: by index, as the existing several-collection loop, the reference variable being `T &a = xs[i]`; same conditions on the list.
* Refused: the body mentions the collection (13 programs), lists of lists (`for @r in rows`), strings, sets, tuples, `range`, objects, `for @v in d` (keys).

## 6. Small fixes

(a) Old backend. `__y_nested_dup` (`include/ylang/transpiler_runtime.hpp`) now builds an `OverloadObject` for a second nested function of one name with other parameters (the same
definition running again, a loop, replaces its member; the same parameters stay a NameError). A function nested two levels deep gets `fenv->parent = __lam_env` (the enclosing
lambda's base Env) instead of the globals, so it sees the enclosing function's nested functions. Limit: its own siblings at that level are still not visible to each other (only
the whole chain above and itself); the VM sees them. Tests `tests/transpile/s20_nested_overload`, `s20_nested_chain`.
(b) VM. `Chunk::addConstant` (`include/ylang/objects.hpp`) kept one constant for `0.0` and `-0.0`; it now compares the sign of float constants. `let const z = 0.0; println(z * -1)` prints `-0.0`.
Strict native had copied the bug (`zeroSign` in `floatLit`): removed. `tests/strict/native/float_basic.expected` had the old value (`0.0 * -1` printed `0.0`) and moved. New test
`tests/neg_zero_constant_pool`; `tests/transpile_todo/r16_neg_zero_constant_pool.ymm` moved to it. Not changed: unary minus of a float (`-z`, `-0.0`) still gives `0.0` (`OP_NEGATE` computes `0.0 - x` on purpose, comment in `vm.cpp`).
(c) `scripts/transpile_check.py` `-j` default is 4.

## 5. Not done: `list[bigint]` for an overflowing comprehension

The checker would type `[x * 2 for x in l]` as `list[bigint]`; the same expression is assigned to `list[int]` in 5 of the 7 programs, so the checker needs an assignability rule
(`list[bigint]` into `list[int]`, checked per element at run time with the VM's text for that sink) and the emitter a `std::vector<ys::I>` comprehension with a typed sink per
context (typed let, return, argument, print). I did not start; it is a checker, emitter and runtime change of its own.

## Tests added

`tests/strict/native/s20_ref_list_dies`, `s20_ref_dict_dies`, `s20_ref_loops`, `s20_was_h15_dict_ref_loop`, `s20_was_s16_ref_dies` (the last two were `refused/`, now native);
`tests/strict/refused/s20_dead_arith`; `tests/neg_zero_constant_pool`; `tests/transpile/s20_nested_overload`, `s20_nested_chain`; `scripts/strict_fuzz.py --s20` (class `GR`);
`scripts/s20_reasons.sh` (prints the native refusal reason of strict files).

## Checks (release build of the final tree, `-j 4`, one heavy check at a time)

| check | result |
|---|---|
| `tests/run.sh` | 250 passed, 0 failed (start 249; +`neg_zero_constant_pool`) |
| `tests/transpile/run.sh` | 189 + 11 (start 187 + 11; +2 nested tests) |
| `tests/strict/run.sh` | 181 passed, 0 failed (start 182: two refused tests became native tests, one refused test added) |
| `tests/strict/native/run.sh` | all programs pass |
| `strict_manifest_native.py` then `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1574 1039 41 20 471`, 0 verification failures (start `3870 2299 1505 1039 41 20 471`) |
| `strict_native_all.py -j 4` | 1,557 pass; 2 VM-nondeterministic skipped; `ch14/depth3` (prints its stack depth, by nature); `ch01/p5/l3` (100,003 `println`s, 8 MB of C++) is a compiler timeout, also alone at 300 s: not caused by this stage (its C++ has the same statements as before, and 53 bench programs emit byte-identical C++ against a base build), but I did not run it on a base build |
| corpus (`transpile_check`, 3,747 programs here) | `{'vm_skip': 88, 'pass': 3747, 'module': 30, 'by_nature': 5}`, 0 differences (`build/corpus.json`) |
| fuzz, VM against native, seed 4242, 130 asked (`--ymm` drops what is refused) | plain 122 kept / 0 diff, classes 130 / 0, errors 130 / 0, dicts 130 / 0, tuples 130 / 0, s8 130 / 0, s9 128 / 0, s10 130 / 0, s11 128 / 0, s12 130 / 0, s13 130 / 0, s15 71 / 0, s16 130 / 0, s17 121 / 0, s18 130 / 0, s19 130 / 0, **s20 129 kept, 1 cpp_error before the fix below, 129 / 0 after** |
| fuzz `--s20`, seeds 1, 2, 3 x 200 | 195, 197, 196 kept; all pass, 0 differences |

Fuzz found one native hole on the way: `typeof` of a `bool` element alias (`let q: bool = @l[i]`, a `ys::B8 &`) did not compile (`ys::V::of(B8)` missing). Fixed, test `s20_typeof_bool_alias`.
The dicts / tuples differences of the S19 fuzz do not show any more (the copy order fix of the merge).

Counts after each item: after item 1 native 1,563 (+58), after item 2 1,574 (+11); 6a-6c change no count.

## Benchmarks

`strict_bench.py --runs 3 --no-old --no-o0`: no strict emitter output changed for any of the 53 programs of `tests/transpile/bench` (checked by emitting each with the base build `bced017` and
this build: 0 differ), and `strict_rt.hpp` only gained templates, so no existing benchmark moved; I did not time a base build against this one. New benchmarks (instructions of the native binary, -O3):

| program | native time | instructions | what |
|---|---|---|---|
| `refs_elem_plain` | 0.021 s | 185 Mi | 20 M stores through `@l[2]`, list never changed: plain C++ reference |
| `refs_elem_dying` | 0.026 s | 425 Mi | 20 M stores through the same reference, list appended once: `ERef` (liveness check per store) |

Cost of item 1 on a hot reference: about 2.3x the instructions of a plain store, 1.2x the time here (the loop bodies differ, the second also counts `n`). A reference that cannot die costs what it did.
A reference in the new form costs one `shared_ptr` copy when made.

## VM bugs met

* `-z` and `-0.0` (unary minus of a float zero) give `0.0` on purpose (`OP_NEGATE` computes `0.0 - x`, comment in `vm.cpp`); the owner ruled only the folding bug. Not changed.
* The old backend (strict file that falls back) differs from the VM on some `strict_examples/book/ch05` programs that stay refused natively (`const_isconst`, `p6/b34`, `p4/a24`, ...: `transpile_check --strict --native` showed `runtime_diff` instead of `unsupported` for them). Not looked into; the VM is the reference and these programs stay on the old backend.

## Not verified

* The new reference forms were compared with the VM only on the tests above, the book programs and the `--s20` fuzz (about 900 programs); `println` / `print` / `typeof` / `q = v` are the only operations on a reference that can die, so dead reads in arithmetic, comparisons, string interpolation are untested because they are refused.
* The detach on `l = x` copies the old container: a program that rebinds a very large list with references alive pays O(n) once per rebind.
* Reference loops over dicts with `float` / `bool` values were tested in `s20_ref_loops` only for one store each.
* ASan / UBSan runs of the new reference code (`YMM_CHECK_CXXFLAGS=-fsanitize=address,undefined`): not run.
* `ch01/p5/l3` compile timeout (above).

## Commits

See `git log bced017..strict/s20`.
