# VM audit: references (`@x`) and compile-time folding

Branch `vm/audit-refs-fold`, base `cb483b3`. Scope: the VM, the compiler, `objects.hpp`; nothing under `src/strict_*`,
`src/transpiler/`, `tests/strict/`, `strict_examples/`, `report.md` was touched.

## Tools added

| what | where |
|---|---|
| ASan + UBSan build (`-O1 -g`, no LTO, output in `build/asan`), default off | `cmake -DYLANG_SANITIZE=ON` |
| quick no-LTO build next to the release one | `-DYLANG_OUT_SUBDIR=dev` |
| `YMM_NO_FOLD=1`: turns off all compile-time evaluation (constants from `tryExtractConstant`, compile-time loops, compile-time calls, enum `case` keys) | `src/compiler.cpp` (`foldingOff`) |
| `YMM_FOLD_TRACE=1`: prints each compile-time loop that was folded or given up | `src/compiler.cpp` |
| corpus / program runner: source, `.ymc`, folding off, compiled with folding off; sanitizer reports, signals, differences | `scripts/vm_modes.py` |
| reference stress generator, seeded | `scripts/ref_fuzz.py` |
| reference lifetime oracle, seeded (a dead reference must read NoType, a live one its own tag, a write through a dead one must not show up) | `scripts/ref_oracle.py` |
| folding generator, seeded | `scripts/fold_fuzz.py` |
| line reducer (ddmin) | `scripts/ref_reduce.py` |

Run the ASan binary with `ASAN_OPTIONS=detect_leaks=0` (the AST is never freed on purpose) and a big stack
(`ulimit -s 1000000`): the sanitizer's C++ frames are much larger than the VM's own recursion limit allows for.

## Bugs found and fixed

Each has a regression test in `tests/` (`.ymm` + `.expected`). "before" = base commit.

1. **Compile-time loop wrote constants back into `let const` locals** (`fold_ctle_const_locals`).
   `let const k = 4; for let i = 0 if i < k then i++ do: { let u = i }; println(k)` raised ConstError at the loop and never
   printed. Cause: `tryEvaluateCompileTimeLoop` emitted `SET_LOCAL` for every outer local after the sandbox run. Fix: the loop
   only counts as folded when every outer local came out unchanged (compared with `strictEquals`), and nothing is written back.
   A loop that would write a const is left to the real run, which raises ConstError at the right moment.
2. **`return` inside a loop the compiler evaluates ahead of time** (`fold_ctle_return_in_loop`).
   `for let i = 0 if i < 3 then i++ do: { return [i + 7] }` crashed ymm (SIGSEGV) or erased the loop so the code after it ran.
   Cause: the sandbox took the returned list for its own result list. Fix: `return`, `define function`, `define class`, `import`
   inside a sandboxed loop abort the folding (`compileStmt`, `isCTLE`).
3. **Sandbox compiler at scope depth 0** (`fold_ctle_scope_depth`). A do-while/while inside `try:` or a nested block whose
   condition reads a local of that block failed under `ymm -c` with "Undefined variable". Cause: the temporary compiler got the
   outer locals but `scopeDepth` 0, so its first `endScope` dropped all of them. Fix: copy `scopeDepth`, `inFunction`,
   `knownEnums`, `noFold`, `globalSpecs`.
4. **Folded calls gave other results than the real call** (`fold_call_results`):
   - a typed function without a value (`-> list()`, `-> dict()`) folded to `None` instead of `[]` / `{:}`;
   - a function returning a list that holds a reference to its own local folded to a list of dead references
     (`typeof(r[0])` printed `NoType` instead of `Reference`);
   - a function that defines a nested function was run in the throw-away VM, so the definition never reached the program
     (`other()` raised NameError only with folding on; corpus `ch02/nested_scope.ymm`, `ch08/nested_scope.ymm`);
   - a returned dict or set iterates in another order than the one the program builds (a deep copy reverses it).
   Fix: such calls are not folded (`holdsReference`, `definesNested`, typed-default check). Also `tryExtractType` no longer
   answers with a global const's type for a local or parameter of the same name.
5. **The garbage collector emptied folded containers** (`gc_folded_constants`). Chunk constants were not GC roots: after
   about 50 000 allocations, a folded `mkl()` / `mkd()` / `let const L = [...]` was cut up by `breakCycles` and later reads gave
   `[]` / `{:}` (found by reading `gcMarkRoots`, then reproduced). Fix: `markChunk` marks the constants of every function
   (`FUNCTION` case) and of every chunk `run()` is executing (`VM::runChunks`).
6. **A reference to a dict entry or vector element did not keep its container alive for the GC** (`gc_dict_ref_alive`).
   `return [@d["k"]]` where the dict is only held by that reference: the collector destroyed the dict and ran `__destruct__` on
   the object inside it while the reference still pointed at it. Fix: `markObject` follows `DictRefObject` and `VectorRefObject`
   (it already did for list and field references).
7. **References to list elements stayed alive when the elements changed places** (`ref_permute_kills`). `sort` and `reverse`
   killed them, `shuffle`, `rotate`, `swap`, `sort_by`, `retain`, `remove_if`, `remove_all`, `dedup`, `compact`, `intersperse`,
   `interleave`, `repeat`, `insert_sorted`, `MaxHeapify` / `MinHeapify` / `MaxHeapPush` / `MinHeapPush` did not: the reference
   then read a different element (`let r = @l[0]; l.rotate(1)` read the old last element). Fix: they bump the list generation
   (`XCtx::mut()` for the extended methods). Vectors got the same generation (`vector_reversal`).
8. **References held by globals** (`ref_global_top_level`):
   - `let rd = @D["k"]` and `let rv = @V[1]` at the top level defined nothing (`OP_DEFINE_REF` only knew lists): NameError on use;
   - a global holding a reference object (`let rl = @L[1]`) was rebound by `rl = 6` instead of writing through, unlike a local;
   - **heap-use-after-free (ASan)**: `let r = pick(@L)` with `define function pick(@l) -> @int()`: `Env::set` kept a raw pointer into the
     list's storage; after `L.append` x 300 `r` read freed memory. Fix: `Env::set` keeps the reference object (it knows when its
     target moves or dies), `OP_SET_VAR` writes through it, `DEFINE_REF` handles dict and vector entries and raises the same
     errors as `@x[i]` for other bases, `@obj.field` at the top level takes the ordinary path.
9. **`delete g` on a global did not kill the references to it** (`ref_delete_global`): after `delete g; g = 77` an older `@g`
   read 77 and writing through it changed `g`. Fix: `Var::delGen`, checked by `VarRefObject`.
10. **Overloads with default parameters in `.ymc` / `.yb`** (`overload_defaults`; found by the corpus,
    `ch08/overloaddefault.ymm`): the source run worked, the compiled run said "No matching overload" because overload
    resolution looked at the AST default only and a compiled file keeps the default as a chunk.
11. Hardening, no program known to fail: `VectorRefObject::get_ptr` checks that the GC did not cut its vector loose.

## Counts

Corpus = `example programs/*.ymm` (66) + `../ylang-book-work/examples` (3 804): 3 870 programs on this machine.

| measure | before | after |
|---|---|---|
| ASan/UBSan reports, `tests/run.sh` on an ASan build (VM tests only) | 0 | not repeated |
| ASan/UBSan reports, corpus: every program from source and from `.ymc` (`vm_modes.py --modes run,ymc`) | not run (the sanitizer build came first) | 0 in 7 740 runs; 0 signals |
| ASan reports found by hand-written programs (bug 8) | 1 heap-use-after-free | 0 |
| fold on vs `YMM_NO_FOLD=1`, deterministic differences in stdout / exit status (corpus) | 5 (`ch02/nested_scope`, `ch08/nested_scope`, `ch05/ex/d5`, `ch08/nodefault`, `ch14/depth3`) | 1 (`ch14/depth3`: prints its own stack depth, by nature) |
| `tests/` with `YMM_NO_FOLD=1` | not run | all pass |
| `ymm -c` fails for a program that runs fine | 16 (programs that read an undefined name on purpose: `-c` refuses them) | 16, same programs |
| source vs `.ymc` differences | 20 | 16: 14 print `argv[0]` (`x.ymm` vs `x.ymc`), `depth3`, `ch08/overloaddefault` (fixed afterwards, bug 10) |
| crashes (signals) in the corpus | 0 | 0 |
| `ref_fuzz.py`, final run, seeds 1-300 (release run, `.ymc`, `YMM_NO_FOLD=1`, ASan run, ASan `.ymc`) | - | 300 programs x 5 = 1 500 runs: 0 reports, 0 crashes, 0 differences |
| `ref_oracle.py`, final run, seeds 1-300 (release run, `.ymc`, no fold, ASan) | 26 of 40 programs break the oracle on the base binary | 300 programs x 4 = 1 200 runs: 0 violations |
| `fold_fuzz.py`, final run, seeds 1-300 (release run, no fold, `.ymc`, no-fold `.ymc`, ASan) | 0 of 60 (the generator did not reach the bugs above) | 300 programs x 5 = 1 500 runs: 0 differences |

Earlier, smaller fuzz runs on intermediate builds: `ref_fuzz` 40 + 120 + 150 + 60 programs, `ref_oracle` 60, `fold_fuzz` 60: no
report, crash or difference after the first fixes.

The final fuzz and corpus runs used the build of commit `a2f9314`; the later commits add the overload fix (bug 10) and tests, and
`tests/run.sh` / `checks_for_change.sh` ran on the final build.

Final `scripts/checks_for_change.sh origin/feature-transpiler` (release build, native cache `build/transpile_check` kept):

- `tests/run.sh`: 242 passed, 0 failed (232 at the start, 10 tests added)
- `tests/transpile/run.sh`: 176 + 11 pass
- `tests/strict/run.sh`: 144 passed, 0 failed; `tests/strict/native/run.sh`: all programs pass
- `strict_examples_check.py --all`: 3 870 rows, 0 verification failures
- `strict_native_all.py`: no failure (2 programs have a VM output that is not deterministic)
- corpus (`transpile_check.py`): `{'pass': 3743, 'vm_skip': 88, 'module': 30, 'runtime_diff': 4, 'by_nature': 5}`; expected at
  the start `{'pass': 3753, 'vm_skip': 88, 'module': 30, 'by_nature': 5}` (3 876 programs; this machine has 3 870). The four
  `runtime_diff` programs are the ones where the VM used to print the compile-time-folded answer, which the old native backend
  also gave, and now prints the real one (next section).

## Native differences (old native backend, not changed)

1. `ch02/nested_scope.ymm`, `ch08/nested_scope.ymm`: native raises NameError for a nested function called from another
   function (the owner's "nested functions are local"); the VM leaks the nested function (open decision). With folding the VM
   used to hide the leak, which is why it matched native.
2. `ch08/nodefault.ymm`: native returns `None` from `-> list()` / `-> dict()` functions without a return; the VM returns the
   default `[]` / `{:}` (the folded VM said `None`).
3. `ch05/ex/d5.ymm`: `typeof(r[0])` of a dead reference inside a list: native `NoType`, VM `Reference`.
4. A sample of 70 generated programs (40 `ref_fuzz`, 15 `ref_oracle`, 15 `fold_fuzz`, through `transpile_check.py`): 32 pass,
   36 differ, 2 native crashes. The differences are almost all one thing: native keeps a dead local's value readable through a
   reference where the VM reads NoType (the rule of 2026-12-11 is not in the native backend). The two crashes (`f2`, `f24` of
   `ref_fuzz` seed 1) are heap-use-after-free in the native runtime, found with an ASan build of the native program: printing
   a reference to a local of a function that has returned reads a freed `Var` node of an `Env` (`nativePrint` ->
   `valueToString`; freed in `Env::~Env`). That is `include/ylang/transpiler_runtime.hpp`, not touched.

## Observations, not changed

- `delete o.f` leaves the field as NoType; a reference made before still aliases the field, so `r = 5` brings `o.f` back
  (a dict entry or list element would stay dead). Making it dead needs a per-field generation.
- `delete obj` kills variables, elements and fields holding the object, but a reference to one of its fields
  (`@obj.n`) keeps the object alive and still reads the field (the destructor has run).
- `let r = @l[0]` taken inside a function where `l` is a local list: when the function returns the reference still reads the
  element (the reference keeps the list alive); only the variable `l` itself reads NoType. By design of `ListRefObject`.
- A global reference taken at the top level of a file with `let r = @g` (variable target) is still a raw pointer to the other
  global's cell; `delete g` followed by `g = 5` revives it (`OP_DEFINE_REF`, `OP_SET_REF`). Only the references taken inside
  functions (`VarRefObject`) are generation checked.
- Nested `define function` still leaks into the global scope (the owner's 2026-12-03 decision "make them local" is not
  implemented); folding now agrees with not folding.
- `$d` (deep copy) of a dict or set iterates in the reverse order of the original. Not changed (unordered by definition),
  but it is why a folded dict result cannot be a constant.
- `ch14/depth3.ymm` prints the stack depth it reaches; folding changes it by one (by nature).
- Compile-time loop folding only applies where every outer local is a `let const` one (the sandbox cannot read any other local, so
  the loop is given up with `CTLE abort`). It did not fire in the 66 programs of `example programs/` (checked with `YMM_FOLD_TRACE=1`).
