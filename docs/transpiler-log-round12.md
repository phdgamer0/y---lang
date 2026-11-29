# Transpiler round 12 (branch tp12/bugs, from 61355a4)

Three items: the typed-key index bug (found in strict-mode S1), the lambda that cannot call a sibling nested function (open since round 11), and a typed-variable stress test. The stress
test found one more bug (return types), fixed here too. No VM file was changed.

## 1. `d[key]` with a typed `str` key does not compile

- Root cause: a typed `str` local or parameter is a C++ `std::string` (`a_k`). `__y_get_index` / `__y_set_index` had overloads for `Value` and `long long` only, so `__y_get_index(Value, std::string&)` found
  no match. `int`, `float` and `bool` keys were already boxed by `operand()`; `std::string` was not covered (and `let key: str` locals are plain `Value`s, so only parameters showed it).
- Fix: two overloads in `transpiler_runtime.hpp` that box the string (`__y_get_index(base, const std::string&, line, col)`, `__y_set_index(base, const std::string&, val)`). One place covers
  every index form that goes through these helpers.
- Test `tests/transpile/r12_typed_index.ymm`: dict read, write, `+=`, `is in`, `delete d[k]`, nested `d[k1][k2]` (read, write, `+=`, delete), typed `int` / `float` / `bool` / `tuple` keys, dict of
  lists indexed by a typed int (`groups[gi][0] = ..`, `.append`), list by typed int (read, write, `+=`, negative), string by typed int, tuple by typed int, typed `str` parameters for all of these.
- Typed loop variable is not possible in today's syntax (see below); the loop test uses an untyped loop variable.

## 2. A lambda cannot call a sibling nested function

- Root cause: nested functions of a top-level function share one Env (`_nenv`, round 6) so they see each other. A lambda started in `__y_fresh_env()`, an Env that holds no nested function, so
  `deep(y)` was an `Undefined variable`.
- Fix (`expressions.cpp` LAMBDA, `statements.cpp`, `classes.cpp`): a lambda directly in a function or method body starts in `_nenv`; a lambda inside a nested function or such a lambda starts in
  the base Env of the enclosing one (`__lam_env`). The text is not known until the function ends (does it have nested functions at all?), so the code holds the markers `\x02` / `\x03`, replaced at the
  end of the function: `_nenv` / `__lam_env` if a nested function was emitted, else `__y_fresh_env()` as before (functions without nested functions produce the same C++). Methods now declare
  `_nenv` / `_topenv` the same way functions do, so nested functions of a method see each other too (before, each got its own Env).
- Test `tests/transpile/r12_nested_siblings.ymm`: lambda calls sibling; nested calls sibling; nested calls itself; lambda in a nested function calls a sibling of that function; lambda calls the nested
  function that contains another lambda; mutual recursion of two nested functions; lambda inside a recursive nested function; the same in a method (siblings, lambda, recursion).
- Observed VM behaviour (matched, not changed): a nested function and a lambda do not see locals of the enclosing function or method (`Undefined variable 'base'`, also `self` inside a nested function
  of a method), only functions. The test passes values as arguments.

## 3. Typed stress test

Programs typed by hand (every `let`, parameter and return), no pragma, in `tests/transpile/typed/` (picked up by `tests/transpile/run.sh`, which recurses): binary_search, base_conversion,
caesar_cipher, n_queens (with `@` parameters), matrix (`list[list[int]]`), life (typed lambdas inside `map`), linked_list (a class with `Node | None` links), dictionaries (typed `dict[str, int]`,
typed keys), sieve (from bench/prime_sieve), tree_strings (bench/b_recobj + bench/b_strings), plus `r12_typed_edges` (numeric mixing, type errors, defaults, keywords, varargs, nested functions,
sets, tuples, `int | None`). VM output of every typed copy equals the original's (except where noted below).

Found and fixed: **return type `-> L` / `-> list[int]` failed natively** on methods and on function values (`Type mismatch for the return value of 'append': expected LinkedList, got None()`).
Root cause: calls through a FunctionObject make the VM bind the arguments in a run that ends at the trampoline, which returns `None` through the VM's `OP_RETURN`; a `returnType` such as `int` lets `None`
pass there, a `returnSpec` (class, `list[int]`, unions) does not. Direct calls of named functions never go through this, which is why only methods and function values showed it.
Fix (`transpiler_runtime.hpp`): the FunctionObject carries `spec | None`; the real spec is kept in the `__YCell` and enforced on the body's result, in the trampoline (full run) and in
`__y_finish_return` (binder run). Error texts are the VM's (test compares them). Test `tests/transpile/r12_typed_returns.ymm`.

Cannot be typed (or behaves differently) with today's syntax:
- a typed loop variable: `for let i: int = 0 if ...` and `for x: int in xs` are syntax errors; `catch E as e` and comprehension variables have no type slot either.
- a constructor cannot have `-> None` (`Return type mismatch in '__construct__': expected None, got object()`); typed constructors can only take typed parameters.
- `int` is 64 bit and a result beyond it is a TypeError (`expected int(), got bigint()`), so BigInt code (`2 ** 80`, `fib(90)` by matrix squaring) cannot be typed; the typed copies use smaller numbers. There is no BigInt type name.
- a typed multi-assignment works (`let a: int, b: str = 1, "x"`).
- nested functions and lambdas cannot be typed to capture locals (the VM has no closures over locals); not a typing issue.

## 4. Class names as types (coordinator's extra item)

Same root cause as the return-type bug in section 3 (a method `-> Vec` failed natively). Test `tests/transpile/r12_class_types.ymm`: method and free function `-> Vec`, `-> Vec | None` (instance and
None), a subclass instance returned under a declared parent type, typed class parameters (and the TypeError text for a wrong one), typed class local and field, `list[Vec]` parameter / return / field,
lambda `-> Vec`, constructors written `-> object` and `-> Vec3`. (`-> None` on a constructor is a VM error, see above.)

## Checks after the last code change

- Corpus (`example programs` + book `ch*`): pass 3,744, runtime_diff 0, cpp_error 0, native_crash 0, by_nature 5, vm_skip 90, timeout 1 (`ch13/ffi_lists`, native timeout under load average 30+;
  run alone it is `vm_skip`, the VM side is what is slow). No program left `pass`.
- `tests`: 349 pass, 1 runtime_diff (`tests/transpile_todo/gc_cycle_destructor_timing.ymm`), 1 vm_skip.
- `tests/transpile/run.sh`: 133 pass (before the class test; 134 with it). `tests/run.sh`: 218 passed, 0 failed.
- `scripts/transpile_bench.sh`: all programs same ratios as round 11 within noise (load 20 to 40); `b_strings` and `float_loop` showed 4.6 s / 0.5 s once under load, 0.5 to 0.9 s / 0.02 s on a rerun
  (generated C++ of programs without lambdas, methods or nested functions is unchanged).
