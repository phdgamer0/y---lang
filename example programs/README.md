# y-- example programs

Run one with `ymm "example programs/<name>.ymm"` (from this folder: `ymm <name>.ymm`).
Run them all against their recorded output with `./run_examples.sh [path/to/ymm]`
(`--update` rewrites the `.expected` files). Every example is deterministic, finishes in
well under a second, prints no warnings, and has a `<name>.expected` file with its exact
output. Programs that need a library that is not part of ymm (marked **needs Raylib** /
**needs OpenNN**) open a window or train a network; they are kept warning-free but are
skipped by the runner. Install the library with `yenv install <name>` to run them.

## Language tour

| Program | What it shows |
|---|---|
| `variables_locks_const.ymm` | let, swaps, `:=` type locks, typed declarations, `let const`, reference parameters |
| `numbers_and_bigint.ymm` | `/` vs `//`, floor modulo, automatic BigInt, literals, bit vs logical operators, `==` vs `===` |
| `float_formatting.ymm` | shortest float printing, rounding rules, float methods, format specs for floats |
| `fstring_format_specs.ymm` | f-strings: width, alignment, fill, precision, `,`, hex, nested specs, an aligned table |
| `string_methods_query.ymm` | indexing, slicing, find/index, before/after/between, character tests, split/join, functional string methods |
| `string_methods_edit.ymm` | in-place editing methods, `($s)` copies, padding, replace, wrap, indent, naming-style converters |
| `lists_and_slices.ymm` | list literals, slices, slice assignment, append/insert/pop, sort, flatten, chunk, windows, heaps |
| `list_functional_methods.ymm` | map, filter, partition, reduce/fold/scan, group_by, min_by, flat_map, lambdas in dicts |
| `tuples_and_sets.ymm` | tuples (immutable, ordered, dict keys), sets and set algebra with methods and operators |
| `dictionaries.ymm` | lookup, insert/delete, iteration, merge, invert, map_values, sorted views, two-variable comprehension |
| `ranges_and_vectors.ymm` | `..` vs `...`, `range()` with a step, ranges as indexes, vector arithmetic, dot and cross products |
| `comprehensions.ymm` | list/tuple/set/dict comprehensions, several `for`/`if` clauses, triples, two-variable form |
| `number_methods.ymm` | gcd, is_prime, factorial, digits, to_hex/to_base, clamp, divmod, times, rounding family |
| `functions_defaults_keywords.ymm` | defaults (using earlier parameters), keyword arguments, tuple results, nested functions, argument errors |
| `functions_varargs_spread.ymm` | `*args`, `**kwargs`, typed varargs, spreading lists and dicts in calls, forwarding wrappers |
| `functions_overloads_typed.ymm` | typed parameters and returns, overloading by type, union types, class names as types |
| `cached_functions_and_lambdas.ymm` | `define cached function`, call counters, lambdas as values, passing and returning functions |
| `references_and_copies.ymm` | `@` references, `$` deep copies, reference parameters, `for @v`, `for k, @v` |
| `control_flow_loops.ymm` | if/elif/else, conditional expressions, while, do-while, C-style for, for-each, break/continue |
| `switch_and_skip.ymm` | the re-evaluating `switch`, `then do` / `do`, continue inside a switch, `skip n` |
| `classes_basics_access.ymm` | classes, access sections, constructors, private fields/methods, `:=` fields, AccessError |
| `classes_inheritance_super.ymm` | inheritance, `super()`, overriding, polymorphism, `is` tests, class names as types |
| `classes_static_fields.ymm` | class-level fields and constants with `obj`, subclass overrides, instance counters |
| `magic_methods_operators.ymm` | operator overloading, reflected operators, comparisons, `+=`, `++`, `__call__`, `__at__`, `__display__` |
| `magic_methods_containers.ymm` | `__traverse__`, `__has__`, `__to_string__`, `__to_int__`, `__to_bool__`, `__copy__` / `__clone__` |
| `destructors_lifetime.ymm` | `__destruct__` on reassignment, scope exit, `delete` and program end |
| `enums.ymm` | `inherits Enum`, numbering, names/values/items, lookup by value, extending enums, enums in a switch |
| `reflection_properties.ymm` | `__class_name__`, `__parents__`, `__function_names__`, `__variable_pairs__` and friends |
| `errors_try_catch_finally.ymm` | try/catch/else/finally, error families, rethrow, assert, error fields |
| `errors_custom_classes.ymm` | custom error classes with extra fields and codes, catch order, catching warnings |

## Standard library

| Program | What it shows |
|---|---|
| `modules_multifile.ymm` | importing functions, a constant and a class from `modules/geometry.ymm` (the helper in the sub-folder) |
| `math_module.ymm` | the Math module: constants, trigonometry, logs, Gcd/Fib/Comb, statistics, base conversion |
| `random_module.ymm` | Random (unseeded, so only checks properties that always hold): RandFloat, RandChoice, Shuffle, Sample |
| `time_module.ymm` | Time: Now, Clock, Sleep, Format and Local on fixed timestamps, a stopwatch |
| `files_and_os.ymm` | Os and FileStream: create, write, read, copy, rename, list and remove a scratch folder |
| `regex_module.ymm` | Regex: match, search with groups, find_all, replace with `$1`, a log parser |
| `serial_module.ymm` | Serial: opening a port and handling the error when the device is missing |

## Small real programs

| Program | What it shows |
|---|---|
| `sorting_algorithms.ymm` | bubble, insertion, selection, merge and quick sort checked against the built-in sort |
| `binary_search.ymm` | iterative and recursive binary search, lower bound, probe counting |
| `prime_sieve.ymm` | Sieve of Eratosthenes, twin primes, gaps, cross-check with `is_prime` |
| `matrix_multiplication.ymm` | matrices as lists of lists, multiplication, transpose, Fibonacci by matrix power |
| `n_queens.ymm` | backtracking: solution counts for boards 1-8 and a drawn solution |
| `word_frequency.ymm` | counting words with a dict, ranking, a bar chart |
| `stack_and_queue.ymm` | Stack and Queue classes, balanced brackets, breadth-first search |
| `linked_list.ymm` | a singly linked list: append, prepend, remove, reverse, `__traverse__` |
| `bank_account_simulation.ymm` | account hierarchy, custom errors, a transfer that rolls back, interest in cents |
| `rpn_calculator.ymm` | tokenizer, shunting-yard (infix to RPN) and an RPN evaluator with error handling |
| `text_table_formatter.ymm` | a table with computed column widths, alignment and box-drawing borders |
| `game_of_life.ymm` | Conway's Game of Life on a wrapping grid, a glider for five generations |
| `base_conversion.ymm` | converting to and from any base by hand, compared with the built-in methods |
| `memoized_fibonacci_bigint.ymm` | cached recursion, call counts, Fibonacci numbers far beyond 64 bits |
| `state_machine.ymm` | a table-driven turnstile, a switch-based state chain, an Enum of states |
| `caesar_cipher.ymm` | shift cipher, ROT13, cracking by letter frequency |

## Larger programs

| Program | What it shows |
|---|---|
| `wordle.ymm` | terminal Wordle: file input, set maths, `$` copies, ANSI colours (reads guesses from stdin; quits when there is none) |
| `huffman_tree.ymm` | Huffman coding with a heap, operator overloading and recursion with `@` |
| `analog_clock.ymm` | analog clock drawn with Raylib (**needs Raylib**) |
| `digital_clock.ymm` | digital clock, classes, access modifiers, the re-evaluating switch (**needs Raylib**) |
| `block_blast.ymm` | drag-and-drop block puzzle (**needs Raylib**) |
| `julian.ymm` | Julia set rendered by C++ code compiled through `cppCompile` (**needs Raylib**) |
| `maze_gen.ymm` | maze generation by randomized depth-first search (**needs Raylib**) |
| `minesweeper.ymm` | Minesweeper with textures and recursion (**needs Raylib**) |
| `pichart.ymm` | pie chart with comprehensions and static class members (**needs Raylib**) |
| `ray_caster.ymm` | a DDA ray caster, a 3D-style game (**needs Raylib**) |
| `rgb_guessing.ymm` | mouse-driven RGB guessing game (**needs Raylib**) |
| `speedometer.ymm` | 2D speedometer with trigonometry and texture caching (**needs Raylib**) |
| `openYNN.ymm` | training an XOR neural network (**needs OpenNN**) |
