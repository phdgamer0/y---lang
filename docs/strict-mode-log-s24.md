# Strict mode, stage S24

Branch `strict/s24` from `153b600`. Task: take the reference shapes that S23 left refused, with checked references. Done: items 1 (partly), 3 and 4 (mostly). Not done: item 2 (function returning a reference into an
object field), dict-entry references of other types, references stored in a list, `System.Args` in `main`.

Native count: 1,775 -> 1,811 of 2,299 strict examples. Manifest row `ALL 3870 2299 1,811 ...`.

## What is native now

VM probes: every shape was run on the VM first (`scratchpad` probes, not kept); all are compared by `tests/strict/native/s24_*` and `strict_fuzz.py --s24`.

1. **Reference loop over a list that the body mentions (`for @v in l`, `l` a local list of int / float / bool).** The VM's loop is live (`i < size` at every step) and its variable is the slot `l[i]` of that step (`ListRefObject`
   with the list's generation `gen` captured when the step starts).
   * The body uses `l` only as an index base (read or store), `length` / `println` / `print` argument, `append` / `extend` / `fill` or a non-mutating method (`growSafeBody`): nothing can kill the reference, the
     variable is the expression `(l[i])` (no C++ reference: an append may reallocate the vector). No runtime cost, no counter.
   * The body kills elements (`pop`, `clear`, `sort`, `insert`, `remove`, ... in a simple statement): `l` gets the generation counter of S20 (`listBumps` now counts such a loop as a reference) and the variable is a
     `ys::ERef` made at the top of every step (`{core, i, core->g}`). It may be mentioned only as an argument of `println` / `print` / `typeof` or as the target of `v = x` (a dead one reads NoType, a write is dropped);
     no bumping statement may mention it. Refused with its reason: the body reassigns `l` (`l = [9]`: the loop would run on the old list), arithmetic on a variable that can die.
2. **Function returning an element reference (`return @l[i]` / `return l[i]` of a reference parameter that is a list of scalars) and `let r = f(@l)`.** The function is emitted twice: the value version, and `<name>__slot`
   which returns the checked index (`ys::at_idx`, so an index error comes from the same place). At the call `r` is a `ys::ERef {core of l, slot, gen}`. Conditions: `l` is a local list that has a counter (S20 conditions; the
   argument of such a call counts as a mention that is allowed), the callee mentions its list only as an index, `length` / `println` / `print`, `append` / `extend` / `fill` or a non-mutating method (so it cannot kill
   references), the callee has no lambda or nested function, all `return`s are element references of the same parameter. The caller then shrinks / grows / reassigns / sorts the list: a dead reference reads NoType, writes are
   dropped (probed: the reference follows the slot, never the element; `sort` / `pop` / `delete` / `clear` kill it, `append` / `extend` do not).
3. **`f(@x)` for a plain (non-`@`) scalar parameter (int / float / bool / str).** The VM binds the caller's variable. The call goes to a second copy of the function (`<name>_r<mask>`, made once per set of marked
   parameters from a copy of the `FuncStmt` whose parameters are references); the first copy is untouched. `$x` parameters ignore the mark (a copy, as in the VM). `typeof(@x)` is `"Reference"`, `isConst(@x)` is
   `isConst(x)`, `isLocked(@x)` is `false` (probed).
4. **Cheap ones.**
   * `let c := @l[a..b]`, `@l[true]`, `@l[1.5]`, `@l["a"]` on a list: `TypeError: List index must be an integer` where the reference is taken (also as an expression).
   * `x[i] = @y` / `x[i] = @y[j]` into a list of scalars: after the operands' index checks (the value's first, then the target's `List assignment index out of range`) `TypeError: Cannot put @T into list()[T]`.
   * `a = @a` / `y = @y` of a reference parameter or a reference variable: nothing happens (probed).
   * `for @v in <tuple>` of ints / floats / bools: the variable is a const copy; a write raises `ConstError: Cannot assign to const variable` (`isConst(v)` is true).

## Still refused, and why

* **Item 2 of the task (function returning a reference into an object field, `return @self.n`, `return self.items[i]`)**: not started. It needs a weak owner + field pointer in the runtime and the method call path.
* **Function returning a reference into a global list or a field, plain list parameter (`f(l)` with `return @l[0]`)**: the global has no counter; the value copy case needs the callee's copy to be treated as a hidden list.
* **Arithmetic on a dead reference** (`q + 1` after `l.pop()`; `dead_arith`, `d1`): the VM's error text depends on the operator and the other operand's type (`Unsupported operand types for +: NoType and int()`, `Cannot order NoType and int()`, `==` is just false);
  a read inside `if v == 1` of a loop variable that can die. Probed for `+ - * / % ** < > <= >= == != unary-`; not wired.
* **Reference into a list that the function reassigns while a whole-list alias exists** (`let whole = @l` then `l = [...]`, `ref_pins_list`, `r08`), a reference loop whose body reassigns the list (`l = [9]` inside `for @v in l`, `b43`).
* **Reference loop over a list of lists / strings / objects with a body that resizes the list**, loops over several collections with a mentioned list, `for @v in <tuple of lists / strings>` (methods on a const element).
* **`@l[0][0]`** (the inner list may be replaced or shrunk: needs a second counter), **dict-entry references of other types** (`@d["a"]` of a list value, the key can be deleted: `b13`, `q07`), **references stored in a list or dict**
  (the typed collection refuses them: this is the VM's TypeError, the checker already reports it), **`r = @b.v`** as an assignment into a plain variable of an object whose destructor runs (`c02`), `r = @y` in a branch,
  `x = @y` where y is an alias of x (needs alias identity), a reference to a const list element when the list is not a plain `let const`.
* **`System.Args` in `main`** (2 programs): the VM's `System.Args` lists `ymm script`, a native program lists itself; kept refused with that reason.

## Tests

native: `s24_ref_loop_grow`, `s24_ref_loop_dies`, `s24_return_elem` (shrunk, grown, reassigned, element removed, sorted, written, index errors), `s24_ref_index_errors`, `s24_at_plain_param`, `s24_tuple_ref_loop`; one refused program became
native (`s24_moved_h15_typeof_ref`). `scripts/strict_fuzz.py --s24` (class `GJ`).

## Checks

Release build of the final tree, `-j 4`, one heavy check at a time. `tests/run.sh` and `tests/transpile/run.sh` were not run: `scripts/checks_for_change.sh 153b600` chose only the strict suites (no VM, compiler or old-transpiler file changed).

Per-reason gains (programs refused with that reason at the base, native now): reference loop over a list that the body mentions 11 of 13, reference expression 8, function returning a reference 7, `@` argument to a non-reference parameter 6 of 7,
for with a reference variable 3, reference index of this type 1: 36 in all (1,775 -> 1,811).

| check | result |
|---|---|
| `tests/strict/run.sh` | 185 passed, 0 failed (186 at the base; `h15_typeof_ref` moved to native as `s24_moved_h15_typeof_ref`) |
| `tests/strict/native/run.sh` | all programs pass (7 new tests) |
| `strict_manifest_native.py -j 4` | 39 rows changed, 36 became native, 0 problems |
| `strict_examples_check.py -j 4 --all` | `ALL 3870 2299 1811 1039 41 20 471`, 3870 rows checked, 0 verification failures |
| `strict_native_all.py -j 4` | 1,811 staged; all equal the VM except the 2 known ones (`ch14/depth3`, `ch01/p5/l3` compile timeout) and 2 programs whose VM output is not deterministic |
| quick fuzz (plain, classes, errors, dicts, tuples, 60 each, seed 4242) | 300 pass, 0 differences |
| `strict_fuzz.py --s24`, seed 4242, 130 asked / seed 4243, 130 asked | 130 / 130 kept (all native), all pass, 0 differences |
| `strict_fuzz.py --s23`, seed 4242, 130 asked | 115 kept, 115 pass, 0 differences |
| ASan + UBSan (`scripts/strict_sanitize.py`, `-fsanitize=address,undefined`, leaks off) | 607 native tests + 130 `--s24` programs: clean 737 |
| C++ of `tests/transpile/bench/strict/*.ymm` (39 programs) from `--emit-cpp`, base build `153b600` against this build | 0 files differ: no benchmark program changed, so `strict_bench.py` was not run |
| corpus | not run: nothing in the VM or the old transpiler changed |

## VM bugs met

None. (`==` is truthiness in these programs, the known trap: two first versions of tests used `l[0] == 1` as a stop condition and looped for ever in the VM; the tests use `===`.)

## Not verified

* The words path of `main(args)` and the destructor timing of a reference that keeps an object alive are still as in S23.
* The slot function is emitted from the same statements as the value function: a callee with side effects before its `return` runs them once per call (the call site calls only one of the two), but the VM-order of an index error against such a side effect was probed only with pure callees.
* `@l[a..b]` on a base that is not a plain variable (`@f()[0..1]`) stays refused; the error position of the new TypeErrors is the index expression (the harness compares the header line only).

