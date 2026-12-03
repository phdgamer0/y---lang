# Strict mode, stage S14: strict versions of the example programs (log)

Branch `strict/s14`, base `0e5cae7`. Files: `scripts/to_strict.py` (improved), `scripts/strict_examples_run.py` (makes the versions and the manifest),
`scripts/strict_examples_check.py` (the proof: re-verifies the manifest from scratch), `scripts/strict_examples_hist.py` (histograms), `strict_examples/`
(`examples/`, `book/chNN/`, `MANIFEST.tsv`, `HAND.txt`, `OVERRIDES.tsv`, `native_diffs/`, `checker_findings/`). Nothing under `src/`, `include/`, `tests/transpile/`, `report.md` was touched.

## How to verify
`scripts/strict_examples_check.py -j 4 --all` (about 10 minutes): for every `strict` row it checks that the file starts with `#mode=strict` (a shebang may stay first: the lexer refuses
the pragma before it), `ymm -c` passes, stdout + exit status on the VM equal the original's (private copy of the source folder, stdin /dev/null, strict modules laid over the imports),
and the native flag and reason of `ymm --emit-cpp --strict-report` equal the manifest. Last run: **3870 rows checked, 0 verification failures**.
Sources: A = `example programs/` (67 `.ymm` files today, not 73), B = `ylang-book-work/examples/ch*` (3,803 files; `ch12n` is empty; the folder `dbg` is not a chapter and is left out; `ch11p3` and `ch11x` keep their names).

## Summary table (output of the check script)
```
set         total   strict   native  dynamic-by-purpose  library     skip   failed
A              67       20       16                  12       17        0       18
ch01          519      295      177                 189        1        1       33
ch02          116       65       47                  35        0        0       16
ch03          190      129      111                  52        0        0        9
ch04          126       40       34                  64        0        0       22
ch05          770      491      101                 208        0        1       70
ch06          183       84       48                  25        5        0       69
ch07          448      329      260                  84        0        6       29
ch08          124       62       42                  27        0        0       35
ch09           99       40       17                  31        0        0       28
ch10          155       87       30                  22        3        1       42
ch11           54       39       37                  11        0        0        4
ch11p3        103       68       58                  21        0        0       14
ch11x          89       63       53                  15        0        0       11
ch12          241      109       94                  98        3        4       27
ch13          289       89       65                  42       89        2       67
ch14          126       68       51                  33        6        5       14
ch15          171      107       72                  41        0        0       23
ALL          3870     2185     1313                1010      124       20      531
3870 rows checked, 0 verification failures
```
Columns: `strict` = strict version exists, passes the checker, same stdout and exit status on the VM; `native` = of those, `strict-native: yes`.
A: 67 programs = 20 strict (16 native), 12 dynamic-by-purpose, 17 library, 18 failed.
B: 3,803 = 2,165 strict (1,297 native), 998 dynamic-by-purpose, 107 library, 20 skip, 513 failed. Skip, all sets: 11 original times out at 60 s, 7 output of the original differs between two runs, 1 not UTF-8, 1 random.

## Method and how the numbers moved
| step | strict (of 3,870) | note |
|---|---|---|
| 1. converter of S12 as it was, all of A and B | 2,001 (A 12, B 1,989); native 1,212 | B: 59 more pass the checker but print something else; 1,802 B programs fail the checker |
| 2. repair loop driven by the checker (below) + classification | 2,113 | +112 |
| 3. module tracing, line-neutral pragma, runtime widening, assignment merge | 2,179 | +66 |
| 4. reasons only (hints, later errors, broader test) | 2,179 | 0 |
| 5. relaxed repair test, reasons for output differences | 2,186 | +7: below 30, stop. One random program then moved to skip: 2,185 |

### Improvements of `scripts/to_strict.py` (all generic, no per-file case)
1. **Repair loop** (`repair`): after the traced conversion the checker is run; for a missing parameter / result type (`S0004`, `S0005`) the candidate types (types the traced run saw, the declared types of
   the variables the calls pass at that position, `int str float bool list[...] dict[...] bigint`, the classes of the file, `None` for results) are tried one by one; the one with the fewest checker errors is kept,
   but only if the program with the annotation, run WITHOUT the pragma (the VM then checks the annotations as it runs), prints what the original printed. Parameters are typed before results (lambdas).
   Also: `let x := []` / `{}` gets its element type the same way; an assignment of a wider class (`saved = e` with `e` caught as `Error`) widens the declaration.
2. **Assignments** of every variable are merged into its type (`let r = 0` and later a bigint: `bigint`), not only when `None` was seen.
3. **Run-time widening** (`runtime_widen`): `Type mismatch for 'k': expected int(), got float()` in the pragma-less run widens the declaration (`k **= -1`, `big *= 4`).
4. **Unions written by the tracer** (`list[str] | list[?]`) are merged where the members unify.
5. **Modules**: a module is never run on its own, so no function of it was seen; the programs that import it are run with the traced module laid over it and their observations are merged.
6. **Pragma line**: a blank or `~` first line is REPLACED by `#mode=strict`, so line numbers printed by the program stay the same (an inserted line moves every `line N`).
7. `to_strict.py` has a `__main__` guard (it can be imported).

The runner files: `dynamic-by-purpose` (rules: the first checker error is a violation such as a delete, a const write, an unknown name, a rebinding, a wrong call, AND the original ends with an error or catches one and prints an error text;
errors written without a code, like `duplicate-definition`, and syntax / limit errors count when the original fails with the same error; if the first error is a missing annotation, a later error of that kind counts),
`library` (`S0027` naming a library or `Lib.Func`), `skip` (original times out, differs between two runs, not UTF-8), `failed` (everything else, with the checker's first error).

## Histograms (final manifest; `scripts/strict_examples_hist.py`)
```

strict-native: no, by first refusal reason (872 programs)
   269  reference expression at L:C
    66  for with a reference variable at L:C
    52  main with parameters at L:C
    35  built-in function exit at L:C
    23  expression kind at L:C
    20  built-in function input at L:C
    19  throw of a value at L:C
    19  __destruct__ outside the one matched shape: not exactly one construction at L:C
    13  built-in function range at L:C
    12  variable type range at L:C
    12  built-in function swap at L:C
    12  function returning a reference at L:C
    12  reference argument that is not a variable at L:C
    11  magic method __clone__ at L:C
     9  call in a top-level initialiser at L:C
     9  argument of this type for a library call at L:C
     9  statement kind at L:C
     9  variable type vector[int] at L:C
     9  magic method __copy__ at L:C
     9  skip with a computed count at L:C
     7  name X declared by the file and a module (or two modules) at L:C
     7  a name declared twice in one scope: X at L:C
     7  comprehension with an int expression that can overflow (the VM keeps the BigInt in an untyped list) at L:C
     7  `is` against this operand at L:C
     7  parameter type <error> at L:C
     6  element assignment on this type at L:C
     6  name X at L:C
     6  error attribute .__class_name__ at L:C
     5  __destruct__ outside the one matched shape: exit() or a call of main at L:C
     5  `is` on this type at L:C

failed, by first checker error (531 programs)
    36  checker: error[SN missing-return-type]: X has no return type
    24  checker: error[SN untyped-parameter]: parameter X of X has no type
    23  checker: error[SN unknown-name]: X is not defined
    20  checker: error[SN no-signature]: the reflection value X has no static type (its length or its value types depe
    19  checker: error[SN bad-call]: wrong number of arguments for X: got N
    13  checker: error[SN missing-return-value]: X is declared `-> int` but can reach its end without returning a valu
    11  checker: error[SN type-mismatch]: cannot assign to X: found str, expected int
    10  checker: error[SN unsupported-in-strict]: the built-in function X cannot be used as a value in a strict file: 
     9  checker: error[EN SyntaxError]: Typed, const or locked names cannot be unpacked from one value
     7  checker: error[SN overload-resolution]: no signature of list[int].append() takes (str) on a list[int]
     7  checker: error[SN no-signature]: the built-in X has no strict signature yet
     5  checker: error[SN possibly-none]: X on a value that may be None (Node | None)
     5  checker: error[SN cannot-infer-type]: the elements of this list have different types (int and str)
     5  checker: error[SN untyped-declaration]: variable X has no type
     5  checker: error[SN type-mismatch]: cannot put this in a list[int]: found str, expected int
     5  checker: error[SN unsupported-in-strict]: a tuple comprehension has no static length
     5  checker: error[SN unknown-name]: X is not an error class
     4  checker: error[SN type-mismatch]: cannot return from X: found float, expected int
     4  checker: error[SN cannot-infer-type]: the elements of this list have different types (int and float)
     4  checker: error[SN overload-resolution]: no signature of list[int].append() takes (list[int]) on a list[int]
     4  checker: error[SN bare-collection-type]: the type of X is a bare X: it has no element types
     4  checker: error[SN bad-call]: cannot call X: X is a reference parameter (@x): pass a variable
     4  checker: error[EN UnexpectedTokenError]: unexpected character X
     4  checker: error[SN cannot-infer-type]: the key and value types of `{}` cannot be inferred
     4  checker: error[SN no-such-member]: a range has no method X
     4  output differs: the program prints line numbers and the pragma line moves it down one line (-inner sees line N
     4  output differs: the program prints line numbers and the pragma line moves it down one line (-Assertion failed 
     4  checker: error[SN overload-resolution]: no signature of Math.Abs takes (bigint)
     3  checker: error[SN interop-import]: "mN.ymm" is not a strict file: importing from it into a strict file comes i
     3  checker: error[SN type-mismatch]: cannot return from X: found str, expected int
     3  checker: error[SN cannot-infer-type]: list() creates an empty list whose element type cannot be inferred
     3  checker: error[SN no-such-member]: X on a value of the union type int | list[int]: the alternatives have diffe
     3  checker: error[SN notype-written]: the type of X is written as NoType, which means any value
     3  checker: error[SN type-mismatch]: cannot call X: argument N (X) is str but the parameter is int
     3  checker: error[SN bad-call]: cannot call X: X is a reference parameter (@a): pass a variable
     3  checker: error[SN bare-collection-type]: the type of the result of X is a bare X: it has no element types
     3  checker: error[SN cannot-infer-type]: X would have the type None: write the type, for example `let x: int | No
     3  checker: error[SN no-signature]: the method X of tuple[int, int, int, int] has no strict signature yet
     3  checker: error[SN unsupported-in-strict]: X is a method: it cannot be used as a value, call it with `()`
     3  checker: error[SN unsupported-in-strict]: class X has several parents (B, C): multiple inheritance is not avai

dynamic-by-purpose (1010 programs)
   104  the program uses a name that is not defined: X is not defined 
    61  the program deletes a variable: X leaves the name with no value: a strict variable always has its type 
    54  an empty collection literal with no static element type: the element type of `[]` cannot be inferred
    42  the program writes a const: cannot assign to X: it is const (ConstError at run time) 
    35  the program gives a name a value of another type: cannot assign to X: found str, expected int 
    25  deliberate error test: the original fails with EN SyntaxError too (Expected expression)
    18  deliberate error test: the original fails with EN SyntaxError too (Expected X to close the call)
    16  the program calls with the wrong arguments: wrong number of arguments for X: got N 
    15  deliberate error test: the original fails with EN RangeError too (Too many elements or arguments in one expres
    14  the program uses a name that is not defined: X is not defined  
    14  the program builds lists / dicts of references (@x values): a typed collection refuses them (VM TypeError: err
    13  deliberate error test: the original fails with EN SyntaxError too (Only X, X (functions and classes) and X may

library (124 programs)
    93  the library X has no strict signatures yet
    27  X has no strict signature yet
     4  X of the library X has no strict signature yet

skip (20 programs)
    11  original times out (N s)
     7  output of the original differs between two runs (time, random or a timing line)
     1  source is not UTF-N
     1  output is random
```
Native refusals are counted by the FIRST reason `--strict-report` prints; the count of programs blocked by that reason alone was not measured (the report prints one reason only).

### What the remaining `failed` (531) are
Most are not missing annotations: a function called with an int and a float (`square(7)`, `square(2.5)`: one type `float` would print `49.0`) or with a list and a dict (`lookup(items, key)`), a container that
holds int and str, a name that starts as `None` and is used without a test (`Node | None` then `.name`), `let a, b = value` (strict refuses a typed unpack from one value), code after `return` in a `-> int` function (checker, F5),
`import "f.ymm"` used as a value (`f.name`), reflection values without a static type, built-ins used as values, methods the checker has no signature for (`list.scan`, `str.ascii`, `tuple.sorted`, `range.reverse`, `int.base`, `float.to_string(1)` ...), `input(prompt, type)` (checker arity, F6), and programs that print line numbers while the first line is code (the pragma line moves them).
Of the 112 `no return type / untyped parameter` failures of round 3, the traced run "never reached" the function in 65 (a deliberate-error program, a function never called, a function that always throws).

## Hand work
Done: `cached_functions_and_lambdas` (function types for `twice`, `make_adder`, the lambdas, `list[function[...]]`; listed in `HAND.txt`, never overwritten by the converter) and 9 hand decisions of status in `OVERRIDES.tsv` (A: `base_conversion`, `classes_inheritance_super`,
`functions_defaults_keywords`, `functions_overloads_typed`, `functions_varargs_spread`, `dictionaries`, `errors_try_catch_finally`, `stack_and_queue`; B: `ch13/random_range`). **No hand edit in B.** All other versions are the converter's own output (e.g. `sorting_algorithms`, `memoized_fibonacci_bigint`, `modules/geometry` of A came out of the converter after the improvements).
This is far short of "B by hand, chapter by chapter": hand-written files per chapter: 0 in every B chapter, 1 in A.

## Findings: the strict version passes the checker (or the checker refuses) although only types were added (`strict_examples/checker_findings/`)
| file | what |
|---|---|
| `f1_bigint_return_identity.ymm` | a function declared `-> bigint` that returns a small int: `g(15) === 15` is false and `g(a) === a` is false (untyped: true). The VM keeps a BigInt value that is not `===` to the int (`typeof` says `integer` for both). A `let b: bigint = 5` is normalised, a function result is not. Hit by A `base_conversion`. |
| `f2_ref_value_into_typed_list.ymm` | `keep.append(@inner)` on a `list[int]`: the checker accepts, the VM raises `TypeError: Cannot put @int() into list()[int()]`. |
| `f3_ref_literal_in_typed_list.ymm` | `let rs: list[int] = [@a]`: the checker accepts, the VM raises `Type mismatch for 'rs': expected list()[int()], got list()[@int()]`. (F2 and F3: 14 B programs, filed `dynamic-by-purpose`: they build lists of references.) |
| `f4_typed_param_at_argument.ymm` | `define function ap(x: list[int])` called `ap(@l)`: untyped `ap(x)` gives `[1, 0]` (the `@` argument aliases), the typed one `[1]`. Not strict-specific (the same without the pragma): a type annotation changes the meaning of `@` at the call. Found by `ch08/matrix`. |
| `f5_dead_code_after_return.ymm` | a `-> int` function whose body is `return 7` followed by a statement: checker error S0025 "can reach its end without returning a value" (the unreachable-code warning alone would be right). 13 B programs. |
| `f6_input_with_type_argument.ymm` | `input("p> ", "dflt")`: the checker says `wrong number of arguments for 'input': got 2`; the VM takes a second argument. 14+ B programs. |

Other checker signature gaps seen (the VM accepts these): `dict.sorted_by_value()` with 1 argument, `str.truncate` with 2, `float.to_string` with 1, `list.get(i, default)`, `list.sort` with 3, `str.chars(1)`, `Math.Abs(bigint)`, `range.reverse`.
Cases of "passes the checker, VM output differs": the 59 of round 1 were, after the converter improvements, 43 rows. They are F1, F2/F3, F4, the pragma line moving printed line numbers (8 programs), and types the converter inferred too narrowly (a program that changes type, `resize()` slots of `NoType`, `None` put in a typed variable, an original that fails on purpose and the wider strict version does not). The labels in the manifest say which.

## Native against the VM (`scripts/transpile_check.py --native`, -O0, the 1,313 programs with `strict-native: yes`, run from copies in /tmp)
Result: **1,248 pass**, 9 modules (not counted), 2 VM output not deterministic, 1 `by_nature` (`ch14/depth4`), 1 compiler timeout (`ch01/p5/l3`, retried alone, same), **48 output / status differences, 4 native crashes**.
Per chapter (pass / diff / crash): A 16/0/0, ch01 175 (+1 compiler timeout, 1 not deterministic), ch02 45/1/0, ch03 111, ch04 34, ch05 87/13/1, ch06 46/2/0, ch07 252/8/0, ch08 41/1/0, ch09 13/4/0, ch10 28/1/1, ch11 36/1/0, ch11p3 54/4/0, ch11x 49/4/0, ch12 83/6/2, ch13 58/1/0, ch14 49/1/0, ch15 71/1/0.
Each difference below has a minimal program in `strict_examples/native_diffs/`; all 25 were run and VM and native differ in each. Nothing was fixed (as ordered).

| minimal program | programs | VM / native |
|---|---|---|
| `n01_dict_ref_loop` | 7 (ch05/t01, p4/a15, p5/b39, ch07/dict_update, foreach_dict_ref, v03, ch15/tour/t_multi) | `for k, @v in d` writes back in the VM (`{"a": 10, "b": 20}`), not natively (`{"a": 1, "b": 2}`) |
| `n02_shadow_self_init` | ch12/k19 | `let factor: int = factor * 2` in a loop (the new name reads the outer one): VM `[6, 12]`, native `[0, 0]` (garbage numbers in k19: C++ `int factor = factor * 2` reads itself) |
| `n03_enum_private` | ch10/enum7 | a `#private` member of an Enum class: the VM leaves it out of `names()` / `count()`, native lists it |
| `n04_override_default` | ch09/ex76 | an override with another default, called through a base-typed parameter: VM uses the object's default (`good day`), native the static type's (`hello`) |
| `n05_eval_order` | ch09/ex123 | `println(c.tick().n, c.tick().n)`: VM `1 2`, native `2 2` |
| `n06_inherits_forward` | ch09/ex47 | `class Child: inherits Parent` written before `Parent`: VM exit status 1, native 0 |
| `n07_protected_ctor` | ch09/ex109 | `Base()` with a protected constructor from main: VM AccessError, native builds it |
| `n08_warning_throw` | 12 (ch11/e13, ch11p3/warn_basic, warn_deep, warn_nomatch, ch11x/warn_basic, warn_deep, warn_nomatch, ch12/r03, w01, w02, y11, z07) | `throw Warning, "..."` does not stop the VM (the next statement runs); native stops |
| `n09_destructor_error` | 2 (ch12/dtor2, w03), crash | an error inside `__destruct__`: VM reports it, native `terminate called after throwing ys::Error` (signal 6) |
| `n10_range_bigint_bound` | 4 (ch07/range_bound_limit, p7/a18, m06, m07) | a range with a bigint bound: VM `OverflowError`, native `ValueError` |
| `n11_ref_param_const` | 3 (ch05/x04, ex/const_to_ref_param, ch08/refconst) | `bump(@k)` with `let const k`: VM ConstError, native changes it (prints 3) |
| `n12_display_recursion` | ch10/disp3, crash | `__display__` that prints `self`: VM catches the recursion, native segfault (signal 11) |
| `n13_copy_cycle` | ch05/p6/c09, crash | `$n` of an object that points to itself: VM copies, native segfault (signal 11) |
| `n14_copy_keeps_sharing` | 2 (ch05/p6/c10, p7/b43) | `$y` of `[x, x]`: the VM copy keeps both elements as ONE list (`[[1, 2], [1, 2]]`), native copies each (`[[1, 2], [1]]`) |
| `n25_alias_of_const_list` | ch05/p6/b17 | `let d = l` of a const list, then `d[0].append(2)`: VM error, native prints `[[1, 2]] [[1, 2]]` |
| `n15_copy_nested_shared` | ch05/p6/c14 | `$c` of a list of lists of lists: the VM copy is deep (`a` stays `[1]`), native shares the innermost list (`[1, 7]`) |
| `n16_string_method_in_place` | ch05/p4/e02 | `d["k"].upper()` on a dict value: the VM changes the string in place (`AB`), native not (for list elements both agree) |
| `n17_plain_call_to_ref_param` | 2 (ch05/ex/mistake_missing_at, param_which_mark) | a method / function with `@v` called with a plain variable: VM keeps the caller's value (10), native changes it (11) |
| `n18_flatten` | ch06/k03_comp_flatten | `pairs.flatten()` on `list[list[int]]`: VM `[1, 2, 3, 4]`, native leaves it |
| `n19_typeof_ref` | ch05/v02 | `typeof(@s)`: VM `Reference`, native `string` |
| `n20_error_display_no_message` | 2 (ch11p3/ex058, ch11x/custom_basic) | `println(e)` of `ConfigError()` without text: VM `ConfigError`, native `ConfigError: ` |
| `n21_locked_int_overflow` | ch07/p7/m05 | `let i: int :=` at the limit, `i += 1`: the message differs (VM `Cannot change type of locked variable ...`, native `Type mismatch for 'i': expected int(), got bigint()`) |
| `n22_resize_warning` | ch06/b19b_resize_catch | `l.resize(1)` raises a Warning in the VM (caught), native resizes |
| `n23_function_value_before_def` | ch02/global_fnval | `let handler := later` at top level before `later` is defined: VM error, native works |
| `n24_redefine_imported_name` | ch13/lockedname | `import Sqrt from Math` and `define function Sqrt`: VM error, native uses the new function |
| (no minimal file) | ch14/depth3 | prints the VM's recursion depth (19997 against 19996): different by nature |

## NOT verified or not done
* Hand work: only 1 file of A and 0 of B were written by hand; 531 programs stay `failed`. Many are polymorphic by nature, but I did not read each one: some may become strict with a real hand edit (a union result, narrowing of a `Node | None` by an `if`).
* `dynamic-by-purpose` and `library` are decided by rules (first checker error + what the original does), not by reading each program. I read about a dozen: they were right. The 1,010 were not all read: a program with a `catch` and an error word in its output counts as deliberate even if it only happens to have both. 8 A programs were decided by hand (`OVERRIDES.tsv`).
* The "blocked by that reason alone" count of the native refusals was not measured (the report prints one reason).
* `skip` for timeouts is re-checked by the script only with `--all` (11 originals time out at 60 s). A program with random output can pass the comparison once by chance (`ch13/random_range` did); other flaky programs may be among the strict ones (the runner compared the original twice only for programs that failed once).
* Programs run with stdin from /dev/null and in a copy of their folder; files written by one program for another are not carried over.
* The native comparison ran at `-O0` only, once, from copies in /tmp; the differences are as the script reports them (first differing line).
* `strict_examples/` holds the 2,185 strict files only; the failed conversions are in `build/s14_fail/` (not committed).
* The pragma replaces a blank / `~` first line (a comment on line 1 is lost); a program whose first line is code gets the line inserted, so printed line numbers move by one (8 programs, status `failed`). A shebang stays first.
