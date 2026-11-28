# Transpiler round 2, package "diffs" (branch tp2/diffs)

Scope: runtime_diff (not imports / function-name NameErrors / speed), cpp_error, non-import unsupported,
native_crash, timeout, the 100,043-line program.

Test programs of this package: `tests/transpile/diff_*.ymm` (checked against the VM by
`scripts/transpile_check.py --strict`).

## What was chosen

- References to variables die like the VM's (`diff_refs_dead`). A reference to an Env variable is now a
  `__YVarRef` (runtime header): it holds its scope's Env weakly (a block, a loop body or a function that has ended
  makes it dead) and a per-variable generation (`delete x` bumps it, also for the variables a chain `b = @a` points
  at). A variable that is itself bound to a reference no longer copies a raw `alias` pointer
  (`__y_let`, `__y_assign`, `__y_rebind_env` reset `Var::alias`): every read goes through the reference object, so a
  removed list element or dict key reads NoType. `__y_kill_var` also repoints other aliases at `deadRefTarget()`.
- `let a, b = v` and `a, b = v` with ONE value (`MultiLetStmt::unpack`, values padded with nullptr) unpack at run
  time with the VM's own errors (`__y_unpack`, `diff_unpack`). Before, only the first name got the whole value.
- Functions are FunctionObjects when used as values: top-level functions are registered through `__y_func` (the
  VM's binder does defaults, keywords, `*args`/`**kw`, copy modes, type checks and the argument errors), lambdas and
  nested functions are `__y_func` too. `typeof` / printing give `function` / `<function f>`; keyword errors
  (`Unknown keyword argument`, `given twice`, `Too many arguments`) match (`diff_functions_values`). Direct C++ calls
  stay direct; they now raise the same errors (`__y_too_many`, `__y_bad_kw`).
- A top-level name assigned anywhere (`greet = shout`) is called through the variable (`reassignedFuncs`,
  `findUserFn`), like the VM's late binding.
- Two top-level functions with one name are overloads: each gets its own C++ name (`yf_name__ovN`), they are
  registered with `__y_define_function` (a copy of the VM's rule: other parameters make an `OverloadObject`, same
  parameters raise NameError), calls go through `__y_call` and the VM picks (`diff_overloads`).
- Every user function has the C++ name `yf_<name>`: a user function called `double`, `plus`, `pair`, `tokenize`
  or `safe` clashed with C++ keywords or library names (ambiguous call / syntax error).
- `main(a, b, ...)` with a non-variadic first parameter is called through its FunctionObject with the argument list
  (so `Missing required argument` / type errors come out as in the VM).
- Arguments are evaluated left to right when two or more of them have effects (`f(g(), h())`): the call becomes
  `[&]{ auto &&_o0 = ...; auto &&_o1 = ...; return f(forward(_o0), ...); }()` (`mayHaveEffects`).
- Spread in calls (`f(*xs, **d)`, `__y_spread_args`), calls on expressions (`f(x)(y)`, `fs[0](1)`), `omit`
  (`Value::Omit()`; in a direct call the default applies, `cannot be omitted` otherwise) (`diff_spread_calls`).
- Comprehensions with any number of `for` / `if` clauses and `for k, v in d` (`__y_pair_items`) nest like the VM's
  clauses (`diff_comprehensions`). `tests/run.sh` used a two-`for` comprehension as its "construct -t cannot build";
  it uses an import of a user file now.
- Long runs of expression statements in a function body go into lambdas of 200 (see below).
- `scripts/transpile_check.py`: an exit status >= 128 that the VM has too (`exit(255)` in the program) is not a
  native crash.

## The 100,043-line program (ch01/p5/l3.ymm: 100,000 times `println(1)` in `main`)

Not the emitted size but GCC's time in ONE function: the compile time of a function body is quadratic
(`__y_call(__y_get(...), {init-list})`, 500 statements 3 s, 1000 7 s, 2000 29 s, 3000 61 s, 30,000 20 minutes at -O0;
the cost is code generation, an unused `inline` function is never generated, which is why a quick experiment of
mine first looked fast). Runs of 200 plain expression statements are now wrapped in `[&]() { ... }();`: the cost is
linear (about 6 ms per statement; 3000 statements 20 s whatever the chunk size). The program still needs about
10 minutes at -O0 (the checker times a compile out after 120 s), instead of 52 minutes and 8 GB. The cost per
statement is the init-list vector of `Value` with its cleanups: a `__YArgs{...}` variadic holder halves it (6 s
instead of 10 s per 1000) but touches every call site; not done.

## Numbers

Whole corpus (3,870 entries, one run at the end): pass 3,359 -> 3,496; runtime_diff 212 -> 149 (of which about 75 are
NameErrors/transpile failures of other packages); cpp_error 49 -> 13; unsupported 125 -> 91 (89 are imports, two are
`example programs/` files my runner skipped because of the space in the path); native_crash 5 -> 0 (4 were `exit(255)`,
1 a VM segfault); timeout 1 -> 1 (ch14/gc/cycle2). No program that passed before fails now.

## Not done / left

- ch01/p5/l3 still compiles for about 10 minutes (see above).
- ch14/gc/cycle2 (timeout): 100,000 garbage cycles are not collected by the native program (known limit of the
  object model, docs/transpiler-log-classes.md).
- Small cpp_errors, one program each: `-> @int` returning an element (`return l[0]` binds `long long&` to an
  rvalue: ch05/r03, ch05/ex/return_ref_first, ch08/returnref), `i < 9223372036854775807LL` with a `Value` (ch07/p7/m05),
  string default in a typed parameter (ch08/typeddefault), a call whose value is void (ch08/nothing),
  ch09/ex98, ch15/typed.
- runtime_diff long tail (ConstError / TypeError message texts, locked-type messages, `swap(@a, @b)` of two
  `let x: int` (ch05/p4/g04)).
- Programs that print `Os.args()` or the script path (ch13/h1, ch13/system_args) differ by nature (the binary is not
  the script).

## VM findings

- ch13/q2.ymm (`cppCompile` with a header path) crashes the VM with a segmentation fault (so the program only
  "passes" now because both die the same way).
- Importing a name that is also a C++ name works only because of the `yf_` prefix; the VM has no such issue.
