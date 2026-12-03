# Strict mode, stage S6: log (custom errors, optional scalars, None guards, enum helpers; stage PARTLY done)

Branch `strict/s6`, base `e9b6c81`. Files: `src/transpiler/strict_emit.cpp`, `include/ylang/strict_rt.hpp`, `src/strict_rt.cpp`, `scripts/strict_fuzz.py` (`--errors`), tests in
`tests/strict/native/` (`err_*`, `port_*`, `fld_*`, `rng_*`, `none_*`, `opt_*`, `enum_*`, `fuzzerr_*`), benchmarks in `tests/transpile/bench/strict/` (`errors`, `optional_scan`, `dict_count`).

## State of the work items

| item | state |
|---|---|
| 1 custom `Error` subclasses | DONE: classes inheriting `Error` or any built-in error type (also `Warning` kinds), through any depth of user classes; `throw C(...)`, `throw C, "msg"`, `throw e`; `catch` by the class, a parent class, a built-in ancestor, `Error`, several types; `finally`, `else`, rethrow, errors in methods, uncaught (header and exit status) |
| 2 `T \| None` | DONE for `int`, `float`, `bool`, `str` and enum types (variables, parameters, results, fields, ternaries, `is None` narrowing). NOT done: `list[...] \| None`, lists of optionals (fall back) |
| 3 guard on a None handle | DONE (field read, field store, method call raise the VM's `AttributeError`); see the table "A None handle" below |
| 4 dict, tuple, set | NOT started (measured the VM's dict behaviour, see below: it rules out a quick typed implementation) |
| 5 `int \| float`, lambdas, function values, enum helpers | enum helpers `name` `names` `values` `has` `count` `value` DONE; `items()` (tuples), `int \| float`, lambdas, function values NOT started |
| 6 S2 corrections, error-path leaks | NOT started (no list of open S2 corrections exists in `docs/strict-mode-log-s2.md`; leaks: see the sanitizer line below) |

Besides the plan (needed by the three programs of item 1): fields made by the constructor (`let self.x: T = v` at the top of a constructor body), `list[str]` / `list[list[...]]` fields,
`list(a..b..s)`, `ValueError.code` (the class's default code).

## What the VM does (probed; programs in `tests/strict/native/err_*`, `none_*`, `opt_*`, `enum_*`)

Errors that are class instances:

* A class chain that ends in a built-in error type gives instances the fields `message` (default `""`), `code` (default: the code of the built-in root, `Error` -1000000, `ValueError` -3050000),
  `line`, `col` (both 0 until the object is thrown). `super().__construct__(msg[, code])` sets message and code; a class without a user constructor anywhere in its chain takes the built-in
  `(message[, code])` constructor, so `Plain("m")` works and `throw Plain, "m"` is the same as `throw Plain("m")`. A constructor that never calls super leaves the defaults (message `""`).
* `throw obj` stores the position of the `throw` statement in `obj.line` / `obj.col` only if they are still 0: a rethrow keeps the first position. The uncaught message is
  `error[Class]: message` with the class chain in a note, exit status 1, `error code <code>`.
* The catch variable *is* the thrown object (a change to `e.message` is seen through the original); `catch Error` matches everything, a parent class or built-in ancestor matches subclasses.
* Printing: `println(e)`, `string(e)`, f-string: the class's `__display__` if it has one, else `Class: message`; `__to_string__` is NOT used for an error instance (it is for other objects).
  Inside a printed list an error instance is always `Class: message`, even when the class has `__display__` (other objects use `__display__` there).
  A caught built-in error prints as `ValueError: bad`. `typeof(e)` is `instance`.
* `===` between two error objects is structural and includes `line` and `col` (so `e === C("same")` is false after the throw).
* `try ... else`: the else block runs only when the try block finished without an error (the S3 emitter ran it after a caught error too: fixed).

`T | None`:

* `println(x)` of None is `None`; a failed store of an overflowed `int` (a BigInt) into an `int | None` target has its own texts, different from `int`:
  `Type mismatch for 'x': expected int()|None(), got bigint()` (let, assignment, parameter), `Type mismatch for the return value of 'f': ...`, `Type mismatch for field 'v': ...`.
* `let x := f()` where f returns an optional locks the variable to the type of the first value (S2 log, point 2): the emitter falls back for an inferred optional variable.

A None handle (reachable only through a name narrowed by `is not None` and then cleared by a `f(@x)` call: the checker rejects every other access, S0024):

| operation | VM error (AttributeError) | position |
|---|---|---|
| `x.value` | `Cannot read property 'value' of None` | the `.` |
| `x.value += 1` | the same read error, before the right-hand side is evaluated | the `+=` |
| `x.m(side())` | `None() has no method 'm'`, after the arguments were evaluated | the method name (one past the `.`) |
| `x.value = side()` | `Cannot set property on non-object`, after the right-hand side was evaluated | the `=` |

Enum helpers: `Color.name(v)` (first member with that value), `names()`, `values()`, `has(v)`, `count()`, `value("NAME")`; a missing member raises `KeyError`
(`Color has no member with value 7`, `Color has no member named 'NOPE'`, value printed raw) at the position of the `.`.

`list(a..b..s)`: bounds checked first (`range step must not be zero`, 2**53 limit), empty when the range is empty, a `MemoryError` whose message starts with `MemoryError: ` for more than
1,000,000 steps (`1000000` steps is fine). The VM builds the range with doubles; the native helper does the same.

Dicts (probed, NOT implemented): iteration order is NOT insertion order. The VM's dict is a `std::unordered_map<Value, Value, ValueHash, ValueEqual>`, so `{"b": 2, "a": 1}` then `d["c"] = 3`
prints `{"c" : 3, "b" : 2, "a" : 1}` and the order after deletions and growth depends on the hash table. A native dict has to be that same container with the VM's hash to print what the VM
prints. Sharing: `let e := d` copies, a plain parameter and a return value copy (a callee's change is lost), `@d` shares, `[d]` shares the dict with the list element, `$d` copies; a missing key
is `Key not found: zz`; `d.get(k)` is None; a dict prints as `{"a" : 1}` (space before the colon).

## Representation

| y-- | C++ |
|---|---|
| class inheriting a built-in error | `struct C_X : C_Parent` (root: `ys::ErrObj : ys::Obj` with `f_message`, `f_code`, `f_line`, `f_col`, virtual `ys_lineage()`), a factory like any class |
| a thrown instance | `ys::Error` (the VM's `LangError`, type = class name, lineage, code, position) plus `obj`, the shared instance; `throw_obj` applies the VM's position rule |
| `catch C as e` with a user class | `e` is an ordinary object handle (`std::static_pointer_cast<C_C>(_e.obj)`) |
| `catch Error as e` (built-in static type) | `ys::Error`; `e.message`, `.code`, `.line`, `.col` read the object when there is one; printing is `Error::str()` |
| `T \| None` (int, float, bool, str, enum) | `std::optional<T>`; a name narrowed by `is None` is read with `ys::unopt` (raises an internal error if the checker's narrowing were wrong) |
| field made by the constructor | a C++ member, assigned where the `let` is; a read before the `let`, a `let` in a nested block, a field the parent already has: fall back |
| `Color.name(v)` ... | helper templates over inline tables |

## Not modelled (the file falls back)

return / break / continue inside a `try` that has `finally` (S3 limit, still there), a catch variable used as a value other than printing / `.message` / `.code` / `.line` / `.col` / `throw e`,
assigning to an attribute of a caught built-in error, `e is Class` on a built-in-typed catch variable, `__traverse__`, `list[...] | None`, a `list[str]` field assigned from a variable (element sharing
not probed), a field redeclared in a derived class (found by the fuzzer: two C++ members would hide each other; the VM has one field).

## Coverage of the strict programs (`build/cov.sh`-style loop over `tests/strict/ported/*.ymm`, `tests/strict/ok_*.ymm`, `tests/strict/types_*.ymm` with `--emit-cpp --strict-report`)

Native now: **9** (S5: 5): `ok_header`, `caesar_cipher`, `n_queens`, `sorting_algorithms`, `magic_methods_operators` (S5) and, new, `bank_account_simulation`, `errors_custom_classes`,
`ok_classes`, `binary_search`. (The loop lists 31 strict programs; S5's text says 29 without naming the two it left out, so the same 5 are "5 of 29" there and "5 of 31" here.)
Target 12 NOT reached. First blocker of each program still on the old backend:

| program | first blocker |
|---|---|
| `base_conversion`, `memoized_fibonacci_bigint`, `matrix_multiplication`, `ok_operators` | `bigint` (stays on the fallback by decision) |
| `ok_classes_typed` | `__destruct__` (fallback by decision; everything else in it is now native) |
| `ok_imports`, `ok_imports_typed`, `ok_modules` | imports (fallback by decision) |
| `classes_inheritance_super`, `rpn_calculator` | `int \| float` |
| `game_of_life`, `ok_lambda`, `types_classes` | lambdas / function values |
| `word_frequency`, `ok_basic`, `ok_collections`, `types_basic` | `dict[str, int]` |
| `prime_sieve`, `ok_enum_types`, `types_enum` | tuples (`list[tuple[int, int]]`, `Color.items()`) |
| `stack_and_queue` | magic method `__traverse__` |
| `ok_functions` | variadic parameters (`*nums`, `**attrs`) |

Optional scalars (item 2) and the error classes (item 1) removed the blocker of `ok_enum_types` and `ok_basic` as first blocker only; both still need dicts and tuples.

## Results

* Tests: `tests/strict/native/` 191 programs (136 before): 55 new, each asserted by the runner to report `strict-native: yes` and to print what the VM printed: 7 hand-written error programs
  (`err_e1` to `err_e7`, `err_x1`), 3 ported strict programs that are now native (`port_bank`, `port_okcls`, `port_ecc`) and `binary_search` (`rng_bs`), constructor fields / list fields
  (`fld_f1`, `fld_c1`), ranges (`rng_r1`), None guards (`none_nn1` to `none_nn5`: caught, uncaught, in a method call, in a store, through a global), optionals (`opt_o1` to `opt_o3`,
  `opt_x2`), enum helpers (`enum_en1`, `enum_en2`) and 29 fuzzed programs kept from `fuzzerr_*`. `tests/run.sh` 228 passed, 0 failed; `tests/strict/run.sh` 123 passed, 0 failed
  (numbers of the final run in the hand-back message).
* Fuzz: `scripts/strict_fuzz.py --errors` (error class chains over `Error` / `ValueError` / `KeyError` / `RuntimeError` with and without constructors, `throw C(...)`, `throw C, "m"`, catch lists,
  `then`, `else`, `finally`, rethrow, errors in a list, `===`, printing, `int | None` / `str | None` / `float | None` / `bool | None` variables, parameters, results and fields, `Tone.name/names/values/has/count/value`,
  constructor fields, `list[str]` fields). Equal to the VM, through `scripts/transpile_check.py`: seed 2: 200, seeds 3 to 6: 250 each, seed 7: 150, seed 8: 150 = **1,500 programs, 0 differences**
  (seed 1, 40 programs, found the three bugs below and is not counted). Also seeds 31 (`--classes`, 100) and 32 (plain, 97 kept) as a regression check (all equal) of the older generators. The fuzzer found:
  the `__display__` rule for errors inside a list (probed afterwards) and the redeclared field.
* `-O0` against `-O3` (`scripts/transpile_opt_check.sh`): 190 of the 191 tests same, 0 different (the run was made before `none_nn5` and the guard narrowing below; the 12 programs that use `@`, a global
  optional or are `none_*` were run again after that change: 12 same, 0 different).
* Sanitizers (`YS_LEAKS=1 scripts/strict_sanitize.py`): 186 clean, 2 reports before the last tests were added: the same two as S5 (`int_locked_vars`: the 32-byte BigInt leak; `obj_mutual`: a parent/child cycle,
  256 bytes). The 2 later tests (`err_x1`, `opt_x2`) and the 12-program subset after the guard change: clean. No leak on the error paths of the new tests (an uncaught error leaves through `run_main`'s handler).
* No regression: `ymm --emit-cpp` of the 201 non-strict programs of `example programs` and `tests/transpile` is byte-identical to the output of the base binary (copy of the e9b6c81 build made before the first
  change; compared with `diff -r` twice, after the last emitter change too).

### Speed (`scripts/strict_bench.py --runs 3`, instructions in millions, machine shared with another agent, wall times are noisy)

| program | VM | old backend | new backend | hand C++ | new / hand |
|---|---|---|---|---|---|
| errors (400k iterations, 200k throws of a user `Error` class) | 2.013s 31184Mi | 1.713s 16504Mi | 0.350s 4448Mi | 0.134s 1743Mi | 2.60x time, 2.55x ins |
| optional_scan (5M `int \| None` results) | 1.095s 12853Mi | 0.957s 11761Mi | 0.012s 64Mi | 0.011s 52Mi | 1.09x time, 1.24x ins |
| dict_count (300k dict updates; NOT native: the new column is the old backend) | 0.161s 1727Mi | 0.201s 1949Mi | 0.211s 1949Mi | 0.013s 21Mi | 16x time, 95x ins |
| object_tree | 1.265s 9789Mi | 3.338s 24504Mi | 0.077s 218Mi | 0.029s 58Mi | 2.65x time, 3.75x ins |
| linked_list | 2.342s 21649Mi | 4.413s 35875Mi | 0.179s 723Mi | 0.034s 205Mi | 5.22x time, 3.53x ins |
| method_calls | 0.736s 8827Mi | 2.870s 27580Mi | 0.051s 118Mi | 0.013s 46Mi | 4.03x time, 2.55x ins |
| particles | 0.708s 7682Mi | 1.606s 15326Mi | 0.022s 52Mi | 0.010s 26Mi | 2.22x time, 2.03x ins |
| state_machine | 0.551s 5830Mi | 2.630s 24979Mi | 0.010s 26Mi | 0.009s 16Mi | 1.10x time, 1.61x ins |

The five S5 benchmarks were run again to see whether the new guards cost anything: the first run had `object_tree` at 256Mi (S5: 218Mi) because every field access through a `Node | None`
name paid a null check; the guard is now emitted only for a name that the function passes as `@name` or for a global (the only two ways the checker's narrowing can be wrong), and the numbers
are the S5 ones again (218Mi, 723Mi). Exceptions: a throw costs about 22,000 instructions natively against 8,700 for the hand-written `throw` of a `shared_ptr` (the `LangError` for the uncaught
report, the class chain as strings, a `make_shared`); within 3x. The dict benchmark exists for the next stage: with the old backend as fallback the strict program is as slow as the old backend
(95x the hand-written `unordered_map`).

## Bugs found (all fixed unless noted)

1. S3 emitter: `try ... else` ran the else block after a caught error too (found while writing `err_e4`).
2. S5 emitter: a constructor-made field (`let self.x: T = v` in a constructor body) became `long long v_self.x` (invalid C++); such classes now get a real member.
3. `ys::range_list` was declared in `strict_rt.hpp` and never defined (link error for `list(a..b)`).
4. S5 emitter (found by the fuzzer): a derived class that declares a field its parent already has got two C++ members; the VM has one field. The emitter now falls back.
5. Error instances inside a list print as `Class: message` even when the class has `__display__` (VM rule, not a bug of the stage; found by the fuzzer, the first version printed `__display__`).
6. Not fixed, S3 limit: return / break / continue inside a `try` that has `finally` falls back.

## Not verified

* Optional `str` / `float` / `bool` stores of anything but the program's own values: the only failing store the VM can raise is the BigInt one for `int | None`, which is checked; nothing else was probed.
* A caught built-in error's `.line` / `.col` for errors raised inside library calls (the fuzzer prints `e.line > 0`, not the number); the number for errors raised by `throw` statements and by division is compared.
* The position the VM gives for a None-handle method call is "one past the dot": it holds when the method name follows the dot directly (a call split over two lines was not probed).
* Error classes inheriting `Warning` kinds were compared in one program (`port_ecc`) only; `__display__` or `__to_string__` that raises inside `println` of an error.
* The guard only covers names passed with `@name` and globals; a narrowed name cleared by another route (none known) would crash natively instead of raising.
* Dict, tuple, set, `int | float`, lambdas, function values, `list | None`, `Color.items()`, `e is Class` on a built-in-typed catch variable, assigning to `e.message` on a built-in-typed catch variable: not started (fall back).
* The sanitizer and `-O0`/`-O3` runs of the first 187 tests used the binary before the guard narrowing and the printing of caught errors (`ER`); the later binary was run on the 12-program subset
  named above, on the three tests added since (`-O0`/`-O3`) and on two of them (sanitizer).
